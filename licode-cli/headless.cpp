// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "headless.h"

#include "claude/claudeheadlessrun.h"
#include "claude/claudeprobe.h"
#include "claude/claudeversion.h"
#include "config.h"
#include "discovery.h"
#include "exitcode.h"
#include "output.h"
#include "project.h"
#include "runtimeenvironment.h"

#include <QDir>
#include <QEventLoop>
#include <QJsonArray>
#include <QSocketNotifier>

#include <csignal>
#include <fcntl.h>
#include <unistd.h>

namespace licode::cli {

namespace {

int g_signalPipe[2] = {-1, -1};

void onSignal(int sig)
{
    const char c = char(sig);
    const int saved = errno;
    (void)!::write(g_signalPipe[1], &c, 1);
    errno = saved;
}

QJsonObject errorObject(const QString &kind, const QString &message)
{
    return {{QStringLiteral("kind"), kind}, {QStringLiteral("message"), message}};
}

// The result object shared by `json` and the last line of `stream-json`.
struct ResultInfo {
    ExitCode code = ExitFailure;
    QString status = QStringLiteral("error");
    QJsonValue resultText = QJsonValue::Null;
    QJsonValue error = QJsonValue::Null;
    PermissionMode mode = PermissionMode::Manual;
    bool planDelivered = false;
    QJsonArray denials;
    bool denialsComplete = false;
    QJsonObject projectConfiguration;
    QJsonObject runtime{{QStringLiteral("name"), QStringLiteral("claude")}};
    QJsonValue usage = QJsonValue::Null;
    QJsonValue numTurns = QJsonValue::Null;

    QJsonObject toJson() const
    {
        return {{QStringLiteral("schema"), kEventSchemaVersion},
                {QStringLiteral("type"), QStringLiteral("result")},
                {QStringLiteral("status"), status},
                {QStringLiteral("exit_code"), int(code)},
                {QStringLiteral("result"), resultText},
                {QStringLiteral("error"), error},
                {QStringLiteral("permission_mode"), permissionModeName(mode)},
                {QStringLiteral("plan_delivered"), planDelivered},
                {QStringLiteral("denials"), denials},
                {QStringLiteral("denials_complete"), denialsComplete},
                {QStringLiteral("project_configuration"), projectConfiguration},
                {QStringLiteral("runtime"), runtime},
                {QStringLiteral("usage"), usage},
                {QStringLiteral("num_turns"), numTurns}};
    }
};

void emitResult(const Request &req, const ResultInfo &info)
{
    if (req.format == OutputFormat::Text) {
        if (info.resultText.isString() && !info.resultText.toString().isEmpty()) {
            QString text = info.resultText.toString();
            if (!text.endsWith(QLatin1Char('\n')))
                text += QLatin1Char('\n');
            writeStdout(text.toUtf8());
        }
    } else {
        writeJsonLine(info.toJson());
    }
}

// Ends the run before Claude starts.
int refuse(const Request &req, ResultInfo info, ExitCode code, const QString &kind, const QString &message)
{
    info.code = code;
    info.status = QStringLiteral("error");
    info.error = errorObject(kind, message);
    diagnostic(message);
    emitResult(req, info);
    return code;
}

QJsonObject projectConfigurationJson(const QList<ProjectSource> &sources)
{
    QJsonArray ignored;
    for (const ProjectSource &s : sources)
        ignored.append(QJsonObject{{QStringLiteral("path"), s.path}, {QStringLiteral("kind"), s.kind}});
    return {{QStringLiteral("mode"), QStringLiteral("restricted")},
            {QStringLiteral("ignored_sources"), ignored}};
}

void describeDenials(const QJsonArray &denials)
{
    if (denials.isEmpty())
        return;
    QStringList tools;
    for (const QJsonValue &v : denials)
        tools << v.toObject().value(QStringLiteral("tool")).toString();
    diagnostic(QStringLiteral("denied %1 tool call%2: %3 (headless runs cannot ask for approval)")
                   .arg(denials.size())
                   .arg(denials.size() == 1 ? QString() : QStringLiteral("s"))
                   .arg(tools.join(QStringLiteral(", "))));
}

} // namespace

int runHeadless(const Request &req)
{
    ResultInfo info;
    info.mode = req.mode;

    // 1. Project and runtime environment. HOME and the XDG folders decide
    // where Licode and Claude Code read configuration, so they are checked
    // before anything is read from them.
    const QString dir = req.directory.isEmpty() ? QDir::currentPath() : req.directory;
    const ProjectLocation project = locateProject(dir);
    const QList<ProjectSource> sources = inspectClaudeSources(project);
    info.projectConfiguration = projectConfigurationJson(sources);
    const RuntimeEnvironment env = runtimeEnvironment(QProcessEnvironment::systemEnvironment(), project.roots());
    QString profileError = env.profileDirectoryError();
    if (profileError.isEmpty())
        profileError = configDirectoryProblem(project.roots());
    if (!profileError.isEmpty())
        return refuse(req, info, ExitTrustUnmet, QStringLiteral("unsafe_runtime_environment"), profileError);

    // 2. User configuration (never project-supplied).
    const UserConfig cfg = loadUserConfig();
    for (const ConfigProblem &p : cfg.problems) {
        if (p.file == QLatin1String("settings.json"))
            return refuse(req, info, ExitFailure, QStringLiteral("config_error"),
                          QStringLiteral("%1/settings.json %2; fix or remove it (see licode doctor)")
                              .arg(tildePath(cfg.directory), p.message));
    }

    // 3. Bypass needs the user's opt-in as well as the explicit flag.
    if (req.mode == PermissionMode::Bypass && !cfg.allowBypassPermissions)
        return refuse(req, info, ExitPermissionFailure, QStringLiteral("bypass_not_allowed"),
                      QStringLiteral("--permission-mode bypass needs \"allowBypassPermissions\": true in %1/settings.json")
                          .arg(tildePath(cfg.directory)));

    // 4. Executable discovery.
    for (const ConfigProblem &p : cfg.problems) {
        if (p.file == QLatin1String("providers.json"))
            return refuse(req, info, ExitBackendUnavailable, QStringLiteral("config_error"),
                          QStringLiteral("%1/providers.json %2; fix or remove it (see licode doctor)")
                              .arg(tildePath(cfg.directory), p.message));
    }
    const DiscoveryResult found = discoverExecutable(
        DiscoveryOptions::defaults(QStringLiteral("claude"), project.roots(), cfg.claudeOverrideSet, cfg.claudePathOverride));
    if (!found.overrideError.isEmpty())
        return refuse(req, info, ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                      QStringLiteral("Claude Code path in providers.json: %1").arg(found.overrideError));
    if (!found.found())
        return refuse(req, info, ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                      QStringLiteral("Claude Code was not found (run licode doctor for details)"));

    // 5. Version: only versions with recorded evidence may run.
    const ClaudeVersionProbe ver = probeClaudeVersion(found.path, 15000, env.environment);
    if (!ver.version)
        return refuse(req, info, ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                      QStringLiteral("could not read the Claude Code version from %1: %2").arg(found.path, ver.error));
    info.runtime.insert(QStringLiteral("version"), ver.version->text());
    if (!isClaudeVersionTested(*ver.version))
        return refuse(req, info, ExitBackendUnavailable, QStringLiteral("unverified_version"),
                      QStringLiteral("Claude Code %1 is not verified with Licode %2 (verified: %3). Headless runs rely "
                                     "on its restricted launch and approval handling, so Licode refuses to run it.")
                          .arg(ver.version->text(), QStringLiteral(LICODE_VERSION),
                               claudeTestedVersions().join(QStringLiteral(", "))));

    // 6. Permission mode.
    const ClaudeModeSupport support = claudeHeadlessModeSupport(req.mode);
    if (!support.supported)
        return refuse(req, info, ExitModeUnsupported, QStringLiteral("mode_unsupported"),
                      QStringLiteral("--permission-mode %1 is not available: %2")
                          .arg(permissionModeName(req.mode), support.reason));

    if (!sources.isEmpty() && req.format == OutputFormat::Text) {
        QStringList names;
        for (const ProjectSource &s : sources)
            names << s.path;
        diagnostic(QStringLiteral("project configuration stays inactive (restricted launch; project trust is not "
                                  "available yet): %1").arg(names.join(QStringLiteral(", "))));
    }

    // 7. Run.
    ClaudeRunOptions opts;
    opts.executable = found.path;
    opts.workingDirectory = project.launchDir;
    opts.prompt = req.prompt;
    opts.mode = req.mode;
    opts.model = req.model;
    opts.environment = env.environment;
    opts.includePartialMessages = req.format == OutputFormat::StreamJson;
    ClaudeHeadlessRun run(opts);

    if (req.format == OutputFormat::StreamJson) {
        writeJsonLine({{QStringLiteral("schema"), kEventSchemaVersion},
                       {QStringLiteral("seq"), 0},
                       {QStringLiteral("type"), QStringLiteral("run_started")},
                       {QStringLiteral("permission_mode"), permissionModeName(req.mode)},
                       {QStringLiteral("project_configuration"), info.projectConfiguration},
                       {QStringLiteral("runtime"), info.runtime}});
        QObject::connect(&run, &ClaudeHeadlessRun::eventRecorded, [](const Event &e) {
            if (e.type != EventType::Raw)
                writeJsonLine(e.toJson());
        });
    }

    // Ctrl+C / SIGTERM: interrupt the turn; a second signal kills Claude.
    if (::pipe2(g_signalPipe, O_CLOEXEC | O_NONBLOCK) != 0)
        return refuse(req, info, ExitFailure, QStringLiteral("internal"), QStringLiteral("cannot install signal handlers"));
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    QSocketNotifier notifier(g_signalPipe[0], QSocketNotifier::Read);
    QObject::connect(&notifier, &QSocketNotifier::activated, [&run] {
        char buf[16];
        while (::read(g_signalPipe[0], buf, sizeof buf) > 0) {
        }
        run.interrupt();
    });

    QEventLoop loop;
    QObject::connect(&run, &ClaudeHeadlessRun::finished, &loop, &QEventLoop::quit);
    run.start();
    if (!run.isFinished())
        loop.exec();

    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);

    const ClaudeOutcome outcome = run.outcome();
    info.code = outcome.code;
    info.status = outcome.status;
    if (!outcome.errorKind.isEmpty())
        info.error = errorObject(outcome.errorKind, outcome.errorMessage);
    const QString text = run.resultText();
    if (!text.isEmpty())
        info.resultText = text;
    info.planDelivered = run.planDelivered();
    info.denials = run.denials();
    info.denialsComplete = run.denialsComplete();
    const QJsonObject runtime = run.runtimeInfo();
    for (auto it = runtime.begin(); it != runtime.end(); ++it)
        info.runtime.insert(it.key(), *it);
    const QJsonObject usage = run.usage();
    if (!usage.isEmpty())
        info.usage = usage;
    if (const auto turns = run.numTurns())
        info.numTurns = *turns;

    describeDenials(info.denials);
    if (outcome.code != ExitSuccess) {
        diagnostic(outcome.errorMessage);
        if (outcome.errorKind == QLatin1String("missing_result") || outcome.errorKind == QLatin1String("backend_unavailable")) {
            for (const QString &line : run.stderrTail())
                diagnosticRaw(QStringLiteral("  claude: ") + line + QLatin1Char('\n'));
        }
    }
    emitResult(req, info);
    return outcome.code;
}

} // namespace licode::cli
