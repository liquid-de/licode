// E07 line-oriented terminal prototype.
//
// Raw-mode stdin read through QSocketNotifier on Qt's event loop, a minimal
// line editor, streamed output printed above the prompt, inline approval,
// Ctrl+C interrupting the active turn, SIGWINCH through a self-pipe, and
// termios restored on every exit path.
#include "replay.h"

#include <QCoreApplication>
#include <QSocketNotifier>

#include <csignal>
#include <cstdlib>
#include <string>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace {
termios g_saved;
bool g_raw = false;
int g_winchPipe[2] = {-1, -1};

void restoreTerminal()
{
    if (g_raw) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_saved);
        g_raw = false;
        const char show[] = "\x1b[?25h";
        (void)!write(STDOUT_FILENO, show, sizeof show - 1);
    }
}

void onFatal(int sig)
{
    restoreTerminal();
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

void onWinch(int)
{
    const char c = 'w';
    (void)!write(g_winchPipe[1], &c, 1);
}

int columns()
{
    winsize ws{};
    return ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 ? ws.ws_col : 80;
}

void out(const std::string &s)
{
    (void)!write(STDOUT_FILENO, s.data(), s.size());
}
} // namespace

class LineUi : public QObject {
public:
    explicit LineUi(Replay *replay)
        : m_replay(replay)
    {
        connect(replay, &Replay::textDelta, this, [this](const QString &t) { stream(t.toStdString()); });
        connect(replay, &Replay::approvalRequested, this, [this](const QString &s, const QStringList &) {
            commitPartial();
            m_approval = "Allow? " + s.toStdString() + " [y]es / [n]o";
            redraw();
        });
        connect(replay, &Replay::approvalCancelled, this, [this] {
            m_approval.clear();
            printAbove("(approval cancelled)");
        });
        connect(replay, &Replay::turnFinished, this, [this](const QString &status) {
            commitPartial();
            m_approval.clear();
            printAbove("[turn " + status.toStdString() + "]");
        });
    }

    void start() { redraw(); }

    void onBytes(const char *buf, ssize_t n)
    {
        for (ssize_t i = 0; i < n; ++i) {
            const unsigned char c = buf[i];
            if (c == 0x03) { // Ctrl+C
                if (m_replay->turnActive()) {
                    m_replay->interrupt();
                } else {
                    m_input.clear();
                    redraw();
                }
            } else if (c == 0x04 && m_input.empty() && !m_replay->turnActive()) { // Ctrl+D
                quit();
                return;
            } else if (!m_approval.empty() && (c == 'y' || c == 'n')) {
                m_approval.clear();
                printAbove(c == 'y' ? "> allowed" : "> denied");
                m_replay->answer(c == 'y');
            } else if (c == '\r' || c == '\n') {
                submit();
            } else if (c == 0x7f || c == 0x08) {
                while (!m_input.empty() && (static_cast<unsigned char>(m_input.back()) & 0xC0) == 0x80)
                    m_input.pop_back();
                if (!m_input.empty())
                    m_input.pop_back();
                redraw();
            } else if (c == 0x1b) {
                // Ignore escape sequences (arrows etc.) in this prototype.
                while (i + 1 < n && !(buf[i + 1] >= '@' && buf[i + 1] <= '~' && buf[i + 1] != '['))
                    ++i;
                if (i + 1 < n)
                    ++i;
            } else if (c >= 0x20) {
                m_input.push_back(static_cast<char>(c));
                redraw();
            }
        }
    }

    void onResize()
    {
        char drain[64];
        (void)!read(g_winchPipe[0], drain, sizeof drain);
        winsize ws{};
        ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws);
        e07Log(QStringLiteral("resize %1 %2").arg(ws.ws_col).arg(ws.ws_row));
        redraw();
    }

    void quit()
    {
        commitPartial();
        out("\r\x1b[2K");
        e07Log(QStringLiteral("exit"));
        restoreTerminal();
        QCoreApplication::quit();
    }

private:
    void submit()
    {
        const std::string line = m_input;
        m_input.clear();
        if (line == "/exit") {
            quit();
            return;
        }
        printAbove("> " + line);
        if (m_replay->turnActive()) {
            e07Log(QStringLiteral("queued-while-busy %1").arg(QString::fromStdString(line)));
            return;
        }
        if (!line.empty())
            m_replay->startTurn(QString::fromStdString(line));
    }

    // Prompt area: optional approval line, then the input line.
    void clearPromptArea()
    {
        out("\r\x1b[2K");
        if (m_promptLines > 1)
            out("\x1b[1A\r\x1b[2K");
    }

    void redraw()
    {
        clearPromptArea();
        if (m_partialShown)
            out("\x1b[1A\r\x1b[2K" + m_partial + "\n");
        std::string s;
        if (!m_approval.empty())
            s += "\x1b[1m" + m_approval + "\x1b[0m\r\n";
        const int width = columns();
        std::string shown = m_input;
        const size_t room = width > 4 ? width - 3 : 1;
        if (shown.size() > room)
            shown = shown.substr(shown.size() - room);
        s += "\x1b[36m>\x1b[0m " + shown;
        out(s);
        m_promptLines = m_approval.empty() ? 1 : 2;
    }

    void printAbove(const std::string &text)
    {
        commitPartial();
        clearPromptArea();
        out(text + "\r\n");
        m_promptLines = 1;
        out("\r\x1b[2K");
        redraw();
    }

    void stream(const std::string &delta)
    {
        if (delta == "\n") {
            commitPartial();
            return;
        }
        clearPromptArea();
        if (m_partialShown)
            out("\x1b[1A\r\x1b[2K");
        const int width = columns();
        if (static_cast<int>(m_partial.size() + delta.size()) >= width - 1) {
            out(m_partial + "\r\n");
            m_partial = delta.size() && delta[0] == ' ' ? delta.substr(1) : delta;
        } else {
            m_partial += delta;
        }
        out(m_partial + "\r\n");
        m_partialShown = true;
        m_promptLines = 1;
        redraw();
    }

    void commitPartial()
    {
        m_partial.clear();
        m_partialShown = false;
    }

    Replay *m_replay;
    std::string m_input;
    std::string m_partial;
    std::string m_approval;
    bool m_partialShown = false;
    int m_promptLines = 1;
};

int main(int argc, char **argv)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs("e07-line: needs a terminal; use -p for unattended runs\n", stderr);
        return 2;
    }
    QCoreApplication app(argc, argv);
    tcgetattr(STDIN_FILENO, &g_saved);
    termios raw = g_saved;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_iflag &= ~(IXON | ICRNL);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw);
    g_raw = true;
    std::atexit(restoreTerminal);
    for (int sig : {SIGTERM, SIGHUP, SIGQUIT, SIGSEGV, SIGABRT})
        std::signal(sig, onFatal);
    if (pipe(g_winchPipe) != 0)
        return 1;
    std::signal(SIGWINCH, onWinch);

    Replay replay;
    LineUi ui(&replay);
    QSocketNotifier in(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&in, &QSocketNotifier::activated, &ui, [&] {
        char buf[256];
        const ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
        if (n <= 0) {
            ui.quit();
            return;
        }
        ui.onBytes(buf, n);
    });
    QSocketNotifier winch(g_winchPipe[0], QSocketNotifier::Read);
    QObject::connect(&winch, &QSocketNotifier::activated, &ui, [&] { ui.onResize(); });

    e07Log(QStringLiteral("start line"));
    ui.start();
    const int rc = app.exec();
    restoreTerminal();
    return rc;
}
