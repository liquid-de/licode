// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "headless.h"

#include "launch.h"

#include "claude/claudeheadlessrun.h"
#include "codex/codexsession.h"
#include "openai/openaicompatession.h"
#include "import/runtimestores.h"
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

bool installSignalPipe()
{
    if (::pipe2(g_signalPipe, O_CLOEXEC | O_NONBLOCK) != 0)
        return false;
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);
    return true;
}

// `licode -p` over any AgentSession (Codex, Gemini, Local): one turn, every
// host approval declined.
int runSessionHeadless(AgentSession &session, const Request &req, ResultInfo info)
{
    if (req.format == OutputFormat::StreamJson) {
        writeJsonLine({{QStringLiteral("schema"), kEventSchemaVersion},
                       {QStringLiteral("seq"), 0},
                       {QStringLiteral("type"), QStringLiteral("run_started")},
                       {QStringLiteral("permission_mode"), permissionModeName(req.mode)},
                       {QStringLiteral("project_configuration"), info.projectConfiguration},
                       {QStringLiteral("runtime"), info.runtime}});
    }
    QJsonArray denials;
    QObject::connect(&session, &AgentSession::eventRecorded, [&](const Event &e) {
        if (e.type == EventType::ApprovalDenied)
            denials.append(QJsonObject{{QStringLiteral("tool"), e.data.value(QStringLiteral("tool"))},
                                       {QStringLiteral("tool_use_id"), e.data.value(QStringLiteral("tool_use_id"))},
                                       {QStringLiteral("input"), e.data.value(QStringLiteral("input"))}});
        if (req.format == OutputFormat::StreamJson && e.type != EventType::Raw)
            writeJsonLine(e.toJson());
    });

    if (!installSignalPipe())
        return refuse(req, info, ExitFailure, QStringLiteral("internal"), QStringLiteral("cannot install signal handlers"));
    QSocketNotifier notifier(g_signalPipe[0], QSocketNotifier::Read);
    QObject::connect(&notifier, &QSocketNotifier::activated, [&session] {
        char buf[16];
        while (::read(g_signalPipe[0], buf, sizeof buf) > 0) {
        }
        session.interrupt();
    });

    std::optional<TurnOutcome> outcome;
    int endCode = ExitFailure;
    QString endMessage;
    QEventLoop loop;
    QObject::connect(&session, &AgentSession::ready, [&] {
        if (!session.sendPrompt(req.prompt))
            session.stop();
    });
    QObject::connect(&session, &AgentSession::turnFinished, [&](const TurnOutcome &o) {
        outcome = o;
        session.stop();
    });
    QObject::connect(&session, &AgentSession::ended, [&](int code, const QString &message) {
        endCode = code;
        endMessage = message;
        loop.quit();
    });
    session.start();
    if (session.state() != AgentSession::State::Ended)
        loop.exec();
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);

    info.runtime.insert(QStringLiteral("session_id"), session.runtimeSessionId());
    if (!session.model().isEmpty())
        info.runtime.insert(QStringLiteral("model"), session.model());
    if (!req.resumeId.isEmpty())
        info.runtime.insert(QStringLiteral("forked_from"), req.resumeId);
    info.denials = denials;
    if (outcome) {
        info.code = codexTurnExitCode(*outcome);
        info.status = outcome->status;
        if (!outcome->errorKind.isEmpty())
            info.error = errorObject(outcome->errorKind, outcome->errorMessage);
        if (!outcome->resultText.isEmpty())
            info.resultText = outcome->resultText;
        info.denialsComplete = outcome->denialsComplete;
        info.planDelivered = outcome->planDelivered;
        if (!outcome->usage.isEmpty())
            info.usage = outcome->usage;
        info.numTurns = 1;
    } else {
        info.code = ExitCode(endCode == 0 ? ExitFailure : endCode);
        info.status = info.code == ExitInterrupted ? QStringLiteral("interrupted") : QStringLiteral("error");
        const QString message = endMessage.isEmpty()
            ? QStringLiteral("%1 ended without finishing the turn").arg(runtimeTitle(session.runtime()))
            : endMessage;
        info.error = errorObject(info.code == ExitBackendUnavailable ? QStringLiteral("backend_unavailable")
                                                                     : QStringLiteral("missing_result"),
                                 message);
        diagnostic(message);
        for (const QString &line : session.stderrTail())
            diagnosticRaw(QStringLiteral("  %1: %2\n").arg(runtimeName(session.runtime()), line));
    }
    describeDenials(info.denials);
    if (outcome && info.code != ExitSuccess)
        diagnostic(outcome->errorMessage);
    emitResult(req, info);
    return info.code;
}

int runCodexHeadless(const Request &req, const RuntimeLaunch &launch, ResultInfo info)
{
    CodexRunOptions opts;
    opts.allowBypassPermissions = launch.config.allowBypassPermissions;
    opts.executable = launch.executable;
    opts.workingDirectory = launch.project.launchDir;
    opts.untrustedRoots = launch.codexUntrustedRoots;
    opts.extraSkillRoots = launch.codexExtraSkillRoots;
    opts.mode = req.mode;
    opts.model = req.model;
    opts.systemPrompt = launch.systemPrompt();
    opts.effort = req.effort;
    opts.headless = true;
    opts.forkThreadId = req.resumeId;
    opts.environment = launch.environment.environment;
    if (req.effort)
        info.runtime.insert(QStringLiteral("effort"), reasoningEffortName(*req.effort));
    CodexSession session(opts);
    return runSessionHeadless(session, req, std::move(info));
}

int runOpenAICompatHeadless(const Request &req, const RuntimeLaunch &launch, ResultInfo info)
{
    const QString model = splitQualifiedModel(req.model).runtime ? splitQualifiedModel(req.model).model : req.model;
    const OpenAICompatOptions opts = openAICompatOptionsFromLaunch(launch, req.mode, model, launch.systemPrompt(), true);
    OpenAICompatSession session(opts);
    return runSessionHeadless(session, req, std::move(info));
}

} // namespace

int runHeadless(const Request &req)
{
    ResultInfo info;
    info.mode = req.mode;
    const Runtime runtime = chooseRuntime(req.runtime, req.model);
    info.runtime.insert(QStringLiteral("name"), runtimeName(runtime));

    // 1-7. Project, profile folders, configuration, Bypass opt-in,
    // discovery, version and mode (runtimelaunch.h).
    const RuntimeLaunch launch = prepareLaunch(runtime, req.directory, req.mode, false);
    const QList<ProjectSource> &sources = launch.sources;
    info.projectConfiguration = projectConfigurationJson(sources);
    if (!launch.version.isEmpty())
        info.runtime.insert(QStringLiteral("version"), launch.version);
    if (!launch.verifiedVersions.isEmpty())
        info.runtime.insert(QStringLiteral("version_status"), versionStatusName(launch.versionStatus));
    if (!launch.ok())
        return refuse(req, info, launch.code, launch.kind, launch.message);
    if (launch.versionStatus == VersionStatus::Unverified)
        diagnostic(unverifiedVersionNotice(runtime, launch.version, launch.verifiedVersions));

    // An imported session must exist in the user's own store.
    if (!req.resumeId.isEmpty()) {
        QString error;
        if (!findImportedSession(RuntimeStores::fromEnvironment(launch.environment.environment), runtime, req.resumeId, &error))
            return refuse(req, info, ExitInvalidArguments, QStringLiteral("unknown_session"), error);
    }
    const ProjectLocation &project = launch.project;
    const RuntimeEnvironment &env = launch.environment;

    if (!sources.isEmpty() && req.format == OutputFormat::Text) {
        QStringList names;
        for (const ProjectSource &s : sources)
            names << s.path;
        diagnostic(QStringLiteral("project configuration stays inactive (restricted launch; project trust is not "
                                  "available yet): %1").arg(names.join(QStringLiteral(", "))));
    }

    if (runtime == Runtime::Codex)
        return runCodexHeadless(req, launch, info);
    if (runtime == Runtime::Gemini || runtime == Runtime::Local)
        return runOpenAICompatHeadless(req, launch, info);

    // 8. Run.
    ClaudeRunOptions opts;
    opts.allowBypassPermissions = launch.config.allowBypassPermissions;
    opts.resumeSessionId = req.resumeId;
    opts.executable = launch.executable;
    opts.workingDirectory = project.launchDir;
    opts.prompt = req.prompt;
    opts.mode = req.mode;
    opts.model = req.model;
    opts.systemPrompt = launch.systemPrompt();
    opts.effort = req.effort;
    opts.environment = env.environment;
    if (req.effort)
        info.runtime.insert(QStringLiteral("effort"), reasoningEffortName(*req.effort));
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
    if (!installSignalPipe())
        return refuse(req, info, ExitFailure, QStringLiteral("internal"), QStringLiteral("cannot install signal handlers"));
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
    const QJsonObject runtimeInfo = run.runtimeInfo();
    for (auto it = runtimeInfo.begin(); it != runtimeInfo.end(); ++it)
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
