// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "arguments.h"

namespace licode::cli {

// `licode doctor`: discovery, versions, compatibility, authentication and
// configuration problems. Exit 0 with at least one usable backend and no
// critical configuration error; 1 otherwise. Works before sign-in and
// without a project.
int runDoctor(const Request &request);

} // namespace licode::cli
