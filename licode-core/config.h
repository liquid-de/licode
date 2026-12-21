// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "local/modelparams.h"
#include "permissionmode.h"

#include <QMap>

#include <QString>
#include <QStringList>

namespace licode {

inline constexpr qsizetype kMaxSystemPromptChars = 32768;
inline constexpr qsizetype kMaxUserNameChars = 64;
inline constexpr qsizetype kMaxSessionNamingPromptChars = 4096;

// User configuration shared by the CLI and (later) the desktop app.
// Lives only in the user's config directory: Licode reads no
// project-supplied Licode configuration.
//
//   ~/.config/licode/settings.json   {"allowBypassPermissions": false,
//                                     "diffMaxFileBytes": 1048576, "diffMaxTotalBytes": 67108864,
//                                     "desktopAppearance": "system"}
//   ~/.config/licode/providers.json  {"claude": {"path": "/abs/path/to/claude"},
//                                     "codex": {"path": "/abs/path/to/codex"}}
struct ConfigProblem {
    QString file;    // "settings.json" or "providers.json"
    QString message;
};

struct UserConfig {
    QString directory;
    bool allowBypassPermissions = false;
    // Diff snapshot limits; 0 keeps Licode's defaults (DiffLimits).
    qint64 diffMaxFileBytes = 0;
    qint64 diffMaxTotalBytes = 0;
    // licode-desktop's colours: "system" (follow the desktop), "light" or
    // "dark". A wrong value is only a warning: it changes nothing but looks.
    QString desktopAppearance = QStringLiteral("system");
    QString userName;
    QString imageProvider = QStringLiteral("gpt");
    bool imageProviderFallback = false;
    bool shareSystemPrompt = true;
    QString sharedSystemPrompt;
    QString claudeSystemPrompt;
    QString codexSystemPrompt;
    QString geminiSystemPrompt;
    QString localSystemPrompt;
    // Saved sessions get a short generated name after their first turn;
    // off: the first line of the first prompt.
    bool sessionNaming = true;
    QString sessionNamingPrompt; // the user's extra naming rules
    QString claudePathOverride;     // empty when not set
    bool claudeOverrideSet = false; // a "path" key was present, even if invalid
    QString codexPathOverride;      // providers.json {"codex": {"path": ...}}
    bool codexOverrideSet = false;

    // Provider settings persisted privately (0600) in providers.json.
    QString geminiApiKey;
    QString geminiBaseUrl = QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai");
    QString geminiDefaultModel = QStringLiteral("gemini-2.5-flash");
    QString localBackend = QStringLiteral("ollama"); // "ollama" or "open-webui"
    QString ollamaUrl = QStringLiteral("http://127.0.0.1:11434");
    QString openWebUiUrl = QStringLiteral("http://127.0.0.1:8080");
    QString openWebUiApiKey;
    QString openTerminalPath;
    QString openTerminalUrl;
    QString openTerminalApiKey;
    // providers.json local.modelParams: model id -> params; key "*" holds the
    // defaults for every local model. Entries with empty params are not saved.
    QMap<QString, LocalModelParams> localModelParams;

    // A file that exists but is not private or not valid. Its settings are
    // ignored and the problem is a critical configuration error.
    QList<ConfigProblem> problems;
    QStringList warnings;            // unknown keys and other non-critical notes
};

QString configDirectory();

// Persistent instruction trust, scoped to a canonical launch folder across runtimes.
bool isProjectAlwaysTrusted(const QString &projectDirectory, const QString &directory = configDirectory());
bool setProjectAlwaysTrusted(const QString &projectDirectory, bool trusted, QString *error,
                             const QString &directory = configDirectory());

PermissionMode projectPermissionMode(const QString &projectDirectory, const QString &directory = configDirectory());
bool saveProjectPermissionMode(const QString &projectDirectory, PermissionMode mode, QString *error,
                               const QString &directory = configDirectory());

// Why Licode must not read its configuration from `directory` (by default
// configDirectory()): it is relative or resolves inside the project.
// Empty when it is safe. Check this, and the runtime environment's profile
// folders, before loadUserConfig().
QString configDirectoryProblem(const QStringList &projectRoots, const QString &directory = configDirectory());
UserConfig loadUserConfig(const QString &directory = configDirectory());

// Writes settings.json or providers.json privately (0700 dir, 0600 file).
// An empty `claudePath` removes the override from providers.json.
bool saveUserSettings(const UserConfig &config, QString *error, const QString &directory = configDirectory());
bool isDesktopAppearance(const QString &value);
bool saveClaudeProviderOverride(const QString &claudePath, QString *error,
                                const QString &directory = configDirectory());
// The same for any provider key ("claude", "codex").
bool saveProviderOverride(const QString &provider, const QString &path, QString *error,
                          const QString &directory = configDirectory());
bool saveProviderSettings(const UserConfig &config, QString *error,
                          const QString &directory = configDirectory());

// Returns config.geminiApiKey if set, else the GEMINI_API_KEY environment variable.
QString effectiveGeminiApiKey(const UserConfig &config);
bool isLocalBackend(const QString &value);
// mergeLocalModelParams(config.localModelParams["*"], config.localModelParams[model]).
LocalModelParams effectiveLocalModelParams(const UserConfig &config, const QString &model);
// Validates an HTTP(S) endpoint URL: allows http:// only on loopback
// (localhost, 127.0.0.1, [::1]); requires https:// for remote hosts.
// Returns an empty string when valid, or a human-readable error message.
QString validateEndpointUrl(const QString &rawUrl, bool allowEmpty = false);

} // namespace licode
