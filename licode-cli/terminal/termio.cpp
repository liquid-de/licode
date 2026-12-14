// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "termio.h"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace licode::term::termio {

namespace {

termios g_saved{};
volatile sig_atomic_t g_raw = 0;
bool g_atexitInstalled = false;
int g_pipe[2] = {-1, -1};

// Bracketed paste off, show the cursor, default colours. Written before the
// terminal settings are restored.
constexpr char kRestoreSequence[] = "\x1b[?2004l\x1b[?25h\x1b[0m";
constexpr char kEnterSequence[] = "\x1b[?2004h";

void writeRaw(const char *p, size_t n)
{
    while (n > 0) {
        const ssize_t w = ::write(STDOUT_FILENO, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        p += w;
        n -= size_t(w);
    }
}

void onFatal(int sig)
{
    restore();
    ::signal(sig, SIG_DFL);
    ::raise(sig);
}

void onForward(int sig)
{
    const int saved = errno;
    const char c = char(sig);
    if (g_pipe[1] >= 0)
        (void)!::write(g_pipe[1], &c, 1);
    errno = saved;
}

bool applyRaw()
{
    termios raw = g_saved;
    raw.c_iflag &= ~tcflag_t(IXON | ICRNL | INLCR | IGNCR | ISTRIP | BRKINT);
    raw.c_lflag &= ~tcflag_t(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_oflag |= OPOST; // keep "\n" -> "\r\n" for anything written by others
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (::tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0)
        return false;
    g_raw = 1;
    writeRaw(kEnterSequence, sizeof kEnterSequence - 1);
    return true;
}

} // namespace

bool enter()
{
    if (::tcgetattr(STDIN_FILENO, &g_saved) != 0)
        return false;
    if (!g_atexitInstalled) {
        std::atexit([] { restore(); });
        g_atexitInstalled = true;
    }
    return applyRaw();
}

bool reenter()
{
    return applyRaw();
}

void restore()
{
    if (!g_raw)
        return;
    g_raw = 0;
    writeRaw(kRestoreSequence, sizeof kRestoreSequence - 1);
    ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved);
}

bool isRaw()
{
    return g_raw != 0;
}

int installSignalHandlers()
{
    if (g_pipe[0] < 0 && ::pipe2(g_pipe, O_CLOEXEC | O_NONBLOCK) != 0)
        return -1;
    struct sigaction fatal{};
    fatal.sa_handler = onFatal;
    sigemptyset(&fatal.sa_mask);
    fatal.sa_flags = SA_RESETHAND;
    for (int sig : {SIGQUIT, SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT})
        ::sigaction(sig, &fatal, nullptr);
    struct sigaction forward{};
    forward.sa_handler = onForward;
    sigemptyset(&forward.sa_mask);
    forward.sa_flags = SA_RESTART;
    for (int sig : {SIGINT, SIGTERM, SIGHUP, SIGWINCH, SIGTSTP, SIGCONT})
        ::sigaction(sig, &forward, nullptr);
    ::signal(SIGPIPE, SIG_IGN);
    return g_pipe[0];
}

void suspend()
{
    restore();
    struct sigaction def{};
    def.sa_handler = SIG_DFL;
    sigemptyset(&def.sa_mask);
    struct sigaction previous{};
    ::sigaction(SIGTSTP, &def, &previous);
    ::raise(SIGTSTP);
    // Execution continues here after SIGCONT.
    ::sigaction(SIGTSTP, &previous, nullptr);
    reenter();
}

int columns()
{
    winsize ws{};
    return ::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 ? ws.ws_col : 80;
}

int rows()
{
    winsize ws{};
    return ::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0 ? ws.ws_row : 24;
}

void write(const QByteArray &bytes)
{
    writeRaw(bytes.constData(), size_t(bytes.size()));
}

} // namespace licode::term::termio
