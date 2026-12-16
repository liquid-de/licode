// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

class QProcess;

namespace licode {

// Makes the kernel send SIGTERM to the child when the Licode process that
// started it dies, even by SIGKILL or a crash (Linux PR_SET_PDEATHSIG), so a
// runtime never outlives the terminal, `licode -p` or `licode app-server`.
// Call before QProcess::start(). The normal path still closes the runtime's
// stdin and waits for it; this only covers an abrupt end.
void stopWithParent(QProcess &process);

} // namespace licode
