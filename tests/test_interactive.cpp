// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The interactive terminal (0.1b), driven through a pseudo-terminal against
// the fake claude: streaming, approvals answered with y while a draft is
// kept, interruption with Ctrl+C, bracketed paste, slash commands (/model
// availability, /permissions, /diff), resize, the trust notice, startup
// failures, and terminal restoration on exit and on every handled signal.
// E12: subcommand precedence, explicit paths and path typos.

#include "arguments.h"
#include "testutil.h"

#include <QRegularExpression>
#include <QTest>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

using namespace licode;
using namespace testutil;

namespace {

void writeFakeConfig(const QProcessEnvironment &env)
{
    QJsonObject fakeConfig;
    for (const QString &key : env.keys()) {
        if (key.startsWith(QLatin1String("FAKE_CLAUDE_")))
            fakeConfig.insert(key, env.value(key));
    }
    QFile cfg(env.value(QStringLiteral("HOME")) + QStringLiteral("/../fake-claude.json"));
    if (cfg.open(QIODevice::WriteOnly | QIODevice::Truncate))
        cfg.write(QJsonDocument(fakeConfig).toJson(QJsonDocument::Compact));
}

// Escape sequences removed, so tests can look for visible text.
QByteArray plainText(const QByteArray &raw)
{
    QByteArray out;
    for (qsizetype i = 0; i < raw.size(); ++i) {
        const char c = raw.at(i);
        if (c == '\x1b' && i + 1 < raw.size()) {
            const char n = raw.at(i + 1);
            if (n == '[') {
                qsizetype j = i + 2;
                while (j < raw.size() && !(raw.at(j) >= 0x40 && raw.at(j) <= 0x7e))
                    ++j;
                i = j;
                continue;
            }
            if (n == ']') {
                qsizetype j = i + 2;
                while (j < raw.size() && raw.at(j) != '\x07')
                    ++j;
                i = j;
                continue;
            }
            ++i;
            continue;
        }
        if (c == '\r')
            continue;
        out += c;
    }
    return out;
}

struct Pty {
    int master = -1;
    int slave = -1;
    pid_t pid = -1;
    QByteArray out;
    termios initial{};
    int status = -1;

    ~Pty()
    {
        if (pid > 0 && status < 0) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
        }
        if (master >= 0)
            ::close(master);
        if (slave >= 0)
            ::close(slave);
    }

    bool start(const QStringList &args, QProcessEnvironment env, const QString &cwd, int cols = 100, int rows = 30)
    {
        env.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));
        writeFakeConfig(env);
        winsize ws{};
        ws.ws_col = static_cast<unsigned short>(cols);
        ws.ws_row = static_cast<unsigned short>(rows);
        if (::openpty(&master, &slave, nullptr, nullptr, &ws) != 0)
            return false;
        ::tcgetattr(slave, &initial);
        QList<QByteArray> argv{QFile::encodeName(testutil::licode())};
        for (const QString &a : args)
            argv << a.toUtf8();
        QList<QByteArray> envp;
        for (const QString &k : env.keys())
            envp << (k + QLatin1Char('=') + env.value(k)).toUtf8();
        const QByteArray dir = QFile::encodeName(cwd);
        pid = ::fork();
        if (pid == 0) {
            ::setsid();
            ::ioctl(slave, TIOCSCTTY, 0);
            ::dup2(slave, 0);
            ::dup2(slave, 1);
            ::dup2(slave, 2);
            ::close(master);
            if (slave > 2)
                ::close(slave);
            if (::chdir(dir.constData()) != 0)
                ::_exit(126);
            std::vector<char *> a, e;
            for (QByteArray &s : argv)
                a.push_back(s.data());
            a.push_back(nullptr);
            for (QByteArray &s : envp)
                e.push_back(s.data());
            e.push_back(nullptr);
            ::execve(a[0], a.data(), e.data());
            ::_exit(127);
        }
        ::fcntl(master, F_SETFL, ::fcntl(master, F_GETFL) | O_NONBLOCK);
        return pid > 0;
    }

    void pump(int ms)
    {
        pollfd p{master, POLLIN, 0};
        if (::poll(&p, 1, ms) > 0) {
            char buf[8192];
            ssize_t n;
            while ((n = ::read(master, buf, sizeof buf)) > 0)
                out += QByteArray(buf, n);
        }
    }

    QByteArray plain() const { return plainText(out); }

    // Waits until the visible output after `from` contains `needle`.
    bool waitFor(const QByteArray &needle, int ms = 10000, qsizetype from = 0)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            if (plainText(out.mid(from)).contains(needle))
                return true;
            pump(50);
            if (exited())
                return plainText(out.mid(from)).contains(needle);
        }
        return false;
    }

    bool waitForAfter(const QByteArray &anchor, const QByteArray &needle, int ms = 10000)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            const QByteArray p = plain();
            const qsizetype at = p.indexOf(anchor);
            if (at >= 0 && p.indexOf(needle, at + anchor.size()) >= 0)
                return true;
            pump(50);
        }
        return false;
    }

    void send(const QByteArray &bytes)
    {
        (void)!::write(master, bytes.constData(), size_t(bytes.size()));
        pump(30);
    }

    void type(const QByteArray &bytes)
    {
        for (char c : bytes)
            send(QByteArray(1, c));
    }

    bool exited()
    {
        if (status >= 0)
            return true;
        int st = 0;
        if (::waitpid(pid, &st, WNOHANG) == pid) {
            status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
            pump(0);
            return true;
        }
        return false;
    }

    int waitExit(int ms = 10000)
    {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            if (exited())
                return status;
            pump(50);
        }
        return -1;
    }

    bool terminalRestored() const
    {
        termios now{};
        ::tcgetattr(slave, &now);
        return now.c_lflag == initial.c_lflag && now.c_iflag == initial.c_iflag && now.c_oflag == initial.c_oflag
            && now.c_cc[VMIN] == initial.c_cc[VMIN];
    }

    void resize(int cols, int rows)
    {
        winsize ws{};
        ws.ws_col = static_cast<unsigned short>(cols);
        ws.ws_row = static_cast<unsigned short>(rows);
        ::ioctl(master, TIOCSWINSZ, &ws); // the kernel sends SIGWINCH
        pump(50);
    }
};

QProcessEnvironment fixtureEnv(const Sandbox &sb, const QString &fixture, const QByteArray &mode = {})
{
    QProcessEnvironment env = sb.env();
    if (!fixture.isEmpty())
        env.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), fixture);
    if (!mode.isEmpty())
        env.insert(QStringLiteral("FAKE_CLAUDE_MODE"), QString::fromLatin1(mode));
    return env;
}

QList<QJsonObject> sentToClaude(const Sandbox &sb)
{
    QList<QJsonObject> out;
    for (const QJsonObject &l : sb.fakeLog()) {
        if (l.contains(QStringLiteral("stdin")))
            out << QJsonDocument::fromJson(l.value(QStringLiteral("stdin")).toString().toUtf8()).object();
    }
    return out;
}

bool launchedClaude(const Sandbox &sb)
{
    for (const QJsonObject &l : sb.fakeLog()) {
        const QJsonArray argv = l.value(QStringLiteral("argv")).toArray();
        if (!argv.isEmpty() && argv.first().toString() == QLatin1String("-p"))
            return true;
    }
    return false;
}

QStringList userMessages(const Sandbox &sb)
{
    QStringList out;
    for (const QJsonObject &m : sentToClaude(sb)) {
        if (m.value(QStringLiteral("type")).toString() == QLatin1String("user"))
            out << m.value(QStringLiteral("message")).toObject().value(QStringLiteral("content")).toString();
    }
    return out;
}

const QByteArray kCtrlC("\x03");
const QByteArray kCtrlD("\x04");
const QByteArray kCtrlU("\x15");

} // namespace

class TestInteractive : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    // ------------------------------------------------------------- E12

    void argumentPrecedence()
    {
        QTemporaryDir tmp;
        QDir(tmp.path()).mkpath(QStringLiteral("doctor"));
        QDir(tmp.path()).mkpath(QStringLiteral("proj"));
        const QString cwd = QDir::currentPath();
        QDir::setCurrent(tmp.path());
        using K = cli::Request::Kind;

        cli::Request r = cli::parseArguments({QStringLiteral("doctor")});
        QCOMPARE(r.kind, K::Doctor); // the subcommand wins over the folder
        r = cli::parseArguments({QStringLiteral("-C"), QStringLiteral("./doctor")});
        QCOMPARE(r.kind, K::Interactive);
        QCOMPARE(r.directory, QStringLiteral("./doctor"));
        QVERIFY(r.prompt.isEmpty());
        r = cli::parseArguments({QStringLiteral("-C"), QStringLiteral("proj"), QStringLiteral("./doctor"), QStringLiteral("now")});
        QCOMPARE(r.prompt, QStringLiteral("./doctor now")); // with -C, the rest is the prompt
        r = cli::parseArguments({QStringLiteral("--model"), QStringLiteral("haiku"), QStringLiteral("doctor")});
        QVERIFY(r.error.contains(QStringLiteral("subcommand")));
        r = cli::parseArguments({QStringLiteral("proj"), QStringLiteral("Fix"), QStringLiteral("the sidebar")});
        QCOMPARE(r.kind, K::Interactive);
        QCOMPARE(r.directory, QStringLiteral("proj"));
        QCOMPARE(r.prompt, QStringLiteral("Fix the sidebar"));
        r = cli::parseArguments({QStringLiteral("Fix the sidebar")});
        QVERIFY(r.directory.isEmpty());
        QCOMPARE(r.prompt, QStringLiteral("Fix the sidebar"));
        r = cli::parseArguments({QStringLiteral("--permission-mode"), QStringLiteral("plan"), QStringLiteral("proj")});
        QCOMPARE(r.mode, PermissionMode::Plan);
        QVERIFY(!cli::parseArguments({QStringLiteral("--output-format"), QStringLiteral("json")}).error.isEmpty());

        // Path typos and non-directories never become prompts.
        for (const char *typo : {"./prj", "../no-such-dir-licode", "/no/such/licode/dir", "~/no-such-licode-dir"}) {
            r = cli::parseArguments({QString::fromUtf8(typo), QStringLiteral("hello")});
            QVERIFY2(r.error.contains(QStringLiteral("does not exist")), typo);
        }
        QFile f(tmp.filePath(QStringLiteral("file.txt")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.close();
        r = cli::parseArguments({QStringLiteral("./file.txt")});
        QVERIFY(r.error.contains(QStringLiteral("not a directory")));
        r = cli::parseArguments({QStringLiteral("-C"), QStringLiteral("./prj")});
        QVERIFY(r.error.contains(QStringLiteral("does not exist")));
        QDir::setCurrent(cwd);
    }

    void typoExitsBeforeLaunch()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode({QStringLiteral("./no-such-folder"), QStringLiteral("fix it")},
                                fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 2);
        QVERIFY(r.err.contains("does not exist"));
        QVERIFY(sb.fakeLog().isEmpty()); // not even a version probe
    }

    void doctorFolderOpensWithC()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QDir(sb.project).mkpath(QStringLiteral("doctor"));
        // `licode doctor` in a folder holding "doctor/" still runs doctor.
        const Run d = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, sb.env(), sb.project);
        QVERIFY(d.json().contains(QStringLiteral("runtimes")) || d.out.contains("claude"));
        // `licode -C ./doctor` opens the folder (interactive: needs a terminal).
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("-C"), QStringLiteral("./doctor")},
                          fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project));
        QVERIFY2(pty.waitFor("ready"), pty.plain().constData());
        QVERIFY(pty.plain().contains("project/doctor"));
        pty.send(QByteArrayLiteral("/exit\r"));
        QCOMPARE(pty.waitExit(), 0);
    }

    void needsTerminal()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode({QStringLiteral("hello there")}, fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")),
                                sb.project);
        QCOMPARE(r.exitCode, 2);
        QVERIFY(r.err.contains("needs a terminal"));
        QVERIFY(!launchedClaude(sb));
    }

    // -------------------------------------------------------- full flow

    void conversationApprovalsCommandsAndDiff()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        {
            QFile f(sb.project + QStringLiteral("/hello.txt"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("hello\n");
        }
        const QStringList homeBefore = sb.filesUnder(sb.home);
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("--model"), QStringLiteral("haiku")},
                          fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project));
        QVERIFY2(pty.waitFor("ready"), pty.plain().constData());
        QVERIFY(pty.out.contains("\x1b[?2004h")); // bracketed paste on
        // Status line: project, runtime, model, mode.
        QVERIFY(pty.plain().contains("project · claude 2.1.346 · haiku · Manual"));

        pty.type("edit hello.txt\r");
        QVERIFY2(pty.waitFor("Hello 世界, wide text works."), pty.plain().constData());
        QVERIFY(pty.waitFor("Second line ends here."));
        QVERIFY2(pty.waitFor("Allow Edit"), pty.plain().constData());
        QVERIFY(pty.plain().contains("- hello"));
        QVERIFY(pty.plain().contains("+ hi"));
        QVERIFY(pty.plain().contains("a allow, then Accept edits after this turn"));
        QVERIFY(pty.plain().contains("not offered"));
        // A draft typed while the approval waits is kept; y answers at once.
        pty.type("check it");
        qsizetype mark = pty.out.size();
        pty.send(QByteArrayLiteral("y"));
        QVERIFY(pty.waitFor("✓ allow", 10000, mark));
        QVERIFY2(pty.waitFor("Done editing."), pty.plain().constData());
        QVERIFY(pty.waitForAfter("Done editing.", "ready"));
        QVERIFY(pty.plain().mid(pty.plain().lastIndexOf("Done editing.")).contains("check it"));
        pty.send(kCtrlU);
        pty.type("second\r");
        QVERIFY(pty.waitFor("Second turn answer."));

        // /model lists what Claude Code offers; only those are accepted.
        mark = pty.out.size();
        pty.type("/model\r");
        QVERIFY(pty.waitFor("Haiku 5.5", 10000, mark));
        pty.type("/model opus\r");
        QVERIFY(pty.waitFor("not one of the models", 10000, mark));
        pty.type("/model sonnet\r");
        QVERIFY(pty.waitFor("Model: claude-sonnet-5-5", 10000, mark));
        pty.type("/permissions auto\r");
        QVERIFY(pty.waitFor("auto is unavailable", 10000, mark));
        pty.type("/permissions accept-edits\r");
        QVERIFY(pty.waitFor("Permission mode: Accept edits", 10000, mark));
        QVERIFY(pty.waitFor("· Accept edits ·", 10000, mark)); // status line follows

        // /diff: an edit made during the session shows; Working tree says
        // why it is unavailable (this .git cannot be read by git).
        {
            QFile f(sb.project + QStringLiteral("/hello.txt"));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("hi\nmore\n");
        }
        mark = pty.out.size();
        pty.type("/diff\r");
        QVERIFY2(pty.waitFor("Session diff · 1 file, +2 −1", 10000, mark), pty.plain().mid(mark).constData());
        QVERIFY(pty.waitFor("hello.txt", 10000, mark));
        pty.type("/diff 1\r");
        QVERIFY(pty.waitFor("@@ -1,1 +1,2 @@", 10000, mark));
        pty.type("/diff tree\r");
        QVERIFY(pty.waitFor("Working tree · unavailable", 10000, mark));
        pty.type("/nonsense\r");
        QVERIFY(pty.waitFor("Unknown command /nonsense", 10000, mark));

        pty.type("/exit\r");
        QCOMPARE(pty.waitExit(), 0);
        QVERIFY(pty.terminalRestored());
        QVERIFY(pty.out.lastIndexOf("\x1b[?2004l") > pty.out.lastIndexOf("\x1b[?2004h"));

        // Claude got exactly the expected messages, in order.
        const QStringList users = userMessages(sb);
        QCOMPARE(users, (QStringList{QStringLiteral("edit hello.txt"), QStringLiteral("second")}));
        for (const QJsonObject &l : sb.fakeLog())
            QVERIFY2(!l.contains(QStringLiteral("mismatch")), QJsonDocument(l).toJson().constData());
        // Session content stays in memory: nothing new under HOME.
        QCOMPARE(sb.filesUnder(sb.home), homeBefore);
    }

    void commandAutocomplete()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        {
            QFile f(sb.project + QStringLiteral("/hello.txt"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("hello\n");
        }
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("--model"), QStringLiteral("haiku")},
                          fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project));
        QVERIFY2(pty.waitFor("ready"), pty.plain().constData());

        // Live command suggestions appear while typing; Down + Enter runs /help via /h or navigates /p.
        qsizetype mark = pty.out.size();
        pty.type("/p");
        QVERIFY2(pty.waitFor("/permissions", 10000, mark), pty.plain().mid(mark).constData());
        QVERIFY(pty.waitFor("/plan", 10000, mark));
        pty.send(QByteArrayLiteral("\x1b[B\t")); // Down to /plan, Tab fills /plan
        QVERIFY2(pty.waitFor("› /plan", 10000, mark), pty.plain().mid(mark).constData());
        pty.send(kCtrlU);

        // Partial no-arg command + Enter runs /help immediately.
        mark = pty.out.size();
        pty.type("/he\r");
        QVERIFY2(pty.waitFor("Tab completes slash commands", 10000, mark), pty.plain().mid(mark).constData());

        // Complete the fixture's two turns so fake-claude is ready for set_model & set_permission_mode.
        pty.type("edit hello.txt\r");
        QVERIFY2(pty.waitFor("Allow Edit"), pty.plain().constData());
        pty.send(QByteArrayLiteral("y"));
        QVERIFY(pty.waitForAfter("Done editing.", "ready"));
        pty.type("second\r");
        QVERIFY(pty.waitForAfter("Second turn answer.", "ready"));

        // Tab completes /model with a space and opens Claude's reported models
        // (default, haiku, sonnet); Down twice + Tab fills sonnet; Enter switches to it.
        mark = pty.out.size();
        pty.type("/m");
        pty.send(QByteArrayLiteral("\t"));
        QVERIFY2(pty.waitFor("Haiku 5.5", 10000, mark), pty.plain().mid(mark).constData());
        QVERIFY(pty.waitFor("Sonnet 5.5", 10000, mark));
        pty.send(QByteArrayLiteral("\x1b[B\x1b[B\t\r"));
        QVERIFY2(pty.waitFor("Model: claude-sonnet-5-5", 10000, mark), pty.plain().mid(mark).constData());

        // Partial argument + Enter completes and runs /permissions accept-edits.
        mark = pty.out.size();
        pty.type("/pe");
        pty.send(QByteArrayLiteral("\t"));
        QVERIFY2(pty.waitFor("accept-edits", 10000, mark), pty.plain().mid(mark).constData());
        pty.type("ac\r");
        QVERIFY2(pty.waitFor("Permission mode: Accept edits", 10000, mark), pty.plain().mid(mark).constData());

        // After /diff runs, changed file paths are offered for /diff <path>.
        {
            QFile f(sb.project + QStringLiteral("/hello.txt"));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write("hello\nworld\n");
        }
        mark = pty.out.size();
        pty.type("/diff\r");
        QVERIFY2(pty.waitFor("hello.txt", 10000, mark), pty.plain().mid(mark).constData());
        mark = pty.out.size();
        pty.type("/diff h");
        QVERIFY2(pty.waitFor("hello.txt", 10000, mark), pty.plain().mid(mark).constData());
        pty.send(QByteArrayLiteral("\t\r"));
        QVERIFY2(pty.waitFor("+ world", 10000, mark), plainText(pty.out.mid(mark)).constData());

        // Esc dismisses suggestions so Up recalls history (/diff hello.txt) instead of moving in the menu.
        mark = pty.out.size();
        pty.type("/");
        QVERIFY(pty.waitFor("/help", 10000, mark));
        pty.send(QByteArrayLiteral("\x1b"));
        QTest::qWait(80); // let the lone-ESC flush timer fire
        pty.send(QByteArrayLiteral("\x1b[A\r"));
        QVERIFY2(pty.waitFor("+ world", 10000, mark), plainText(pty.out.mid(mark)).constData());

        // Partial /ex + Enter exits cleanly.
        pty.type("/ex\r");
        QCOMPARE(pty.waitExit(), 0);
        QVERIFY(pty.terminalRestored());
        // Typed slash commands were color-coded in magenta+bold.
        QVERIFY(pty.out.contains("\x1b[35m\x1b[1m/diff\x1b[0m"));
        for (const QJsonObject &l : sb.fakeLog())
            QVERIFY2(!l.contains(QStringLiteral("mismatch")), QJsonDocument(l).toJson().constData());
    }

    void reasoningEffortInteractive()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("--model"), QStringLiteral("haiku"), QStringLiteral("--effort"), QStringLiteral("medium")},
                          fixtureEnv(sb, synthetic("synthetic-effort.jsonl")), sb.project));
        QVERIFY2(pty.waitFor("ready"), pty.plain().constData());
        // Status line shows active effort next to the model.
        QVERIFY2(pty.plain().contains("haiku (medium)"), pty.plain().constData());

        // /effort lists levels and current selection.
        qsizetype mark = pty.out.size();
        pty.type("/effort\r");
        QVERIFY2(pty.waitFor("Reasoning effort: medium", 10000, mark), plainText(pty.out.mid(mark)).constData());

        // Complete and switch to high via /ef + Tab + h + Enter.
        mark = pty.out.size();
        pty.type("/ef");
        pty.send(QByteArrayLiteral("\t"));
        QVERIFY2(pty.waitFor("deeper reasoning", 10000, mark), plainText(pty.out.mid(mark)).constData());
        pty.type("h\r");
        QVERIFY2(pty.waitFor("Reasoning effort: high", 10000, mark), plainText(pty.out.mid(mark)).constData());
        QVERIFY2(pty.waitFor("haiku (high)", 10000, mark), plainText(pty.out.mid(mark)).constData());

        // Reset to default via /effort default.
        mark = pty.out.size();
        pty.type("/effort def\r");
        QVERIFY2(pty.waitFor("Reasoning effort: default", 10000, mark), plainText(pty.out.mid(mark)).constData());

        // Unknown command gets red highlighting in the prompt.
        mark = pty.out.size();
        pty.type("/nope");
        QVERIFY(pty.waitFor("/nope", 10000, mark));
        QVERIFY(pty.out.mid(mark).contains("\x1b[31m/nope\x1b[0m"));
        pty.send(kCtrlU);

        pty.type("/exit\r");
        QCOMPARE(pty.waitExit(), 0);
        QVERIFY(pty.terminalRestored());
        for (const QJsonObject &l : sb.fakeLog())
            QVERIFY2(!l.contains(QStringLiteral("mismatch")), QJsonDocument(l).toJson().constData());
    }

    void usageCommandInteractive()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("--model"), QStringLiteral("haiku")},
                          fixtureEnv(sb, synthetic("synthetic-usage.jsonl")), sb.project));
        QVERIFY2(pty.waitFor("ready"), pty.plain().constData());

        // /usage fetches live limits and shows used, remaining, extra usage, and session cost.
        qsizetype mark = pty.out.size();
        pty.type("/usage\r");
        QVERIFY2(pty.waitFor("Usage (Pro)", 10000, mark), plainText(pty.out.mid(mark)).constData());
        QVERIFY2(pty.waitFor("This session", 10000, mark), plainText(pty.out.mid(mark)).constData());
        const QByteArray out = plainText(pty.out.mid(mark));
        QVERIFY2(out.contains("Session (5h)"), out.constData());
        QVERIFY2(out.contains("64.5% used"), out.constData());
        QVERIFY2(out.contains("35.5% left"), out.constData());
        QVERIFY2(out.contains("Weekly (all)"), out.constData());
        QVERIFY2(out.contains("90.9% used"), out.constData());
        QVERIFY2(out.contains("9.1% left"), out.constData());
        QVERIFY2(out.contains("$4.20 / $20.00 ($15.80 left)"), out.constData());
        QVERIFY2(out.contains("$0.42"), out.constData());

        // Second /usage hits the error response and displays it cleanly.
        mark = pty.out.size();
        pty.type("/usage\r");
        QVERIFY2(pty.waitFor("temporarily unavailable", 10000, mark), plainText(pty.out.mid(mark)).constData());

        pty.type("/exit\r");
        QCOMPARE(pty.waitExit(), 0);
        QVERIFY(pty.terminalRestored());
        for (const QJsonObject &l : sb.fakeLog())
            QVERIFY2(!l.contains(QStringLiteral("mismatch")), QJsonDocument(l).toJson().constData());
    }

    void interruptWithOpenApproval()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({}, fixtureEnv(sb, synthetic("synthetic-interactive-interrupt.jsonl")), sb.project));
        QVERIFY(pty.waitFor("ready"));
        pty.type("go\r");
        QVERIFY(pty.waitFor("Streaming line 3 of a long answer."));
        QVERIFY(pty.waitFor("Allow Bash make test?"));
        QVERIFY(pty.plain().contains("$ make test"));
        QVERIFY(pty.plain().contains("reason: This command requires approval"));
        qsizetype mark = pty.out.size();
        pty.send(kCtrlC);
        QVERIFY(pty.waitFor("approval request cancelled", 10000, mark));
        QVERIFY(pty.waitFor("Interrupted.", 10000, mark));
        QVERIFY(pty.waitFor("ready", 10000, mark));
        pty.type("next\r");
        QVERIFY(pty.waitFor("After the interrupt."));
        // The status line drawn while typing also said "ready": wait for
        // one drawn after the answer.
        QVERIFY(pty.waitForAfter("After the interrupt.", "ready"));
        pty.send(kCtrlD);
        QCOMPARE(pty.waitExit(), 0);
        QVERIFY(pty.terminalRestored());
        for (const QJsonObject &m : sentToClaude(sb))
            QVERIFY(m.value(QStringLiteral("type")).toString() != QLatin1String("control_response")); // no late answer
    }

    void bracketedPasteAndMultiLine()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({}, fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project));
        QVERIFY(pty.waitFor("ready"));
        // A pasted newline never submits; a trailing backslash adds a line.
        pty.send(QByteArrayLiteral("\x1b[200~pasted one\r\npasted two\x1b[201~"));
        pty.type(" end\\\r");
        pty.type("last\r");
        QVERIFY(pty.waitFor("Allow Edit"));
        QCOMPARE(userMessages(sb), QStringList{QStringLiteral("pasted one\npasted two end\nlast")});
        pty.send(QByteArrayLiteral("n"));
        QVERIFY(pty.waitFor("✗ deny"));
        pty.send(QByteArrayLiteral("/exit\r"));
        QCOMPARE(pty.waitExit(), 0);
    }

    void resizeRedraws()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({}, fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project, 100));
        QVERIFY(pty.waitFor("ready"));
        pty.pump(200);
        const qsizetype mark = pty.out.size();
        pty.resize(30, 20);
        // The status line is redrawn, shortened to the new width: no run of
        // text between escape sequences and line breaks is wider than that.
        QVERIFY(pty.waitFor("…", 5000, mark));
        pty.pump(200);
        static const QRegularExpression controls(QStringLiteral("\x1b\\[[0-9;?]*[ -/]*[@-~]|[\r\n]"));
        for (const QString &run : QString::fromUtf8(pty.out.mid(mark)).split(controls))
            QVERIFY2(run.size() <= 30, qPrintable(run));
        pty.send(QByteArrayLiteral("/exit\r"));
        QCOMPARE(pty.waitExit(), 0);
    }

    // ---------------------------------------------------- trust notice

    void trustNoticeCancel()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QFile f(sb.project + QStringLiteral("/CLAUDE.md"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("Project instructions\n");
        f.close();
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("hello")}, fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project));
        QVERIFY(pty.waitFor("Enter: open restricted"));
        QVERIFY(pty.plain().contains("CLAUDE.md"));
        QVERIFY(pty.plain().contains("Trust project is not available yet"));
        pty.send(QByteArrayLiteral("q"));
        QCOMPARE(pty.waitExit(), 0);
        QVERIFY(!launchedClaude(sb)); // Claude never started
        QVERIFY(pty.terminalRestored());
    }

    void trustNoticeOpenRestricted()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QDir(sb.project).mkpath(QStringLiteral(".claude"));
        QFile f(sb.project + QStringLiteral("/.claude/settings.json"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("{\"hooks\":{}}");
        f.close();
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("edit hello.txt")}, fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")),
                          sb.project));
        QVERIFY(pty.waitFor("Enter: open restricted"));
        QVERIFY(!launchedClaude(sb));
        pty.send(QByteArrayLiteral("\r"));
        // The initial prompt from the command line goes out once Claude is ready.
        QVERIFY2(pty.waitFor("Allow Edit"), pty.plain().constData());
        QCOMPARE(userMessages(sb), QStringList{QStringLiteral("edit hello.txt")});
        pty.send(QByteArrayLiteral("y"));
        QVERIFY(pty.waitFor("Done editing."));
        pty.send(QByteArrayLiteral("/exit\r"));
        QCOMPARE(pty.waitExit(), 0);
    }

    // -------------------------------------------------- startup failures

    void untestedVersionRefusedBeforeRawMode()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = fixtureEnv(sb, synthetic("synthetic-interactive.jsonl"));
        env.insert(QStringLiteral("FAKE_CLAUDE_VERSION"), QStringLiteral("2.2.0 (Claude Code)"));
        Pty pty;
        QVERIFY(pty.start({}, env, sb.project));
        QCOMPARE(pty.waitExit(), 5);
        QVERIFY(pty.plain().contains("not verified"));
        QVERIFY(!pty.out.contains("\x1b[?2004h"));
        QVERIFY(!launchedClaude(sb));
    }

    void compactCommand()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({}, fixtureEnv(sb, synthetic("synthetic-compaction-claude.jsonl")), sb.project));
        QVERIFY(pty.waitFor("ready"));
        pty.send(QByteArrayLiteral("/compact\r"));
        QVERIFY(pty.waitForAfter("Context compacted (manual)", "ready"));
        QVERIFY(pty.plain().contains("25000"));
        pty.send(QByteArrayLiteral("continue\r"));
        QVERIFY(pty.waitFor("Allow Edit"));
        QVERIFY(pty.waitFor("Context compacted (auto)"));
        pty.send(QByteArrayLiteral("n"));
        QVERIFY(pty.waitForAfter("Done editing.", "ready"));
        pty.send(QByteArrayLiteral("/exit\r"));
        QCOMPARE(pty.waitExit(), 0);
    }

    void unverifiedPatchRuns()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = fixtureEnv(sb, synthetic("synthetic-interactive.jsonl"));
        env.insert(QStringLiteral("FAKE_CLAUDE_VERSION"), QStringLiteral("2.1.999 (Claude Code)"));
        Pty pty;
        QVERIFY(pty.start({}, env, sb.project));
        QVERIFY(pty.waitFor("not verified with Licode"));
        QVERIFY(pty.waitFor("not verified)"));
        pty.send(QByteArrayLiteral("/exit\r"));
        QCOMPARE(pty.waitExit(), 0);
    }

    void handshakeFailureExits5()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("hi")}, fixtureEnv(sb, synthetic("synthetic-init-error.jsonl")), sb.project));
        QCOMPARE(pty.waitExit(), 5);
        QVERIFY(pty.plain().contains("rejected the startup handshake"));
        QVERIFY(pty.terminalRestored());
        QVERIFY(userMessages(sb).isEmpty());
    }

    void bypassNeedsOptIn()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({QStringLiteral("--permission-mode"), QStringLiteral("bypass")},
                          fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project));
        QCOMPARE(pty.waitExit(), 3);
        Pty pty2;
        QVERIFY(pty2.start({QStringLiteral("--permission-mode"), QStringLiteral("auto")},
                           fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project));
        QCOMPARE(pty2.waitExit(), 6);
    }

    // ---------------------------------------------- terminal restoration

    void restoredOnSignal_data()
    {
        QTest::addColumn<int>("sig");
        QTest::addColumn<int>("status");
        QTest::newRow("SIGTERM") << int(SIGTERM) << 128 + SIGTERM;
        QTest::newRow("SIGHUP") << int(SIGHUP) << 128 + SIGHUP;
        QTest::newRow("SIGQUIT") << int(SIGQUIT) << 128 + SIGQUIT;
        QTest::newRow("SIGSEGV") << int(SIGSEGV) << 128 + SIGSEGV;
        QTest::newRow("SIGABRT") << int(SIGABRT) << 128 + SIGABRT;
    }

    void restoredOnSignal()
    {
        QFETCH(int, sig);
        QFETCH(int, status);
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({}, fixtureEnv(sb, synthetic("synthetic-interactive.jsonl")), sb.project));
        QVERIFY(pty.waitFor("ready"));
        pty.type("half-typed draft");
        ::kill(pty.pid, sig);
        QCOMPARE(pty.waitExit(), status);
        QVERIFY(pty.terminalRestored());
        QVERIFY(pty.out.lastIndexOf("\x1b[?2004l") > pty.out.lastIndexOf("\x1b[?2004h"));
    }

    void externalSigintInterrupts()
    {
        // SIGINT from outside acts like Ctrl+C: it interrupts, never kills.
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Pty pty;
        QVERIFY(pty.start({}, fixtureEnv(sb, synthetic("synthetic-interactive-interrupt.jsonl")), sb.project));
        QVERIFY(pty.waitFor("ready"));
        pty.type("go\r");
        QVERIFY(pty.waitFor("Allow Bash"));
        ::kill(pty.pid, SIGINT);
        QVERIFY(pty.waitFor("Interrupted."));
        QVERIFY(!pty.exited());
        pty.send(QByteArrayLiteral("/exit\r"));
        QCOMPARE(pty.waitExit(), 0);
        QVERIFY(pty.terminalRestored());
    }
};

QTEST_GUILESS_MAIN(TestInteractive)
#include "test_interactive.moc"
