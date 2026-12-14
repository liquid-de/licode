// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "arguments.h"

namespace licode::cli {

// Bare `licode`: the interactive terminal (docs/PLAN.md, "Interactive
// terminal"). Needs a terminal on stdin and stdout (otherwise exit 2), runs
// the same checks as `licode -p` before Claude starts, and returns the exit
// code: 0 after /exit, Ctrl+D or a cancelled trust prompt; the headless
// codes when Claude cannot start (5, 6, 7); 128+N after signal N.
int runInteractive(const Request &request);

} // namespace licode::cli
