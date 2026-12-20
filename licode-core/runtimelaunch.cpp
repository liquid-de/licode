// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "runtimelaunch.h"

#include "claude/claudeversion.h"
#include "codex/codexhome.h"
#include "codex/codexversion.h"
#include "discovery.h"
#include "skillsstore.h"

#include <QDir>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QStandardPaths>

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

Runtime chooseRuntime(std::optional<Runtime> explicitRuntime, const QString &model)
{
    if (explicitRuntime)
        return *explicitRuntime;
    if (const auto r = splitQualifiedModel(model).runtime)
        return *r;
    return Runtime::Claude;
}

RuntimeLaunch prepareLaunch(Runtime runtime, const QString &directory, PermissionMode mode, bool interactive)
{
    RuntimeLaunch l;
    l.runtime = runtime;
    const QString title = runtimeTitle(runtime);
    auto refuse = [&l](ExitCode code, const QString &kind, const QString &message) {
        l.code = code;
        l.kind = kind;
        l.message = message;
        return l;
    };

    // 1. Project and runtime environment, checked before anything is read.
    const QString dir = directory.isEmpty() ? QDir::currentPath() : directory;
    l.project = locateProject(dir);
    if (runtime == Runtime::Codex)
        l.sources = inspectCodexSources(l.project);
    else if (runtime == Runtime::Claude)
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

    // 4. Executable discovery (or endpoint validation for HTTP-backed runtimes).
    for (const ConfigProblem &p : l.config.problems) {
        if (p.file == QLatin1String("providers.json"))
            return refuse(ExitBackendUnavailable, QStringLiteral("config_error"),
                          QStringLiteral("%1/providers.json %2; fix or remove it (see licode doctor)")
                              .arg(tildeDisplayPath(l.config.directory), p.message));
    }
    if (runtime == Runtime::Gemini || runtime == Runtime::Local) {
        if (runtime == Runtime::Gemini) {
            const QString urlErr = validateEndpointUrl(l.config.geminiBaseUrl);
            if (!urlErr.isEmpty())
                return refuse(ExitBackendUnavailable, QStringLiteral("invalid_endpoint"),
                              QStringLiteral("Gemini base URL: %1").arg(urlErr));
            if (effectiveGeminiApiKey(l.config).isEmpty())
                return refuse(ExitBackendUnavailable, QStringLiteral("missing_api_key"),
                              QStringLiteral("Gemini API key is not configured (set it in Settings -> Models or GEMINI_API_KEY)"));
            l.version = QStringLiteral("openai-compat");
        } else {
            const QString endpoint = l.config.localBackend == QLatin1String("open-webui")
                ? l.config.openWebUiUrl
                : l.config.ollamaUrl;
            const QString urlErr = validateEndpointUrl(endpoint);
            if (!urlErr.isEmpty())
                return refuse(ExitBackendUnavailable, QStringLiteral("invalid_endpoint"),
                              QStringLiteral("Local backend URL: %1").arg(urlErr));
            l.version = l.config.localBackend;
        }
        const QString otUrlErr = validateEndpointUrl(l.config.openTerminalUrl, true);
        if (!otUrlErr.isEmpty())
            return refuse(ExitBackendUnavailable, QStringLiteral("invalid_endpoint"),
                          QStringLiteral("Open Terminal URL: %1").arg(otUrlErr));
        l.versionStatus = VersionStatus::Verified;

        // Discover open-terminal optionally (non-fatal if missing; Qt fallback exists).
        if (!l.config.openTerminalPath.isEmpty()) {
            const QFileInfo fi(l.config.openTerminalPath);
            if (fi.isFile() && fi.isExecutable())
                l.openTerminalExecutable = fi.absoluteFilePath();
        }
        if (l.openTerminalExecutable.isEmpty()) {
            QString foundOt = QStandardPaths::findExecutable(QStringLiteral("open-terminal"));
            if (foundOt.isEmpty()) {
                const QString localBin = QDir::homePath() + QStringLiteral("/.local/bin/open-terminal");
                const QFileInfo fi(localBin);
                if (fi.isFile() && fi.isExecutable())
                    foundOt = fi.absoluteFilePath();
            }
            l.openTerminalExecutable = foundOt;
        }
        // All permission modes are supported for Gemini and Local (Bypass already checked in step 3).
        return l;
    }
    const bool codex = runtime == Runtime::Codex;
    const DiscoveryResult found = discoverExecutable(DiscoveryOptions::defaults(
        runtimeName(runtime), l.project.roots(), codex ? l.config.codexOverrideSet : l.config.claudeOverrideSet,
        codex ? l.config.codexPathOverride : l.config.claudePathOverride));
    if (!found.overrideError.isEmpty())
        return refuse(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                      QStringLiteral("%1 path in providers.json: %2").arg(title, found.overrideError));
    if (!found.found())
        return refuse(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                      QStringLiteral("%1 was not found (run licode doctor for details)").arg(title));
    l.executable = found.path;

    // 5. Version compatibility.
    const RuntimeVersionCheck version = checkRuntimeVersion(runtime, found.path, l.environment.environment);
    l.version = version.text;
    l.versionStatus = version.status;
    l.verifiedVersions = version.verified;
    if (version.text.isEmpty())
        return refuse(ExitBackendUnavailable, QStringLiteral("unverified_version"),
                      QStringLiteral("could not read the %1 version from %2: %3").arg(title, found.path, version.error));
    if (!version.runnable())
        return refuse(ExitBackendUnavailable, QStringLiteral("unverified_version"),
                      unverifiedVersionNotice(runtime, version.text, version.verified)
                          + QStringLiteral("; runs are refused"));

    // 6. Permission mode.
    if (codex) {
        const CodexModeSupport support = codexModeSupport(mode, interactive);
        if (!support.supported)
            return refuse(ExitModeUnsupported, QStringLiteral("mode_unsupported"),
                          QStringLiteral("--permission-mode %1 is not available: %2").arg(permissionModeName(mode), support.reason));
    } else {
        const ClaudeModeSupport support = interactive ? claudeInteractiveModeSupport(mode) : claudeHeadlessModeSupport(mode);
        if (!support.supported)
            return refuse(ExitModeUnsupported, QStringLiteral("mode_unsupported"),
                          QStringLiteral("--permission-mode %1 is not available: %2").arg(permissionModeName(mode), support.reason));
    }

    // 7. Codex: restricted start and pins.
    if (codex) {
        const QStringList skills = codexRepositorySkillFolders(l.sources);
        if (!skills.isEmpty())
            return refuse(ExitTrustUnmet, QStringLiteral("restricted_unavailable"),
                          QStringLiteral("Codex loads repository skills (%1) even in an untrusted folder, with no switch "
                                         "to turn them off, so Licode cannot open this project restricted with Codex")
                              .arg(skills.join(QStringLiteral(", "))));
        QStringList roots = l.project.roots();
        if (roots.isEmpty())
            roots << l.project.launchDir;
        const QString codexHome = codexHomeDirectory(l.environment.environment);
        l.codexUntrustedRoots = roots;
        for (const QString &r : codexUserTrustedRoots(codexHome, roots + QStringList{l.project.launchDir})) {
            if (!l.codexUntrustedRoots.contains(r))
                l.codexUntrustedRoots << r;
        }
        const QString home = l.environment.environment.value(QStringLiteral("HOME"));
        const QString claudeSkills = home + QStringLiteral("/.claude/skills");
        if (!home.isEmpty() && QFileInfo(claudeSkills).isDir())
            l.codexExtraSkillRoots << QDir::cleanPath(claudeSkills);
        const QString licodeSkills = skillsDirectory(l.config.directory);
        if (QFileInfo(licodeSkills).isDir() && !l.codexExtraSkillRoots.contains(QDir::cleanPath(licodeSkills)))
            l.codexExtraSkillRoots << QDir::cleanPath(licodeSkills);
    }
    return l;
}

} // namespace licode
