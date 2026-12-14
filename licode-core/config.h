// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QString>
#include <QStringList>

namespace licode {

// User configuration shared by the CLI and (later) the desktop app.
// Lives only in the user's config directory: Licode reads no
// project-supplied Licode configuration.
//
//   ~/.config/licode/settings.json   {"allowBypassPermissions": false}
//   ~/.config/licode/providers.json  {"claude": {"path": "/abs/path/to/claude"}}
struct ConfigProblem {
    QString file;    // "settings.json" or "providers.json"
    QString message;
};

struct UserConfig {
    QString directory;
    bool allowBypassPermissions = false;
    QString claudePathOverride;     // empty when not set
    bool claudeOverrideSet = false; // a "path" key was present, even if invalid
    // A file that exists but is not private or not valid. Its settings are
    // ignored and the problem is a critical configuration error.
    QList<ConfigProblem> problems;
    QStringList warnings;            // unknown keys and other non-critical notes
};

QString configDirectory();
UserConfig loadUserConfig(const QString &directory = configDirectory());

} // namespace licode
