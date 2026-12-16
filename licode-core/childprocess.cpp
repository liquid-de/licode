// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "childprocess.h"

#include <QProcess>

#include <csignal>
#include <unistd.h>
#if defined(Q_OS_LINUX)
#include <sys/prctl.h>
#endif

namespace licode {

void stopWithParent(QProcess &process)
{
#if defined(Q_OS_LINUX)
    const pid_t parent = ::getpid();
    process.setChildProcessModifier([parent] {
        // Runs in the child between fork and exec: async-signal-safe calls only.
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
        // The parent may have died before prctl took effect.
        if (::getppid() != parent)
            ::raise(SIGTERM);
    });
#else
    Q_UNUSED(process);
#endif
}

} // namespace licode
