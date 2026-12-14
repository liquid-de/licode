// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "arguments.h"
#include "claude/claudeoutcome.h"
#include "claude/claudeversion.h"
#include "events.h"
#include "permissionmode.h"
#include "redactor.h"
#include "testutil.h"

#include <QJsonArray>
#include <QTest>

using namespace licode;

class TestCore : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void permissionModes()
    {
        for (const QString &name : permissionModeNames())
            QCOMPARE(permissionModeName(*parsePermissionMode(name)), name);
        QVERIFY(!parsePermissionMode(QStringLiteral("acceptEdits"))); // CLI spelling only
        QVERIFY(!parsePermissionMode(QStringLiteral("default")));
    }

    void eventSerialization()
    {
        SessionRecord record;
        record.append(EventType::Text, {{QStringLiteral("text"), QStringLiteral("hi")}});
        const Event &e = record.append(EventType::ToolCall, {{QStringLiteral("tool"), QStringLiteral("Read")}});
        QCOMPARE(e.seq, 2);
        const QJsonObject j = e.toJson();
        QCOMPARE(j.value(QStringLiteral("schema")).toInt(), kEventSchemaVersion);
        QCOMPARE(j.value(QStringLiteral("type")).toString(), QStringLiteral("tool_call"));
        QCOMPARE(j.value(QStringLiteral("seq")).toInt(), 2);
        QCOMPARE(j.value(QStringLiteral("tool")).toString(), QStringLiteral("Read"));
        QCOMPARE(record.events().size(), 2);
    }

    void redactText_data()
    {
        QTest::addColumn<QString>("input");
        QTest::addColumn<QString>("secret");
        QTest::newRow("anthropic") << QStringLiteral("key sk-ant-api03-abcdefghijklmnop rest") << QStringLiteral("abcdefghijklmnop");
        QTest::newRow("openai") << QStringLiteral("sk-proj-ABCDEFGHIJKLMNOPQRSTUV123") << QStringLiteral("ABCDEFGHIJKLMNOPQRSTUV");
        QTest::newRow("bearer") << QStringLiteral("curl -H 'Authorization: Bearer tok3n-value-12345'") << QStringLiteral("tok3n-value-12345");
        QTest::newRow("bearer-bare") << QStringLiteral("use Bearer abcdefgh12345678 now") << QStringLiteral("abcdefgh12345678");
        QTest::newRow("password") << QStringLiteral("password=hunter2xyz") << QStringLiteral("hunter2xyz");
        QTest::newRow("api_key-json") << QStringLiteral("{\"api_key\": \"zzzsecretzzz\"}") << QStringLiteral("zzzsecretzzz");
        QTest::newRow("github") << QStringLiteral("ghp_abcdefghijklmnopqrstuvwxyz0123") << QStringLiteral("abcdefghijklmnopqrstuvwxyz0123");
        QTest::newRow("aws") << QStringLiteral("AKIAABCDEFGHIJKLMNOP") << QStringLiteral("ABCDEFGHIJKLMNOP");
        QTest::newRow("url") << QStringLiteral("https://user:pa55word@example.invalid/x") << QStringLiteral("pa55word");
        QTest::newRow("jwt") << QStringLiteral("eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.dozjgNryP4J3jVmNHl0w5N")
                             << QStringLiteral("dozjgNryP4J3jVmNHl0w5N");
        QTest::newRow("pem") << QStringLiteral("-----BEGIN RSA PRIVATE KEY-----\nMIIEsecretbody\n-----END RSA PRIVATE KEY-----")
                             << QStringLiteral("MIIEsecretbody");
    }

    void redactText()
    {
        QFETCH(QString, input);
        QFETCH(QString, secret);
        const QString out = Redactor::redact(input);
        QVERIFY2(!out.contains(secret), qPrintable(out));
        QVERIFY(out.contains(Redactor::kMask));
    }

    void redactKeepsOrdinaryText()
    {
        const QString text = QStringLiteral("input_tokens: 42, the password field is empty, see token budget");
        QCOMPARE(Redactor::redact(text), text);
    }

    void redactJsonKeys()
    {
        const QJsonObject in{{QStringLiteral("accessToken"), QStringLiteral("abc")},
                             {QStringLiteral("input_tokens"), 12},
                             {QStringLiteral("nested"), QJsonObject{{QStringLiteral("client-secret"), QStringLiteral("s")}}},
                             {QStringLiteral("note"), QStringLiteral("Bearer abcdefgh12345678")}};
        const QJsonObject out = Redactor::redact(QJsonValue(in)).toObject();
        QCOMPARE(out.value(QStringLiteral("accessToken")).toString(), Redactor::kMask);
        QCOMPARE(out.value(QStringLiteral("input_tokens")).toInt(), 12);
        QCOMPARE(out.value(QStringLiteral("nested")).toObject().value(QStringLiteral("client-secret")).toString(),
                 Redactor::kMask);
        QVERIFY(!out.value(QStringLiteral("note")).toString().contains(QStringLiteral("abcdefgh12345678")));
    }

    void streamRedactorAcrossChunks()
    {
        StreamRedactor s;
        QString out;
        for (const char *chunk : {"Here: Authorization: Bea", "rer abcdefgh", "12345678\nnext ", "line sk-ant-", "api03-ZZZZZZZZZZ"})
            out += s.push(QString::fromLatin1(chunk));
        out += s.finish();
        QVERIFY2(!out.contains(QStringLiteral("abcdefgh12345678")), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("ZZZZZZZZZZ")), qPrintable(out));
        QVERIFY(out.startsWith(QStringLiteral("Here: ")));
        QVERIFY(out.contains(QStringLiteral("next line ")));
    }

    void streamRedactorHoldsPrivateKey()
    {
        StreamRedactor s;
        QString out = s.push(QStringLiteral("before\n-----BEGIN PRIVATE KEY-----\nAAAAsecret\n"));
        QVERIFY(!out.contains(QStringLiteral("AAAAsecret")));
        out += s.push(QStringLiteral("-----END PRIVATE KEY-----\nafter\n"));
        out += s.finish();
        QVERIFY(!out.contains(QStringLiteral("AAAAsecret")));
        QVERIFY(out.contains(QStringLiteral("before")) && out.contains(QStringLiteral("after")));
    }

    void claudeVersions()
    {
        QCOMPARE(parseClaudeVersion(QStringLiteral("2.1.346 (Claude Code)"))->text(), QStringLiteral("2.1.346"));
        QVERIFY(!parseClaudeVersion(QStringLiteral("Claude Code")));
        QVERIFY(isClaudeVersionTested(*parseClaudeVersion(QStringLiteral("2.1.346"))));
        QVERIFY(!isClaudeVersionTested(*parseClaudeVersion(QStringLiteral("2.1.347"))));
        QVERIFY(!isClaudeVersionTested(*parseClaudeVersion(QStringLiteral("3.0.0"))));
    }

    // No weaker fallback: unsupported modes stay unsupported.
    void claudeModeSupport()
    {
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::Manual).supported);
        QCOMPARE(claudeHeadlessModeSupport(PermissionMode::Manual).reportedMode, QStringLiteral("default"));
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::AcceptEdits).supported);
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::Plan).supported);
        QVERIFY(!claudeHeadlessModeSupport(PermissionMode::Auto).supported);
        QVERIFY(!claudeHeadlessModeSupport(PermissionMode::Bypass).supported);
        QVERIFY(!claudeHeadlessModeSupport(PermissionMode::Auto).reason.isEmpty());
    }

    void outcomes_data()
    {
        QTest::addColumn<QJsonObject>("result");
        QTest::addColumn<bool>("hasResult");
        QTest::addColumn<bool>("interrupted");
        QTest::addColumn<int>("code");
        const auto ok = QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")}, {QStringLiteral("is_error"), false}};
        QTest::newRow("success") << ok << true << false << 0;
        QTest::newRow("recovered-denial")
            << QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")}, {QStringLiteral("is_error"), false},
                           {QStringLiteral("permission_denials"), QJsonArray{QJsonObject{{QStringLiteral("tool_name"), QStringLiteral("Edit")}}}}}
            << true << false << 0;
        QTest::newRow("success-flag-but-error")
            << QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")}, {QStringLiteral("is_error"), true}}
            << true << false << 1;
        QTest::newRow("auth")
            << QJsonObject{{QStringLiteral("is_error"), true}, {QStringLiteral("api_error"), QStringLiteral("no_credential")}}
            << true << false << 4;
        const auto aborted = QJsonObject{{QStringLiteral("subtype"), QStringLiteral("error_during_execution")},
                                         {QStringLiteral("is_error"), true},
                                         {QStringLiteral("terminal_reason"), QStringLiteral("aborted_streaming")}};
        QTest::newRow("interrupted") << aborted << true << true << 130;
        QTest::newRow("aborted-not-by-us") << aborted << true << false << 1;
        QTest::newRow("success-despite-interrupt") << ok << true << true << 0;
        QTest::newRow("no-result") << QJsonObject{} << false << false << 1;
        QTest::newRow("no-result-interrupted") << QJsonObject{} << false << true << 130;
        QTest::newRow("unknown-api-error")
            << QJsonObject{{QStringLiteral("is_error"), true}, {QStringLiteral("api_error"), QStringLiteral("overloaded")}}
            << true << false << 1;
    }

    void outcomes()
    {
        QFETCH(QJsonObject, result);
        QFETCH(bool, hasResult);
        QFETCH(bool, interrupted);
        QFETCH(int, code);
        ClaudeOutcomeInput in;
        if (hasResult)
            in.result = result;
        in.interruptRequested = interrupted;
        QCOMPARE(int(classifyClaudeOutcome(in).code), code);
    }

    void adapterFailures()
    {
        ClaudeOutcomeInput in;
        in.startFailed = true;
        QCOMPARE(int(classifyClaudeOutcome(in).code), 5);
        in = {};
        in.handshakeTimedOut = true;
        QCOMPARE(int(classifyClaudeOutcome(in).code), 5);
        in = {};
        in.modeNotPreserved = true;
        QCOMPARE(int(classifyClaudeOutcome(in).code), 6);
    }

    void arguments_data()
    {
        QTest::addColumn<QStringList>("args");
        QTest::addColumn<int>("kind");
        QTest::addColumn<bool>("error");
        using K = cli::Request::Kind;
        QTest::newRow("print") << QStringList{QStringLiteral("-p"), QStringLiteral("hi")} << int(K::Print) << false;
        QTest::newRow("prompt-looks-like-flag") << QStringList{QStringLiteral("-p"), QStringLiteral("--help")} << int(K::Print) << false;
        QTest::newRow("prompt-is-doctor") << QStringList{QStringLiteral("-p"), QStringLiteral("doctor")} << int(K::Print) << false;
        QTest::newRow("doctor") << QStringList{QStringLiteral("doctor")} << int(K::Doctor) << false;
        QTest::newRow("doctor-json") << QStringList{QStringLiteral("doctor"), QStringLiteral("--json")} << int(K::Doctor) << false;
        QTest::newRow("doctor-extra") << QStringList{QStringLiteral("doctor"), QStringLiteral("x")} << int(K::Doctor) << true;
        QTest::newRow("unknown-flag") << QStringList{QStringLiteral("--frobnicate")} << 0 << true;
        QTest::newRow("bad-mode") << QStringList{QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--permission-mode"), QStringLiteral("yolo")} << 0 << true;
        QTest::newRow("bad-format") << QStringList{QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--output-format=xml")} << 0 << true;
        QTest::newRow("empty-prompt") << QStringList{QStringLiteral("-p"), QString()} << 0 << true;
        QTest::newRow("missing-prompt") << QStringList{QStringLiteral("-p")} << 0 << true;
        QTest::newRow("extra-positional") << QStringList{QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("y")} << 0 << true;
        QTest::newRow("bad-dir") << QStringList{QStringLiteral("-C"), QStringLiteral("/no/such/dir"), QStringLiteral("-p"), QStringLiteral("x")} << 0 << true;
        QTest::newRow("interactive") << QStringList{} << int(K::Interactive) << false;
        QTest::newRow("mode-without-p") << QStringList{QStringLiteral("--permission-mode"), QStringLiteral("plan")} << 0 << true;
    }

    void arguments()
    {
        QFETCH(QStringList, args);
        QFETCH(int, kind);
        QFETCH(bool, error);
        const cli::Request r = cli::parseArguments(args);
        QCOMPARE(!r.error.isEmpty(), error);
        if (!error)
            QCOMPARE(int(r.kind), kind);
    }

    void argumentDefaults()
    {
        const cli::Request r = cli::parseArguments({QStringLiteral("-p"), QStringLiteral("x")});
        QCOMPARE(r.mode, PermissionMode::Manual);
        QCOMPARE(r.format, cli::OutputFormat::Text);
        const cli::Request s = cli::parseArguments({QStringLiteral("--permission-mode=plan"), QStringLiteral("-p"),
                                                    QStringLiteral("x"), QStringLiteral("--output-format"),
                                                    QStringLiteral("stream-json")});
        QCOMPARE(s.mode, PermissionMode::Plan);
        QCOMPARE(s.format, cli::OutputFormat::StreamJson);
    }
};

QTEST_GUILESS_MAIN(TestCore)
#include "test_core.moc"
