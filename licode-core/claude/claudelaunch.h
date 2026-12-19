// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "runtimelaunch.h"

namespace licode {

// The 0.1 name for a Claude Code launch; see runtimelaunch.h.
using ClaudeLaunch = RuntimeLaunch;

inline ClaudeLaunch prepareClaudeLaunch(const QString &directory, PermissionMode mode, bool interactive)
{
    return prepareLaunch(Runtime::Claude, directory, mode, interactive);
}

} // namespace licode
