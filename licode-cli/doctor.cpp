// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "doctor.h"

#include "claude/claudeprobe.h"
#include "local/ollamamanager.h"
#include "openai/openterminalexecutor.h"
#include "runtimeversion.h"
#include "codex/codexprobe.h"
#include "config.h"
#include "discovery.h"
#include "events.h"
#include "exitcode.h"
#include "output.h"
#include "privatefiles.h"
#include "project.h"
#include "runtimeenvironment.h"

#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QTimer>
#include <QUrl>

namespace licode::cli {

namespace {

struct Finding {
    QString severity; // "ok", "info", "warning", "error"
    QString area;     // "config", "claude", "codex", "project"
    QString message;
};

} // namespace

int runDoctor(const Request &req)
{
    QList<Finding> findings;
    bool criticalConfig = false;
    auto add = [&findings](const char *sev, const char *area, const QString &msg) {
        findings.append({QString::fromLatin1(sev), QString::fromLatin1(area), msg});
    };

    // Project and runtime environment first: HOME and the XDG folders decide
    // where Licode and Claude Code read configuration, so nothing is read
    // from them, and nothing started, until they are known to be safe.
    const ProjectLocation project = locateProject(QDir::currentPath());
    const RuntimeEnvironment env = runtimeEnvironment(QProcessEnvironment::systemEnvironment(), project.roots());
    QString profileError = env.profileDirectoryError();
    if (profileError.isEmpty())
        profileError = configDirectoryProblem(project.roots());
    const bool profileSafe = profileError.isEmpty();

    // Configuration.
    UserConfig cfg;
    if (!profileSafe) {
        add("error", "config", QStringLiteral("%1; Licode's configuration was not read").arg(profileError));
        criticalConfig = true;
    } else {
        cfg = loadUserConfig();
        if (QFileInfo::exists(cfg.directory)) {
            const QString problem = PrivateFiles::privacyProblem(cfg.directory, true);
            if (!problem.isEmpty()) {
                add("error", "config", QStringLiteral("%1 %2").arg(tildePath(cfg.directory), problem));
                criticalConfig = true;
            } else {
                add("ok", "config", QStringLiteral("%1 is private").arg(tildePath(cfg.directory)));
            }
        } else {
            add("info", "config", QStringLiteral("%1 does not exist; defaults apply").arg(tildePath(cfg.directory)));
        }
        for (const ConfigProblem &p : cfg.problems) {
            add("error", "config", QStringLiteral("%1 %2; its settings are ignored").arg(p.file, p.message));
            criticalConfig = true;
        }
        for (const QString &w : cfg.warnings)
            add("warning", "config", w);
        add("info", "config", cfg.allowBypassPermissions ? QStringLiteral("Bypass permissions is allowed in settings.json")
                                                         : QStringLiteral("Bypass permissions is not allowed (default)"));
    }

    // Claude Code.
    // A broken providers.json is already a critical error; its override is not used.
    bool providersBroken = false;
    for (const ConfigProblem &p : cfg.problems)
        providersBroken |= p.file == QLatin1String("providers.json");

    // The same environment `licode -p` gives the runtimes.
    if (!env.droppedRuntimeVariables.isEmpty()) {
        const QStringList &names = env.droppedRuntimeVariables;
        QString list = names.mid(0, 6).join(QStringLiteral(", "));
        if (names.size() > 6)
            list += QStringLiteral(" and %1 more").arg(names.size() - 6);
        add("info", "config", QStringLiteral("not passed to the runtimes: %1 (Licode starts runtimes with a clean "
                                             "environment; sign in with Claude Code or Codex itself)").arg(list));
    }

    auto checkRuntime = [&](Runtime runtime, QJsonObject &json) -> bool {
        const bool codex = runtime == Runtime::Codex;
        const QString title = runtimeTitle(runtime);
        const QByteArray areaBytes = runtimeName(runtime).toLatin1();
        const char *area = areaBytes.constData();
        DiscoveryResult found;
        if (profileSafe)
            found = discoverExecutable(DiscoveryOptions::defaults(
                runtimeName(runtime), project.roots(),
                (codex ? cfg.codexOverrideSet : cfg.claudeOverrideSet) && !providersBroken,
                codex ? cfg.codexPathOverride : cfg.claudePathOverride));
        QJsonArray considered;
        for (const DiscoveryCandidate &c : found.considered) {
            considered.append(QJsonObject{{QStringLiteral("path"), c.path}, {QStringLiteral("rejection"), c.rejection}});
            if (!c.rejection.isEmpty() && c.path != found.path)
                add("info", area, QStringLiteral("%1: %2").arg(tildePath(c.path), c.rejection));
        }
        json.insert(QStringLiteral("considered"), considered);

        if (!profileSafe) {
            add("error", area, QStringLiteral("not started: HOME and the XDG folders must be outside the project"));
            json.insert(QStringLiteral("status"), QStringLiteral("unsafe_runtime_environment"));
            return false;
        }
        if (!found.overrideError.isEmpty()) {
            add("error", area, QStringLiteral("providers.json: %1; fix or clear the override").arg(found.overrideError));
            criticalConfig = true;
            json.insert(QStringLiteral("status"), QStringLiteral("invalid_override"));
            return false;
        }
        if (!found.found()) {
            add(codex ? "info" : "error", area,
                QStringLiteral("%1 not found on the filtered PATH or in the fallback folders").arg(title));
            json.insert(QStringLiteral("status"), QStringLiteral("not_found"));
            return false;
        }
        QString where = QStringLiteral("%1 (%2)").arg(tildePath(found.path), found.source);
        if (!found.resolvedPath.isEmpty() && found.resolvedPath != found.path)
            where += QStringLiteral(" -> %1").arg(tildePath(found.resolvedPath));
        add("ok", area, where);
        json.insert(QStringLiteral("path"), found.path);
        json.insert(QStringLiteral("resolved_path"), found.resolvedPath);
        json.insert(QStringLiteral("source"), found.source);

        const RuntimeVersionCheck version = checkRuntimeVersion(runtime, found.path, env.environment);
        json.insert(QStringLiteral("version_status"), versionStatusName(version.status));
        if (version.text.isEmpty()) {
            add("error", area, QStringLiteral("version unknown: %1").arg(version.error));
            json.insert(QStringLiteral("status"), QStringLiteral("version_unknown"));
            return false;
        }
        json.insert(QStringLiteral("version"), version.text);
        if (version.status == VersionStatus::Verified)
            add("ok", area, QStringLiteral("version %1 (verified)").arg(version.text));
        else if (version.runnable())
            add("warning", area, unverifiedVersionNotice(runtime, version.text, version.verified));
        else {
            add("error", area, unverifiedVersionNotice(runtime, version.text, version.verified)
                                  + QStringLiteral("; runs are refused"));
            json.insert(QStringLiteral("status"), QStringLiteral("unusable"));
            return false;
        }

        add("warning", area, QStringLiteral("automatic compaction events are supported; reaching the context limit live has not been verified"));
        QJsonObject authJson;
        std::optional<bool> loggedIn;
        if (codex) {
            // Codex's own login in ~/.codex is used as it is; Licode reads
            // only the account type, never the credential store.
            const CodexAccountProbe auth = probeCodexAccount(found.path, 20000, env.environment);
            loggedIn = auth.loggedIn;
            if (auth.loggedIn.has_value()) {
                authJson.insert(QStringLiteral("logged_in"), *auth.loggedIn);
                authJson.insert(QStringLiteral("method"), auth.accountType);
                if (*auth.loggedIn)
                    add("ok", area, QStringLiteral("signed in with Codex's own login (%1)").arg(auth.accountType));
                else
                    add("error", area, QStringLiteral("not signed in: sign in with Codex itself (codex login)"));
            } else {
                authJson.insert(QStringLiteral("logged_in"), QJsonValue::Null);
                add("warning", area, QStringLiteral("sign-in status unknown: %1").arg(auth.error));
            }
            if (auth.modelsReported)
                json.insert(QStringLiteral("models"), int(auth.models.size()));
        } else {
            const ClaudeAuthProbe auth = probeClaudeAuth(found.path, 15000, env.environment);
            loggedIn = auth.loggedIn;
            if (auth.loggedIn.has_value()) {
                authJson.insert(QStringLiteral("logged_in"), *auth.loggedIn);
                authJson.insert(QStringLiteral("method"), auth.authMethod);
                authJson.insert(QStringLiteral("provider"), auth.apiProvider);
                if (*auth.loggedIn)
                    add("ok", area, QStringLiteral("signed in (%1, %2)").arg(auth.authMethod, auth.apiProvider));
                else
                    add("error", area, QStringLiteral("not signed in: sign in with Claude Code (claude auth login)"));
            } else {
                authJson.insert(QStringLiteral("logged_in"), QJsonValue::Null);
                add("warning", area, QStringLiteral("sign-in status unknown: %1").arg(auth.error));
            }
        }
        json.insert(QStringLiteral("auth"), authJson);

        const bool usable = loggedIn.value_or(true);
        json.insert(QStringLiteral("status"), usable ? QStringLiteral("usable") : QStringLiteral("unusable"));
        add("info", area, codex
                ? QStringLiteral("modes: manual (read-only sandbox, each command and edit asked). Not available: "
                                 "accept-edits, auto, plan, bypass. Project hooks stay off (E06)")
                : QStringLiteral("headless modes: manual, accept-edits, plan. Not available: auto, bypass "
                                 "(not verified for unattended runs)"));
        return usable;
    };

    QJsonObject claude, codexJson, geminiJson, localJson;
    const bool claudeUsable = checkRuntime(Runtime::Claude, claude);
    const bool codexUsable = checkRuntime(Runtime::Codex, codexJson);

    // Gemini (API key + endpoint).
    bool geminiUsable = false;
    if (!profileSafe) {
        add("error", "gemini", QStringLiteral("not checked: HOME and the XDG folders must be outside the project"));
        geminiJson.insert(QStringLiteral("status"), QStringLiteral("unsafe_runtime_environment"));
    } else {
        const QString urlErr = validateEndpointUrl(cfg.geminiBaseUrl);
        const QString apiKey = effectiveGeminiApiKey(cfg);
        geminiJson.insert(QStringLiteral("endpoint"), cfg.geminiBaseUrl);
        geminiJson.insert(QStringLiteral("api_key_set"), !apiKey.isEmpty());
        geminiJson.insert(QStringLiteral("default_model"), cfg.geminiDefaultModel);
        if (!urlErr.isEmpty()) {
            add("error", "gemini", QStringLiteral("invalid endpoint URL: %1").arg(urlErr));
            geminiJson.insert(QStringLiteral("status"), QStringLiteral("invalid_endpoint"));
        } else if (apiKey.isEmpty()) {
            add("info", "gemini", QStringLiteral("no Gemini API key configured (set in Settings -> Models or GEMINI_API_KEY)"));
            geminiJson.insert(QStringLiteral("status"), QStringLiteral("not_configured"));
        } else {
            geminiUsable = true;
            add("ok", "gemini", QStringLiteral("API key configured (%1, default model %2)").arg(cfg.geminiBaseUrl, cfg.geminiDefaultModel));
            geminiJson.insert(QStringLiteral("status"), QStringLiteral("usable"));
        }
    }

    // Local Models (Ollama / Open WebUI + Open Terminal).
    bool localUsable = false;
    if (!profileSafe) {
        add("error", "local", QStringLiteral("not checked: HOME and the XDG folders must be outside the project"));
        localJson.insert(QStringLiteral("status"), QStringLiteral("unsafe_runtime_environment"));
    } else {
        const QString endpoint = cfg.localBackend == QLatin1String("open-webui") ? cfg.openWebUiUrl : cfg.ollamaUrl;
        const QString urlErr = validateEndpointUrl(endpoint);
        const QString otPath = OpenTerminalExecutor::discoverOpenTerminal(cfg.openTerminalPath);
        localJson.insert(QStringLiteral("backend"), cfg.localBackend);
        localJson.insert(QStringLiteral("endpoint"), endpoint);
        localJson.insert(QStringLiteral("open_terminal_available"), !otPath.isEmpty() || !cfg.openTerminalUrl.isEmpty());
        if (!otPath.isEmpty())
            localJson.insert(QStringLiteral("open_terminal_path"), otPath);
        if (!urlErr.isEmpty()) {
            add("error", "local", QStringLiteral("invalid endpoint URL: %1").arg(urlErr));
            localJson.insert(QStringLiteral("status"), QStringLiteral("invalid_endpoint"));
        } else {
            OllamaManager mgr;
            mgr.configure(cfg.localBackend, QUrl(cfg.ollamaUrl, QUrl::StrictMode),
                          QUrl(cfg.openWebUiUrl, QUrl::StrictMode), cfg.openWebUiApiKey);
            bool reachable = false;
            QList<LocalModelInfo> installed;
            QString localErr;
            QEventLoop loop;
            QTimer::singleShot(3000, &loop, &QEventLoop::quit);
            mgr.listInstalled([&](bool ok, const QList<LocalModelInfo> &models, const QString &err) {
                reachable = ok;
                installed = models;
                localErr = err;
                loop.quit();
            });
            loop.exec();
            localJson.insert(QStringLiteral("reachable"), reachable);
            localJson.insert(QStringLiteral("installed_models"), int(installed.size()));
            if (reachable) {
                localUsable = !installed.isEmpty();
                add("ok", "local", QStringLiteral("%1 reachable at %2 (%3 model(s) installed)")
                                       .arg(cfg.localBackend, endpoint).arg(installed.size()));
                localJson.insert(QStringLiteral("status"), localUsable ? QStringLiteral("usable") : QStringLiteral("no_models"));
            } else {
                add("info", "local", QStringLiteral("%1 not reachable at %2 (%3)")
                                         .arg(cfg.localBackend, endpoint, localErr.isEmpty() ? QStringLiteral("timed out") : localErr));
                localJson.insert(QStringLiteral("status"), QStringLiteral("unreachable"));
            }
            if (!otPath.isEmpty())
                add("ok", "local", QStringLiteral("open-terminal found at %1").arg(tildePath(otPath)));
            else if (!cfg.openTerminalUrl.isEmpty())
                add("ok", "local", QStringLiteral("open-terminal configured at %1").arg(cfg.openTerminalUrl));
            else
                add("info", "local", QStringLiteral("open-terminal not found (built-in Qt tool fallback will be used)"));
        }
    }

    // Usable: no critical configuration error, at least one runtime usable,
    // and none that is installed unusable (a runtime that is not installed
    // does not count against the result).
    const bool codexMissing = codexJson.value(QStringLiteral("status")).toString() == QLatin1String("not_found");
    const bool claudeMissing = claude.value(QStringLiteral("status")).toString() == QLatin1String("not_found");
    const bool usable = (claudeUsable || codexUsable || geminiUsable || localUsable)
        && (claudeUsable || claudeMissing) && (codexUsable || codexMissing);

    const QList<ProjectSource> sources = inspectClaudeSources(project) + inspectCodexSources(project);
    const QStringList codexSkills = codexRepositorySkillFolders(inspectCodexSources(project));
    if (!codexSkills.isEmpty())
        add("warning", "project", QStringLiteral("Codex cannot open this folder restricted: it loads repository skills (%1) "
                                                 "even in an untrusted folder").arg(codexSkills.join(QStringLiteral(", "))));
    if (!sources.isEmpty()) {
        QStringList names;
        for (const ProjectSource &s : sources)
            names << s.path;
        add("info", "project",
            QStringLiteral("this folder has project configuration (%1); headless runs keep it inactive, and project "
                           "trust is not available yet").arg(names.join(QStringLiteral(", "))));
    }

    const ExitCode code = (usable && !criticalConfig) ? ExitSuccess : ExitFailure;

    if (req.doctorJson) {
        QJsonArray list;
        for (const Finding &f : findings)
            list.append(QJsonObject{{QStringLiteral("severity"), f.severity},
                                    {QStringLiteral("area"), f.area},
                                    {QStringLiteral("message"), f.message}});
        QJsonArray usableBackends;
        if (claudeUsable)
            usableBackends.append(QStringLiteral("claude"));
        if (codexUsable)
            usableBackends.append(QStringLiteral("codex"));
        if (geminiUsable)
            usableBackends.append(QStringLiteral("gemini"));
        if (localUsable)
            usableBackends.append(QStringLiteral("local"));
        writeJsonLine({{QStringLiteral("schema"), kEventSchemaVersion},
                       {QStringLiteral("type"), QStringLiteral("doctor")},
                       {QStringLiteral("licode_version"), QStringLiteral(LICODE_VERSION)},
                       {QStringLiteral("exit_code"), int(code)},
                       {QStringLiteral("usable_backends"), usableBackends},
                       {QStringLiteral("critical_configuration_error"), criticalConfig},
                       {QStringLiteral("config_directory"), profileSafe ? QJsonValue(cfg.directory) : QJsonValue()},
                       {QStringLiteral("backends"),
                        QJsonObject{{QStringLiteral("claude"), claude},
                                    {QStringLiteral("codex"), codexJson},
                                    {QStringLiteral("gemini"), geminiJson},
                                    {QStringLiteral("local"), localJson}}},
                       {QStringLiteral("findings"), list}});
        return code;
    }

    QString text = QStringLiteral("Licode %1 doctor\n").arg(QStringLiteral(LICODE_VERSION));
    const struct {
        const char *area;
        const char *title;
    } sections[] = {{"config", "Configuration"}, {"claude", "Claude Code"}, {"codex", "Codex"},
                    {"gemini", "Gemini"}, {"local", "Local Models"}, {"project", "This folder"}};
    for (const auto &s : sections) {
        bool header = false;
        for (const Finding &f : findings) {
            if (f.area != QLatin1StringView(s.area))
                continue;
            if (!header) {
                text += QStringLiteral("\n%1\n").arg(QLatin1StringView(s.title));
                header = true;
            }
            text += QStringLiteral("  %1 %2\n").arg(f.severity.leftJustified(8), f.message);
        }
    }
    QStringList usableNames;
    if (claudeUsable)
        usableNames << QStringLiteral("Claude Code");
    if (codexUsable)
        usableNames << QStringLiteral("Codex");
    if (geminiUsable)
        usableNames << QStringLiteral("Gemini");
    if (localUsable)
        usableNames << QStringLiteral("Local Models");
    if (code == ExitSuccess)
        text += QStringLiteral("\nResult: usable: %1.\n").arg(usableNames.join(QStringLiteral(", ")));
    else if (!usableNames.isEmpty() && !criticalConfig)
        text += QStringLiteral("\nResult: usable: %1; the other runtime needs attention.\n").arg(usableNames.join(QStringLiteral(", ")));
    else
        text += QStringLiteral("\nResult: no usable backend or a critical configuration error.\n");
    writeStdout(text.toUtf8());
    return code;
}

} // namespace licode::cli
