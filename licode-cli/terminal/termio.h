// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QByteArray>

namespace licode::term {

// Raw terminal mode for the interactive terminal, on stdin/stdout.
//
// enter() saves the terminal settings, switches to raw input (no echo, no
// line buffering, no signal keys: Ctrl+C and Ctrl+Z arrive as bytes) and
// turns on bracketed paste. restore() undoes all of it; it is
// async-signal-safe and runs from atexit and from the handlers for
// SIGQUIT, SIGSEGV, SIGBUS, SIGILL, SIGFPE and SIGABRT, which then re-raise
// the signal. SIGINT, SIGTERM, SIGHUP, SIGWINCH, SIGTSTP and SIGCONT are
// written to a self-pipe for the event loop (signalFd()).
namespace termio {

bool enter();
void restore();          // safe to call twice, and from a signal handler
bool reenter();          // after suspend (SIGCONT)
bool isRaw();

// Installs the handlers. Returns the read end of the self-pipe; each byte
// read from it is a signal number.
int installSignalHandlers();

// Stops the process the way Ctrl+Z would (terminal restored first);
// returns after SIGCONT with raw mode back on.
void suspend();

int columns();
int rows();

void write(const QByteArray &bytes);

} // namespace termio
} // namespace licode::term
