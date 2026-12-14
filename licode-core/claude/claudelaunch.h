// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "config.h"
#include "exitcode.h"
#include "permissionmode.h"
#include "project.h"
#include "runtimeenvironment.h"

#include <QString>

namespace licode {

// Everything checked before Claude Code may start, shared by `licode -p`,
// the interactive terminal and `licode-desktop`, in this order:
//  1. the project, and HOME, XDG and Licode's config folder outside it (7);
//  2. settings.json readable (1);
//  3. Bypass opt-in (3);
//  4. providers.json readable, executable discovery (5);
//  5. a tested Claude Code version (5);
//  6. the permission mode available for this kind of run (6).
struct ClaudeLaunch {
    ExitCode code = ExitSuccess; // anything else: refuse with kind and message
    QString kind;
    QString message;

    ProjectLocation project;
    QList<ProjectSource> sources; // project configuration that stays inactive
    RuntimeEnvironment environment;
    UserConfig config;
    QString executable;
    QString version;              // empty until read

    bool ok() const { return code == ExitSuccess; }
};

ClaudeLaunch prepareClaudeLaunch(const QString &directory, PermissionMode mode, bool interactive);

} // namespace licode
