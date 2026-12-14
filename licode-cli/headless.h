// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "arguments.h"

namespace licode::cli {

// `licode -p`: checks configuration, discovery, version and mode support
// before starting Claude Code, then runs one turn. Returns the exit code.
int runHeadless(const Request &request);

} // namespace licode::cli
