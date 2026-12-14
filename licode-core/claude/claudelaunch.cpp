// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "claude/claudelaunch.h"

#include "claude/claudeprobe.h"
#include "claude/claudeversion.h"
#include "discovery.h"

#include <QDir>
#include <QProcessEnvironment>

namespace licode {

static QString tildeDisplayPath(const QString &path)
{
    const QString home = QDir::homePath();
    if (path == home)
        return QStringLiteral("~");
    if (path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

ClaudeLaunch prepareClaudeLaunch(const QString &directory, PermissionMode mode, bool interactive)
{
    ClaudeLaunch l;
    auto refuse = [&l](ExitCode code, const QString &kind, const QString &message) {
        l.code = code;
        l.kind = kind;
        l.message = message;
        return l;
    };

    // 1. Project and runtime environment. HOME and the XDG folders decide
    // where Licode and Claude Code read configuration, so they are checked
    // before anything is read from them.
    const QString dir = directory.isEmpty() ? QDir::currentPath() : directory;
    l.project = locateProject(dir);
    l.sources = inspectClaudeSources(l.project);
    l.environment = runtimeEnvironment(QProcessEnvironment::systemEnvironment(), l.project.roots());
    QString profileError = l.environment.profileDirectoryError();
    if (profileError.isEmpty())
        profileError = configDirectoryProblem(l.project.roots());
    if (!profileError.isEmpty())
        return refuse(ExitTrustUnmet, QStringLiteral("unsafe_runtime_environment"), profileError);

    // 2. User configuration (never project-supplied).
    l.config = loadUserConfig();
    for (const ConfigProblem &p : l.config.problems) {
        if (p.file == QLatin1String("settings.json"))
            return refuse(ExitFailure, QStringLiteral("config_error"),
                          QStringLiteral("%1/settings.json %2; fix or remove it (see licode doctor)")
                              .arg(tildeDisplayPath(l.config.directory), p.message));
    }

    // 3. Bypass needs the user's opt-in as well as the explicit flag.
    if (mode == PermissionMode::Bypass && !l.config.allowBypassPermissions)
        return refuse(ExitPermissionFailure, QStringLiteral("bypass_not_allowed"),
                      QStringLiteral("--permission-mode bypass needs \"allowBypassPermissions\": true in %1/settings.json")
                          .arg(tildeDisplayPath(l.config.directory)));

    // 4. Executable discovery.
    for (const ConfigProblem &p : l.config.problems) {
        if (p.file == QLatin1String("providers.json"))
            return refuse(ExitBackendUnavailable, QStringLiteral("config_error"),
                          QStringLiteral("%1/providers.json %2; fix or remove it (see licode doctor)")
                              .arg(tildeDisplayPath(l.config.directory), p.message));
    }
    const DiscoveryResult found = discoverExecutable(DiscoveryOptions::defaults(
        QStringLiteral("claude"), l.project.roots(), l.config.claudeOverrideSet, l.config.claudePathOverride));
    if (!found.overrideError.isEmpty())
        return refuse(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                      QStringLiteral("Claude Code path in providers.json: %1").arg(found.overrideError));
    if (!found.found())
        return refuse(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                      QStringLiteral("Claude Code was not found (run licode doctor for details)"));
    l.executable = found.path;

    // 5. Version: only versions with recorded evidence may run.
    const ClaudeVersionProbe ver = probeClaudeVersion(found.path, 15000, l.environment.environment);
    if (!ver.version)
        return refuse(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                      QStringLiteral("could not read the Claude Code version from %1: %2").arg(found.path, ver.error));
    l.version = ver.version->text();
    if (!isClaudeVersionTested(*ver.version))
        return refuse(ExitBackendUnavailable, QStringLiteral("unverified_version"),
                      QStringLiteral("Claude Code %1 is not verified with Licode %2 (verified: %3). Licode relies on "
                                     "its restricted launch and approval handling, so it refuses to run it.")
                          .arg(ver.version->text(), QStringLiteral(LICODE_VERSION),
                               claudeTestedVersions().join(QStringLiteral(", "))));

    // 6. Permission mode.
    const ClaudeModeSupport support = interactive ? claudeInteractiveModeSupport(mode) : claudeHeadlessModeSupport(mode);
    if (!support.supported)
        return refuse(ExitModeUnsupported, QStringLiteral("mode_unsupported"),
                      QStringLiteral("--permission-mode %1 is not available: %2").arg(permissionModeName(mode), support.reason));
    return l;
}

} // namespace licode
