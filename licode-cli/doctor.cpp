// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "doctor.h"

#include "claude/claudeprobe.h"
#include "claude/claudeversion.h"
#include "config.h"
#include "discovery.h"
#include "events.h"
#include "exitcode.h"
#include "output.h"
#include "privatefiles.h"
#include "project.h"
#include "runtimeenvironment.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>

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
    DiscoveryResult found;
    if (profileSafe)
        found = discoverExecutable(DiscoveryOptions::defaults(
            QStringLiteral("claude"), project.roots(), cfg.claudeOverrideSet && !providersBroken, cfg.claudePathOverride));

    // The same environment `licode -p` gives Claude Code.
    if (!env.droppedRuntimeVariables.isEmpty()) {
        const QStringList &names = env.droppedRuntimeVariables;
        QString list = names.mid(0, 6).join(QStringLiteral(", "));
        if (names.size() > 6)
            list += QStringLiteral(" and %1 more").arg(names.size() - 6);
        add("info", "claude", QStringLiteral("not passed to Claude Code: %1 (Licode starts runtimes with a clean "
                                             "environment; sign in with Claude Code itself)").arg(list));
    }

    QJsonObject claude;
    QJsonArray considered;
    for (const DiscoveryCandidate &c : found.considered) {
        considered.append(QJsonObject{{QStringLiteral("path"), c.path}, {QStringLiteral("rejection"), c.rejection}});
        if (!c.rejection.isEmpty() && c.path != found.path)
            add("info", "claude", QStringLiteral("%1: %2").arg(tildePath(c.path), c.rejection));
    }
    claude.insert(QStringLiteral("considered"), considered);

    bool usable = false;
    if (!profileSafe) {
        add("error", "claude", QStringLiteral("not started: HOME and the XDG folders must be outside the project"));
        claude.insert(QStringLiteral("status"), QStringLiteral("unsafe_runtime_environment"));
    } else if (!found.overrideError.isEmpty()) {
        add("error", "claude", QStringLiteral("providers.json: %1; fix or clear the override").arg(found.overrideError));
        criticalConfig = true;
        claude.insert(QStringLiteral("status"), QStringLiteral("invalid_override"));
    } else if (!found.found()) {
        add("error", "claude", QStringLiteral("Claude Code not found on the filtered PATH or in the fallback folders"));
        claude.insert(QStringLiteral("status"), QStringLiteral("not_found"));
    } else {
        QString where = QStringLiteral("%1 (%2)").arg(tildePath(found.path), found.source);
        if (!found.resolvedPath.isEmpty() && found.resolvedPath != found.path)
            where += QStringLiteral(" -> %1").arg(tildePath(found.resolvedPath));
        add("ok", "claude", where);
        claude.insert(QStringLiteral("path"), found.path);
        claude.insert(QStringLiteral("resolved_path"), found.resolvedPath);
        claude.insert(QStringLiteral("source"), found.source);

        const ClaudeVersionProbe ver = probeClaudeVersion(found.path, 15000, env.environment);
        bool tested = false;
        if (!ver.version) {
            add("error", "claude", QStringLiteral("version unknown: %1").arg(ver.error));
            claude.insert(QStringLiteral("status"), QStringLiteral("version_unknown"));
        } else {
            tested = isClaudeVersionTested(*ver.version);
            claude.insert(QStringLiteral("version"), ver.version->text());
            claude.insert(QStringLiteral("version_status"), tested ? QStringLiteral("verified") : QStringLiteral("unverified"));
            if (tested)
                add("ok", "claude", QStringLiteral("version %1 (verified)").arg(ver.version->text()));
            else
                add("error", "claude",
                    QStringLiteral("version %1 is not verified with Licode %2 (verified: %3); headless runs are refused")
                        .arg(ver.version->text(), QStringLiteral(LICODE_VERSION),
                             claudeTestedVersions().join(QStringLiteral(", "))));
        }

        const ClaudeAuthProbe auth = probeClaudeAuth(found.path, 15000, env.environment);
        QJsonObject authJson;
        if (auth.loggedIn.has_value()) {
            authJson.insert(QStringLiteral("logged_in"), *auth.loggedIn);
            authJson.insert(QStringLiteral("method"), auth.authMethod);
            authJson.insert(QStringLiteral("provider"), auth.apiProvider);
            if (*auth.loggedIn)
                add("ok", "claude", QStringLiteral("signed in (%1, %2)").arg(auth.authMethod, auth.apiProvider));
            else
                add("error", "claude", QStringLiteral("not signed in: sign in with Claude Code (claude auth login)"));
        } else {
            authJson.insert(QStringLiteral("logged_in"), QJsonValue::Null);
            add("warning", "claude", QStringLiteral("sign-in status unknown: %1").arg(auth.error));
        }
        claude.insert(QStringLiteral("auth"), authJson);

        usable = tested && auth.loggedIn.value_or(true);
        claude.insert(QStringLiteral("status"), usable ? QStringLiteral("usable") : QStringLiteral("unusable"));
        if (tested) {
            add("info", "claude", QStringLiteral("headless modes: manual, accept-edits, plan. Not available: auto, bypass "
                                                 "(not verified for unattended runs)"));
        }
    }

    add("info", "codex", QStringLiteral("Codex support arrives in Licode 0.2"));

    const QList<ProjectSource> sources = inspectClaudeSources(project);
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
        if (usable)
            usableBackends.append(QStringLiteral("claude"));
        writeJsonLine({{QStringLiteral("schema"), kEventSchemaVersion},
                       {QStringLiteral("type"), QStringLiteral("doctor")},
                       {QStringLiteral("licode_version"), QStringLiteral(LICODE_VERSION)},
                       {QStringLiteral("exit_code"), int(code)},
                       {QStringLiteral("usable_backends"), usableBackends},
                       {QStringLiteral("critical_configuration_error"), criticalConfig},
                       {QStringLiteral("config_directory"), profileSafe ? QJsonValue(cfg.directory) : QJsonValue()},
                       {QStringLiteral("backends"),
                        QJsonObject{{QStringLiteral("claude"), claude},
                                    {QStringLiteral("codex"), QJsonObject{{QStringLiteral("status"),
                                                                           QStringLiteral("not_in_this_release")}}}}},
                       {QStringLiteral("findings"), list}});
        return code;
    }

    QString text = QStringLiteral("Licode %1 doctor\n").arg(QStringLiteral(LICODE_VERSION));
    const struct {
        const char *area;
        const char *title;
    } sections[] = {{"config", "Configuration"}, {"claude", "Claude Code"}, {"codex", "Codex"}, {"project", "This folder"}};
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
    text += code == ExitSuccess ? QStringLiteral("\nResult: Claude Code is usable.\n")
                                : QStringLiteral("\nResult: no usable backend or a critical configuration error.\n");
    writeStdout(text.toUtf8());
    return code;
}

} // namespace licode::cli
