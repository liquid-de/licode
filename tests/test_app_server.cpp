// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// `licode app-server` (0.1c, E18) against the fake claude: the JSON-RPC
// protocol, the same launch checks and exit codes as `licode -p` and the
// terminal, the trust prompt, turns, approvals limited to the offered
// answers, interruption, model and mode changes, both diffs, settings,
// Developer-mode raw events, redaction, and that the server and its
// runtimes stop with the client.

#include "diff/gitreader.h"
#include "sessioncontext.h"
#include "sessionstore.h"
#include "testutil.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTest>

#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace testutil;

namespace {

// Processes whose working directory is `dir`: the runtimes a server started
// in a sandbox project.
QList<int> processesIn(const QString &dir)
{
    QList<int> out;
    const QString canonical = QFileInfo(dir).canonicalFilePath();
    const QStringList entries = QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &e : entries) {
        bool ok = false;
        const int pid = e.toInt(&ok);
        if (!ok || pid == ::getpid())
            continue;
        const QString cwd = QFileInfo(QStringLiteral("/proc/%1/cwd").arg(pid)).symLinkTarget();
        if (!cwd.isEmpty() && cwd == canonical) {
            // Ignore zombies: they have exited.
            QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
            if (stat.open(QIODevice::ReadOnly)) {
                const QByteArray s = stat.readAll();
                const qsizetype close = s.lastIndexOf(')');
                if (close > 0 && s.size() > close + 2 && s.at(close + 2) == 'Z')
                    continue;
            }
            out << pid;
        }
    }
    return out;
}

QString gitDir()
{
    return QFileInfo(licode::GitReader::findGit(QProcessEnvironment::systemEnvironment())).absolutePath();
}

struct Server {
    Sandbox sb;
    QProcess p;
    QByteArray buffer;
    QByteArray allOutput;
    QList<QJsonObject> notes;
    QMap<int, QJsonObject> responses;
    int nextId = 1;

    // `fake`: settings for the fake claude (FAKE_CLAUDE_FIXTURE, ...).
    // `env`: extra variables for the server's own environment.
    explicit Server(const QJsonObject &fake = {}, const QMap<QString, QString> &env = {}, bool claudePath = true)
    {
        if (claudePath)
            sb.setClaudePath(fakeClaude());
        writeFake(fake);
        QProcessEnvironment e = sb.env();
        for (auto it = env.begin(); it != env.end(); ++it)
            e.insert(it.key(), it.value());
        p.setProgram(testutil::licode());
        p.setArguments({QStringLiteral("app-server")});
        p.setProcessEnvironment(e);
        p.setWorkingDirectory(sb.root.path());
        p.start();
        p.waitForStarted(10000);
    }

    ~Server()
    {
        if (p.state() != QProcess::NotRunning) {
            p.closeWriteChannel();
            if (!p.waitForFinished(5000)) {
                p.kill();
                p.waitForFinished();
            }
        }
    }

    void writeFake(QJsonObject fake) const
    {
        fake.insert(QStringLiteral("FAKE_CLAUDE_LOG"), sb.log);
        QFile cfg(sb.home + QStringLiteral("/../fake-claude.json"));
        if (cfg.open(QIODevice::WriteOnly | QIODevice::Truncate))
            cfg.write(QJsonDocument(fake).toJson(QJsonDocument::Compact));
    }

    void writeFakeCodex(QJsonObject fake) const
    {
        fake.insert(QStringLiteral("FAKE_CODEX_LOG"), sb.codexLog);
        QFile cfg(sb.home + QStringLiteral("/../fake-codex.json"));
        if (cfg.open(QIODevice::WriteOnly | QIODevice::Truncate))
            cfg.write(QJsonDocument(fake).toJson(QJsonDocument::Compact));
    }

    void pump(int ms = 50)
    {
        p.waitForReadyRead(ms);
        const QByteArray chunk = p.readAllStandardOutput();
        allOutput += chunk;
        buffer += chunk;
        qsizetype nl;
        while ((nl = buffer.indexOf('\n')) >= 0) {
            const QByteArray line = buffer.left(nl);
            buffer.remove(0, nl + 1);
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            if (o.contains(QStringLiteral("method")))
                notes << o;
            else if (o.value(QStringLiteral("id")).isDouble())
                responses.insert(o.value(QStringLiteral("id")).toInt(), o);
            else
                responses.insert(-1, o); // id null: parse errors
        }
    }

    void sendRaw(const QByteArray &line)
    {
        p.write(line + '\n');
        p.waitForBytesWritten(5000);
    }

    QJsonObject call(const QString &method, const QJsonObject &params = {}, int timeoutMs = 20000)
    {
        const int id = nextId++;
        sendRaw(QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                          {QStringLiteral("id"), id},
                                          {QStringLiteral("method"), method},
                                          {QStringLiteral("params"), params}})
                    .toJson(QJsonDocument::Compact));
        QElapsedTimer t;
        t.start();
        while (!responses.contains(id) && t.elapsed() < timeoutMs && p.state() == QProcess::Running)
            pump();
        return responses.take(id);
    }

    QJsonObject result(const QString &method, const QJsonObject &params = {})
    {
        const QJsonObject r = call(method, params);
        if (!r.contains(QStringLiteral("result")))
            qWarning().noquote() << method << QJsonDocument(r).toJson(QJsonDocument::Compact);
        return r.value(QStringLiteral("result")).toObject();
    }

    bool initialize(bool developer = false)
    {
        return result(QStringLiteral("initialize"), {{QStringLiteral("protocol_version"), 1},
                                                     {QStringLiteral("client"), QJsonObject{{QStringLiteral("name"), QStringLiteral("test")}}},
                                                     {QStringLiteral("developer_mode"), developer}})
                   .value(QStringLiteral("protocol_version"))
                   .toInt()
            == 1;
    }

    // Waits for a notification after index `from` matching `pred`; returns it.
    std::optional<QJsonObject> waitNote(const std::function<bool(const QJsonObject &)> &pred, int timeoutMs = 15000,
                                        qsizetype from = 0)
    {
        QElapsedTimer t;
        t.start();
        for (;;) {
            for (qsizetype i = from; i < notes.size(); ++i) {
                if (pred(notes.at(i)))
                    return notes.at(i);
            }
            if (t.elapsed() > timeoutMs || p.state() != QProcess::Running)
                return std::nullopt;
            pump();
        }
    }

    std::optional<QJsonObject> waitMethod(const char *method, int timeoutMs = 15000, qsizetype from = 0)
    {
        return waitNote([method](const QJsonObject &n) { return n.value(QStringLiteral("method")).toString() == QLatin1String(method); },
                        timeoutMs, from);
    }

    std::optional<QJsonObject> waitState(const char *state, int timeoutMs = 15000)
    {
        return waitNote([state](const QJsonObject &n) {
            return n.value(QStringLiteral("method")).toString() == QLatin1String("session/updated")
                && n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject().value(QStringLiteral("state")).toString()
                == QLatin1String(state);
        }, timeoutMs);
    }

    QList<QJsonObject> events() const
    {
        QList<QJsonObject> out;
        for (const QJsonObject &n : notes) {
            if (n.value(QStringLiteral("method")).toString() == QLatin1String("session/event"))
                out << n.value(QStringLiteral("params")).toObject();
        }
        return out;
    }

    QJsonObject start(QJsonObject params = {})
    {
        if (!params.contains(QStringLiteral("directory")) && !params.contains(QStringLiteral("scratch")))
            params.insert(QStringLiteral("directory"), sb.project);
        return call(QStringLiteral("session/start"), params);
    }

    QStringList runtimeArgv() const
    {
        QStringList argv;
        for (const QJsonObject &l : sb.fakeLog()) {
            const QJsonArray a = l.value(QStringLiteral("argv")).toArray();
            if (a.contains(QStringLiteral("-p"))) {
                for (const QJsonValue &v : a)
                    argv << v.toString();
                return argv;
            }
        }
        return argv;
    }

    bool waitExit(int ms)
    {
        QElapsedTimer t;
        t.start();
        while (p.state() != QProcess::NotRunning && t.elapsed() < ms) {
            p.waitForFinished(100);
            pump(1);
        }
        return p.state() == QProcess::NotRunning;
    }
};

void copyTree(const QString &from, const QString &to)
{
    QDirIterator it(from, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString src = it.next();
        const QString dst = to + QLatin1Char('/') + QDir(from).relativeFilePath(src);
        QDir().mkpath(QFileInfo(dst).path());
        QFile::copy(src, dst);
    }
}

int errorCode(const QJsonObject &response)
{
    return response.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt();
}

QJsonObject errorData(const QJsonObject &response)
{
    return response.value(QStringLiteral("error")).toObject().value(QStringLiteral("data")).toObject();
}

QJsonObject fixture(const QString &path, const QJsonObject &extra = {})
{
    QJsonObject o = extra;
    o.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), path);
    return o;
}

void writeFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(path));
    f.write(data);
}

QByteArray readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}

QString startedId(const QJsonObject &response)
{
    return response.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
        .value(QStringLiteral("session_id")).toString();
}

} // namespace

class TestAppServer : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void protocolBasics()
    {
        Server s;
        QJsonObject r = s.call(QStringLiteral("session/list"));
        QCOMPARE(errorCode(r), -32002); // initialize first
        s.sendRaw("not json");
        QVERIFY(QTest::qWaitFor([&] { s.pump(); return s.responses.contains(-1); }, 5000));
        QCOMPARE(errorCode(s.responses.take(-1)), -32700);

        r = s.call(QStringLiteral("initialize"), {{QStringLiteral("protocol_version"), 2}});
        QCOMPARE(errorCode(r), -32602);
        QCOMPARE(errorData(r).value(QStringLiteral("supported")).toArray(), QJsonArray{1});

        r = s.call(QStringLiteral("initialize"), {{QStringLiteral("protocol_version"), 1}});
        const QJsonObject init = r.value(QStringLiteral("result")).toObject();
        QCOMPARE(init.value(QStringLiteral("protocol_version")).toInt(), 1);
        QCOMPARE(init.value(QStringLiteral("event_schema")).toInt(), 1);
        QCOMPARE(init.value(QStringLiteral("server")).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("licode"));
        QCOMPARE(errorCode(s.call(QStringLiteral("initialize"), {{QStringLiteral("protocol_version"), 1}})), -32003);

        QCOMPARE(errorCode(s.call(QStringLiteral("no/such"))), -32601);
        s.sendRaw(R"({"jsonrpc":"2.0","id":99,"method":"session/list","params":[1]})");
        QVERIFY(QTest::qWaitFor([&] { s.pump(); return s.responses.contains(99); }, 5000));
        QCOMPARE(errorCode(s.responses.take(99)), -32602);
        QCOMPARE(errorCode(s.call(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), QStringLiteral("s9")},
                                                                  {QStringLiteral("text"), QStringLiteral("hi")}})),
                 -32004);
        QCOMPARE(errorCode(s.call(QStringLiteral("session/start"), {{QStringLiteral("directory"), QStringLiteral("relative/dir")}})),
                 -32602);
        QCOMPARE(s.result(QStringLiteral("session/list")).value(QStringLiteral("sessions")).toArray().size(), 0);

        // Nothing but JSON-RPC on stdout.
        for (const QByteArray &line : s.allOutput.split('\n')) {
            if (!line.isEmpty())
                QCOMPARE(QJsonDocument::fromJson(line).object().value(QStringLiteral("jsonrpc")).toString(), QStringLiteral("2.0"));
        }
        s.call(QStringLiteral("shutdown"));
        QVERIFY(s.waitExit(5000));
        QCOMPARE(s.p.exitCode(), 0);
    }

    // The same refusals, with the same exit codes, as `licode -p`.
    void launchChecksMatchHeadless_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("setup");
        QTest::addColumn<int>("code");
        QTest::addColumn<QString>("kind");
        QTest::newRow("profile-inside-project") << "manual" << "xdg-in-project" << 7 << "unsafe_runtime_environment";
        QTest::newRow("bad-settings") << "manual" << "bad-settings" << 1 << "config_error";
        QTest::newRow("bypass-without-opt-in") << "bypass" << "" << 3 << "bypass_not_allowed";
        QTest::newRow("missing-claude") << "manual" << "missing-claude" << 5 << "backend_unavailable";
        QTest::newRow("untested-version") << "manual" << "old-version" << 5 << "unverified_version";
    }

    void launchChecksMatchHeadless()
    {
        QFETCH(QString, mode);
        QFETCH(QString, setup);
        QFETCH(int, code);
        QFETCH(QString, kind);

        QJsonObject fake = fixture(synthetic("synthetic-interactive.jsonl"));
        QMap<QString, QString> env;
        if (setup == QLatin1String("old-version"))
            fake.insert(QStringLiteral("FAKE_CLAUDE_VERSION"), QStringLiteral("2.0.1 (Claude Code)"));
        Server s(fake, env);
        if (setup == QLatin1String("xdg-in-project"))
            env.insert(QStringLiteral("XDG_CONFIG_HOME"), s.sb.project + QStringLiteral("/.config"));
        if (setup == QLatin1String("bad-settings")) {
            QDir().mkpath(s.sb.config + QStringLiteral("/licode"));
            QFile f(s.sb.config + QStringLiteral("/licode/settings.json"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("{not json");
            f.close();
            QFile::setPermissions(f.fileName(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        if (setup == QLatin1String("missing-claude"))
            s.sb.setClaudePath(s.sb.root.filePath(QStringLiteral("no-such-claude")));
        if (!env.isEmpty()) {
            // Restart with the changed environment.
            s.p.closeWriteChannel();
            s.p.waitForFinished(5000);
            QProcessEnvironment e = s.sb.env();
            for (auto it = env.begin(); it != env.end(); ++it)
                e.insert(it.key(), it.value());
            s.p.setProcessEnvironment(e);
            s.p.start();
            QVERIFY(s.p.waitForStarted(5000));
        }
        QVERIFY(s.initialize());

        const QJsonObject r = s.start({{QStringLiteral("mode"), mode}});
        QCOMPARE(errorCode(r), -32001);
        QCOMPARE(errorData(r).value(QStringLiteral("exit_code")).toInt(), code);
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), kind);
        const QJsonObject inspect = s.result(QStringLiteral("project/inspect"),
                                             {{QStringLiteral("directory"), s.sb.project}, {QStringLiteral("mode"), mode}});
        QCOMPARE(inspect.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(inspect.value(QStringLiteral("exit_code")).toInt(), code);
        // Claude Code was never started for a turn.
        QVERIFY(s.runtimeArgv().isEmpty());

        // `licode -p` refuses the same way.
        QProcessEnvironment e = s.sb.env();
        for (auto it = env.begin(); it != env.end(); ++it)
            e.insert(it.key(), it.value());
        for (auto it = fake.begin(); it != fake.end(); ++it)
            e.insert(it.key(), it.value().toString());
        const Run headless = runLicode({QStringLiteral("-p"), QStringLiteral("hi"), QStringLiteral("--permission-mode"), mode},
                                       e, s.sb.project);
        QCOMPARE(headless.exitCode, code);
    }

    void trustPromptBeforeStart()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        QFile md(s.sb.project + QStringLiteral("/CLAUDE.md"));
        QVERIFY(md.open(QIODevice::WriteOnly));
        md.write("project instructions\n");
        md.close();
        QDir().mkpath(s.sb.project + QStringLiteral("/.claude"));
        QFile settings(s.sb.project + QStringLiteral("/.claude/settings.json"));
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write(R"({"hooks":{}})");
        settings.close();
        QVERIFY(s.initialize());

        const QJsonObject inspect = s.result(QStringLiteral("project/inspect"), {{QStringLiteral("directory"), s.sb.project}});
        QVERIFY(inspect.value(QStringLiteral("ok")).toBool());
        const QJsonArray sources = inspect.value(QStringLiteral("sources")).toArray();
        QVERIFY(sources.size() >= 2);
        const QJsonObject trust = inspect.value(QStringLiteral("trust")).toObject();
        QVERIFY(trust.value(QStringLiteral("required")).toBool());
        QVERIFY(trust.value(QStringLiteral("trust_project_available")).toBool());

        QJsonObject r = s.start();
        QCOMPARE(errorCode(r), -32001);
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("trust_required"));
        QCOMPARE(errorData(r).value(QStringLiteral("exit_code")).toInt(), 7);
        QCOMPARE(errorData(r).value(QStringLiteral("sources")).toArray(), sources);
        QVERIFY(s.runtimeArgv().isEmpty());

        r = s.start({{QStringLiteral("trust"), QStringLiteral("open_restricted")}});
        QVERIFY2(r.contains(QStringLiteral("result")), QJsonDocument(r).toJson().constData());
        QVERIFY(s.waitState("idle"));
        // The restricted launch of the terminal and -p.
        const QStringList argv = s.runtimeArgv();
        QCOMPARE(argv.value(argv.indexOf(QStringLiteral("--setting-sources")) + 1), QStringLiteral("user"));
        QVERIFY(argv.contains(QStringLiteral("--strict-mcp-config")));
        QVERIFY(argv.contains(QStringLiteral("--no-session-persistence")));
        QCOMPARE(argv.value(argv.indexOf(QStringLiteral("--permission-prompts")) + 1), QStringLiteral("host"));
        QCOMPARE(argv.value(argv.indexOf(QStringLiteral("--permission-mode")) + 1), QStringLiteral("manual"));
        const QString sid = r.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        auto latestPrompt = [&s]() {
            QString prompt;
            for (const QJsonObject &line : s.sb.fakeLog()) {
                const auto message = QJsonDocument::fromJson(line.value(QStringLiteral("stdin")).toString().toUtf8()).object();
                const auto request = message.value(QStringLiteral("request")).toObject();
                if (request.value(QStringLiteral("subtype")) == QLatin1String("initialize"))
                    prompt = request.value(QStringLiteral("appendSystemPrompt")).toString();
            }
            return prompt;
        };
        QVERIFY(!latestPrompt().contains(QStringLiteral("project instructions")));
        s.notes.clear();
        QJsonObject changed = s.result(QStringLiteral("session/setTrust"), {{QStringLiteral("session_id"), sid},
                                                   {QStringLiteral("trust"), QStringLiteral("trust_project")}});
        QVERIFY(changed.value(QStringLiteral("session")).toObject().value(QStringLiteral("trusted")).toBool());
        QVERIFY(s.waitState("idle"));
        QVERIFY(latestPrompt().contains(QStringLiteral("project instructions")));
        QCOMPARE(s.runtimeArgv().value(argv.indexOf(QStringLiteral("--setting-sources")) + 1), QStringLiteral("user"));
        s.notes.clear();
        changed = s.result(QStringLiteral("session/setTrust"), {{QStringLiteral("session_id"), sid},
                                                   {QStringLiteral("trust"), QStringLiteral("open_restricted")}});
        QVERIFY(!changed.value(QStringLiteral("session")).toObject().value(QStringLiteral("trusted")).toBool());
        QVERIFY(s.waitState("idle"));
        QVERIFY(!latestPrompt().contains(QStringLiteral("project instructions")));
        s.notes.clear();
        r = s.start({{QStringLiteral("trust"), QStringLiteral("trust_project")}});
        QVERIFY(r.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                    .value(QStringLiteral("trusted")).toBool());
        QVERIFY(s.waitState("idle"));
        QVERIFY(latestPrompt().contains(QStringLiteral("project instructions")));

    }

    void persistentFolderTrust()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        s.writeFakeCodex({});
        QFile instructions(s.sb.project + QStringLiteral("/AGENTS.md"));
        QVERIFY(instructions.open(QIODevice::WriteOnly));
        instructions.write("trusted across runtimes");
        instructions.close();
        QVERIFY(s.initialize());

        const auto started = s.start({{QStringLiteral("trust"), QStringLiteral("trust_project")},
                                      {QStringLiteral("always_trust"), true}});
        QVERIFY2(started.contains(QStringLiteral("result")), QJsonDocument(started).toJson().constData());
        QVERIFY(s.waitState("idle"));
        s.p.closeWriteChannel();
        QVERIFY(s.p.waitForFinished(5000));
        s.p.start();
        QVERIFY(s.p.waitForStarted(5000));
        s.notes.clear();
        QVERIFY(s.initialize());
        const QJsonObject inspect = s.result(QStringLiteral("project/inspect"), {{QStringLiteral("directory"), s.sb.project},
                                             {QStringLiteral("runtime"), QStringLiteral("codex")}});
        QVERIFY(inspect.value(QStringLiteral("ok")).toBool());
        QVERIFY(!inspect.value(QStringLiteral("trust")).toObject().value(QStringLiteral("required")).toBool());
        s.notes.clear();
        const auto codex = s.start({{QStringLiteral("runtime"), QStringLiteral("codex")}});
        QVERIFY2(codex.contains(QStringLiteral("result")), QJsonDocument(codex).toJson().constData());
        const auto session = codex.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        QVERIFY(session.value(QStringLiteral("trusted")).toBool());
        QVERIFY(s.waitState("idle"));
        const auto restricted = s.result(QStringLiteral("session/setTrust"), {
            {QStringLiteral("session_id"), session.value(QStringLiteral("session_id"))},
            {QStringLiteral("trust"), QStringLiteral("open_restricted")}});
        QVERIFY(!restricted.isEmpty());
        const auto again = s.result(QStringLiteral("project/inspect"), {{QStringLiteral("directory"), s.sb.project},
                                   {QStringLiteral("runtime"), QStringLiteral("codex")}});
        QVERIFY(again.value(QStringLiteral("trust")).toObject().value(QStringLiteral("required")).toBool());
    }

    void trustedCodexInstructions()
    {
        Server s;
        s.writeFakeCodex({});
        QFile instructions(s.sb.project + QStringLiteral("/AGENTS.md"));
        QVERIFY(instructions.open(QIODevice::WriteOnly));
        instructions.write("default project instructions");
        instructions.close();
        QFile overrideInstructions(s.sb.project + QStringLiteral("/AGENTS.override.md"));
        QVERIFY(overrideInstructions.open(QIODevice::WriteOnly));
        overrideInstructions.write("override project instructions");
        overrideInstructions.close();
        QVERIFY(s.initialize());
        const auto started = s.start({{QStringLiteral("runtime"), QStringLiteral("codex")},
                                      {QStringLiteral("trust"), QStringLiteral("trust_project")}});
        QVERIFY2(started.contains(QStringLiteral("result")), QJsonDocument(started).toJson().constData());
        QVERIFY(s.waitState("idle"));
        QJsonObject thread;
        for (const QJsonObject &request : s.sb.codexRequests()) {
            if (request.value(QStringLiteral("method")) == QLatin1String("thread/start"))
                thread = request.value(QStringLiteral("params")).toObject();
        }
        const QString prompt = thread.value(QStringLiteral("developerInstructions")).toString();
        QVERIFY(prompt.contains(QStringLiteral("override project instructions")));
        QVERIFY(!prompt.contains(QStringLiteral("default project instructions")));
        const QJsonObject config = thread.value(QStringLiteral("config")).toObject();
        QCOMPARE(config.value(QStringLiteral("project_doc_max_bytes")).toInt(-1), 0);
        QCOMPARE(config.value(QStringLiteral("projects")).toObject().value(s.sb.project).toObject()
                     .value(QStringLiteral("trust_level")).toString(), QStringLiteral("untrusted"));
    }

    void agentSessions()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        s.writeFakeCodex({{QStringLiteral("FAKE_CODEX_PAGINATE_MODELS"), QStringLiteral("1")}});
        QVERIFY(s.initialize());
        QVERIFY(s.start().contains(QStringLiteral("result")));
        QVERIFY(s.waitState("idle"));
        QProcessEnvironment env = s.sb.env();
        for (const QJsonObject &line : s.sb.fakeLog()) {
            const QJsonObject runtimeEnv = line.value(QStringLiteral("env")).toObject();
            for (const QString &key : {QStringLiteral("LICODE_SESSION_SOCKET"), QStringLiteral("LICODE_SESSION_CAPABILITY")}) {
                if (runtimeEnv.contains(key))
                    env.insert(key, runtimeEnv.value(key).toString());
            }
        }
        QVERIFY(env.contains(QStringLiteral("LICODE_SESSION_CAPABILITY")));
        auto startCommand = [&](QProcess &client, const QJsonObject &request) {
            client.setProcessEnvironment(env);
            client.start(testutil::licode(), {QStringLiteral("session"), QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact))});
        };
        auto command = [&](const QJsonObject &request) {
            QProcess client;
            startCommand(client, request);
            if (!client.waitForFinished(20000))
                return QJsonObject();
            return QJsonDocument::fromJson(client.readAllStandardOutput()).object();
        };
        const QJsonObject list{{QStringLiteral("action"), QStringLiteral("list")}};
        QVERIFY(command(list).contains(QStringLiteral("error"))); // idle source
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), QStringLiteral("s1")},
                                                {QStringLiteral("text"), QStringLiteral("delegate")}});
        QVERIFY(s.waitMethod("approval/requested"));
        QCOMPARE(command(list).value(QStringLiteral("result")).toArray().size(), 1);
        QJsonObject modelsRequest{{QStringLiteral("action"), QStringLiteral("models")}};
        const auto claudeModels = command(modelsRequest).value(QStringLiteral("result")).toObject();
        QCOMPARE(claudeModels.value(QStringLiteral("runtime")).toString(), QStringLiteral("claude"));
        QCOMPARE(claudeModels.value(QStringLiteral("models")).toArray().size(), 3);
        modelsRequest.insert(QStringLiteral("runtime"), QStringLiteral("codex"));
        const auto codexModels = command(modelsRequest).value(QStringLiteral("result")).toObject();
        QCOMPARE(codexModels.value(QStringLiteral("runtime")).toString(), QStringLiteral("codex"));
        const auto models = codexModels.value(QStringLiteral("models")).toArray();
        QCOMPARE(models.size(), 2);
        const QString codexModel = models.at(1).toObject().value(QStringLiteral("value")).toString();
        QCOMPARE(codexModel, QStringLiteral("gpt-fake-mini"));
        for (const auto &request : s.sb.codexRequests())
            QVERIFY(request.value(QStringLiteral("method")) != QLatin1String("thread/start"));
        const QJsonObject worker = command({{QStringLiteral("action"), QStringLiteral("start")},
                                            {QStringLiteral("scratch"), true},
                                            {QStringLiteral("prompt"), QStringLiteral("worker task")}});
        QVERIFY2(worker.contains(QStringLiteral("result")), QJsonDocument(worker).toJson().constData());
        QCOMPARE(worker.value(QStringLiteral("result")).toObject().value(QStringLiteral("session_id")).toString(), QStringLiteral("s2"));
        const auto nested = s.waitNote([](const QJsonObject &n) {
            const QJsonObject snap = n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject();
            return snap.value(QStringLiteral("session_id")) == QLatin1String("s2")
                && snap.value(QStringLiteral("state")) == QLatin1String("busy");
        });
        QVERIFY(nested);
        const auto snap = nested->value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject();
        QCOMPARE(snap.value(QStringLiteral("parent_session_id")).toString(), QStringLiteral("s1"));
        QCOMPARE(snap.value(QStringLiteral("creator_session_id")).toString(), QStringLiteral("s1"));
        QCOMPARE(snap.value(QStringLiteral("mode")).toString(), QStringLiteral("manual"));
        const auto status = command({{QStringLiteral("action"), QStringLiteral("status")}, {QStringLiteral("session_id"), QStringLiteral("s2")}});
        QCOMPARE(status.value(QStringLiteral("result")).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("busy"));
        const auto approval = s.waitNote([](const QJsonObject &n) {
            return n.value(QStringLiteral("method")) == QLatin1String("approval/requested")
                && n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session_id")) == QLatin1String("s2");
        });
        QVERIFY(approval);
        const QProcessEnvironment parentEnv = env;
        for (const QJsonObject &line : s.sb.fakeLog()) {
            const auto runtimeEnv = line.value(QStringLiteral("env")).toObject();
            if (runtimeEnv.contains(QStringLiteral("LICODE_SESSION_CAPABILITY")))
                env.insert(QStringLiteral("LICODE_SESSION_CAPABILITY"), runtimeEnv.value(QStringLiteral("LICODE_SESSION_CAPABILITY")).toString());
        }
        QVERIFY(env.value(QStringLiteral("LICODE_SESSION_CAPABILITY")) != parentEnv.value(QStringLiteral("LICODE_SESSION_CAPABILITY")));
        const QProcessEnvironment childEnv = env;
        const QJsonObject registration{{QStringLiteral("action"), QStringLiteral("register")},
                                       {QStringLiteral("label"), QStringLiteral("reviewer")}};
        const QString childAgent = command(registration).value(QStringLiteral("result")).toObject().value(QStringLiteral("agent_id")).toString();
        QVERIFY(!childAgent.isEmpty());
        env = parentEnv;
        const QString parentAgent = command(registration).value(QStringLiteral("result")).toObject().value(QStringLiteral("agent_id")).toString();
        QVERIFY(!parentAgent.isEmpty());
        const auto agentSend = command({{QStringLiteral("action"), QStringLiteral("send")},
                                       {QStringLiteral("agent_id"), parentAgent},
                                       {QStringLiteral("session_id"), QStringLiteral("s2")},
                                       {QStringLiteral("recipient_agent_id"), childAgent},
                                       {QStringLiteral("text"), QStringLiteral("agent to agent")}});
        QVERIFY(agentSend.value(QStringLiteral("result")).toObject().value(QStringLiteral("queued")).toBool());
        env = childEnv;
        const auto agentMessage = command({{QStringLiteral("action"), QStringLiteral("receive")},
                                           {QStringLiteral("agent_id"), childAgent}}).value(QStringLiteral("result")).toObject();
        QCOMPARE(agentMessage.value(QStringLiteral("sender_agent_id")).toString(), parentAgent);
        QCOMPARE(agentMessage.value(QStringLiteral("text")).toString(), QStringLiteral("agent to agent"));
        const QJsonObject receive{{QStringLiteral("action"), QStringLiteral("receive")}};
        const auto reply = command({{QStringLiteral("action"), QStringLiteral("send")},
                                    {QStringLiteral("agent_id"), childAgent},
                                    {QStringLiteral("session_id"), QStringLiteral("s1")},
                                    {QStringLiteral("text"), QStringLiteral("child report")}});
        QVERIFY(reply.value(QStringLiteral("result")).toObject().value(QStringLiteral("queued")).toBool());
        env = parentEnv;
        const auto message = command(receive).value(QStringLiteral("result")).toObject();
        QCOMPARE(message.value(QStringLiteral("sender_session_id")).toString(), QStringLiteral("s2"));
        QCOMPARE(message.value(QStringLiteral("sender_agent_id")).toString(), childAgent);
        QCOMPARE(message.value(QStringLiteral("text")).toString(), QStringLiteral("child report"));
        QVERIFY(command(receive).value(QStringLiteral("result")).isNull());
        const auto queued = command({{QStringLiteral("action"), QStringLiteral("send")},
                                     {QStringLiteral("session_id"), QStringLiteral("s2")},
                                     {QStringLiteral("text"), QStringLiteral("queued follow-up")}});
        QVERIFY(queued.value(QStringLiteral("result")).toObject().value(QStringLiteral("queued")).toBool());
        const auto requestId = approval->value(QStringLiteral("params")).toObject().value(QStringLiteral("approval"))
                                   .toObject().value(QStringLiteral("request_id"));
        s.result(QStringLiteral("approval/answer"), {{QStringLiteral("session_id"), QStringLiteral("s2")},
                                                     {QStringLiteral("request_id"), requestId},
                                                     {QStringLiteral("decision"), QStringLiteral("deny")}});
        QVERIFY(s.waitNote([](const QJsonObject &n) {
            return n.value(QStringLiteral("method")) == QLatin1String("turn/finished")
                && n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session_id")) == QLatin1String("s2");
        }));
        QVERIFY(s.waitNote([](const QJsonObject &n) {
            const auto snap = n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject();
            return snap.value(QStringLiteral("session_id")) == QLatin1String("s2")
                && snap.value(QStringLiteral("state")) == QLatin1String("idle")
                && snap.value(QStringLiteral("turn_count")).toInt() == 2;
        }));
        bool delivered = false;
        for (const auto &line : s.sb.fakeLog()) {
            if (line.value(QStringLiteral("stdin")).toString().contains(QStringLiteral("Message from Licode session s1:"))
                && line.value(QStringLiteral("stdin")).toString().contains(QStringLiteral("queued follow-up")))
                delivered = true;
        }
        QVERIFY(delivered);
        const auto completed = command({{QStringLiteral("action"), QStringLiteral("status")}, {QStringLiteral("session_id"), QStringLiteral("s2")}});
        QVERIFY(!completed.value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString().isEmpty());
        const auto direct = command({{QStringLiteral("action"), QStringLiteral("send")},
                                     {QStringLiteral("session_id"), QStringLiteral("s2")},
                                     {QStringLiteral("recipient_agent_id"), childAgent},
                                     {QStringLiteral("text"), QStringLiteral("background message")}});
        QVERIFY(direct.value(QStringLiteral("result")).toObject().value(QStringLiteral("queued")).toBool());
        env = childEnv;
        const auto background = command({{QStringLiteral("action"), QStringLiteral("receive")},
                                          {QStringLiteral("agent_id"), childAgent}}).value(QStringLiteral("result")).toObject();
        QCOMPARE(background.value(QStringLiteral("sender_session_id")).toString(), QStringLiteral("s1"));
        QCOMPARE(background.value(QStringLiteral("text")).toString(), QStringLiteral("background message"));
        env = parentEnv;

        const QString otherProject = s.sb.root.filePath(QStringLiteral("other-project"));
        QVERIFY(QDir().mkpath(otherProject + QStringLiteral("/.git")));
        const auto other = command({{QStringLiteral("action"), QStringLiteral("start")},
                                    {QStringLiteral("runtime"), QStringLiteral("codex")},
                                    {QStringLiteral("directory"), otherProject},
                                    {QStringLiteral("model"), codexModel},
                                    {QStringLiteral("parent_session_id"), QStringLiteral("s2")}});
        QVERIFY2(other.contains(QStringLiteral("result")), QJsonDocument(other).toJson().constData());
        QCOMPARE(other.value(QStringLiteral("result")).toObject().value(QStringLiteral("session_id")).toString(), QStringLiteral("s3"));
        const auto sessions = command(list).value(QStringLiteral("result")).toArray();
        QCOMPARE(sessions.size(), 3);
        const QJsonObject third = sessions.at(2).toObject();
        QCOMPARE(third.value(QStringLiteral("parent_session_id")).toString(), QStringLiteral("s2"));
        QCOMPARE(third.value(QStringLiteral("runtime")).toString(), QStringLiteral("codex"));
        QCOMPARE(third.value(QStringLiteral("directory")).toString(), otherProject);
        const auto codexReady = s.waitNote([](const QJsonObject &n) {
            const auto snap = n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject();
            return snap.value(QStringLiteral("session_id")) == QLatin1String("s3")
                && snap.value(QStringLiteral("state")) == QLatin1String("idle");
        });
        QVERIFY(codexReady);
        const auto invalid = command({{QStringLiteral("action"), QStringLiteral("start")},
                                      {QStringLiteral("model"), QStringLiteral("codex:gpt-sol")},
                                      {QStringLiteral("prompt"), QStringLiteral("worker task")}});
        QVERIFY2(invalid.contains(QStringLiteral("result")), QJsonDocument(invalid).toJson().constData());
        const auto rejected = s.waitNote([](const QJsonObject &n) {
            const auto snap = n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject();
            return snap.value(QStringLiteral("session_id")) == QLatin1String("s4")
                && snap.value(QStringLiteral("state")) == QLatin1String("ended");
        });
        QVERIFY(rejected);
        const auto failure = command({{QStringLiteral("action"), QStringLiteral("status")},
                                      {QStringLiteral("session_id"), QStringLiteral("s4")}})
                                 .value(QStringLiteral("result")).toObject().value(QStringLiteral("ended")).toObject();
        QVERIFY(failure.value(QStringLiteral("message")).toString().contains(QStringLiteral("gpt-sol")));
        QVERIFY(failure.value(QStringLiteral("message")).toString().contains(QStringLiteral("models action")));
        int threadStarts = 0;
        for (const auto &request : s.sb.codexRequests()) {
            if (request.value(QStringLiteral("method")) == QLatin1String("thread/start")) {
                ++threadStarts;
                QCOMPARE(request.value(QStringLiteral("params")).toObject().value(QStringLiteral("model")).toString(),
                         codexModel);
            }
            QVERIFY(request.value(QStringLiteral("method")) != QLatin1String("turn/start"));
        }
        QCOMPARE(threadStarts, 1);

        s.result(QStringLiteral("config/write"), {{QStringLiteral("session_naming"), false}});
        const auto started = s.start({{QStringLiteral("directory"), otherProject}, {QStringLiteral("save"), true}});
        const auto saved = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        const QString savedId = saved.value(QStringLiteral("saved_id")).toString();
        const QString liveId = saved.value(QStringLiteral("session_id")).toString();
        QVERIFY(!savedId.isEmpty());
        const QJsonObject listSaved{{QStringLiteral("action"), QStringLiteral("list_saved")},
                                    {QStringLiteral("directory"), otherProject}};
        const auto savedEntries = command(listSaved).value(QStringLiteral("result")).toArray();
        QCOMPARE(savedEntries.size(), 1);
        QCOMPARE(savedEntries.first().toObject().value(QStringLiteral("id")).toString(), savedId);
        const auto filtered = command({{QStringLiteral("action"), QStringLiteral("list")},
                                       {QStringLiteral("directory"), otherProject}}).value(QStringLiteral("result")).toArray();
        QCOMPARE(filtered.size(), 2);
        QCOMPARE(filtered.last().toObject().value(QStringLiteral("saved_id")).toString(), savedId);
        const auto renamed = command({{QStringLiteral("action"), QStringLiteral("rename")},
                                      {QStringLiteral("session_id"), liveId},
                                      {QStringLiteral("title"), QStringLiteral("  Agent \n named ")}});
        QCOMPARE(renamed.value(QStringLiteral("result")).toObject().value(QStringLiteral("title")).toString(), QStringLiteral("Agent named"));
        QCOMPARE(command(listSaved).value(QStringLiteral("result")).toArray().first().toObject()
                     .value(QStringLiteral("title")).toString(), QStringLiteral("Agent named"));
        QVERIFY(command({{QStringLiteral("action"), QStringLiteral("rename")}, {QStringLiteral("session_id"), QStringLiteral("s3")},
                         {QStringLiteral("title"), QStringLiteral("Codex worker")}}).contains(QStringLiteral("result")));
        QCOMPARE(command(list).value(QStringLiteral("result")).toArray().at(2).toObject().value(QStringLiteral("title")).toString(),
                 QStringLiteral("Codex worker"));
        // Nothing was asked yet, so there is nothing to name it from.
        QVERIFY(command({{QStringLiteral("action"), QStringLiteral("rename")}, {QStringLiteral("session_id"), liveId}})
                    .contains(QStringLiteral("error")));

        const QJsonObject close{{QStringLiteral("action"), QStringLiteral("close")}, {QStringLiteral("session_id"), liveId}};
        const QJsonObject remove{{QStringLiteral("action"), QStringLiteral("delete")}, {QStringLiteral("id"), savedId}};
        auto confirm = [&](const QJsonObject &request, bool approve) {
            QProcess client;
            const qsizetype from = s.notes.size();
            startCommand(client, request);
            const auto note = s.waitMethod("session/confirmationRequested", 5000, from);
            if (!note)
                return QJsonObject{};
            const auto requestId = note->value(QStringLiteral("params")).toObject().value(QStringLiteral("request_id"));
            s.result(QStringLiteral("session/answerConfirmation"), {{QStringLiteral("request_id"), requestId},
                                                                   {QStringLiteral("approved"), approve}});
            if (!client.waitForFinished(5000))
                return QJsonObject{};
            return QJsonDocument::fromJson(client.readAllStandardOutput()).object().value(QStringLiteral("result")).toObject();
        };
        QCOMPARE(command(close).value(QStringLiteral("result")).toObject().value(QStringLiteral("closed")), QJsonValue(true));
        const auto closed = s.waitMethod("session/closed");
        QVERIFY(closed);
        QCOMPARE(closed->value(QStringLiteral("params")).toObject().value(QStringLiteral("session_id")).toString(), liveId);
        QCOMPARE(command(listSaved).value(QStringLiteral("result")).toArray().size(), 1);

        const QString resume = QStringLiteral("saved:") + savedId;
        const auto resumed = s.start({{QStringLiteral("directory"), otherProject}, {QStringLiteral("resume"), resume}});
        const QString resumedId = resumed.value(QStringLiteral("result")).toObject().value(QStringLiteral("session"))
                                      .toObject().value(QStringLiteral("session_id")).toString();
        QVERIFY(!resumedId.isEmpty());
        const auto result = confirm(remove, true);
        QCOMPARE(result.value(QStringLiteral("deleted")), QJsonValue(true));
        QCOMPARE(result.value(QStringLiteral("closed")).toArray(), QJsonArray{resumedId});
        QVERIFY(s.waitMethod("saved/changed"));
        QCOMPARE(command(listSaved).value(QStringLiteral("result")).toArray().size(), 0);
    }

    void workerVerify()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        s.writeFakeCodex({});
        QVERIFY(s.initialize());
        QVERIFY(s.start().contains(QStringLiteral("result")));
        QVERIFY(s.waitState("idle"));
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), QStringLiteral("s1")},
                                                {QStringLiteral("text"), QStringLiteral("delegate")}});
        QVERIFY(s.waitMethod("approval/requested")); // keeps s1's turn active
        QProcessEnvironment env = s.sb.env();
        for (const QJsonObject &line : s.sb.fakeLog()) {
            const QJsonObject runtimeEnv = line.value(QStringLiteral("env")).toObject();
            for (const QString &key : {QStringLiteral("LICODE_SESSION_SOCKET"), QStringLiteral("LICODE_SESSION_CAPABILITY")}) {
                if (runtimeEnv.contains(key))
                    env.insert(key, runtimeEnv.value(key).toString());
            }
        }
        auto command = [&](const QJsonObject &request) {
            QProcess client;
            client.setProcessEnvironment(env);
            client.start(testutil::licode(), {QStringLiteral("session"), QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact))});
            if (!client.waitForFinished(20000))
                return QJsonObject();
            return QJsonDocument::fromJson(client.readAllStandardOutput()).object();
        };
        const QString project = s.sb.root.filePath(QStringLiteral("verify-project"));
        QVERIFY(QDir().mkpath(project + QStringLiteral("/.git")));
        auto startWorker = [&](const QString &verify) {
            const auto started = command({{QStringLiteral("action"), QStringLiteral("start")},
                                          {QStringLiteral("runtime"), QStringLiteral("codex")},
                                          {QStringLiteral("model"), QStringLiteral("gpt-fake-mini")},
                                          {QStringLiteral("directory"), project},
                                          {QStringLiteral("prompt"), QStringLiteral("worker task")},
                                          {QStringLiteral("verify"), verify}});
            return started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session_id")).toString();
        };
        auto waitVerify = [&](const QString &id, const QString &want) {
            QJsonObject status;
            for (int i = 0; i < 200; ++i) {
                status = command({{QStringLiteral("action"), QStringLiteral("status")}, {QStringLiteral("session_id"), id}})
                             .value(QStringLiteral("result")).toObject();
                if (status.value(QStringLiteral("verify")).toObject().value(QStringLiteral("status")) == want
                    && status.value(QStringLiteral("state")) == QLatin1String("idle"))
                    return status;
                QTest::qWait(100);
            }
            qWarning() << status;
            return QJsonObject();
        };

        const QString passing = startWorker(QStringLiteral("test -d .git && echo all good"));
        QVERIFY(!passing.isEmpty());
        const QJsonObject passed = waitVerify(passing, QStringLiteral("passed"));
        QCOMPARE(passed.value(QStringLiteral("status")).toString(), QStringLiteral("success"));
        QCOMPARE(passed.value(QStringLiteral("verify")).toObject().value(QStringLiteral("retries")).toInt(), 0);
        QVERIFY(passed.value(QStringLiteral("verify")).toObject().value(QStringLiteral("output")).toString().contains(QStringLiteral("all good")));

        const QString failing = startWorker(QStringLiteral("echo broken build; exit 3"));
        QVERIFY(!failing.isEmpty());
        const QJsonObject failed = waitVerify(failing, QStringLiteral("failed"));
        QCOMPARE(failed.value(QStringLiteral("status")).toString(), QStringLiteral("error"));
        QCOMPARE(failed.value(QStringLiteral("error_kind")).toString(), QStringLiteral("verify_failed"));
        const QJsonObject verify = failed.value(QStringLiteral("verify")).toObject();
        QCOMPARE(verify.value(QStringLiteral("retries")).toInt(), 2);
        QCOMPARE(verify.value(QStringLiteral("exit_code")).toInt(), 3);
        QVERIFY(verify.value(QStringLiteral("output")).toString().contains(QStringLiteral("broken build")));
        // The worker got the original task plus two retry prompts with the output.
        int retryPrompts = 0;
        for (const auto &request : s.sb.codexRequests()) {
            if (request.value(QStringLiteral("method")) != QLatin1String("turn/start"))
                continue;
            const QString input = QString::fromUtf8(QJsonDocument(request.value(QStringLiteral("params")).toObject()).toJson());
            if (input.contains(QStringLiteral("VERIFY failed (exit code 3)")) && input.contains(QStringLiteral("broken build")))
                ++retryPrompts;
        }
        QCOMPARE(retryPrompts, 2);
    }

    void turnApprovalModelAndMode()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        QVERIFY(s.initialize());
        const QJsonObject started = s.start({{QStringLiteral("model"), QStringLiteral("haiku")}});
        const QJsonObject session = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        const QString sid = session.value(QStringLiteral("session_id")).toString();
        QCOMPARE(sid, QStringLiteral("s1"));
        const auto idle = s.waitState("idle");
        QVERIFY(idle);
        const QJsonObject snap = idle->value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject();
        QCOMPARE(snap.value(QStringLiteral("models")).toArray().size(), 3);
        QVERIFY(snap.value(QStringLiteral("models_reported")).toBool());
        const QJsonArray commands = snap.value(QStringLiteral("commands")).toArray();
        QCOMPARE(commands.size(), 1);
        QCOMPARE(commands.first().toObject().value(QStringLiteral("name")).toString(), QStringLiteral("review"));
        QCOMPARE(commands.first().toObject().value(QStringLiteral("argument_hint")).toString(), QStringLiteral("[path]"));

        const QJsonObject sidParam{{QStringLiteral("session_id"), sid}};
        auto with = [&sidParam](QJsonObject o) {
            o.insert(QStringLiteral("session_id"), sidParam.value(QStringLiteral("session_id")));
            return o;
        };
        QCOMPARE(s.result(QStringLiteral("turn/start"), with({{QStringLiteral("text"), QStringLiteral("edit hello.txt")}}))
                     .value(QStringLiteral("turn")).toInt(), 1);
        QJsonObject r = s.call(QStringLiteral("turn/start"), with({{QStringLiteral("text"), QStringLiteral("again")}}));
        QCOMPARE(errorCode(r), -32003);
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("not_idle"));
        r = s.call(QStringLiteral("session/editPrompt"), with({{QStringLiteral("turn"), 1}, {QStringLiteral("text"), QStringLiteral("again")}}));
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("turn_active"));
        r = s.call(QStringLiteral("session/setModel"), with({{QStringLiteral("model"), QStringLiteral("sonnet")}}));
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("model_unavailable"));

        const auto requested = s.waitMethod("approval/requested");
        QVERIFY(requested);
        const QJsonObject approval = requested->value(QStringLiteral("params")).toObject().value(QStringLiteral("approval")).toObject();
        QCOMPARE(approval.value(QStringLiteral("tool")).toString(), QStringLiteral("Edit"));
        const QJsonArray options = approval.value(QStringLiteral("options")).toArray();
        QCOMPARE(options.size(), 3);
        QCOMPARE(options.at(0).toObject().value(QStringLiteral("decision")).toString(), QStringLiteral("allow"));
        QCOMPARE(options.at(1).toObject().value(QStringLiteral("decision")).toString(), QStringLiteral("deny"));
        QCOMPARE(options.at(2).toObject().value(QStringLiteral("mode")).toString(), QStringLiteral("accept-edits"));
        QVERIFY(approval.value(QStringLiteral("other_suggestions")).toArray().first().toString().contains(QStringLiteral("localSettings")));
        const QString requestId = approval.value(QStringLiteral("request_id")).toString();

        // Only an offered answer is accepted.
        r = s.call(QStringLiteral("approval/answer"), with({{QStringLiteral("request_id"), requestId},
                                                            {QStringLiteral("decision"), QStringLiteral("allow_and_switch_mode")},
                                                            {QStringLiteral("mode"), QStringLiteral("bypass")}}));
        QCOMPARE(errorCode(r), -32602);
        r = s.call(QStringLiteral("approval/answer"), with({{QStringLiteral("request_id"), requestId},
                                                            {QStringLiteral("decision"), QStringLiteral("maybe")}}));
        QCOMPARE(errorCode(r), -32602);
        QCOMPARE(s.result(QStringLiteral("approval/answer"), with({{QStringLiteral("request_id"), requestId},
                                                                   {QStringLiteral("decision"), QStringLiteral("allow")}}))
                     .value(QStringLiteral("decision")).toString(),
                 QStringLiteral("allow"));
        // A second (late) answer is never sent.
        r = s.call(QStringLiteral("approval/answer"), with({{QStringLiteral("request_id"), requestId},
                                                            {QStringLiteral("decision"), QStringLiteral("deny")}}));
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("approval_closed"));

        const auto finished = s.waitMethod("turn/finished");
        QVERIFY(finished);
        QCOMPARE(finished->value(QStringLiteral("params")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("success"));
        QVERIFY(s.waitState("idle"));

        // Every event: the stream-json schema plus the session ID, in order.
        const QList<QJsonObject> events = s.events();
        QVERIFY(events.size() > 5);
        qint64 last = 0;
        QStringList types;
        for (const QJsonObject &e : events) {
            QCOMPARE(e.value(QStringLiteral("schema")).toInt(), 1);
            QCOMPARE(e.value(QStringLiteral("session_id")).toString(), sid);
            QVERIFY(e.value(QStringLiteral("seq")).toInteger() > last);
            last = e.value(QStringLiteral("seq")).toInteger();
            types << e.value(QStringLiteral("type")).toString();
        }
        for (const char *t : {"session_started", "turn_started", "text_delta", "tool_call", "approval_requested",
                              "approval_allowed", "tool_result", "usage", "turn_completed"})
            QVERIFY2(types.contains(QLatin1StringView(t)), t);
        QVERIFY(!types.contains(QStringLiteral("raw")));
        const QJsonArray replay = s.result(QStringLiteral("session/events"), sidParam).value(QStringLiteral("events")).toArray();
        QCOMPARE(replay.size(), events.size());

        // Second turn, then model and mode changes between turns.
        s.result(QStringLiteral("turn/start"), with({{QStringLiteral("text"), QStringLiteral("second")}}));
        QVERIFY(s.waitNote([](const QJsonObject &n) {
            return n.value(QStringLiteral("method")).toString() == QLatin1String("turn/finished");
        }, 15000, s.notes.indexOf(*finished) + 1));
        QVERIFY(QTest::qWaitFor([&] { s.pump(); return s.result(QStringLiteral("session/list")).value(QStringLiteral("sessions")).toArray().first().toObject().value(QStringLiteral("state")).toString() == QLatin1String("idle"); }, 10000));

        QCOMPARE(errorCode(s.call(QStringLiteral("session/setModel"), with({{QStringLiteral("model"), QStringLiteral("--settings=/tmp/x")}}))), -32602);
        r = s.call(QStringLiteral("session/setModel"), with({{QStringLiteral("model"), QStringLiteral("claude-opus-9")}}));
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("model_unavailable"));
        const qsizetype before = s.notes.size();
        s.result(QStringLiteral("session/setModel"), with({{QStringLiteral("model"), QStringLiteral("sonnet")}}));
        QVERIFY(s.waitNote([](const QJsonObject &n) {
            return n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject().value(QStringLiteral("model")).toString()
                == QLatin1String("claude-sonnet-5-5");
        }, 10000, before));

        r = s.call(QStringLiteral("session/setMode"), with({{QStringLiteral("mode"), QStringLiteral("bypass")}}));
        QCOMPARE(errorData(r).value(QStringLiteral("exit_code")).toInt(), 3); // needs the opt-in
        s.result(QStringLiteral("session/setMode"), with({{QStringLiteral("mode"), QStringLiteral("accept-edits")}}));
        QVERIFY(s.waitNote([](const QJsonObject &n) {
            const QJsonObject e = n.value(QStringLiteral("params")).toObject();
            return e.value(QStringLiteral("type")).toString() == QLatin1String("mode_changed")
                && e.value(QStringLiteral("mode")).toString() == QLatin1String("accept-edits");
        }));
        QVERIFY(!s.waitMethod("session/ended", 200));
    }

    void switchToAutoBetweenTurns()
    {
        Server s(fixture(synthetic("synthetic-auto-between-turns.jsonl")));
        QVERIFY(s.initialize());
        const QString sid = s.start().value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        QVERIFY(s.waitState("idle"));
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), QStringLiteral("go")}});
        const auto requested = s.waitMethod("approval/requested");
        QVERIFY(requested);
        const QJsonObject modeParams{{QStringLiteral("session_id"), sid}, {QStringLiteral("mode"), QStringLiteral("auto")}};
        QCOMPARE(errorData(s.call(QStringLiteral("session/setMode"), modeParams)).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("mode_change_refused"));
        const QString requestId = requested->value(QStringLiteral("params")).toObject().value(QStringLiteral("approval")).toObject()
                                      .value(QStringLiteral("request_id")).toString();
        s.result(QStringLiteral("approval/answer"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("request_id"), requestId},
                                                     {QStringLiteral("decision"), QStringLiteral("allow")}});
        const auto finished = s.waitMethod("turn/finished");
        QVERIFY(finished);
        QCOMPARE(finished->value(QStringLiteral("params")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("success"));
        QCOMPARE(s.result(QStringLiteral("session/setMode"), modeParams).value(QStringLiteral("applies")).toString(), QStringLiteral("now"));
        QVERIFY(s.waitNote([](const QJsonObject &n) {
            const QJsonObject session = n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject();
            return session.value(QStringLiteral("mode")).toString() == QLatin1String("auto")
                && session.value(QStringLiteral("state")).toString() == QLatin1String("idle");
        }));
        const auto startMode = [&s](QJsonObject options = {}) {
            const QJsonObject response = s.start(options);
            if (!response.contains(QStringLiteral("result")))
                qWarning().noquote() << QJsonDocument(response).toJson();
            return response.value(QStringLiteral("result")).toObject()
                .value(QStringLiteral("session")).toObject().value(QStringLiteral("mode")).toString();
        };
        QCOMPARE(startMode(), QStringLiteral("auto"));
        const QString other = s.sb.root.filePath(QStringLiteral("new-folder"));
        QVERIFY(QDir().mkpath(other + QStringLiteral("/.git")));
        QCOMPARE(startMode({{QStringLiteral("directory"), other}}), QStringLiteral("manual"));
        QCOMPARE(startMode({{QStringLiteral("directory"), other}, {QStringLiteral("parent_session_id"), sid}}),
                 QStringLiteral("auto"));
        QCOMPARE(startMode({{QStringLiteral("mode"), QStringLiteral("manual")}}), QStringLiteral("manual"));
    }

    void interruptCancelsOpenApproval()
    {
        Server s(fixture(recorded("e05-interrupt-approval.jsonl")));
        QVERIFY(s.initialize());
        const QString sid = s.start().value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        QVERIFY(s.waitState("idle"));
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), QStringLiteral("go")}});
        const auto requested = s.waitMethod("approval/requested");
        QVERIFY(requested);
        const QString requestId = requested->value(QStringLiteral("params")).toObject().value(QStringLiteral("approval")).toObject()
                                      .value(QStringLiteral("request_id")).toString();
        s.result(QStringLiteral("turn/interrupt"), {{QStringLiteral("session_id"), sid}});
        const auto closed = s.waitMethod("approval/closed");
        QVERIFY(closed);
        QCOMPARE(closed->value(QStringLiteral("params")).toObject().value(QStringLiteral("reason")).toString(), QStringLiteral("interrupted"));
        const auto finished = s.waitMethod("turn/finished");
        QVERIFY(finished);
        QCOMPARE(finished->value(QStringLiteral("params")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("interrupted"));
        const QJsonObject r = s.call(QStringLiteral("approval/answer"), {{QStringLiteral("session_id"), sid},
                                                                       {QStringLiteral("request_id"), requestId},
                                                                       {QStringLiteral("decision"), QStringLiteral("allow")}});
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("approval_closed"));
        QCOMPARE(errorData(s.call(QStringLiteral("turn/interrupt"), {{QStringLiteral("session_id"), sid}})).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("no_turn"));
    }

    // A session that ends reports the exit code the terminal would leave with.
    void endedSessionsReportExitCodes_data()
    {
        QTest::addColumn<QString>("fixture");
        QTest::addColumn<bool>("prompt");
        QTest::addColumn<int>("code");
        QTest::addColumn<bool>("startup");
        QTest::newRow("handshake-rejected") << synthetic("synthetic-init-error.jsonl") << false << 5 << true;
        QTest::newRow("result-before-prompt") << synthetic("synthetic-result-before-prompt.jsonl") << false << 5 << true;
        QTest::newRow("mode-drift") << synthetic("synthetic-interactive-mode-drift.jsonl") << true << 6 << false;
        QTest::newRow("malformed-result") << synthetic("synthetic-interactive-malformed.jsonl") << true << 1 << false;
    }

    void endedSessionsReportExitCodes()
    {
        QFETCH(QString, fixture);
        QFETCH(bool, prompt);
        QFETCH(int, code);
        QFETCH(bool, startup);
        Server s(::fixture(fixture));
        QVERIFY(s.initialize());
        const QString sid = s.start().value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        if (prompt) {
            QVERIFY(s.waitState("idle"));
            s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), QStringLiteral("x")}});
        }
        const auto ended = s.waitMethod("session/ended");
        QVERIFY(ended);
        const QJsonObject p = ended->value(QStringLiteral("params")).toObject();
        QCOMPARE(p.value(QStringLiteral("exit_code")).toInt(), code);
        QCOMPARE(p.value(QStringLiteral("during_startup")).toBool(), startup);
        // A turn cannot start on a stopped runtime; clearing starts a new one.
        QCOMPARE(errorData(s.call(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), QStringLiteral("x")}}))
                     .value(QStringLiteral("kind")).toString(),
                 QStringLiteral("session_ended"));
    }

    void diffViews()
    {
        const QString git = gitDir();
        if (git.isEmpty() || git == QLatin1String("."))
            QSKIP("git is not installed");
        Server s(fixture(synthetic("synthetic-interactive.jsonl")), {{QStringLiteral("PATH"), git}});
        // A real repository with committed, staged, unstaged and untracked work.
        QDir(s.sb.project + QStringLiteral("/.git")).removeRecursively();
        auto runGit = [&](const QStringList &args) {
            QProcess g;
            QProcessEnvironment e;
            e.insert(QStringLiteral("HOME"), s.sb.home);
            e.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
            g.setProcessEnvironment(e);
            g.setWorkingDirectory(s.sb.project);
            g.start(git + QStringLiteral("/git"), args);
            g.waitForFinished(20000);
        };
        auto write = [&](const QString &name, const QByteArray &data) {
            QFile f(s.sb.project + QLatin1Char('/') + name);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            f.write(data);
        };
        runGit({QStringLiteral("init"), QStringLiteral("-q")});
        runGit({QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("t@example.invalid")});
        runGit({QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("T")});
        write(QStringLiteral("a.txt"), "one\ntwo\n");
        runGit({QStringLiteral("add"), QStringLiteral("a.txt")});
        runGit({QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"), QStringLiteral("init")});
        write(QStringLiteral("a.txt"), "one\ntwo\nthree\n");
        write(QStringLiteral("untracked.txt"), "new\n");
        QVERIFY(s.initialize());
        const QString sid = s.start().value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        QVERIFY(!sid.isEmpty());
        QJsonObject view = s.result(QStringLiteral("diff/get"), {{QStringLiteral("session_id"), sid}});
        QCOMPARE(view.value(QStringLiteral("name")).toString(), QStringLiteral("Session"));
        QCOMPARE(view.value(QStringLiteral("files")).toArray().size(), 0); // pre-existing work is not in it
        view = s.result(QStringLiteral("diff/get"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("view"), QStringLiteral("working_tree")}});
        QVERIFY(view.value(QStringLiteral("available")).toBool());
        QCOMPARE(view.value(QStringLiteral("files")).toArray().size(), 2);
        QCOMPARE(view.value(QStringLiteral("added")).toInt(), 2);

        write(QStringLiteral("a.txt"), "one\nTWO\nthree\n"); // an edit after the start
        view = s.result(QStringLiteral("diff/get"), {{QStringLiteral("session_id"), sid}});
        const QJsonArray files = view.value(QStringLiteral("files")).toArray();
        QCOMPARE(files.size(), 1);
        const QJsonObject f = files.first().toObject();
        QCOMPARE(f.value(QStringLiteral("path")).toString(), QStringLiteral("a.txt"));
        QCOMPARE(f.value(QStringLiteral("added")).toInt(), 1);
        QCOMPARE(f.value(QStringLiteral("removed")).toInt(), 1);
        QVERIFY(!f.value(QStringLiteral("hunks")).toArray().isEmpty());
        QCOMPARE(errorCode(s.call(QStringLiteral("diff/get"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("view"), QStringLiteral("x")}})),
                 -32602);
    }

    void settingsAndRuntimeCheck()
    {
        Server s;
        QVERIFY(s.initialize());
        QJsonObject c = s.result(QStringLiteral("config/read"));
        QCOMPARE(c.value(QStringLiteral("allow_bypass_permissions")).toBool(), false);
        QCOMPARE(c.value(QStringLiteral("claude_path")).toString(), fakeClaude());

        const QJsonObject check = s.result(QStringLiteral("runtime/check"));
        QVERIFY(check.value(QStringLiteral("found")).toBool());
        QCOMPARE(check.value(QStringLiteral("source")).toString(), QStringLiteral("override"));
        QCOMPARE(check.value(QStringLiteral("version")).toString(), QStringLiteral("2.1.346"));
        QVERIFY(check.value(QStringLiteral("tested")).toBool());
        QVERIFY(check.value(QStringLiteral("auth")).toObject().contains(QStringLiteral("logged_in")));
        QVERIFY(!QJsonDocument(check).toJson().contains("person@example.invalid")); // account details never read
        const QJsonObject missing = s.result(QStringLiteral("runtime/check"), {{QStringLiteral("claude_path"), QStringLiteral("/no/such/claude")}});
        QVERIFY(!missing.value(QStringLiteral("found")).toBool());
        QVERIFY(!missing.value(QStringLiteral("override_error")).toString().isEmpty());

        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("claude_path"), QStringLiteral("relative/claude")}})), -32602);
        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("diff_max_file_bytes"), QStringLiteral("big")}})), -32602);
        c = s.result(QStringLiteral("config/write"), {{QStringLiteral("allow_bypass_permissions"), true},
                                                     {QStringLiteral("diff_max_file_bytes"), 2 * 1024 * 1024}});
        QVERIFY(c.value(QStringLiteral("allow_bypass_permissions")).toBool());
        QCOMPARE(c.value(QStringLiteral("diff_max_file_bytes")).toInteger(), 2 * 1024 * 1024);
        QCOMPARE(c.value(QStringLiteral("claude_path")).toString(), fakeClaude()); // kept
        struct stat st = {};
        QCOMPARE(::stat(QFile::encodeName(s.sb.config + QStringLiteral("/licode/settings.json")).constData(), &st), 0);
        QCOMPARE(st.st_mode & 0777, mode_t(0600));
        QCOMPARE(::stat(QFile::encodeName(s.sb.config + QStringLiteral("/licode")).constData(), &st), 0);
        QCOMPARE(st.st_mode & 0777, mode_t(0700));

        // Local model params: replaced as a whole map, validated, empty entries dropped.
        QVERIFY(c.value(QStringLiteral("local_model_params")).toObject().isEmpty());
        const QJsonObject gemma{{QStringLiteral("num_ctx"), 32768}, {QStringLiteral("think"), false}};
        c = s.result(QStringLiteral("config/write"), {{QStringLiteral("local_model_params"), QJsonObject{
            {QStringLiteral("*"), QJsonObject{{QStringLiteral("temperature"), 0.65}}},
            {QStringLiteral("gemma4:12b"), gemma},
            {QStringLiteral("unset"), QJsonObject{}}}}});
        const QJsonObject mp = c.value(QStringLiteral("local_model_params")).toObject();
        QCOMPARE(mp.keys(), (QStringList{QStringLiteral("*"), QStringLiteral("gemma4:12b")}));
        QCOMPARE(mp.value(QStringLiteral("gemma4:12b")).toObject(), gemma);
        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("local_model_params"), QJsonObject{
            {QStringLiteral("x"), QJsonObject{{QStringLiteral("temperature"), 9}}}}}})), -32602);
        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("local_model_params"), 1}})), -32602);
        c = s.result(QStringLiteral("config/read"));
        QCOMPARE(c.value(QStringLiteral("local_model_params")).toObject().size(), 2); // a refused write changes nothing
        c = s.result(QStringLiteral("config/write"), {{QStringLiteral("local_model_params"), QJsonObject{}}});
        QVERIFY(c.value(QStringLiteral("local_model_params")).toObject().isEmpty());

        // The desktop app's appearance: system by default, light or dark.
        QCOMPARE(c.value(QStringLiteral("appearance")).toString(), QStringLiteral("system"));
        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("appearance"), QStringLiteral("sepia")}})), -32602);
        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("appearance"), 1}})), -32602);
        c = s.result(QStringLiteral("config/write"), {{QStringLiteral("appearance"), QStringLiteral("dark")}});
        QCOMPARE(c.value(QStringLiteral("appearance")).toString(), QStringLiteral("dark"));
        QVERIFY(c.value(QStringLiteral("allow_bypass_permissions")).toBool()); // kept
        QFile file(s.sb.config + QStringLiteral("/licode/settings.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("desktopAppearance")).toString(), QStringLiteral("dark"));
        file.close();
        c = s.result(QStringLiteral("config/write"), {{QStringLiteral("appearance"), QStringLiteral("system")}});
        QCOMPARE(c.value(QStringLiteral("appearance")).toString(), QStringLiteral("system"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(!QJsonDocument::fromJson(file.readAll()).object().contains(QStringLiteral("desktopAppearance"))); // the default is not written
        file.close();

        // Profile display name: persisted in settings.json, trimmed, capped.
        QCOMPARE(c.value(QStringLiteral("user_name")).toString(), QString());
        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("user_name"), 42}})), -32602);
        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("user_name"), QString(65, QLatin1Char('a'))}})), -32602);
        c = s.result(QStringLiteral("config/write"), {{QStringLiteral("user_name"), QStringLiteral("  Mara  ")}});
        QCOMPARE(c.value(QStringLiteral("user_name")).toString(), QStringLiteral("Mara"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("userName")).toString(), QStringLiteral("Mara"));
        file.close();
        c = s.result(QStringLiteral("config/write"), {{QStringLiteral("user_name"), QString()}});
        QCOMPARE(c.value(QStringLiteral("user_name")).toString(), QString());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(!QJsonDocument::fromJson(file.readAll()).object().contains(QStringLiteral("userName")));
    }

    void settingsBadAppearance()
    {
        // An unknown value in settings.json is a warning: the app follows the system.
        Server s;
        QDir().mkpath(s.sb.config + QStringLiteral("/licode"));
        QFile file(s.sb.config + QStringLiteral("/licode/settings.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({"desktopAppearance": "sepia"})");
        file.close();
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        QVERIFY(s.initialize());
        const QJsonObject c = s.result(QStringLiteral("config/read"));
        QCOMPARE(c.value(QStringLiteral("appearance")).toString(), QStringLiteral("system"));
    }

    void systemPrompts_data()
    {
        QTest::addColumn<bool>("shared");
        QTest::addColumn<QString>("claudeExpected");
        QTest::addColumn<QString>("codexExpected");
        QTest::newRow("shared") << true << QStringLiteral("Shared\nInstructions") << QStringLiteral("Shared\nInstructions");
        QTest::newRow("separate") << false << QStringLiteral("Claude instructions") << QStringLiteral("Codex instructions");
    }

    void systemPrompts()
    {
        QFETCH(bool, shared);
        QFETCH(QString, claudeExpected);
        QFETCH(QString, codexExpected);
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        s.writeFakeCodex({});
        QVERIFY(s.initialize());
        const QJsonObject defaults = s.result(QStringLiteral("config/read"));
        QVERIFY(defaults.value(QStringLiteral("share_system_prompt")).toBool());
        QVERIFY(defaults.value(QStringLiteral("shared_system_prompt")).toString().isEmpty());

        const QJsonObject prompts{{QStringLiteral("share_system_prompt"), shared},
                                  {QStringLiteral("shared_system_prompt"), QStringLiteral("Shared\nInstructions")},
                                  {QStringLiteral("claude_system_prompt"), QStringLiteral("Claude instructions")},
                                  {QStringLiteral("codex_system_prompt"), QStringLiteral("Codex instructions")}};
        QVERIFY(!s.result(QStringLiteral("config/write"), prompts).isEmpty());
        const QJsonObject saved = s.result(QStringLiteral("config/write"), {{QStringLiteral("appearance"), QStringLiteral("dark")}});
        for (auto it = prompts.begin(); it != prompts.end(); ++it)
            QCOMPARE(saved.value(it.key()), it.value());
        QCOMPARE(errorCode(s.call(QStringLiteral("config/write"), {{QStringLiteral("claude_system_prompt"), true}})), -32602);

        QVERIFY(s.start({{QStringLiteral("runtime"), QStringLiteral("claude")}}).contains(QStringLiteral("result")));
        QVERIFY(s.waitState("idle"));
        QJsonObject init;
        for (const QJsonObject &line : s.sb.fakeLog()) {
            const QJsonObject m = QJsonDocument::fromJson(line.value(QStringLiteral("stdin")).toString().toUtf8()).object();
            const QJsonObject request = m.value(QStringLiteral("request")).toObject();
            if (request.value(QStringLiteral("subtype")).toString() == QLatin1String("initialize"))
                init = request;
        }
        QVERIFY(init.value(QStringLiteral("appendSystemPrompt")).toString().startsWith(claudeExpected + QStringLiteral("\n\nLicode sessions:")));

        s.notes.clear();
        QVERIFY(s.start({{QStringLiteral("runtime"), QStringLiteral("codex")}}).contains(QStringLiteral("result")));
        QVERIFY(s.waitState("idle"));
        QJsonObject thread;
        for (const QJsonObject &r : s.sb.codexRequests()) {
            if (r.value(QStringLiteral("method")).toString() == QLatin1String("thread/start"))
                thread = r.value(QStringLiteral("params")).toObject();
        }
        QVERIFY(thread.value(QStringLiteral("developerInstructions")).toString().startsWith(codexExpected + QStringLiteral("\n\nLicode sessions:")));
        QVERIFY(!thread.contains(QStringLiteral("baseInstructions")));
    }

    void settingsWithoutBackend()
    {
        // Provider settings open when Claude Code cannot be used (here: the
        // configured path is missing, so no other location is searched).
        Server s({}, {}, false);
        s.sb.setClaudePath(s.sb.root.filePath(QStringLiteral("no-such-claude")));
        QVERIFY(s.initialize());
        QVERIFY(s.call(QStringLiteral("config/read")).contains(QStringLiteral("result")));
        const QJsonObject check = s.result(QStringLiteral("runtime/check"));
        QVERIFY(!check.value(QStringLiteral("found")).toBool());
        QCOMPARE(errorData(s.start()).value(QStringLiteral("exit_code")).toInt(), 5);
    }

    void scratchChat()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        QVERIFY(s.initialize());
        const QJsonObject session = s.start({{QStringLiteral("scratch"), true}}).value(QStringLiteral("result")).toObject()
                                        .value(QStringLiteral("session")).toObject();
        const QString dir = session.value(QStringLiteral("project")).toObject().value(QStringLiteral("launch_dir")).toString();
        QVERIFY(session.value(QStringLiteral("scratch")).toBool());
        QVERIFY(QFileInfo(dir).isDir());
        struct stat st = {};
        QCOMPARE(::stat(QFile::encodeName(dir).constData(), &st), 0);
        QCOMPARE(st.st_mode & 0777, mode_t(0700));
        QVERIFY(s.waitState("idle"));
        s.result(QStringLiteral("session/close"), {{QStringLiteral("session_id"), session.value(QStringLiteral("session_id"))}});
        QVERIFY(QTest::qWaitFor([&] { return !QFileInfo::exists(dir); }, 5000));
        QCOMPARE(errorCode(s.start({{QStringLiteral("scratch"), true}, {QStringLiteral("directory"), s.sb.project}})), -32602);
    }

    void rawEventsOnlyInDeveloperMode()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl"), {{QStringLiteral("FAKE_CLAUDE_MODE"), QStringLiteral("noise")}}));
        QVERIFY(s.initialize(false));
        const QString sid = s.start().value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        QVERIFY(s.waitState("idle"));
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), QStringLiteral("x")}});
        QVERIFY(s.waitMethod("approval/requested"));
        for (const QJsonObject &e : s.events())
            QVERIFY(e.value(QStringLiteral("type")).toString() != QLatin1String("raw"));
        auto rawCount = [&] {
            int n = 0;
            for (const QJsonValue &v : s.result(QStringLiteral("session/events"), {{QStringLiteral("session_id"), sid}})
                                           .value(QStringLiteral("events")).toArray())
                n += v.toObject().value(QStringLiteral("type")).toString() == QLatin1String("raw");
            return n;
        };
        QCOMPARE(rawCount(), 0);
        s.result(QStringLiteral("developer/setEnabled"), {{QStringLiteral("enabled"), true}});
        QVERIFY(rawCount() > 0);
    }

    void eventsAreRedacted()
    {
        Server s(fixture(synthetic("synthetic-secrets.jsonl")));
        QVERIFY(s.initialize(true));
        const QString sid = s.start().value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        QVERIFY(s.waitState("idle"));
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), QStringLiteral("x")}});
        const auto requested = s.waitMethod("approval/requested");
        QVERIFY(requested);
        s.result(QStringLiteral("approval/answer"),
                 {{QStringLiteral("session_id"), sid},
                  {QStringLiteral("request_id"), requested->value(QStringLiteral("params")).toObject().value(QStringLiteral("approval")).toObject()
                                                     .value(QStringLiteral("request_id"))},
                  {QStringLiteral("decision"), QStringLiteral("deny")}});
        QVERIFY(s.waitMethod("turn/finished"));
        s.result(QStringLiteral("session/events"), {{QStringLiteral("session_id"), sid}});
        QVERIFY(!s.allOutput.contains("SYNTHETICSECRET"));
        QVERIFY(!s.allOutput.contains("PRIVATE-REASONING"));
        QVERIFY(!s.allOutput.contains("hunter2"));
        QVERIFY(!s.allOutput.contains("synthAbcdef"));
    }

    // The server and its runtimes stop with the client: stdin closed,
    // `shutdown`, SIGTERM, or the server itself killed.
    void stopsWithClient_data()
    {
        QTest::addColumn<QString>("how");
        QTest::newRow("stdin-closed") << "close";
        QTest::newRow("shutdown") << "shutdown";
        QTest::newRow("sigterm") << "sigterm";
        QTest::newRow("server-killed") << "kill";
    }

    void stopsWithClient()
    {
        QFETCH(QString, how);
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        QVERIFY(s.initialize());
        QVERIFY(s.start().contains(QStringLiteral("result")));
        QVERIFY(s.waitState("idle"));
        QVERIFY(QTest::qWaitFor([&] { return !processesIn(s.sb.project).isEmpty(); }, 5000));

        if (how == QLatin1String("close"))
            s.p.closeWriteChannel();
        else if (how == QLatin1String("shutdown"))
            s.call(QStringLiteral("shutdown"));
        else if (how == QLatin1String("sigterm"))
            ::kill(pid_t(s.p.processId()), SIGTERM);
        else
            ::kill(pid_t(s.p.processId()), SIGKILL);
        QVERIFY(s.waitExit(8000));
        if (how != QLatin1String("kill")) {
            QCOMPARE(s.p.exitStatus(), QProcess::NormalExit);
            QCOMPARE(s.p.exitCode(), 0);
        }
        QVERIFY2(QTest::qWaitFor([&] { return processesIn(s.sb.project).isEmpty(); }, 8000),
                 qPrintable(QStringLiteral("runtime still running: %1").arg(processesIn(s.sb.project).value(0))));
    }

    // An Electron crash: the server's parent dies abruptly while the
    // server's stdin stays open. PR_SET_PDEATHSIG stops the server, and the
    // server stops its runtime.
    void stopsWhenParentDies()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        s.p.closeWriteChannel();
        QVERIFY(s.waitExit(5000));
        const QString fifo = s.sb.root.filePath(QStringLiteral("stdin.fifo"));
        QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
        // Held open read-write here, so the server never sees end of input.
        const int keep = ::open(QFile::encodeName(fifo).constData(), O_RDWR);
        QVERIFY(keep >= 0);
        auto request = [](int id, const char *method, const QJsonObject &params) {
            return QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                             {QStringLiteral("id"), id},
                                             {QStringLiteral("method"), QLatin1StringView(method)},
                                             {QStringLiteral("params"), params}})
                       .toJson(QJsonDocument::Compact)
                + '\n';
        };
        const QByteArray requests = request(1, "initialize", {{QStringLiteral("protocol_version"), 1}})
            + request(2, "session/start", {{QStringLiteral("directory"), s.sb.project}});
        QCOMPARE(::write(keep, requests.constData(), size_t(requests.size())), ssize_t(requests.size()));

        QProcess parent;
        QProcessEnvironment e = s.sb.env();
        parent.setProcessEnvironment(e);
        parent.setProgram(QStringLiteral("/bin/sh"));
        parent.setArguments({QStringLiteral("-c"), QStringLiteral("\"$0\" app-server <\"$1\" >/dev/null & echo $!; wait"),
                             testutil::licode(), fifo});
        parent.start();
        QVERIFY(parent.waitForReadyRead(5000));
        const pid_t server = pid_t(parent.readLine().trimmed().toInt());
        QVERIFY(server > 0);
        QVERIFY(QTest::qWaitFor([&] { return !processesIn(s.sb.project).isEmpty(); }, 10000));

        ::kill(pid_t(parent.processId()), SIGKILL);
        parent.waitForFinished(5000);
        QVERIFY2(QTest::qWaitFor([&] { return ::kill(server, 0) != 0; }, 8000), "app-server outlived its parent");
        QVERIFY2(QTest::qWaitFor([&] { return processesIn(s.sb.project).isEmpty(); }, 8000), "runtime outlived the app-server");
        ::close(keep);
    }

    // `/btw`: a side question during a turn goes to Claude as a
    // side_question control request with the client's history, the answer
    // comes back as session/sideAnswer, and neither joins the conversation.
    void sideQuestion()
    {
        Server s(fixture(synthetic("synthetic-side-question.jsonl")));
        QVERIFY(s.initialize());
        const QString sid = s.start().value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        QVERIFY(s.waitState("idle"));
        auto ask = [&](const QJsonValue &text, const QJsonValue &history = QJsonValue::Undefined) {
            QJsonObject p{{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), text}};
            if (!history.isUndefined())
                p.insert(QStringLiteral("history"), history);
            return s.call(QStringLiteral("session/sideQuestion"), p);
        };
        QCOMPARE(errorCode(ask(QStringLiteral("  "))), -32602);
        QCOMPARE(errorCode(ask(QStringLiteral("q"), QJsonArray{QStringLiteral("not an entry")})), -32602);
        QCOMPARE(errorCode(ask(QStringLiteral("q"), QJsonArray{QJsonObject{{QStringLiteral("question"), QStringLiteral("q")}}})), -32602);
        QCOMPARE(errorCode(s.call(QStringLiteral("session/sideQuestion"), {{QStringLiteral("session_id"), QStringLiteral("nope")},
                                                                         {QStringLiteral("text"), QStringLiteral("q")}})), -32004);

        QVERIFY(s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), QStringLiteral("prompt")}})
                    .contains(QStringLiteral("turn")));
        QVERIFY(s.waitState("busy"));
        const QJsonArray history{QJsonObject{{QStringLiteral("question"), QStringLiteral("earlier?")},
                                             {QStringLiteral("response"), QStringLiteral("earlier answer")}}};
        const QString first = ask(QStringLiteral("What is the codeword?"), history).value(QStringLiteral("result")).toObject()
                                  .value(QStringLiteral("request_id")).toString();
        QVERIFY(!first.isEmpty());
        auto answerFor = [&](const QString &requestId) {
            return s.waitNote([&](const QJsonObject &n) {
                return n.value(QStringLiteral("method")).toString() == QLatin1String("session/sideAnswer")
                    && n.value(QStringLiteral("params")).toObject().value(QStringLiteral("request_id")).toString() == requestId;
            });
        };
        const auto answered = answerFor(first);
        QVERIFY(answered);
        const QJsonObject a = answered->value(QStringLiteral("params")).toObject();
        QCOMPARE(a.value(QStringLiteral("session_id")).toString(), sid);
        QCOMPARE(a.value(QStringLiteral("text")).toString(), QStringLiteral("The codeword is PELICAN."));
        QVERIFY(!a.contains(QStringLiteral("error")));

        // Claude refuses the second one: the reason comes back as `error`.
        const QString second = ask(QStringLiteral("And again?")).value(QStringLiteral("result")).toObject()
                                   .value(QStringLiteral("request_id")).toString();
        const auto refused = answerFor(second);
        QVERIFY(refused);
        QCOMPARE(refused->value(QStringLiteral("params")).toObject().value(QStringLiteral("error")).toString(),
                 QStringLiteral("side_question_busy"));
        QVERIFY(s.waitMethod("turn/finished"));

        // Claude got the question and the history as sent.
        QJsonObject request;
        for (const QJsonObject &l : s.sb.fakeLog()) {
            const QJsonObject m = QJsonDocument::fromJson(l.value(QStringLiteral("stdin")).toString().toUtf8()).object();
            const QJsonObject r = m.value(QStringLiteral("request")).toObject();
            if (r.value(QStringLiteral("subtype")).toString() == QLatin1String("side_question")) {
                request = r;
                break;
            }
        }
        QCOMPARE(request.value(QStringLiteral("question")).toString(), QStringLiteral("What is the codeword?"));
        QCOMPARE(request.value(QStringLiteral("history")).toArray(), history);

        // Nothing of it is in the session's events.
        const QJsonArray events = s.result(QStringLiteral("session/events"), {{QStringLiteral("session_id"), sid}})
                                      .value(QStringLiteral("events")).toArray();
        QVERIFY(!events.isEmpty());
        const QByteArray all = QJsonDocument(events).toJson(QJsonDocument::Compact);
        QVERIFY(!all.contains("PELICAN"));
        QVERIFY(!all.contains("codeword"));
    }

    // Pasted pictures and text files: checked, sent to Claude as content
    // blocks, and named (without contents) in turn_started.
    void turnAttachments()
    {
        Server s(fixture(synthetic("synthetic-attachments.jsonl")));
        QVERIFY(s.initialize());
        const QString sid = s.start().value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        QVERIFY(s.waitState("idle"));
        auto turn = [&](const QJsonValue &text, const QJsonArray &attachments) {
            QJsonObject p{{QStringLiteral("session_id"), sid}, {QStringLiteral("attachments"), attachments}};
            if (!text.isUndefined())
                p.insert(QStringLiteral("text"), text);
            return s.call(QStringLiteral("turn/start"), p);
        };
        const QByteArray png = QByteArray("\x89PNG\r\n\x1a\n", 8) + QByteArray("synthetic picture");
        const QString pngData = QString::fromLatin1(png.toBase64());
        auto image = [](const QString &mediaType, const QString &data) {
            return QJsonObject{{QStringLiteral("type"), QStringLiteral("image")}, {QStringLiteral("name"), QStringLiteral("shot.png")},
                               {QStringLiteral("media_type"), mediaType}, {QStringLiteral("data"), data}};
        };

        // Refused: an unknown type, bytes of another type, bad base64, too
        // many, a picture over 5 MiB of base64, and no text and no attachments.
        QCOMPARE(errorCode(turn(QStringLiteral("x"), {QJsonObject{{QStringLiteral("type"), QStringLiteral("pdf")}}})), -32602);
        QCOMPARE(errorCode(turn(QStringLiteral("x"), {image(QStringLiteral("image/jpeg"), pngData)})), -32602);
        QCOMPARE(errorCode(turn(QStringLiteral("x"), {image(QStringLiteral("image/png"), QStringLiteral("not base64!"))})), -32602);
        QJsonArray many;
        for (int i = 0; i < 11; ++i)
            many.append(image(QStringLiteral("image/png"), pngData));
        QCOMPARE(errorCode(turn(QStringLiteral("x"), many)), -32602);
        QCOMPARE(errorCode(turn(QStringLiteral("x"), {image(QStringLiteral("image/png"), QString(5 * 1024 * 1024 + 4, QLatin1Char('A')))})), -32602);
        QCOMPARE(errorCode(turn(QStringLiteral(" "), {})), -32602);

        // No text at all is fine with attachments.
        const QJsonArray attachments{image(QStringLiteral("image/png"), pngData),
                                     QJsonObject{{QStringLiteral("type"), QStringLiteral("text")},
                                                 {QStringLiteral("name"), QStringLiteral("no\"tes<1>.txt")},
                                                 {QStringLiteral("text"), QStringLiteral("line one\nline two")}}};
        const QJsonObject started = turn(QJsonValue(QJsonValue::Undefined), attachments);
        QCOMPARE(started.value(QStringLiteral("result")).toObject().value(QStringLiteral("turn")).toInt(), 1);
        QVERIFY(s.waitMethod("turn/finished"));

        // Claude got the picture and the file as content blocks, no empty text.
        QJsonArray content;
        for (const QJsonObject &l : s.sb.fakeLog()) {
            const QJsonObject m = QJsonDocument::fromJson(l.value(QStringLiteral("stdin")).toString().toUtf8()).object();
            if (m.value(QStringLiteral("type")).toString() == QLatin1String("user"))
                content = m.value(QStringLiteral("message")).toObject().value(QStringLiteral("content")).toArray();
        }
        QCOMPARE(content.size(), 2);
        const QJsonObject block = content.at(0).toObject();
        QCOMPARE(block.value(QStringLiteral("type")).toString(), QStringLiteral("image"));
        const QJsonObject source = block.value(QStringLiteral("source")).toObject();
        QCOMPARE(source.value(QStringLiteral("type")).toString(), QStringLiteral("base64"));
        QCOMPARE(source.value(QStringLiteral("media_type")).toString(), QStringLiteral("image/png"));
        QCOMPARE(source.value(QStringLiteral("data")).toString(), pngData);
        QCOMPARE(content.at(1).toObject().value(QStringLiteral("text")).toString(),
                 QStringLiteral("<attached_file name=\"no_tes_1_.txt\">\nline one\nline two\n</attached_file>"));

        // The event names them; their contents never reach the client.
        bool seen = false;
        for (const QJsonObject &e : s.events()) {
            if (e.value(QStringLiteral("type")).toString() != QLatin1String("turn_started"))
                continue;
            seen = true;
            const QJsonArray a = e.value(QStringLiteral("attachments")).toArray();
            QCOMPARE(a.size(), 2);
            QCOMPARE(a.at(0).toObject().value(QStringLiteral("type")).toString(), QStringLiteral("image"));
            QCOMPARE(a.at(0).toObject().value(QStringLiteral("media_type")).toString(), QStringLiteral("image/png"));
            QCOMPARE(a.at(0).toObject().value(QStringLiteral("bytes")).toInt(), int(png.size()));
            QCOMPARE(a.at(1).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("no_tes_1_.txt"));
            QCOMPARE(a.at(1).toObject().value(QStringLiteral("bytes")).toInt(), 17);
        }
        QVERIFY(seen);
        QVERIFY(!s.allOutput.contains(pngData.toLatin1()));
        QVERIFY(!s.allOutput.contains("line two"));
    }

    // ---- 0.2: Codex and imported sessions -----------------------------------

    void unverifiedCodexPatchAndCompact()
    {
        Server s;
        s.writeFakeCodex({{QStringLiteral("FAKE_CODEX_VERSION"), QStringLiteral("0.178.1")},
                          {QStringLiteral("FAKE_CODEX_FIXTURE"), synthetic("synthetic-compaction-codex.jsonl")}});
        QVERIFY(s.initialize());
        const QJsonObject check = s.result(QStringLiteral("runtime/check"), {{QStringLiteral("runtime"), QStringLiteral("codex")}});
        QCOMPARE(check.value(QStringLiteral("version_status")).toString(), QStringLiteral("unverified"));
        QVERIFY(!check.value(QStringLiteral("tested")).toBool());
        QCOMPARE(check.value(QStringLiteral("models")).toArray().size(), 2);

        s.result(QStringLiteral("config/write"), {{QStringLiteral("session_naming"), false}});
        const QJsonObject started = s.start({{QStringLiteral("runtime"), QStringLiteral("codex")}, {QStringLiteral("save"), true}});
        const QJsonObject session = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        QCOMPARE(session.value(QStringLiteral("runtime")).toObject().value(QStringLiteral("version_status")).toString(),
                 QStringLiteral("unverified"));
        QVERIFY(s.waitState("idle"));
        const QJsonObject params{{QStringLiteral("session_id"), session.value(QStringLiteral("session_id"))}};
        QCOMPARE(s.result(QStringLiteral("session/compact"), params).value(QStringLiteral("turn")).toInt(), 1);
        QVERIFY(s.waitMethod("turn/finished"));
        const QJsonArray events = s.result(QStringLiteral("session/events"), params).value(QStringLiteral("events")).toArray();
        bool compacted = false;
        for (const QJsonValue &value : events) {
            const QJsonObject e = value.toObject();
            compacted |= e.value(QStringLiteral("type")).toString() == QLatin1String("compaction")
                && e.value(QStringLiteral("trigger")).toString() == QLatin1String("manual");
        }
        QVERIFY(compacted);
        auto edit = params;
        edit.insert(QStringLiteral("turn"), 1);
        edit.insert(QStringLiteral("text"), QStringLiteral("changed"));
        QCOMPARE(errorData(s.call(QStringLiteral("session/editPrompt"), edit)).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("rewind_unavailable"));
    }

    void assistantImages()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        const QString png = QStringLiteral("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+jR1cAAAAASUVORK5CYII=");
        s.writeFakeCodex({{QStringLiteral("FAKE_CODEX_IMAGE"), png}});
        QVERIFY(s.initialize());
        QCOMPARE(s.result(QStringLiteral("config/read")).value(QStringLiteral("image_provider")).toString(), QStringLiteral("gpt"));
        const QJsonObject preference{{QStringLiteral("image_provider"), QStringLiteral("gemini")},
                                     {QStringLiteral("image_provider_fallback"), true}};
        const auto configured = s.result(QStringLiteral("config/write"), preference);
        QCOMPARE(configured.value(QStringLiteral("image_provider")), preference.value(QStringLiteral("image_provider")));
        QVERIFY(configured.value(QStringLiteral("image_provider_fallback")).toBool());
        s.result(QStringLiteral("config/write"), {{QStringLiteral("session_naming"), false}});
        const QJsonObject started = s.start({{QStringLiteral("save"), true}});
        const QJsonObject snapshot = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        const QString savedId = snapshot.value(QStringLiteral("saved_id")).toString();
        QVERIFY(!savedId.isEmpty());
        QVERIFY(s.waitState("idle"));
        QProcessEnvironment env = s.sb.env();
        for (const auto &line : s.sb.fakeLog()) {
            const QJsonObject runtimeEnv = line.value(QStringLiteral("env")).toObject();
            for (const QString &key : {QStringLiteral("LICODE_SESSION_SOCKET"), QStringLiteral("LICODE_SESSION_CAPABILITY")}) {
                if (runtimeEnv.contains(key))
                    env.insert(key, runtimeEnv.value(key).toString());
            }
        }
        QVERIFY(env.contains(QStringLiteral("LICODE_SESSION_CAPABILITY")));
        auto command = [&](const QJsonObject &request) {
            QProcess client;
            client.setProcessEnvironment(env);
            client.start(testutil::licode(), {QStringLiteral("session"), QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact))});
            if (!client.waitForFinished(5000))
                return QJsonObject();
            return QJsonDocument::fromJson(client.readAllStandardOutput()).object().value(QStringLiteral("result")).toObject();
        };
        const QJsonObject turn{{QStringLiteral("session_id"), QStringLiteral("s1")}, {QStringLiteral("text"), QStringLiteral("Draw a ring")}};
        QVERIFY(!s.result(QStringLiteral("turn/start"), turn).isEmpty());
        const auto approval = s.waitMethod("approval/requested");
        QVERIFY(approval);

        const QByteArray svg = R"SVG(<svg xmlns="http://www.w3.org/2000/svg"><circle r="20"/></svg>)SVG";
        QFile file(s.sb.root.path() + QStringLiteral("/ring.svg"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(svg), svg.size());
        file.close();
        const auto published = command({{QStringLiteral("action"), QStringLiteral("publish_image")},
                                        {QStringLiteral("path"), file.fileName()}, {QStringLiteral("caption"), QStringLiteral("Ring")}});
        QCOMPARE(published.value(QStringLiteral("media_type")).toString(), QStringLiteral("image/svg+xml"));
        QVERIFY(!published.value(QStringLiteral("id")).toString().isEmpty());
        QVERIFY(!published.contains(QStringLiteral("data")));
        QVERIFY(file.remove());
        const auto job = command({{QStringLiteral("action"), QStringLiteral("generate_image")},
                                  {QStringLiteral("prompt"), QStringLiteral("One blue ring")}});
        QCOMPARE(job.value(QStringLiteral("provider")).toString(), QStringLiteral("gpt"));
        const auto nativeNote = s.waitNote([](const QJsonObject &note) {
            const auto event = note.value(QStringLiteral("params")).toObject();
            return note.value(QStringLiteral("method")) == QLatin1String("session/event")
                && event.value(QStringLiteral("type")) == QLatin1String("image")
                && event.value(QStringLiteral("media_type")) == QLatin1String("image/png");
        });
        QVERIFY2(nativeNote.has_value(), s.allOutput.constData());
        const auto generated = nativeNote->value(QStringLiteral("params")).toObject();
        QCOMPARE(generated.value(QStringLiteral("session_id")).toString(), QStringLiteral("s1"));

        const auto requestId = approval->value(QStringLiteral("params")).toObject()
                                   .value(QStringLiteral("approval")).toObject().value(QStringLiteral("request_id"));
        s.result(QStringLiteral("approval/answer"), {{QStringLiteral("session_id"), QStringLiteral("s1")},
                                                     {QStringLiteral("request_id"), requestId},
                                                     {QStringLiteral("decision"), QStringLiteral("deny")}});
        QVERIFY(s.waitMethod("turn/finished"));
        s.result(QStringLiteral("shutdown"));
        QVERIFY(s.waitExit(10000));
        s.notes.clear();
        s.p.start();
        QVERIFY(s.p.waitForStarted(10000));
        QVERIFY(s.initialize());
        const auto restored = s.result(QStringLiteral("config/read"));
        QCOMPARE(restored.value(QStringLiteral("image_provider")), preference.value(QStringLiteral("image_provider")));
        QVERIFY(restored.value(QStringLiteral("image_provider_fallback")).toBool());
        const auto history = s.result(QStringLiteral("saved/read"), {{QStringLiteral("id"), savedId}});
        QVERIFY(QJsonDocument(history).toJson().contains("Ring"));
        QVERIFY(!QJsonDocument(history).toJson().contains(png.toLatin1()));
        QVERIFY(s.start({{QStringLiteral("resume"), QString(QStringLiteral("saved:") + savedId)}}).contains(QStringLiteral("result")));

        for (const auto &image : {published, generated}) {
            const auto stored = s.result(QStringLiteral("session/readImage"),
                {{QStringLiteral("session_id"), QStringLiteral("s1")}, {QStringLiteral("id"), image.value(QStringLiteral("id"))}});
            const QString expected = image == published ? QString::fromLatin1(svg.toBase64()) : png;
            QCOMPARE(stored.value(QStringLiteral("data")).toString(), expected);
        }
        QVERIFY(!s.result(QStringLiteral("saved/delete"), {{QStringLiteral("id"), savedId}}).isEmpty());
        QVERIFY(!QFileInfo::exists(licode::SessionStore(s.sb.home + QStringLiteral("/.local/share/licode/sessions")).imageDirectory(savedId)));
    }

    void editPromptRefused()
    {
        for (bool save : {false, true}) {
            Server s;
            s.writeFakeCodex({{QStringLiteral("FAKE_CODEX_REVERT_ERROR"), QStringLiteral("1")}});
            QVERIFY(s.initialize());
            const auto start = s.start({{QStringLiteral("runtime"), QStringLiteral("codex")}, {QStringLiteral("save"), save}});
            const auto snap = start.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
            QCOMPARE(snap.value(QStringLiteral("can_rewind")).toBool(), save);
            QVERIFY(s.waitState("idle"));
            QJsonObject params{{QStringLiteral("session_id"), snap.value(QStringLiteral("session_id"))},
                               {QStringLiteral("text"), QStringLiteral("keep this")}};
            QVERIFY(!s.result(QStringLiteral("turn/start"), params).isEmpty());
            QVERIFY(s.waitMethod("turn/finished"));
            const auto before = s.result(QStringLiteral("session/events"), params);
            params.insert(QStringLiteral("text"), QStringLiteral("refused edit"));
            params.insert(QStringLiteral("turn"), 1);
            const auto failure = s.call(QStringLiteral("session/editPrompt"), params);
            QCOMPARE(errorData(failure).value(QStringLiteral("kind")).toString(),
                     save ? QStringLiteral("rewind_failed") : QStringLiteral("rewind_unavailable"));
            QCOMPARE(s.result(QStringLiteral("session/events"), params), before);
        }
    }

    void editPrompt_data() { savedSessionsRestart_data(); }

    void editPrompt()
    {
        QFETCH(QString, runtime);
        Server s(fixture(synthetic("synthetic-attachments.jsonl"), {{QStringLiteral("FAKE_CLAUDE_MODE"), QStringLiteral("rewind")}}));
        s.writeFakeCodex({});
        QVERIFY(s.initialize());
        s.result(QStringLiteral("config/write"), {{QStringLiteral("session_naming"), false}});
        const auto start = s.start({{QStringLiteral("runtime"), runtime}, {QStringLiteral("save"), true}});
        const auto snap = start.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        QVERIFY(snap.value(QStringLiteral("can_rewind")).toBool());
        QVERIFY(s.waitState("idle"));
        const QJsonObject saved{{QStringLiteral("id"), snap.value(QStringLiteral("saved_id"))}};
        QJsonObject params{{QStringLiteral("session_id"), snap.value(QStringLiteral("session_id"))}};
        for (const auto &text : {QStringLiteral("keep"), QStringLiteral("discard"), QStringLiteral("later")}) {
            s.notes.clear();
            params.insert(QStringLiteral("text"), text);
            QVERIFY(!s.result(QStringLiteral("turn/start"), params).isEmpty());
            QVERIFY(s.waitMethod("turn/finished"));
        }
        s.notes.clear();
        params.insert(QStringLiteral("turn"), 2);
        params.insert(QStringLiteral("text"), QStringLiteral("replacement"));
        const auto edited = s.result(QStringLiteral("session/editPrompt"), params);
        QCOMPARE(edited.value(QStringLiteral("session")).toObject().value(QStringLiteral("turn_count")).toInt(), 2);
        QVERIFY(s.waitMethod("turn/finished"));
        const auto note = s.waitMethod("session/rewound");
        QVERIFY(note);
        QCOMPARE(note->value(QStringLiteral("params")).toObject().value(QStringLiteral("turn")).toInt(), 2);
        if (runtime == QLatin1String("claude")) {
            QStringList args;
            for (const auto &entry : s.sb.fakeLog())
                if (entry.value(QStringLiteral("argv")).toArray().contains(QStringLiteral("-p")))
                    args = entry.value(QStringLiteral("argv")).toVariant().toStringList();
            QVERIFY(args.contains(QStringLiteral("--resume")));
            QVERIFY(!args.contains(QStringLiteral("--fork-session")));
            QCOMPARE(args.value(args.indexOf(QStringLiteral("--resume-session-at")) + 1), QStringLiteral("00000000-0000-4000-8000-000000000001"));
        } else {
            QString before;
            for (const auto &request : s.sb.codexRequests())
                if (request.value(QStringLiteral("method")) == QLatin1String("thread/revert"))
                    before = request.value(QStringLiteral("params")).toObject().value(QStringLiteral("beforeTurnId")).toString();
            QCOMPARE(before, QStringLiteral("fake-turn-2"));
        }
        auto check = [](const QJsonObject &history) {
            const auto body = QJsonDocument(history.value(QStringLiteral("events")).toArray()).toJson();
            QVERIFY(body.contains("keep"));
            QVERIFY(body.contains("replacement"));
            QVERIFY(!body.contains("discard"));
            QVERIFY(!body.contains("later"));
        };
        check(s.result(QStringLiteral("session/events"), params));
        check(s.result(QStringLiteral("saved/read"), saved));
        s.result(QStringLiteral("shutdown"));
        QVERIFY(s.waitExit(10000));
        s.notes.clear();
        s.p.start();
        QVERIFY(s.p.waitForStarted());
        QVERIFY(s.initialize());
        const auto resumed = s.start({{QStringLiteral("resume"), QString(QStringLiteral("saved:") + saved.value(QStringLiteral("id")).toString())}});
        QVERIFY(s.waitState("idle"));
        params.insert(QStringLiteral("session_id"), resumed.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject().value(QStringLiteral("session_id")));
        check(s.result(QStringLiteral("session/events"), params));
        params.insert(QStringLiteral("turn"), 1);
        params.insert(QStringLiteral("text"), QStringLiteral("new title"));
        QVERIFY(!s.result(QStringLiteral("session/editPrompt"), params).isEmpty());
        QVERIFY(s.waitMethod("turn/finished"));
        const auto history = s.result(QStringLiteral("saved/read"), saved);
        QCOMPARE(history.value(QStringLiteral("session")).toObject().value(QStringLiteral("title")).toString(), QStringLiteral("new title"));
        QCOMPARE(history.value(QStringLiteral("session")).toObject().value(QStringLiteral("turns")).toInt(), 1);
        QVERIFY(!QJsonDocument(history).toJson().contains("replacement"));
        s.notes.clear();
        s.result(QStringLiteral("session/clear"), params);
        QVERIFY(s.waitState("idle"));
        QVERIFY(!s.result(QStringLiteral("turn/start"), params).isEmpty());
        QVERIFY(s.waitMethod("turn/finished"));
        params.insert(QStringLiteral("conversation"), 1);
        QCOMPARE(errorData(s.call(QStringLiteral("session/editPrompt"), params)).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("rewind_unavailable"));
    }

    void cannotArchiveBusySession()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        QVERIFY(s.initialize());
        const auto started = s.start({{QStringLiteral("save"), true}});
        const auto session = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        const QJsonObject saved{{QStringLiteral("id"), session.value(QStringLiteral("saved_id"))}};
        QVERIFY(s.waitState("idle"));
        QVERIFY(!s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), session.value(QStringLiteral("session_id"))},
                                                        {QStringLiteral("text"), QStringLiteral("edit hello.txt")}}).isEmpty());
        QVERIFY(s.waitMethod("approval/requested"));
        QCOMPARE(errorData(s.call(QStringLiteral("saved/archive"), saved)).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("session_active"));
        QCOMPARE(s.result(QStringLiteral("saved/list")).value(QStringLiteral("sessions")).toArray().size(), 1);
        QCOMPARE(s.result(QStringLiteral("session/list")).value(QStringLiteral("sessions")).toArray().size(), 1);
    }

    // After the first turn a saved session is named by a separate, tool-less
    // Claude run (Haiku, scratch folder) that gets the user's naming rules.
    void generatedSessionName()
    {
        Server s(fixture(synthetic("synthetic-attachments.jsonl")));
        QVERIFY(s.initialize());
        s.result(QStringLiteral("config/write"), {{QStringLiteral("session_naming_prompt"), QStringLiteral("Rule: prefer short names")}});
        QVERIFY(s.result(QStringLiteral("config/read")).value(QStringLiteral("session_naming")).toBool());
        const auto started = s.start({{QStringLiteral("save"), true}});
        const auto snap = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        const QString savedId = snap.value(QStringLiteral("saved_id")).toString();
        QVERIFY(s.waitState("idle"));
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), snap.value(QStringLiteral("session_id"))},
                                                {QStringLiteral("text"), QStringLiteral("Look at these attachments\nsecond line")}});
        QVERIFY(s.waitMethod("turn/finished"));
        const auto named = s.waitNote([](const QJsonObject &n) {
            return n.value(QStringLiteral("method")).toString() == QLatin1String("session/updated")
                && n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject()
                       .value(QStringLiteral("title")).toString() == QLatin1String("I see a picture and a file");
        });
        QVERIFY(named);
        const auto history = s.result(QStringLiteral("saved/read"), {{QStringLiteral("id"), savedId}});
        QCOMPARE(history.value(QStringLiteral("session")).toObject().value(QStringLiteral("title")).toString(),
                 QStringLiteral("I see a picture and a file"));

        bool namerSeen = false;
        bool rulesSent = false;
        for (const QJsonObject &line : s.sb.fakeLog()) {
            const QJsonArray argv = line.value(QStringLiteral("argv")).toArray();
            if (argv.contains(QStringLiteral("haiku"))) {
                namerSeen = true;
                QVERIFY(line.value(QStringLiteral("cwd")).toString() != s.sb.project);
                QVERIFY(argv.contains(QStringLiteral("--no-session-persistence")));
            }
            if (line.value(QStringLiteral("stdin")).toString().contains(QLatin1String("Rule: prefer short names")))
                rulesSent = true;
        }
        QVERIFY(namerSeen);
        QVERIFY(rulesSent);
    }

    void sessionRename()
    {
        Server s(fixture(synthetic("synthetic-attachments.jsonl")));
        QVERIFY(s.initialize());
        s.result(QStringLiteral("config/write"), {{QStringLiteral("session_naming"), false}});
        const auto snap = s.start({{QStringLiteral("save"), true}}).value(QStringLiteral("result")).toObject()
                              .value(QStringLiteral("session")).toObject();
        const auto sid = snap.value(QStringLiteral("session_id"));
        const QString savedId = snap.value(QStringLiteral("saved_id")).toString();
        QVERIFY(s.waitState("idle"));
        QCOMPARE(errorData(s.call(QStringLiteral("session/rename"), {{QStringLiteral("session_id"), sid}}))
                     .value(QStringLiteral("kind")).toString(), QStringLiteral("nothing_to_name"));
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("text"), QStringLiteral("Look at these")}});
        QVERIFY(s.waitMethod("turn/finished"));

        // Without a title the provider names it, even with automatic naming off.
        QCOMPARE(s.result(QStringLiteral("session/rename"), {{QStringLiteral("session_id"), sid}}).value(QStringLiteral("title")).toString(),
                 QStringLiteral("I see a picture and a file"));
        QCOMPARE(s.result(QStringLiteral("session/rename"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("title"), QStringLiteral("Mine")}})
                     .value(QStringLiteral("title")).toString(), QStringLiteral("Mine"));
        const auto updated = s.waitNote([](const QJsonObject &n) {
            return n.value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject()
                       .value(QStringLiteral("title")).toString() == QLatin1String("Mine");
        });
        QVERIFY(updated);

        s.result(QStringLiteral("session/close"), {{QStringLiteral("session_id"), sid}});
        QCOMPARE(s.result(QStringLiteral("session/rename"), {{QStringLiteral("id"), savedId}, {QStringLiteral("title"), QStringLiteral("Closed one")}})
                     .value(QStringLiteral("title")).toString(), QStringLiteral("Closed one"));
        QCOMPARE(s.result(QStringLiteral("saved/list")).value(QStringLiteral("sessions")).toArray().first().toObject()
                     .value(QStringLiteral("title")).toString(), QStringLiteral("Closed one"));
        QCOMPARE(s.result(QStringLiteral("session/rename"), {{QStringLiteral("id"), savedId}}).value(QStringLiteral("title")).toString(),
                 QStringLiteral("I see a picture and a file"));
    }

    void savedSessionsRestart_data()
    {
        QTest::addColumn<QString>("runtime");
        QTest::newRow("codex") << QStringLiteral("codex");
        QTest::newRow("claude") << QStringLiteral("claude");
    }

    void savedSessionsRestart()
    {
        QFETCH(QString, runtime);
        Server s(fixture(synthetic("synthetic-attachments.jsonl")));
        QVERIFY(s.initialize());
        s.result(QStringLiteral("config/write"), {{QStringLiteral("session_naming"), false}});
        const auto started = s.start({{QStringLiteral("runtime"), runtime},
                                      {QStringLiteral("save"), true}});
        const auto snap = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        const QString savedId = snap.value(QStringLiteral("saved_id")).toString();
        QVERIFY(!savedId.isEmpty());
        QVERIFY(s.waitState("idle"));
        const auto sid = snap.value(QStringLiteral("session_id"));
        const QJsonObject saved{{QStringLiteral("id"), savedId}};
        const QJsonObject archive{{QStringLiteral("archived"), true}};
        const QString reference = QStringLiteral("saved:") + savedId;
        const QJsonObject resume{{QStringLiteral("resume"), reference}};
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), sid},
                                                {QStringLiteral("text"), QStringLiteral("Remember this prompt")}});
        QVERIFY(s.waitMethod("turn/finished"));
        const auto archived = s.result(QStringLiteral("saved/archive"), saved).value(QStringLiteral("session")).toObject();
        QCOMPARE(archived.value(QStringLiteral("archived")), QJsonValue(true));
        QVERIFY(s.waitMethod("session/closed"));
        QVERIFY(s.waitMethod("saved/changed"));
        QVERIFY(s.result(QStringLiteral("saved/list")).value(QStringLiteral("sessions")).toArray().isEmpty());
        s.result(QStringLiteral("shutdown"));
        QVERIFY(s.waitExit(10000));
        s.notes.clear();
        QFile::remove(s.sb.log);
        s.writeFakeCodex({});
        s.p.start();
        QVERIFY(s.p.waitForStarted(10000));
        QVERIFY(s.initialize());
        const auto entries = s.result(QStringLiteral("saved/list"), archive).value(QStringLiteral("sessions")).toArray();
        QCOMPARE(entries.size(), 1);
        const auto record = entries.first().toObject();
        QCOMPARE(record.value(QStringLiteral("id")).toString(), savedId);
        QCOMPARE(record.value(QStringLiteral("title")).toString(), QStringLiteral("Remember this prompt"));
        QCOMPARE(record.value(QStringLiteral("turns")).toInt(), 1);
        const auto history = s.result(QStringLiteral("saved/read"), saved);
        QVERIFY(QJsonDocument(history).toJson().contains(runtime == QLatin1String("codex")
                    ? "Hello from fake Codex." : "I see a picture and a file."));
        const QString runtimeId = record.value(QStringLiteral("runtime_session_id")).toString();
        QVERIFY(!runtimeId.isEmpty());
        QCOMPARE(errorData(s.start(resume)).value(QStringLiteral("kind")).toString(), QStringLiteral("session_archived"));
        const auto restored = s.result(QStringLiteral("saved/restore"), saved).value(QStringLiteral("session")).toObject();
        QCOMPARE(restored.value(QStringLiteral("archived")), QJsonValue(false));
        QCOMPARE(restored.value(QStringLiteral("runtime_session_id")).toString(), runtimeId);
        const auto resumed = s.start(resume);
        QVERIFY(resumed.contains(QStringLiteral("result")));
        QVERIFY(s.waitState("idle"));
        if (runtime == QLatin1String("claude")) {
            const QStringList args = s.runtimeArgv();
            QVERIFY(args.contains(QStringLiteral("--resume")));
            QVERIFY(args.contains(runtimeId));
            QVERIFY(!args.contains(QStringLiteral("--no-session-persistence")));
            QVERIFY(!args.contains(QStringLiteral("--fork-session")));
        }
        const auto resumedSnap = resumed.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        s.result(QStringLiteral("turn/start"), {{QStringLiteral("session_id"), resumedSnap.value(QStringLiteral("session_id"))},
                                                {QStringLiteral("text"), QStringLiteral("Second prompt")}});
        QVERIFY(s.waitMethod("turn/finished"));
        const auto continued = s.result(QStringLiteral("saved/read"), {{QStringLiteral("id"), savedId}});
        QVERIFY(QJsonDocument(continued).toJson().contains("Remember this prompt"));
        QVERIFY(QJsonDocument(continued).toJson().contains("Second prompt"));
        QCOMPARE(continued.value(QStringLiteral("session")).toObject().value(QStringLiteral("turns")).toInt(), 2);
        QVERIFY(!s.result(QStringLiteral("saved/archive"), saved).isEmpty());
        QCOMPARE(s.result(QStringLiteral("saved/delete"), saved).value(QStringLiteral("deleted")), QJsonValue(true));
        QVERIFY(s.result(QStringLiteral("saved/list"), archive).value(QStringLiteral("sessions")).toArray().isEmpty());
    }

    void codexPlanReview()
    {
        Server s;
        s.writeFakeCodex({{QStringLiteral("FAKE_CODEX_FIXTURE"), synthetic("synthetic-plan-codex.jsonl")}});
        QVERIFY(s.initialize());
        const auto started = s.start({{QStringLiteral("runtime"), QStringLiteral("codex")}});
        const auto session = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        const auto sid = session.value(QStringLiteral("session_id"));
        QVERIFY(s.waitState("idle"));
        auto with = [&sid](QJsonObject params) {
            params.insert(QStringLiteral("session_id"), sid);
            return params;
        };
        auto review = [&s](qsizetype from) {
            const auto note = s.waitMethod("approval/requested", 5000, from);
            return note ? note->value(QStringLiteral("params")).toObject().value(QStringLiteral("approval")).toObject() : QJsonObject{};
        };

        QVERIFY(!s.result(QStringLiteral("session/setMode"), with({{QStringLiteral("mode"), QStringLiteral("plan")}})).isEmpty());
        QVERIFY(!s.result(QStringLiteral("turn/start"), with({{QStringLiteral("text"), QStringLiteral("Make a plan")}})).isEmpty());
        const auto first = review(0);
        QCOMPARE(first.value(QStringLiteral("tool")).toString(), QStringLiteral("ExitPlanMode"));
        const auto from = s.notes.size();
        QVERIFY(!s.result(QStringLiteral("approval/answer"),
                          with({{QStringLiteral("request_id"), first.value(QStringLiteral("request_id"))},
                                {QStringLiteral("decision"), QStringLiteral("deny")},
                                {QStringLiteral("message"), QStringLiteral("Add regression coverage")}})).isEmpty());
        const auto revised = review(from);
        QCOMPARE(revised.value(QStringLiteral("tool")).toString(), QStringLiteral("ExitPlanMode"));
        QVERIFY(revised.value(QStringLiteral("request_id")) != first.value(QStringLiteral("request_id")));
        const auto implementing = s.notes.size();
        QVERIFY(!s.result(QStringLiteral("approval/answer"),
                          with({{QStringLiteral("request_id"), revised.value(QStringLiteral("request_id"))},
                                {QStringLiteral("decision"), QStringLiteral("allow_and_switch_mode")},
                                {QStringLiteral("mode"), QStringLiteral("manual")}})).isEmpty());
        QVERIFY(s.waitMethod("turn/finished", 5000, implementing));
        const auto history = s.result(QStringLiteral("session/events"), with({}));
        QStringList prompts;
        for (const auto &event : history.value(QStringLiteral("events")).toArray()) {
            if (event.toObject().value(QStringLiteral("type")).toString() == QLatin1String("turn_started"))
                prompts << event.toObject().value(QStringLiteral("text")).toString();
        }
        QCOMPARE(prompts, (QStringList{QStringLiteral("Make a plan"), QStringLiteral("Add regression coverage"),
                                       QStringLiteral("Implement the plan.")}));
    }

    void codexSession()
    {
        Server s;
        s.writeFakeCodex({{QStringLiteral("FAKE_CODEX_FIXTURE"), codexRecorded("approval-accept.jsonl")}});
        const QJsonObject init = s.result(QStringLiteral("initialize"), {{QStringLiteral("protocol_version"), 1}});
        QCOMPARE(init.value(QStringLiteral("runtimes")).toArray(), (QJsonArray{QStringLiteral("claude"), QStringLiteral("codex")}));
        QVERIFY(init.value(QStringLiteral("tested_versions")).toObject().value(QStringLiteral("codex")).toArray()
                    .contains(QStringLiteral("0.178.0")));

        const QJsonObject check = s.result(QStringLiteral("runtime/check"), {{QStringLiteral("runtime"), QStringLiteral("codex")}});
        QVERIFY(check.value(QStringLiteral("tested")).toBool());
        QCOMPARE(check.value(QStringLiteral("models")).toArray().size(), 2);
        QCOMPARE(check.value(QStringLiteral("auth")).toObject().value(QStringLiteral("auth_method")).toString(), QStringLiteral("chatgpt"));
        QVERIFY(!s.allOutput.contains("fake.user@example.com"));

        const QJsonObject inspect = s.result(QStringLiteral("project/inspect"), {{QStringLiteral("directory"), s.sb.project},
                                                                                 {QStringLiteral("runtime"), QStringLiteral("codex")}});
        QCOMPARE(inspect.value(QStringLiteral("runtime")).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("codex"));
        QCOMPARE(errorCode(s.call(QStringLiteral("project/inspect"), {{QStringLiteral("directory"), s.sb.project},
                                                                    {QStringLiteral("runtime"), QStringLiteral("unknown-runtime")}})),
                 -32602);

        const QJsonObject started = s.start({{QStringLiteral("model"), QStringLiteral("codex:gpt-fake-1")}});
        const QJsonObject session = started.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        QCOMPARE(session.value(QStringLiteral("runtime")).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("codex"));
        const QString sid = session.value(QStringLiteral("session_id")).toString();
        const auto idle = s.waitState("idle");
        QVERIFY(idle);
        const QJsonObject snap = idle->value(QStringLiteral("params")).toObject().value(QStringLiteral("session")).toObject();
        QCOMPARE(snap.value(QStringLiteral("model")).toString(), QStringLiteral("gpt-fake-1"));
        QCOMPARE(snap.value(QStringLiteral("models")).toArray().size(), 2);
        int available = 0;
        for (const QJsonValue &m : snap.value(QStringLiteral("modes")).toArray())
            available += m.toObject().value(QStringLiteral("available")).toBool() ? 1 : 0;
        QCOMPARE(available, 4); // Bypass requires opt-in

        auto with = [&sid](QJsonObject o) {
            o.insert(QStringLiteral("session_id"), sid);
            return o;
        };
        QJsonObject r = s.call(QStringLiteral("session/setMode"), with({{QStringLiteral("mode"), QStringLiteral("accept-edits")}}));
        QVERIFY(r.contains(QStringLiteral("result")));
        s.result(QStringLiteral("turn/start"), with({{QStringLiteral("text"), QStringLiteral("Write the file.")}}));
        const auto requested = s.waitMethod("approval/requested");
        QVERIFY(requested);
        const QJsonObject approval = requested->value(QStringLiteral("params")).toObject().value(QStringLiteral("approval")).toObject();
        QCOMPARE(approval.value(QStringLiteral("runtime")).toString(), QStringLiteral("codex"));
        QCOMPARE(approval.value(QStringLiteral("tool")).toString(), QStringLiteral("command"));
        QCOMPARE(approval.value(QStringLiteral("options")).toArray().size(), 2); // allow, deny: nothing persistent
        QCOMPARE(s.result(QStringLiteral("approval/answer"),
                          with({{QStringLiteral("request_id"), approval.value(QStringLiteral("request_id")).toString()},
                                {QStringLiteral("decision"), QStringLiteral("allow")}}))
                     .value(QStringLiteral("decision")).toString(),
                 QStringLiteral("allow"));
        const auto finished = s.waitMethod("turn/finished");
        QVERIFY(finished);
        QCOMPARE(finished->value(QStringLiteral("params")).toObject().value(QStringLiteral("status")).toString(),
                 QStringLiteral("success"));
        QVERIFY(s.waitState("idle"));
        QCOMPARE(s.result(QStringLiteral("session/setModel"), with({{QStringLiteral("model"), QStringLiteral("codex:gpt-fake-mini")}}))
                     .value(QStringLiteral("requested")).toString(),
                 QStringLiteral("gpt-fake-mini"));
        r = s.call(QStringLiteral("session/setModel"), with({{QStringLiteral("model"), QStringLiteral("claude:sonnet")}}));
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("model_unavailable"));
        r = s.call(QStringLiteral("session/requestUsage"), with({}));
        QVERIFY(r.contains(QStringLiteral("result")));
        const auto usage = s.waitMethod("session/usage");
        QVERIFY(usage);
        QCOMPARE(usage->value(QStringLiteral("params")).toObject().value(QStringLiteral("report")).toObject()
                     .value(QStringLiteral("limits")).toArray().size(), 3);
        s.call(QStringLiteral("shutdown"));
        QVERIFY(s.waitExit(8000));
    }

    // Codex receives a pasted picture as an "image" input with a data URL.
    void codexAttachments()
    {
        Server s;
        s.writeFakeCodex({{QStringLiteral("FAKE_CODEX_FIXTURE"), codexRecorded("approval-accept.jsonl")}});
        QVERIFY(s.initialize());
        const QString sid = s.start({{QStringLiteral("runtime"), QStringLiteral("codex")}})
                                .value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject()
                                .value(QStringLiteral("session_id")).toString();
        QVERIFY(s.waitState("idle"));
        const QString gif = QString::fromLatin1(QByteArray("GIF89a synthetic").toBase64());
        s.result(QStringLiteral("turn/start"),
                 {{QStringLiteral("session_id"), sid},
                  {QStringLiteral("text"), QStringLiteral("Write the file.")},
                  {QStringLiteral("attachments"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("image")},
                                                                         {QStringLiteral("media_type"), QStringLiteral("image/gif")},
                                                                         {QStringLiteral("data"), gif}}}}});
        QJsonArray input;
        QVERIFY(QTest::qWaitFor([&] {
            s.pump();
            for (const QJsonObject &r : s.sb.codexRequests()) {
                if (r.value(QStringLiteral("method")).toString() == QLatin1String("turn/start"))
                    input = r.value(QStringLiteral("params")).toObject().value(QStringLiteral("input")).toArray();
            }
            return !input.isEmpty();
        }, 10000));
        QCOMPARE(input.size(), 2);
        QCOMPARE(input.at(0).toObject().value(QStringLiteral("type")).toString(), QStringLiteral("image"));
        QCOMPARE(input.at(0).toObject().value(QStringLiteral("url")).toString(), QStringLiteral("data:image/gif;base64,") + gif);
        QCOMPARE(input.at(1).toObject().value(QStringLiteral("text")).toString(), QStringLiteral("Write the file."));
    }

    void accountUsageWithoutSession()
    {
        Server s({{QStringLiteral("FAKE_CLAUDE_FIXTURE"), synthetic("synthetic-usage.jsonl")}});
        QVERIFY(s.initialize());
        const QJsonObject codex = s.result(QStringLiteral("runtime/requestUsage"), {{QStringLiteral("runtime"), QStringLiteral("codex")}});
        const QJsonObject report = codex.value(QStringLiteral("report")).toObject();
        QCOMPARE(report.value(QStringLiteral("subscription_type")).toString(), QStringLiteral("plus"));
        QVERIFY(report.value(QStringLiteral("rate_limits_available")).toBool());
        QCOMPARE(report.value(QStringLiteral("credits")).toObject().value(QStringLiteral("balance")).toString(), QStringLiteral("0"));
        QCOMPARE(codex.value(QStringLiteral("models")).toArray().size(), 2);
        const QJsonArray limits = report.value(QStringLiteral("limits")).toArray();
        QCOMPARE(limits.size(), 3);
        const QJsonObject hourly = limits.at(0).toObject();
        QCOMPARE(hourly.value(QStringLiteral("used_percent")).toInt(), 27);
        QCOMPARE(hourly.value(QStringLiteral("window_minutes")).toInt(), 300);
        QCOMPARE(hourly.value(QStringLiteral("resets_at")).toString(), QStringLiteral("2099-01-01T00:00:00Z"));
        QCOMPARE(limits.at(2).toObject().value(QStringLiteral("model")).toString(), QStringLiteral("gpt-fake-mini"));
        const QJsonObject claude = s.result(QStringLiteral("runtime/requestUsage"), {{QStringLiteral("runtime"), QStringLiteral("claude")}});
        QCOMPARE(claude.value(QStringLiteral("report")).toObject().value(QStringLiteral("limits")).toArray().size(), 2);
        QCOMPARE(s.result(QStringLiteral("session/list")).value(QStringLiteral("sessions")).toArray().size(), 0);
        s.call(QStringLiteral("shutdown"));
        QVERIFY(s.waitExit(8000));
    }

    void importedSessions()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        copyTree(synthetic("stores/claude"), s.sb.home + QStringLiteral("/.claude"));
        copyTree(synthetic("stores/codex"), s.sb.home + QStringLiteral("/.codex"));
        copyTree(synthetic("stores/agents"), s.sb.home + QStringLiteral("/.agents"));
        QVERIFY(s.initialize());
        const QJsonObject list = s.result(QStringLiteral("import/list"));
        QCOMPARE(list.value(QStringLiteral("total")).toInt(), 3);
        QCOMPARE(s.result(QStringLiteral("import/list"), {{QStringLiteral("what"), QStringLiteral("projects")}})
                     .value(QStringLiteral("projects")).toArray().size(), 2);
        QCOMPARE(s.result(QStringLiteral("import/list"), {{QStringLiteral("what"), QStringLiteral("skills")},
                                                         {QStringLiteral("runtime"), QStringLiteral("claude")}})
                     .value(QStringLiteral("skills")).toArray().size(), 1);
        const QString claudeId = QStringLiteral("11111111-2222-4333-8444-555555555555");
        const QJsonObject transcript = s.result(QStringLiteral("import/read"), {{QStringLiteral("ref"), QString(QStringLiteral("claude:") + claudeId)}});
        QCOMPARE(transcript.value(QStringLiteral("entries")).toArray().size(), 4);
        QVERIFY(!s.allOutput.contains("SYNTHETICSTORESECRET"));
        QVERIFY(!s.allOutput.contains("PRIVATE-REASONING-MARKER"));
        QCOMPARE(errorCode(s.call(QStringLiteral("import/read"), {{QStringLiteral("ref"), QStringLiteral("claude:../x")}})), -32602);

        // Resume in the matching runtime: a fork that is never saved.
        QJsonObject r = s.start({{QStringLiteral("resume"), QString(QStringLiteral("claude:") + claudeId)}});
        const QJsonObject session = r.value(QStringLiteral("result")).toObject().value(QStringLiteral("session")).toObject();
        QCOMPARE(session.value(QStringLiteral("resumed_from")).toString(), QStringLiteral("claude:") + claudeId);
        QVERIFY(s.waitState("idle"));
        const QStringList argv = s.runtimeArgv();
        const qsizetype at = argv.indexOf(QStringLiteral("--resume"));
        QVERIFY(at > 0);
        QCOMPARE(argv.at(at + 1), claudeId);
        QVERIFY(argv.contains(QStringLiteral("--fork-session")));
        QVERIFY(argv.contains(QStringLiteral("--no-session-persistence")));
        r = s.start({{QStringLiteral("resume"), QStringLiteral("claude:00000000-0000-4000-8000-000000000000")}});
        QCOMPARE(errorCode(r), -32602);
        r = s.start({{QStringLiteral("resume"), QStringLiteral("codex:x")}, {QStringLiteral("runtime"), QStringLiteral("claude")}});
        QCOMPARE(errorCode(r), -32602);
        s.call(QStringLiteral("shutdown"));
        QVERIFY(s.waitExit(8000));
    }

    // ---------------------------------------------------------------- session panel (context/*)

    void contextHelpers()
    {
        QCOMPARE(licode::claudeProjectKey(QStringLiteral("/home/a/liquid-de/.claude/wt_1")),
                 QStringLiteral("-home-a-liquid-de--claude-wt-1"));
        QCOMPARE(licode::tildePath(QStringLiteral("/h/u/x"), QStringLiteral("/h/u")), QStringLiteral("~/x"));
        QCOMPARE(licode::tildePath(QStringLiteral("/h/ux"), QStringLiteral("/h/u")), QStringLiteral("/h/ux"));
        // A linked worktree keys memory by its main work tree and reads its own HEAD.
        QTemporaryDir t;
        const QString main = QFileInfo(t.path()).canonicalFilePath() + QStringLiteral("/main");
        const QString wt = QFileInfo(t.path()).canonicalFilePath() + QStringLiteral("/wt");
        QDir().mkpath(main + QStringLiteral("/.git/worktrees/wt"));
        QDir().mkpath(wt);
        writeFile(wt + QStringLiteral("/.git"), "gitdir: " + main.toUtf8() + "/.git/worktrees/wt\n");
        writeFile(main + QStringLiteral("/.git/worktrees/wt/HEAD"), "ref: refs/heads/side\n");
        const licode::ProjectLocation loc = licode::locateProject(wt);
        QCOMPARE(licode::claudeMemoryProject(loc), main);
        QCOMPARE(licode::readGitHead(loc.gitRoot).branch, QStringLiteral("side"));
        QVERIFY(!licode::readGitHead(QString()).repository);
    }

    void contextEnvironmentAndBranch()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        writeFile(s.sb.project + QStringLiteral("/.git/HEAD"), "ref: refs/heads/feature/panel\n");
        QVERIFY(s.initialize());
        const QString sid = startedId(s.start({{QStringLiteral("model"), QStringLiteral("haiku")}}));
        QVERIFY(s.waitState("idle"));
        QJsonObject ctx = s.result(QStringLiteral("context/get"), {{QStringLiteral("session_id"), sid}});
        QJsonObject env = ctx.value(QStringLiteral("environment")).toObject();
        QCOMPARE(env.value(QStringLiteral("runtime")).toObject().value(QStringLiteral("title")).toString(), QStringLiteral("Claude Code"));
        QCOMPARE(env.value(QStringLiteral("launch")).toString(), QStringLiteral("restricted"));
        QVERIFY(env.value(QStringLiteral("profile")).isNull());
        QCOMPARE(env.value(QStringLiteral("folder")).toString(), QFileInfo(s.sb.project).canonicalFilePath());
        QJsonObject git = env.value(QStringLiteral("git")).toObject();
        QCOMPARE(git.value(QStringLiteral("state")).toString(), QStringLiteral("branch"));
        QCOMPARE(git.value(QStringLiteral("branch")).toString(), QStringLiteral("feature/panel"));

        // A checkout elsewhere: git replaces HEAD by renaming a new file.
        const qsizetype from = s.notes.size();
        writeFile(s.sb.project + QStringLiteral("/.git/HEAD.lock"), "ref: refs/heads/main\n");
        QVERIFY(QFile::remove(s.sb.project + QStringLiteral("/.git/HEAD")));
        QVERIFY(QFile::rename(s.sb.project + QStringLiteral("/.git/HEAD.lock"), s.sb.project + QStringLiteral("/.git/HEAD")));
        const auto changed = s.waitNote([&](const QJsonObject &n) {
            return n.value(QStringLiteral("method")).toString() == QLatin1String("session/contextChanged")
                && n.value(QStringLiteral("params")).toObject().value(QStringLiteral("sections")).toArray().contains(QStringLiteral("environment"));
        }, 10000, from);
        QVERIFY(changed);
        git = s.result(QStringLiteral("context/get"), {{QStringLiteral("session_id"), sid}})
                  .value(QStringLiteral("environment")).toObject().value(QStringLiteral("git")).toObject();
        QCOMPARE(git.value(QStringLiteral("branch")).toString(), QStringLiteral("main"));
        writeFile(s.sb.project + QStringLiteral("/.git/HEAD"), "0123456789abcdef0123456789abcdef01234567\n");
        git = s.result(QStringLiteral("context/get"), {{QStringLiteral("session_id"), sid}})
                  .value(QStringLiteral("environment")).toObject().value(QStringLiteral("git")).toObject();
        QCOMPARE(git.value(QStringLiteral("state")).toString(), QStringLiteral("detached"));
        QCOMPARE(git.value(QStringLiteral("detached_at")).toString(), QStringLiteral("0123456"));

        // A folder in the home directory, outside Git: shown with "~", no branch.
        const QString work = s.sb.home + QStringLiteral("/work");
        QDir().mkpath(work);
        const QString sid2 = startedId(s.start({{QStringLiteral("directory"), work}}));
        env = s.result(QStringLiteral("context/get"), {{QStringLiteral("session_id"), sid2}}).value(QStringLiteral("environment")).toObject();
        QCOMPARE(env.value(QStringLiteral("folder_display")).toString(), QStringLiteral("~/work"));
        QVERIFY(env.value(QStringLiteral("git")).isNull());
        QCOMPARE(errorCode(s.call(QStringLiteral("context/get"), {{QStringLiteral("session_id"), QStringLiteral("s99")}})), -32004);
    }

    void contextInstructionsKeepTrust()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        writeFile(s.sb.project + QStringLiteral("/CLAUDE.md"), "# Project\nUse tabs.\n");
        QDir().mkpath(s.sb.project + QStringLiteral("/.claude/rules/style"));
        writeFile(s.sb.project + QStringLiteral("/.claude/rules/style/naming.md"), "Name things well.\n");
        writeFile(s.sb.project + QStringLiteral("/.claude/settings.json"), R"({"hooks":{}})");
        writeFile(s.sb.root.filePath(QStringLiteral("outside.md")), "outside\n");
        QVERIFY(QFile::link(s.sb.root.filePath(QStringLiteral("outside.md")), s.sb.project + QStringLiteral("/CLAUDE.local.md")));
        QDir().mkpath(s.sb.home + QStringLiteral("/.claude/rules"));
        writeFile(s.sb.home + QStringLiteral("/.claude/rules/keys.md"), "token sk-ant-api03-abcdefghijklmnopqrst\n");
        writeFile(s.sb.home + QStringLiteral("/.claude/.credentials.json"), R"({"secret":"x"})");
        QDir().mkpath(s.sb.home + QStringLiteral("/.codex"));
        writeFile(s.sb.home + QStringLiteral("/.codex/AGENTS.md"), "codex rules\n");
        QVERIFY(s.initialize());
        const QString sid = startedId(s.start({{QStringLiteral("trust"), QStringLiteral("open_restricted")}}));
        QVERIFY(s.waitState("idle"));
        const QStringList argvBefore = s.runtimeArgv();

        QJsonObject ctx = s.result(QStringLiteral("context/get"), {{QStringLiteral("session_id"), sid}});
        QVERIFY(ctx.value(QStringLiteral("can_add_user_instructions")).toBool());
        QMap<QString, QJsonObject> files;
        for (const QJsonValue &v : ctx.value(QStringLiteral("instructions")).toArray())
            files.insert(v.toObject().value(QStringLiteral("id")).toString(), v.toObject());
        QCOMPARE(files.value(QStringLiteral("user/CLAUDE.md")).value(QStringLiteral("status")).toString(), QStringLiteral("missing"));
        QCOMPARE(files.value(QStringLiteral("user/rules/keys.md")).value(QStringLiteral("status")).toString(), QStringLiteral("unverified"));
        QCOMPARE(files.value(QStringLiteral("user/codex/AGENTS.md")).value(QStringLiteral("status")).toString(), QStringLiteral("inactive"));
        QCOMPARE(files.value(QStringLiteral("project/CLAUDE.md")).value(QStringLiteral("status")).toString(), QStringLiteral("inactive"));
        QCOMPARE(files.value(QStringLiteral("project/.claude/rules/style/naming.md")).value(QStringLiteral("kind")).toString(), QStringLiteral("rules"));
        QVERIFY(!files.contains(QStringLiteral("project/CLAUDE.local.md"))); // a symbolic link is never listed
        for (const QString &id : files.keys())
            QVERIFY2(!id.contains(QLatin1String("settings")) && !id.contains(QLatin1String("credentials")), qPrintable(id));

        // Read, preview, save: only with the hash of what was read.
        const QJsonObject read = s.result(QStringLiteral("context/read"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("project/CLAUDE.md")}});
        QCOMPARE(read.value(QStringLiteral("content")).toString(), QStringLiteral("# Project\nUse tabs.\n"));
        QVERIFY(read.value(QStringLiteral("editable")).toBool());
        const QString sha = read.value(QStringLiteral("sha256")).toString();
        const QString edited = QStringLiteral("# Project\nUse spaces.\n");
        const QJsonObject preview = s.result(QStringLiteral("context/preview"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("project/CLAUDE.md")},
                                                                                {QStringLiteral("content"), edited}, {QStringLiteral("base_sha256"), sha}});
        QCOMPARE(preview.value(QStringLiteral("added")).toInt(), 1);
        QCOMPARE(preview.value(QStringLiteral("removed")).toInt(), 1);
        QVERIFY(preview.value(QStringLiteral("trust_unchanged")).toBool());
        QCOMPARE(readFile(s.sb.project + QStringLiteral("/CLAUDE.md")), QByteArray("# Project\nUse tabs.\n")); // a preview writes nothing
        QJsonObject r = s.call(QStringLiteral("context/write"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("project/CLAUDE.md")},
                                                                  {QStringLiteral("content"), edited}, {QStringLiteral("base_sha256"), QString(64, QLatin1Char('0'))}});
        QCOMPARE(errorCode(r), -32003);
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("changed_on_disk"));
        const QJsonObject written = s.result(QStringLiteral("context/write"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("project/CLAUDE.md")},
                                                                               {QStringLiteral("content"), edited}, {QStringLiteral("base_sha256"), sha}});
        QCOMPARE(readFile(s.sb.project + QStringLiteral("/CLAUDE.md")), edited.toUtf8());
        // Still inactive: an edit does not trust the project, and the runtime keeps its restricted launch.
        QCOMPARE(written.value(QStringLiteral("file")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("inactive"));
        QCOMPARE(s.runtimeArgv(), argvBefore);
        QCOMPARE(errorData(s.start({{QStringLiteral("trust"), QStringLiteral("trust_project")}})).value(QStringLiteral("kind")).toString(),
                 QStringLiteral("trust_unavailable"));

        // A redacted file is shown but cannot be saved over.
        const QJsonObject keys = s.result(QStringLiteral("context/read"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("user/rules/keys.md")}});
        QVERIFY(keys.value(QStringLiteral("redacted")).toBool());
        QVERIFY(!keys.value(QStringLiteral("content")).toString().contains(QLatin1String("abcdefghijklmnop")));
        QVERIFY(!keys.value(QStringLiteral("editable")).toBool());
        r = s.call(QStringLiteral("context/write"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("user/rules/keys.md")},
                                                     {QStringLiteral("content"), QStringLiteral("x")}, {QStringLiteral("base_sha256"), keys.value(QStringLiteral("sha256")).toString()}});
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("not_editable"));

        // Only listed files: no paths, no settings, no credentials, no symbolic links.
        for (const QString &id : {QStringLiteral("project/../../etc/passwd"), QStringLiteral("project/.claude/settings.json"),
                                  QStringLiteral("user/.credentials.json"), QStringLiteral("project/CLAUDE.local.md"),
                                  QString(s.sb.project + QStringLiteral("/CLAUDE.md"))}) {
            r = s.call(QStringLiteral("context/write"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), id},
                                                         {QStringLiteral("content"), QStringLiteral("x")}, {QStringLiteral("base_sha256"), QString()}});
            QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("unknown_file"));
        }
        QCOMPARE(readFile(s.sb.root.filePath(QStringLiteral("outside.md"))), QByteArray("outside\n"));
        QCOMPARE(readFile(s.sb.home + QStringLiteral("/.claude/.credentials.json")), QByteArray(R"({"secret":"x"})"));
        QCOMPARE(errorCode(s.call(QStringLiteral("context/write"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("project/CLAUDE.md")},
                                                                    {QStringLiteral("content"), QStringLiteral("x")}, {QStringLiteral("base_sha256"), QStringLiteral("nothex")}})),
                 -32602);

        // Add: a new user instructions file, private, only if it is still missing.
        r = s.call(QStringLiteral("context/write"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("user/CLAUDE.md")},
                                                     {QStringLiteral("content"), QStringLiteral("Be brief.\n")}, {QStringLiteral("base_sha256"), QString()}});
        QVERIFY2(r.contains(QStringLiteral("result")), QJsonDocument(r).toJson().constData());
        const QString userFile = s.sb.home + QStringLiteral("/.claude/CLAUDE.md");
        QCOMPARE(readFile(userFile), QByteArray("Be brief.\n"));
        QCOMPARE(QFileInfo(userFile).permissions() & 0x0077, QFileDevice::Permissions());
        QCOMPARE(r.value(QStringLiteral("result")).toObject().value(QStringLiteral("file")).toObject().value(QStringLiteral("status")).toString(),
                 QStringLiteral("unverified"));
        r = s.call(QStringLiteral("context/write"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("user/CLAUDE.md")},
                                                     {QStringLiteral("content"), QStringLiteral("again")}, {QStringLiteral("base_sha256"), QString()}});
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("changed_on_disk"));
        QVERIFY(!s.result(QStringLiteral("context/get"), {{QStringLiteral("session_id"), sid}}).value(QStringLiteral("can_add_user_instructions")).toBool());
        r = s.call(QStringLiteral("context/delete"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("user/CLAUDE.md")},
                                                      {QStringLiteral("base_sha256"), QString()}});
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("not_editable"));
        QVERIFY(QFileInfo::exists(userFile));
    }

    void contextMemory()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        const QString dir = s.sb.home + QStringLiteral("/.claude/projects/")
            + licode::claudeProjectKey(QFileInfo(s.sb.project).canonicalFilePath()) + QStringLiteral("/memory");
        QDir().mkpath(dir);
        writeFile(dir + QStringLiteral("/MEMORY.md"), "- [Tabs](tabs.md)\n");
        writeFile(dir + QStringLiteral("/tabs.md"), "---\nname: tabs-not-spaces\ndescription: The user prefers tabs\n---\n\nTabs.\n");
        writeFile(dir + QStringLiteral("/a-old.md"), "old\n");
        writeFile(s.sb.root.filePath(QStringLiteral("elsewhere.md")), "elsewhere\n");
        QVERIFY(QFile::link(s.sb.root.filePath(QStringLiteral("elsewhere.md")), dir + QStringLiteral("/linked.md")));
        QVERIFY(s.initialize());
        const QString sid = startedId(s.start());
        QVERIFY(s.waitState("idle"));
        const QJsonObject memory = s.result(QStringLiteral("context/get"), {{QStringLiteral("session_id"), sid}}).value(QStringLiteral("memory")).toObject();
        QVERIFY(memory.value(QStringLiteral("exists")).toBool());
        QVERIFY(memory.value(QStringLiteral("folder_display")).toString().startsWith(QLatin1String("~/.claude/projects/")));
        const QJsonArray entries = memory.value(QStringLiteral("entries")).toArray();
        QStringList ids;
        for (const QJsonValue &v : entries)
            ids << v.toObject().value(QStringLiteral("id")).toString();
        QCOMPARE(ids, (QStringList{QStringLiteral("memory/MEMORY.md"), QStringLiteral("memory/a-old.md"), QStringLiteral("memory/tabs.md")}));
        QCOMPARE(entries.at(2).toObject().value(QStringLiteral("title")).toString(), QStringLiteral("tabs-not-spaces"));
        QCOMPARE(entries.at(2).toObject().value(QStringLiteral("description")).toString(), QStringLiteral("The user prefers tabs"));

        const auto sha = [&](const QString &id) {
            return s.result(QStringLiteral("context/read"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), id}}).value(QStringLiteral("sha256")).toString();
        };
        s.result(QStringLiteral("context/write"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("memory/tabs.md")},
                                                   {QStringLiteral("content"), QStringLiteral("Tabs, width 4.\n")}, {QStringLiteral("base_sha256"), sha(QStringLiteral("memory/tabs.md"))}});
        QCOMPARE(readFile(dir + QStringLiteral("/tabs.md")), QByteArray("Tabs, width 4.\n"));
        QJsonObject r = s.call(QStringLiteral("context/delete"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("memory/a-old.md")},
                                                                  {QStringLiteral("base_sha256"), QString(64, QLatin1Char('1'))}});
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("changed_on_disk"));
        QVERIFY(QFileInfo::exists(dir + QStringLiteral("/a-old.md")));
        const qsizetype from = s.notes.size();
        s.result(QStringLiteral("context/delete"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("memory/a-old.md")},
                                                    {QStringLiteral("base_sha256"), sha(QStringLiteral("memory/a-old.md"))}});
        QVERIFY(!QFileInfo::exists(dir + QStringLiteral("/a-old.md")));
        QVERIFY(s.waitNote([](const QJsonObject &n) {
            return n.value(QStringLiteral("method")).toString() == QLatin1String("session/contextChanged")
                && n.value(QStringLiteral("params")).toObject().value(QStringLiteral("sections")).toArray().contains(QStringLiteral("memory"));
        }, 10000, from));
        r = s.call(QStringLiteral("context/delete"), {{QStringLiteral("session_id"), sid}, {QStringLiteral("id"), QStringLiteral("memory/linked.md")},
                                                      {QStringLiteral("base_sha256"), QString()}});
        QCOMPARE(errorData(r).value(QStringLiteral("kind")).toString(), QStringLiteral("unknown_file"));
        QVERIFY(QFileInfo::exists(s.sb.root.filePath(QStringLiteral("elsewhere.md"))));
    }

    void contextConnectorsAreViewOnly()
    {
        Server s(fixture(synthetic("synthetic-interactive.jsonl")));
        const QString project = QFileInfo(s.sb.project).canonicalFilePath();
        writeFile(s.sb.home + QStringLiteral("/.claude.json"),
                  QJsonDocument(QJsonObject{
                      {QStringLiteral("oauthAccount"), QJsonObject{{QStringLiteral("emailAddress"), QStringLiteral("person@example.invalid")}}},
                      {QStringLiteral("mcpServers"), QJsonObject{{QStringLiteral("tracker"), QJsonObject{{QStringLiteral("type"), QStringLiteral("http")},
                                                                                                         {QStringLiteral("url"), QStringLiteral("https://mcp.example.invalid/x")},
                                                                                                         {QStringLiteral("headers"), QJsonObject{{QStringLiteral("Authorization"), QStringLiteral("Bearer hunter2hunter2")}}}}}}},
                      {QStringLiteral("projects"), QJsonObject{{project, QJsonObject{{QStringLiteral("mcpServers"),
                          QJsonObject{{QStringLiteral("localdb"), QJsonObject{{QStringLiteral("command"), QStringLiteral("/opt/db-mcp")},
                                                                               {QStringLiteral("env"), QJsonObject{{QStringLiteral("DB_TOKEN"), QStringLiteral("tok-123456")}}}}}}}}}}}})
                      .toJson());
        writeFile(s.sb.project + QStringLiteral("/.mcp.json"), R"({"mcpServers":{"projtool":{"command":"node","args":["server.js"]}}})");
        const QByteArray before = readFile(s.sb.home + QStringLiteral("/.claude.json"));
        QVERIFY(s.initialize());
        const QString sid = startedId(s.start({{QStringLiteral("trust"), QStringLiteral("open_restricted")}}));
        QVERIFY(s.waitState("idle"));
        const QJsonObject r = s.call(QStringLiteral("context/get"), {{QStringLiteral("session_id"), sid}});
        const QJsonArray servers = r.value(QStringLiteral("result")).toObject().value(QStringLiteral("connectors")).toObject().value(QStringLiteral("servers")).toArray();
        QMap<QString, QJsonObject> byName;
        for (const QJsonValue &v : servers)
            byName.insert(v.toObject().value(QStringLiteral("name")).toString(), v.toObject());
        QCOMPARE(byName.keys(), (QStringList{QStringLiteral("localdb"), QStringLiteral("projtool"), QStringLiteral("tracker")}));
        QCOMPARE(byName.value(QStringLiteral("tracker")).value(QStringLiteral("scope")).toString(), QStringLiteral("user"));
        QCOMPARE(byName.value(QStringLiteral("tracker")).value(QStringLiteral("transport")).toString(), QStringLiteral("http"));
        QCOMPARE(byName.value(QStringLiteral("localdb")).value(QStringLiteral("scope")).toString(), QStringLiteral("local"));
        QCOMPARE(byName.value(QStringLiteral("projtool")).value(QStringLiteral("scope")).toString(), QStringLiteral("project"));
        for (const QJsonObject &k : byName) {
            QCOMPARE(k.value(QStringLiteral("status")).toString(), QStringLiteral("inactive"));
            QVERIFY(k.value(QStringLiteral("reason")).toString().contains(QLatin1String("strict-mcp-config")));
        }
        QVERIFY(byName.value(QStringLiteral("projtool")).value(QStringLiteral("reason")).toString().contains(QLatin1String("Trust project")));
        // Names and transports only: no URL, command, header, environment or account detail.
        const QByteArray out = QJsonDocument(r).toJson();
        for (const char *secret : {"hunter2", "example.invalid", "/opt/db-mcp", "tok-123456", "server.js", "person@"})
            QVERIFY2(!out.contains(secret), secret);
        // The runtime still gets no MCP configuration, and ~/.claude.json is untouched.
        QVERIFY(s.runtimeArgv().contains(QStringLiteral("--strict-mcp-config")));
        QVERIFY(!s.runtimeArgv().contains(QStringLiteral("--mcp-config")));
        QCOMPARE(readFile(s.sb.home + QStringLiteral("/.claude.json")), before);
        QCOMPARE(errorCode(s.call(QStringLiteral("context/enable"), {{QStringLiteral("session_id"), sid}})), -32601);
    }

    void slowRuntimeCheckDoesNotBlockSavedList()
    {
        Server s;
        QVERIFY(s.initialize());
        const QString slow = s.sb.root.path() + QStringLiteral("/slow-claude");
        writeFile(slow,
                  "#!/bin/sh\n"
                  "sleep 0.5\n"
                  "if [ \"$1\" = \"--version\" ]; then echo '2.1.346 (Claude Code)'; exit 0; fi\n"
                  "echo '{\"loggedIn\":true,\"authMethod\":\"oauth\",\"apiProvider\":\"firstParty\"}'\n");
        QVERIFY(QFile::setPermissions(slow, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        const int checkId = s.nextId++;
        const int savedId = s.nextId++;
        s.sendRaw(QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                            {QStringLiteral("id"), checkId},
                                            {QStringLiteral("method"), QStringLiteral("runtime/check")},
                                            {QStringLiteral("params"), QJsonObject{{QStringLiteral("claude_path"), slow}}}})
                      .toJson(QJsonDocument::Compact));
        s.sendRaw(QJsonDocument(QJsonObject{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                                            {QStringLiteral("id"), savedId},
                                            {QStringLiteral("method"), QStringLiteral("saved/list")},
                                            {QStringLiteral("params"), QJsonObject{}}})
                      .toJson(QJsonDocument::Compact));

        QElapsedTimer t;
        t.start();
        while (!s.responses.contains(savedId) && t.elapsed() < 5000)
            s.pump();
        QVERIFY(s.responses.contains(savedId));
        QVERIFY2(!s.responses.contains(checkId), "saved/list should finish before the slow runtime/check");
        QVERIFY(s.responses.value(savedId).value(QStringLiteral("result")).toObject().contains(QStringLiteral("sessions")));

        while (!s.responses.contains(checkId) && t.elapsed() < 10000)
            s.pump();
        QVERIFY(s.responses.contains(checkId));
        const QJsonObject check = s.responses.value(checkId).value(QStringLiteral("result")).toObject();
        QVERIFY(check.value(QStringLiteral("found")).toBool());
        QCOMPARE(check.value(QStringLiteral("version")).toString(), QStringLiteral("2.1.346"));
        QCOMPARE(check.value(QStringLiteral("auth")).toObject().value(QStringLiteral("logged_in")).toBool(), true);
    }

    void argumentParsing()
    {
        Sandbox sb;
        Run r = runLicode({QStringLiteral("app-server"), QStringLiteral("--json")}, sb.env(), sb.project);
        QCOMPARE(r.exitCode, 2);
        r = runLicode({QStringLiteral("--model"), QStringLiteral("haiku"), QStringLiteral("app-server")}, sb.env(), sb.project);
        QCOMPARE(r.exitCode, 2);
        QVERIFY(r.err.contains("subcommand"));
        r = runLicode({QStringLiteral("--help")}, sb.env(), sb.project);
        QVERIFY(r.out.contains("licode app-server"));
    }
};

QTEST_GUILESS_MAIN(TestAppServer)
#include "test_app_server.moc"
