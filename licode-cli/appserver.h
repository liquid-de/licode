// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "arguments.h"

namespace licode::cli {

// Version of the `licode app-server` JSON-RPC protocol. Bump on any
// incompatible change; docs/app-server.md describes it.
inline constexpr int kAppServerProtocolVersion = 1;

// `licode app-server`: JSON-RPC 2.0 over stdio, one JSON object per line,
// for graphical clients (licode-desktop). It runs the same checks as
// `licode -p` and the terminal before any runtime starts, keeps every
// session in memory, and stops all runtimes when stdin closes, on
// `shutdown`, on SIGTERM/SIGINT/SIGHUP, or when its parent process dies.
// Returns 0 after a normal shutdown, 1 when stdout fails.
int runAppServer(const Request &request);
int runSessionCommand(const QStringList &arguments);

} // namespace licode::cli
