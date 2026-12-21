// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// E10: plan delivery, recovered denials, terminal failures and JSON denial
// records, using `licode -p` against the fake claude and recorded fixtures.

#include "claude/claudeheadlessrun.h"
#include "testutil.h"

#include <QEventLoop>
#include <QTest>

using namespace licode;
using namespace testutil;

namespace {

QProcessEnvironment withFixture(const Sandbox &sb, const QString &fixture, const QByteArray &mode = {})
{
    QProcessEnvironment env = sb.env();
    env.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), fixture);
    if (!mode.isEmpty())
        env.insert(QStringLiteral("FAKE_CLAUDE_MODE"), QString::fromLatin1(mode));
    return env;
}

QStringList runArgv(const Sandbox &sb)
{
    for (const QJsonObject &l : sb.fakeLog()) {
        const QJsonArray argv = l.value(QStringLiteral("argv")).toArray();
        if (!argv.isEmpty() && argv.first().toString() == QLatin1String("-p")) {
            QStringList out;
            for (const QJsonValue &v : argv)
                out << v.toString();
            return out;
        }
    }
    return {};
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

QStringList json(const char *prompt, const char *format = "json", QStringList extra = {})
{
    return QStringList{QStringLiteral("-p"), QString::fromUtf8(prompt), QStringLiteral("--output-format"),
                       QString::fromLatin1(format)} + extra;
}

} // namespace

class TestHeadless : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void recoveredDenialJson()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("edit hello.txt"), withFixture(sb, recorded("e05-manual-deny.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject j = r.json();
        QCOMPARE(j.value(QStringLiteral("status")).toString(), QStringLiteral("success"));
        QCOMPARE(j.value(QStringLiteral("exit_code")).toInt(), 0);
        QCOMPARE(j.value(QStringLiteral("permission_mode")).toString(), QStringLiteral("manual"));
        const QJsonArray denials = j.value(QStringLiteral("denials")).toArray();
        QCOMPARE(denials.size(), 1);
        const QJsonObject d = denials.first().toObject();
        QCOMPARE(d.value(QStringLiteral("tool")).toString(), QStringLiteral("Edit"));
        QCOMPARE(d.value(QStringLiteral("decided_by")).toString(), QStringLiteral("licode"));
        QVERIFY(d.value(QStringLiteral("input")).isObject());
        QVERIFY(j.value(QStringLiteral("denials_complete")).toBool());
        QVERIFY(j.value(QStringLiteral("usage")).toObject().contains(QStringLiteral("tokens")));
        QCOMPARE(j.value(QStringLiteral("usage")).toObject().value(QStringLiteral("cost_source")).toString(),
                 QStringLiteral("estimated by Claude Code"));
        QCOMPARE(j.value(QStringLiteral("runtime")).toObject().value(QStringLiteral("version")).toString(),
                 QStringLiteral("2.1.346"));
        // stdout holds exactly one JSON document; the denial note went to stderr.
        QCOMPARE(r.out.count('\n'), 1);
        QVERIFY(r.err.contains("denied 1 tool call"));

        // Licode denied the request itself, with a deny control_response.
        bool denied = false;
        for (const QJsonObject &m : sentToClaude(sb)) {
            const QJsonObject resp = m.value(QStringLiteral("response")).toObject().value(QStringLiteral("response")).toObject();
            denied |= resp.value(QStringLiteral("behavior")).toString() == QLatin1String("deny");
            QVERIFY(resp.value(QStringLiteral("behavior")).toString() != QLatin1String("allow"));
        }
        QVERIFY(denied);
    }

    void restrictedLaunchArguments()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        runLicode(json("x", "json", {QStringLiteral("--model"), QStringLiteral("haiku")}),
                  withFixture(sb, recorded("e05-manual-deny.jsonl")), sb.project);
        const QStringList argv = runArgv(sb);
        auto valueOf = [&argv](const char *flag) {
            const qsizetype i = argv.indexOf(QLatin1StringView(flag));
            return i >= 0 && i + 1 < argv.size() ? argv.at(i + 1) : QString();
        };
        QCOMPARE(valueOf("--setting-sources"), QStringLiteral("user"));
        QVERIFY(argv.contains(QStringLiteral("--no-session-persistence")));
        QVERIFY(argv.contains(QStringLiteral("--strict-mcp-config")));
        QVERIFY(!argv.contains(QStringLiteral("--include-partial-messages"))); // json output: no deltas needed
        QCOMPARE(valueOf("--permission-mode"), QStringLiteral("manual"));
        QCOMPARE(valueOf("--permission-prompts"), QStringLiteral("host"));
        QCOMPARE(valueOf("--permission-prompt-tool"), QStringLiteral("stdio"));
        QCOMPARE(valueOf("--model"), QStringLiteral("haiku"));
        QVERIFY(!argv.contains(QStringLiteral("--effort")));
        for (const char *forbidden : {"--dangerously-skip-permissions", "--settings", "--mcp-config", "--add-dir",
                                      "--allow-dangerously-skip-permissions"})
            QVERIFY2(!argv.contains(QLatin1StringView(forbidden)), forbidden);
        // The run happens in the project folder; the prompt goes over stdin, never argv.
        QVERIFY(!argv.contains(QStringLiteral("x")));
        bool cwdOk = false;
        for (const QJsonObject &l : sb.fakeLog()) {
            if (l.value(QStringLiteral("argv")).toArray().first().toString() == QLatin1String("-p"))
                cwdOk = l.value(QStringLiteral("cwd")).toString() == QFileInfo(sb.project).canonicalFilePath();
        }
        QVERIFY(cwdOk);
    }

    void effortFlagPassedThrough()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x", "json", {QStringLiteral("--effort"), QStringLiteral("high")}),
                                withFixture(sb, recorded("e05-manual-deny.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QStringList argv = runArgv(sb);
        const qsizetype i = argv.indexOf(QStringLiteral("--effort"));
        QVERIFY(i >= 0 && i + 1 < argv.size());
        QCOMPARE(argv.at(i + 1), QStringLiteral("high"));
        QCOMPARE(r.json().value(QStringLiteral("runtime")).toObject().value(QStringLiteral("effort")).toString(),
                 QStringLiteral("high"));
    }

    void systemPrompt()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const QString prompt = QStringLiteral("Personal\nClaude instructions");
        sb.setSettings({{QStringLiteral("shareSystemPrompt"), false},
                        {QStringLiteral("sharedSystemPrompt"), QStringLiteral("Shared")},
                        {QStringLiteral("claudeSystemPrompt"), prompt}});
        const Run r = runLicode(json("x"), withFixture(sb, recorded("e05-manual-deny.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        QCOMPARE(sentToClaude(sb).first().value(QStringLiteral("request")).toObject()
                     .value(QStringLiteral("appendSystemPrompt")).toString(), prompt);
        QVERIFY(!runArgv(sb).contains(prompt));
    }

    void planDelivered()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("plan it", "json", {QStringLiteral("--permission-mode"), QStringLiteral("plan")}),
                                withFixture(sb, recorded("e05-plan.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject j = r.json();
        QVERIFY(j.value(QStringLiteral("plan_delivered")).toBool());
        QCOMPARE(j.value(QStringLiteral("denials")).toArray().first().toObject().value(QStringLiteral("tool")).toString(),
                 QStringLiteral("ExitPlanMode"));
        QCOMPARE(runArgv(sb).at(runArgv(sb).indexOf(QStringLiteral("--permission-mode")) + 1), QStringLiteral("plan"));
    }

    void acceptEditsMode()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x", "json", {QStringLiteral("--permission-mode"), QStringLiteral("accept-edits")}),
                                withFixture(sb, recorded("e05-accept-edits.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        QCOMPARE(runArgv(sb).at(runArgv(sb).indexOf(QStringLiteral("--permission-mode")) + 1), QStringLiteral("acceptEdits"));
    }

    void autoMode()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x", "json", {QStringLiteral("--permission-mode"), QStringLiteral("auto")}),
                                withFixture(sb, recorded("e05-auto.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QStringList args = runArgv(sb);
        QCOMPARE(args.at(args.indexOf(QStringLiteral("--permission-mode")) + 1), QStringLiteral("auto"));
    }

    void bypassArguments()
    {
        ClaudeRunOptions options;
        QVERIFY(!ClaudeHeadlessRun::claudeArguments(options).contains(QStringLiteral("--allow-dangerously-skip-permissions")));
        options.allowBypassPermissions = true;
        options.mode = PermissionMode::Bypass;
        const QStringList args = ClaudeHeadlessRun::claudeArguments(options);
        QCOMPARE(args.at(args.indexOf(QStringLiteral("--permission-mode")) + 1), QStringLiteral("bypassPermissions"));
        QVERIFY(args.contains(QStringLiteral("--allow-dangerously-skip-permissions")));
    }

    void runtimeReportedDenial()
    {
        // Recorded with --permission-prompts none: Claude denies and reports it.
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x"), withFixture(sb, synthetic("synthetic-claude-denial.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonArray denials = r.json().value(QStringLiteral("denials")).toArray();
        QCOMPARE(denials.size(), 1);
        QCOMPARE(denials.first().toObject().value(QStringLiteral("decided_by")).toString(), QStringLiteral("claude"));
        QVERIFY(denials.first().toObject().value(QStringLiteral("input")).isObject()); // filled from the result
    }

    void textFormat()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("x")}, withFixture(sb, recorded("e05-manual-deny.jsonl")),
                                sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(!r.out.trimmed().isEmpty());
        QVERIFY(!r.out.startsWith('{')); // the result text, not JSON
        QVERIFY(r.err.startsWith("licode: "));
    }

    void streamJsonFormat()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x", "stream-json"), withFixture(sb, recorded("e05-manual-deny.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QList<QJsonObject> lines = r.jsonLines();
        QVERIFY(lines.size() > 4);
        QCOMPARE(lines.first().value(QStringLiteral("type")).toString(), QStringLiteral("run_started"));
        QCOMPARE(lines.last().value(QStringLiteral("type")).toString(), QStringLiteral("result"));
        QStringList types;
        qint64 lastSeq = -1;
        for (const QJsonObject &l : lines) {
            QCOMPARE(l.value(QStringLiteral("schema")).toInt(), 1);
            types << l.value(QStringLiteral("type")).toString();
            if (l.contains(QStringLiteral("seq")) && l.value(QStringLiteral("type")).toString() != QLatin1String("result")) {
                QVERIFY(l.value(QStringLiteral("seq")).toInteger() > lastSeq);
                lastSeq = l.value(QStringLiteral("seq")).toInteger();
            }
        }
        QVERIFY(runArgv(sb).contains(QStringLiteral("--include-partial-messages")));
        for (const char *t : {"session_started", "tool_call", "tool_result", "approval_requested", "approval_denied",
                              "usage", "turn_completed", "runtime_exited"})
            QVERIFY2(types.contains(QLatin1StringView(t)), t);
        QVERIFY(!types.contains(QStringLiteral("raw")));
        // Every stdout line is JSON.
        QCOMPARE(qsizetype(r.out.count('\n')), lines.size());
    }

    // Probes and the run get the allowlisted environment, nothing from the
    // launching shell that could change provider, credentials or behavior.
    void environmentIsFiltered()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = withFixture(sb, recorded("e05-manual-deny.jsonl"));
        env.insert(QStringLiteral("ANTHROPIC_API_KEY"), QStringLiteral("sk-ant-api03-SYNTHETICENVKEY0000"));
        env.insert(QStringLiteral("ANTHROPIC_BASE_URL"), QStringLiteral("http://127.0.0.1:9"));
        env.insert(QStringLiteral("CLAUDE_CODE_USE_BEDROCK"), QStringLiteral("1"));
        env.insert(QStringLiteral("NODE_OPTIONS"), QStringLiteral("--require ./evil.js"));
        env.insert(QStringLiteral("HTTPS_PROXY"), QStringLiteral("http://127.0.0.1:9"));
        const QString projectBin = sb.project + QStringLiteral("/bin");
        QDir().mkpath(projectBin);
        env.insert(QStringLiteral("PATH"), projectBin + QStringLiteral(":/usr/bin"));
        const Run r = runLicode(json("x"), env, sb.project);
        QCOMPARE(r.exitCode, 0);
        int launches = 0;
        for (const QJsonObject &l : sb.fakeLog()) {
            if (!l.contains(QStringLiteral("env")))
                continue;
            ++launches; // --version probe and the run
            const QJsonObject e = l.value(QStringLiteral("env")).toObject();
            for (const QString &k : e.keys()) {
                QVERIFY2(!k.startsWith(QLatin1String("ANTHROPIC")) && !k.startsWith(QLatin1String("CLAUDE"))
                             && !k.startsWith(QLatin1String("NODE_")) && !k.startsWith(QLatin1String("FAKE_"))
                             && k != QLatin1String("HTTPS_PROXY"),
                         qPrintable(k));
            }
            QCOMPARE(e.value(QStringLiteral("PATH")).toString(), QStringLiteral("/usr/bin"));
            QCOMPARE(e.value(QStringLiteral("HOME")).toString(), sb.home);
        }
        QCOMPARE(launches, 2);
    }

    void doctorNamesDroppedVariables()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("ANTHROPIC_API_KEY"), QStringLiteral("sk-ant-api03-SYNTHETICENVKEY0000"));
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, env, sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(r.out.contains("not passed to the runtimes: ANTHROPIC_API_KEY"));
        QVERIFY(!r.out.contains("SYNTHETICENVKEY"));
        for (const QJsonObject &l : sb.fakeLog())
            QVERIFY(!l.value(QStringLiteral("env")).toObject().contains(QStringLiteral("ANTHROPIC_API_KEY")));
    }

    void initializeRejected()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x"), withFixture(sb, synthetic("synthetic-init-error.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 5);
        QVERIFY(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString().contains(
            QStringLiteral("rejected the startup handshake")));
        for (const QJsonObject &m : sentToClaude(sb))
            QVERIFY(m.value(QStringLiteral("type")).toString() != QLatin1String("user")); // the prompt never left
    }

    void resultBeforePrompt()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x"), withFixture(sb, synthetic("synthetic-result-before-prompt.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 5);
        QVERIFY(!r.json().value(QStringLiteral("denials_complete")).toBool());
    }

    void projectProfileDirectoriesBlockLaunchAndProbes()
    {
        Sandbox sb;
        const QString alias = sb.root.filePath(QStringLiteral("project-alias"));
        QVERIFY(QFile::link(sb.project, alias));
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("HOME"), sb.project);
        // Keep Licode's own config outside the workspace while testing the runtime's profile.
        sb.setClaudePath(fakeClaude());
        env.insert(QStringLiteral("XDG_STATE_HOME"), alias + QStringLiteral("/not-created/state"));

        const Run headless = runLicode(json("x"), env, sb.project);
        QCOMPARE(headless.exitCode, 7);
        QVERIFY(headless.err.contains("HOME") && headless.err.contains("XDG_STATE_HOME"));

        const Run doctor = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, env, sb.project);
        QCOMPARE(doctor.exitCode, 1);
        const auto claude = doctor.json().value(QStringLiteral("backends")).toObject()
                                .value(QStringLiteral("claude")).toObject();
        QCOMPARE(claude.value(QStringLiteral("status")).toString(), QStringLiteral("unsafe_runtime_environment"));
        QVERIFY(sb.fakeLog().isEmpty());
    }

    // A project's shell pointing Licode's own configuration into the project:
    // nothing is read from there and nothing starts.
    void projectConfigDirectoryIsNotRead()
    {
        Sandbox sb;
        const QString xdg = sb.project + QStringLiteral("/.xdg");
        // A config that picks the fake runtime, and a broken settings file:
        // read first, it would give exit 1 (config_error) instead of 7.
        Sandbox decoy;
        decoy.config = xdg;
        decoy.setClaudePath(fakeClaude());
        decoy.setSettings({{QStringLiteral("allowBypassPermissions"), QStringLiteral("yes")}});
        QProcessEnvironment env = withFixture(sb, recorded("e05-manual-deny.jsonl"));
        env.insert(QStringLiteral("XDG_CONFIG_HOME"), xdg);

        Run r = runLicode(json("x", "json", {QStringLiteral("--permission-mode"), QStringLiteral("bypass")}), env, sb.project);
        QCOMPARE(r.exitCode, 7);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("unsafe_runtime_environment"));
        r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, env, sb.project);
        QCOMPARE(r.exitCode, 1);
        const QJsonObject j = r.json();
        QVERIFY(j.value(QStringLiteral("config_directory")).isNull());
        QVERIFY(!r.out.contains("allowBypassPermissions"));
        QVERIFY(!r.out.contains(".xdg/licode"));
        QVERIFY(sb.fakeLog().isEmpty()); // no probe, no run

        // HOME inside the project with no XDG_CONFIG_HOME: Licode would read
        // HOME/.config/licode.
        env.remove(QStringLiteral("XDG_CONFIG_HOME"));
        env.insert(QStringLiteral("HOME"), sb.project);
        QCOMPARE(runLicode(json("x"), env, sb.project).exitCode, 7);
        QVERIFY(sb.fakeLog().isEmpty());
    }

    void resultBeforePromptStreamJson()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x", "stream-json"), withFixture(sb, synthetic("synthetic-result-before-prompt.jsonl")),
                                sb.project);
        QCOMPARE(r.exitCode, 5);
        const auto lines = r.jsonLines();
        for (const auto &line : lines)
            QVERIFY(line.value(QStringLiteral("type")).toString() != QLatin1String("turn_completed"));
        QCOMPARE(lines.last().value(QStringLiteral("status")).toString(), QStringLiteral("error"));
    }

    void malformedResultTextShowsNothing()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("x")},
                                withFixture(sb, synthetic("synthetic-malformed-result.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 1);
        QVERIFY2(r.out.isEmpty(), r.out.constData()); // "looks fine" is untrusted
        QVERIFY(r.err.contains("malformed result"));
    }

    void malformedResult()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const auto env = withFixture(sb, synthetic("synthetic-malformed-result.jsonl"));
        const Run r = runLicode(json("x", "stream-json"), env, sb.project);
        QCOMPARE(r.exitCode, 1);
        const auto lines = r.jsonLines();
        QVERIFY(!lines.isEmpty());
        for (const auto &line : lines)
            QVERIFY(line.value(QStringLiteral("type")).toString() != QLatin1String("turn_completed"));
        const auto result = lines.last();
        QCOMPARE(result.value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("invalid_result"));
        QVERIFY(!result.value(QStringLiteral("denials_complete")).toBool());
    }

    // Output before the initialize response (an init message, an unrelated
    // control response) does not release the prompt or stop the deadline.
    void noiseIsNotReadiness()
    {
        QTemporaryDir tmp;
        ClaudeRunOptions o;
        o.executable = fakeClaude();
        o.workingDirectory = tmp.path();
        o.prompt = QStringLiteral("x");
        o.handshakeTimeoutMs = 500;
        o.environment = QProcessEnvironment::systemEnvironment();
        o.environment.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), synthetic("synthetic-noise-no-init.jsonl"));
        o.environment.insert(QStringLiteral("FAKE_CLAUDE_LOG"), tmp.filePath(QStringLiteral("log")));
        ClaudeHeadlessRun run(o);
        QEventLoop loop;
        connect(&run, &ClaudeHeadlessRun::finished, &loop, &QEventLoop::quit);
        run.start();
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        QVERIFY(run.isFinished());
        QCOMPARE(int(run.outcome().code), 5);
        QFile log(tmp.filePath(QStringLiteral("log")));
        QVERIFY(log.open(QIODevice::ReadOnly));
        QVERIFY(!log.readAll().contains("\\\"type\\\":\\\"user\\\""));
    }

    void authFailure()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x"), withFixture(sb, synthetic("synthetic-auth-failure.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 4);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("auth_failed"));
    }

    void unclassifiedRuntimeError()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x"), withFixture(sb, synthetic("synthetic-runtime-error.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 1);
        QCOMPARE(r.json().value(QStringLiteral("status")).toString(), QStringLiteral("error"));
        QVERIFY(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString().contains(
            QStringLiteral("maximum number of turns")));
    }

    void missingResult()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x"), withFixture(sb, recorded("e05-manual-deny.jsonl"), "crash"), sb.project);
        QCOMPARE(r.exitCode, 1);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("missing_result"));
        QVERIFY(!r.json().value(QStringLiteral("denials_complete")).toBool());
    }

    void modeNotPreserved()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x"), withFixture(sb, synthetic("synthetic-mode-mismatch.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 6);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("mode_not_preserved"));
    }

    void noisyRuntime()
    {
        // Stderr chatter, malformed and unknown stdout lines, split writes.
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        Run r = runLicode(json("x"), withFixture(sb, recorded("e05-manual-deny.jsonl"), "noise"), sb.project);
        QCOMPARE(r.exitCode, 0);
        QVERIFY(!r.err.contains("diagnostic chatter")); // runtime stderr is not forwarded on success
        r = runLicode(json("x", "stream-json"), withFixture(sb, recorded("e05-manual-deny.jsonl"), "chunked"), sb.project);
        QCOMPARE(r.exitCode, 0);
        QCOMPARE(r.jsonLines().last().value(QStringLiteral("status")).toString(), QStringLiteral("success"));
    }

    void interruptWithCtrlC()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode(json("x", "stream-json"), withFixture(sb, recorded("e05-interrupt-stream.jsonl")), sb.project,
                                "session_started", [](QProcess &p) { ::kill(pid_t(p.processId()), SIGINT); });
        QCOMPARE(r.exitCode, 130);
        QCOMPARE(r.jsonLines().last().value(QStringLiteral("status")).toString(), QStringLiteral("interrupted"));
        bool interruptSent = false;
        for (const QJsonObject &m : sentToClaude(sb))
            interruptSent |= m.value(QStringLiteral("request")).toObject().value(QStringLiteral("subtype")).toString()
                == QLatin1String("interrupt");
        QVERIFY(interruptSent);
    }

    void refusedModes()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const auto env = withFixture(sb, recorded("e05-manual-deny.jsonl"));
        Run r = runLicode(json("x", "json", {QStringLiteral("--permission-mode"), QStringLiteral("bypass")}), env, sb.project);
        QCOMPARE(r.exitCode, 3);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("bypass_not_allowed"));
        QVERIFY(runArgv(sb).isEmpty());
    }

    void unverifiedVersionRefused()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = withFixture(sb, recorded("e05-manual-deny.jsonl"));
        env.insert(QStringLiteral("FAKE_CLAUDE_VERSION"), QStringLiteral("2.0.1 (Claude Code)"));
        const Run r = runLicode(json("x"), env, sb.project);
        QCOMPARE(r.exitCode, 5);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("unverified_version"));
        QVERIFY(runArgv(sb).isEmpty());
    }

    void unreadableVersionRefused()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = withFixture(sb, recorded("e05-manual-deny.jsonl"));
        env.insert(QStringLiteral("FAKE_CLAUDE_VERSION"), QStringLiteral("unexpected output"));
        const Run r = runLicode(json("x"), env, sb.project);
        QCOMPARE(r.exitCode, 5);
        QCOMPARE(r.json().value(QStringLiteral("runtime")).toObject().value(QStringLiteral("version_status")).toString(),
                 QStringLiteral("refused"));
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("unverified_version"));
        QVERIFY(runArgv(sb).isEmpty());
    }

    void unverifiedPatchRuns()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QProcessEnvironment env = withFixture(sb, recorded("e05-manual-deny.jsonl"));
        env.insert(QStringLiteral("FAKE_CLAUDE_VERSION"), QStringLiteral("2.1.999 (Claude Code)"));
        const Run r = runLicode(json("x"), env, sb.project);
        QCOMPARE(r.exitCode, 0);
        QCOMPARE(r.json().value(QStringLiteral("runtime")).toObject().value(QStringLiteral("version_status")).toString(),
                 QStringLiteral("unverified"));
        QVERIFY(r.err.contains("not verified with Licode"));
    }

    void backendMissing()
    {
        Sandbox sb;
        sb.setClaudePath(QStringLiteral("/no/such/claude"));
        const Run r = runLicode(json("x"), sb.env(), sb.project);
        QCOMPARE(r.exitCode, 5);
    }

    void invalidArguments()
    {
        Sandbox sb;
        Run r = runLicode({QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--permission-mode"), QStringLiteral("yolo")},
                          sb.env(), sb.project);
        QCOMPARE(r.exitCode, 2);
        QVERIFY(r.out.isEmpty());
        r = runLicode({QStringLiteral("-C"), QStringLiteral("./missing"), QStringLiteral("-p"), QStringLiteral("x")}, sb.env(),
                      sb.project);
        QCOMPARE(r.exitCode, 2);
        r = runLicode({}, sb.env(), sb.project); // interactive without a terminal
        QCOMPARE(r.exitCode, 2);
        QVERIFY(r.err.contains("-p"));
    }

    void ignoredProjectSourcesReported()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        QFile claudeMd(sb.project + QStringLiteral("/CLAUDE.md"));
        QVERIFY(claudeMd.open(QIODevice::WriteOnly));
        claudeMd.close();
        QDir().mkpath(sb.project + QStringLiteral("/.claude"));
        QFile settings(sb.project + QStringLiteral("/.claude/settings.json"));
        QVERIFY(settings.open(QIODevice::WriteOnly));
        settings.write(R"({"hooks":{"SessionStart":[{"hooks":[{"type":"command","command":"touch /tmp/never"}]}]}})");
        settings.close();
        const Run r = runLicode(json("x"), withFixture(sb, recorded("e05-manual-deny.jsonl")), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject pc = r.json().value(QStringLiteral("project_configuration")).toObject();
        QCOMPARE(pc.value(QStringLiteral("mode")).toString(), QStringLiteral("restricted"));
        const QByteArray ignored = QJsonDocument(pc.value(QStringLiteral("ignored_sources")).toArray()).toJson();
        QVERIFY(ignored.contains("CLAUDE.md") && ignored.contains(".claude/settings.json"));
    }

    // The adapter directly: a runtime that never answers.
    void handshakeTimeout()
    {
        ClaudeRunOptions o;
        o.executable = fakeClaude();
        o.workingDirectory = QDir::tempPath();
        o.prompt = QStringLiteral("x");
        o.handshakeTimeoutMs = 300;
        o.environment = QProcessEnvironment::systemEnvironment();
        o.environment.insert(QStringLiteral("FAKE_CLAUDE_MODE"), QStringLiteral("hang"));
        o.environment.remove(QStringLiteral("FAKE_CLAUDE_LOG"));
        ClaudeHeadlessRun run(o);
        QEventLoop loop;
        connect(&run, &ClaudeHeadlessRun::finished, &loop, &QEventLoop::quit);
        run.start();
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        QVERIFY(run.isFinished());
        QCOMPARE(int(run.outcome().code), 5);
    }

    void startFailure()
    {
        ClaudeRunOptions o;
        o.executable = QStringLiteral("/no/such/claude");
        o.workingDirectory = QDir::tempPath();
        o.prompt = QStringLiteral("x");
        ClaudeHeadlessRun run(o);
        QEventLoop loop;
        connect(&run, &ClaudeHeadlessRun::finished, &loop, &QEventLoop::quit);
        run.start();
        if (!run.isFinished()) {
            QTimer::singleShot(5000, &loop, &QEventLoop::quit);
            loop.exec();
        }
        QCOMPARE(int(run.outcome().code), 5);
    }
};

QTEST_GUILESS_MAIN(TestHeadless)
#include "test_headless.moc"
