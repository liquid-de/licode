// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace licode {

// The CODEX_HOME Codex uses under Licode: `$HOME/.codex` of the runtime
// environment. Licode never forwards CODEX_HOME (runtimeenvironment.h), so
// Codex runs with the user's own home, where its existing login lives
// (docs/design.md, "Codex login"). Licode itself never writes there.
QString codexHomeDirectory(const QProcessEnvironment &runtimeEnvironment);

// Folders the user marked trusted in their own Codex (`[projects."<path>"]`
// tables of CODEX_HOME/config.toml) that are one of `roots` or contain one.
// Read-only and size-capped; the file is untrusted input and only those
// table headers are read. Each returned folder is pinned "untrusted" for
// Licode's threads (codexThreadConfig()).
QStringList codexUserTrustedRoots(const QString &codexHome, const QStringList &roots);

} // namespace licode
