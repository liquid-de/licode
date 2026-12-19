// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "arguments.h"

namespace licode::cli {

// `licode import [sessions|projects|skills|show REF] [--runtime R] [--json]`:
// lists what the user's own Claude Code and Codex keep (read only).
int runImport(const Request &req);

} // namespace licode::cli
