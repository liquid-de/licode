// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "arguments.h"
#include "agentsession.h"
#include "claude/claudechoices.h"
#include "claude/claudeoutcome.h"
#include "claude/claudeversion.h"
#include "runtimeversion.h"
#include "config.h"
#include "effort.h"
#include "events.h"
#include "project.h"
#include "permissionmode.h"
#include "import/runtimestores.h"
#include "redactor.h"
#include "runtimeenvironment.h"
#include "sessioncontext.h"
#include "sessionstore.h"
#include "sessionnamer.h"
#include "testutil.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <unistd.h>

using namespace licode;

class TestCore : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void sessionNamerCleanName()
    {
        using licode::cli::SessionNamer;
        QCOMPARE(SessionNamer::cleanName(QStringLiteral("\n  **Title:** \"Fix dock blur\".\nextra")), QStringLiteral("Fix dock blur"));
        QCOMPARE(SessionNamer::cleanName(QStringLiteral("# Session name: `Archive sessions`")), QStringLiteral("Archive sessions"));
        QCOMPARE(SessionNamer::cleanName(QStringLiteral(" \n\t\n")), QString());
        const QString longName = SessionNamer::cleanName(QString(QStringLiteral("word ")).repeated(30));
        QVERIFY(longName.size() <= SessionNamer::kMaxNameChars);
        QVERIFY(longName.endsWith(QLatin1String("word")));
        QVERIFY(!SessionNamer::systemPrompt({}).contains(QLatin1String("naming rules")));
        QVERIFY(SessionNamer::systemPrompt(QStringLiteral("  Use English. ")).endsWith(QLatin1String("\nUse English.")));
        QVERIFY(SessionNamer::userMessage(QStringLiteral("Do it"), {}).contains(QLatin1String("<first_request>\nDo it\n")));
        QVERIFY(!SessionNamer::userMessage(QStringLiteral("Do it"), {}).contains(QLatin1String("first_reply")));
    }

    void sessionNamingSettings()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        licode::UserConfig c = licode::loadUserConfig(dir.path());
        QVERIFY(c.sessionNaming);
        QVERIFY(c.sessionNamingPrompt.isEmpty());
        c.sessionNaming = false;
        c.sessionNamingPrompt = QStringLiteral("Start with the repo name");
        QString error;
        QVERIFY2(licode::saveUserSettings(c, &error, dir.path()), qPrintable(error));
        const licode::UserConfig loaded = licode::loadUserConfig(dir.path());
        QVERIFY(!loaded.sessionNaming);
        QCOMPARE(loaded.sessionNamingPrompt, QStringLiteral("Start with the repo name"));
        QVERIFY(loaded.problems.isEmpty());
    }

    void structuredQuestions()
    {
        Approval a;
        a.tool = QStringLiteral("AskUserQuestion");
        const QJsonArray options{QJsonObject{{QStringLiteral("label"), QStringLiteral("First")}},
                                 QJsonObject{{QStringLiteral("label"), QStringLiteral("Second")}}};
        const QJsonObject first{{QStringLiteral("id"), QStringLiteral("one")},
                                {QStringLiteral("question"), QStringLiteral("Which?")},
                                {QStringLiteral("options"), options}};
        QJsonObject second{{QStringLiteral("id"), QStringLiteral("two")},
                           {QStringLiteral("question"), QStringLiteral("Anything else?")},
                           {QStringLiteral("multiSelect"), true},
                           {QStringLiteral("options"), options}};
        a.input = {{QStringLiteral("questions"), QJsonArray{first, second}}};
        const QJsonArray answers{QJsonArray{1}, QJsonArray{0, QStringLiteral("Custom")}};
        const auto claude = questionAnswers(a, answers);
        QVERIFY(claude);
        QCOMPARE(claude->value(QStringLiteral("Which?")).toString(), QStringLiteral("Second"));
        QCOMPARE(claude->value(QStringLiteral("Anything else?")).toString(), QStringLiteral("First, Custom"));
        QVERIFY(!questionAnswers(a, QJsonArray{QJsonArray{2}, QJsonArray{0}}));
        QVERIFY(!questionAnswers(a, QJsonArray{QJsonArray{0, 1}, QJsonArray{0}}));
        QVERIFY(!questionAnswers(a, QJsonArray{QJsonArray{0}}));

        a.runtime = Runtime::Codex;
        a.tool = QStringLiteral("request_user_input");
        second.remove(QStringLiteral("multiSelect"));
        a.input = {{QStringLiteral("questions"), QJsonArray{first, second}}};
        const auto codex = questionAnswers(a, QJsonArray{QJsonArray{1}, QJsonArray{QStringLiteral("Custom")}});
        QVERIFY(codex);
        QCOMPARE(codex->value(QStringLiteral("one")).toObject().value(QStringLiteral("answers")).toArray(),
                 QJsonArray{QStringLiteral("Second")});
        QCOMPARE(codex->value(QStringLiteral("two")).toObject().value(QStringLiteral("answers")).toArray(),
                 QJsonArray{QStringLiteral("Custom")});

        // "isOther": false with options: listed options only.
        second.insert(QStringLiteral("isOther"), false);
        a.input = {{QStringLiteral("questions"), QJsonArray{first, second}}};
        QVERIFY(questionsAnswerable(a));
        QVERIFY(!questionAnswers(a, QJsonArray{QJsonArray{1}, QJsonArray{QStringLiteral("Custom")}}));
        QVERIFY(questionAnswers(a, QJsonArray{QJsonArray{1}, QJsonArray{0}}));
    }

    void malformedQuestionsCanOnlyBeSkipped()
    {
        Approval a;
        a.runtime = Runtime::Codex;
        a.tool = QStringLiteral("request_user_input");
        const QJsonObject ok{{QStringLiteral("id"), QStringLiteral("one")}, {QStringLiteral("question"), QStringLiteral("Q?")}};
        const QList<QJsonValue> bad{
            QJsonArray{},                                                                     // no questions
            QJsonArray{QJsonValue::Null},                                                     // not an object
            QJsonArray{QJsonObject{{QStringLiteral("question"), QStringLiteral("Q?")}}},      // no key
            QJsonArray{ok, ok},                                                               // duplicate key
            QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("x")}, {QStringLiteral("options"), 3}}},
            QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("x")}, {QStringLiteral("options"), QJsonArray{1}}}},
            QStringLiteral("not a list"),
        };
        for (const QJsonValue &questions : bad) {
            a.input = {{QStringLiteral("questions"), questions}};
            QVERIFY(!questionsAnswerable(a));
            QVERIFY(!questionAnswers(a, QJsonArray{QJsonArray{QStringLiteral("text")}}));
        }
        a.input = {{QStringLiteral("questions"), QJsonArray{ok}}};
        QVERIFY(questionsAnswerable(a)); // no options: free text
        QVERIFY(questionAnswers(a, QJsonArray{QJsonArray{QStringLiteral("text")}}));
    }

    void planApprovalOffersModeBeforePlanFirst()
    {
        Approval a;
        a.tool = QStringLiteral("ExitPlanMode");
        auto keys = [](const QList<ApprovalOption> &opts) {
            QString out;
            for (const ApprovalOption &o : opts)
                out += o.key;
            return out;
        };
        // Unknown previous mode: Manual first.
        QList<ApprovalOption> opts = approvalOptions(a);
        QCOMPARE(keys(opts), QStringLiteral("yaen"));
        QCOMPARE(opts.first().mode, PermissionMode::Manual);
        QCOMPARE(opts.last().choice, ApprovalChoice::Deny);

        a.modeBeforePlan = PermissionMode::Auto;
        opts = approvalOptions(a);
        QCOMPARE(keys(opts), QStringLiteral("yemn"));
        QCOMPARE(opts.first().mode, PermissionMode::Auto);
        QCOMPARE(opts.first().choice, ApprovalChoice::AllowAndSwitchMode);
        QCOMPARE(opts.first().label, QStringLiteral("approve, continue in Auto"));

        // Bypass only when it was the mode before Plan.
        a.modeBeforePlan = PermissionMode::Bypass;
        opts = approvalOptions(a);
        QCOMPARE(keys(opts), QStringLiteral("yaemn"));
        QCOMPARE(opts.first().mode, PermissionMode::Bypass);
    }

    void permissionModes()
    {
        for (const QString &name : permissionModeNames())
            QCOMPARE(permissionModeName(*parsePermissionMode(name)), name);
        QVERIFY(!parsePermissionMode(QStringLiteral("acceptEdits"))); // CLI spelling only
        QVERIFY(!parsePermissionMode(QStringLiteral("default")));
    }

    void reasoningEfforts()
    {
        for (const QString &name : reasoningEffortNames())
            QCOMPARE(reasoningEffortName(*parseReasoningEffort(name)), name);
        QCOMPARE(reasoningEffortNames(), (QStringList{QStringLiteral("low"), QStringLiteral("medium"),
                                                      QStringLiteral("high"), QStringLiteral("xhigh"),
                                                      QStringLiteral("max")}));
        QVERIFY(!parseReasoningEffort(QStringLiteral("default")));
        QVERIFY(!parseReasoningEffort(QStringLiteral("HIGH")));
        QVERIFY(!parseReasoningEffort(QStringLiteral("extreme")));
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

    // At the hold limit nothing is released in pieces: the span is masked
    // and the rest of it withheld.
    void streamRedactorLongLine()
    {
        StreamRedactor s;
        const qsizetype n = StreamRedactor::kMaxHold;
        const QString line = QString(n - 10, QLatin1Char('a')) + QStringLiteral(" sk-ant-api03-SECRETSECRETSECRET tail");
        QString out = s.push(QStringLiteral("first line\n"));
        out += s.push(line.left(n + 2)); // splits the token at the limit
        out += s.push(line.mid(n + 2));
        out += s.push(QStringLiteral("\nnext line\n"));
        out += s.finish();
        QVERIFY(out.startsWith(QStringLiteral("first line\n")));
        QVERIFY(out.contains(Redactor::kMask));
        QVERIFY2(!out.contains(QStringLiteral("SECRET")) && !out.contains(QStringLiteral("sk-ant")), qPrintable(out.right(200)));
        QVERIFY(out.endsWith(QStringLiteral("\nnext line\n")));
    }

    void streamRedactorLongPrivateKey()
    {
        StreamRedactor s;
        QString out = s.push(QStringLiteral("before\n-----BEGIN PRIVATE KEY-----\n"));
        for (int i = 0; i < 40; ++i)
            out += s.push(QString(4000, QLatin1Char('Q')) + QLatin1Char('\n'));
        out += s.push(QStringLiteral("-----END PRIV"));
        out += s.push(QStringLiteral("ATE KEY-----\nafter\n"));
        out += s.finish();
        QVERIFY(!out.contains(QStringLiteral("QQQQ")));
        QVERIFY(out.startsWith(QStringLiteral("before\n")));
        QVERIFY(out.contains(Redactor::kMask));
        QVERIFY2(out.endsWith(QStringLiteral("\nafter\n")), qPrintable(out.right(80)));
    }

    void redactsTruncatedPrivateKey()
    {
        const QString truncated = QStringLiteral("before\n-----BEGIN PRIVATE KEY-----\nSENSITIVE_BODY");
        const QString masked = QStringLiteral("before\n") + Redactor::kMask;
        QCOMPARE(Redactor::redact(truncated), masked);
        StreamRedactor stream;
        QString output = stream.push(truncated);
        output += stream.finish();
        QCOMPARE(output, masked);
    }

    // A private key followed by another PEM header (a certificate) before its
    // own END line stays held: the certificate's END does not close it.
    void streamRedactorKeyThenOtherPem()
    {
        const QString text = QStringLiteral("a\n-----BEGIN PRIVATE KEY-----\nKEYBODY1\n-----BEGIN CERTIFICATE-----\n"
                                            "CERTBODY\n-----END CERTIFICATE-----\nKEYBODY2\n");
        StreamRedactor s;
        QString out = s.push(text);
        QVERIFY2(!out.contains(QStringLiteral("KEYBODY")), qPrintable(out));
        out += s.push(QStringLiteral("-----END PRIVATE KEY-----\nafter\n"));
        out += s.finish();
        QVERIFY2(!out.contains(QStringLiteral("KEYBODY")), qPrintable(out));
        QVERIFY(out.startsWith(QStringLiteral("a\n")) && out.endsWith(QStringLiteral("after\n")));
        // Truncated at the end of the stream: still masked.
        StreamRedactor t;
        QString cut = t.push(text);
        cut += t.finish();
        QVERIFY2(!cut.contains(QStringLiteral("KEYBODY")), qPrintable(cut));
    }

    void outsideProjectFollowsLinks()
    {
        QTemporaryDir tmp;
        const QString project = QFileInfo(tmp.path()).canonicalFilePath() + QStringLiteral("/proj");
        QDir().mkpath(project);
        const QStringList roots{project};
        const QString outside = tmp.filePath(QStringLiteral("outside"));
        QDir().mkpath(outside);
        QVERIFY(isOutsideProject(outside + QStringLiteral("/not/created/yet"), roots));
        QVERIFY(!isOutsideProject(project + QStringLiteral("/x"), roots));
        QVERIFY(!isOutsideProject(QStringLiteral("relative/dir"), roots));
        QVERIFY(!isOutsideProject(QString(), roots));
        // An existing link into the project, with a missing tail.
        QVERIFY(QFile::link(project, tmp.filePath(QStringLiteral("alias"))));
        QVERIFY(!isOutsideProject(tmp.filePath(QStringLiteral("alias/not-created/state")), roots));
        // A dangling link whose target, once created, is inside the project.
        QVERIFY(QFile::link(project + QStringLiteral("/future"), tmp.filePath(QStringLiteral("dangling"))));
        QVERIFY(!isOutsideProject(tmp.filePath(QStringLiteral("dangling")), roots));
        QVERIFY(!isOutsideProject(tmp.filePath(QStringLiteral("dangling/deeper")), roots));
        // A relative link that climbs into the project.
        QVERIFY(QFile::link(QStringLiteral("../proj/sub"), outside + QStringLiteral("/rel")));
        QVERIFY(!isOutsideProject(outside + QStringLiteral("/rel"), roots));
        // `..` after a link is resolved against the link's target.
        QVERIFY(!isOutsideProject(tmp.filePath(QStringLiteral("alias/../proj/y")), roots));
        // A link loop is never treated as safe.
        QVERIFY(QFile::link(tmp.filePath(QStringLiteral("loop2")), tmp.filePath(QStringLiteral("loop1"))));
        QVERIFY(QFile::link(tmp.filePath(QStringLiteral("loop1")), tmp.filePath(QStringLiteral("loop2"))));
        QVERIFY(!isOutsideProject(tmp.filePath(QStringLiteral("loop1")), roots));
    }

    void profileDirectories()
    {
        const QStringList roots{QStringLiteral("/p")};
        QProcessEnvironment src;
        src.insert(QStringLiteral("HOME"), QStringLiteral("relative/home"));
        src.insert(QStringLiteral("XDG_CONFIG_HOME"), QStringLiteral("/p/.xdg"));
        src.insert(QStringLiteral("XDG_STATE_HOME"), QString()); // empty: unset, not an error
        src.insert(QStringLiteral("XDG_CACHE_HOME"), QStringLiteral("/elsewhere/cache"));
        RuntimeEnvironment r = runtimeEnvironment(src, roots);
        QCOMPARE(r.invalidProfileDirectories, (QStringList{QStringLiteral("HOME"), QStringLiteral("XDG_CONFIG_HOME")}));
        QVERIFY(!r.environment.contains(QStringLiteral("XDG_CONFIG_HOME")));
        QVERIFY(!r.environment.contains(QStringLiteral("XDG_STATE_HOME")));
        QCOMPARE(r.environment.value(QStringLiteral("XDG_CACHE_HOME")), QStringLiteral("/elsewhere/cache"));
        QVERIFY(r.profileDirectoryError().contains(QStringLiteral("XDG_CONFIG_HOME")));
        // No HOME at all: the account's home from the password database,
        // never this process's $HOME.
        QProcessEnvironment none;
        r = runtimeEnvironment(none, roots);
        QCOMPARE(r.environment.value(QStringLiteral("HOME")), accountHomeDirectory());
        QVERIFY(r.invalidProfileDirectories.isEmpty());
        QVERIFY(!configDirectoryProblem(roots, QStringLiteral("/p/.config/licode")).isEmpty());
        QVERIFY(configDirectoryProblem(roots, QStringLiteral("/elsewhere/.config/licode")).isEmpty());
    }

    void runtimeEnvironmentPolicy()
    {
        QProcessEnvironment src;
        src.insert(QStringLiteral("HOME"), QStringLiteral("/home/u"));
        src.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
        src.insert(QStringLiteral("LC_TIME"), QStringLiteral("C"));
        src.insert(QStringLiteral("ANTHROPIC_API_KEY"), QStringLiteral("sk-ant-x"));
        src.insert(QStringLiteral("ANTHROPIC_BASE_URL"), QStringLiteral("http://127.0.0.1:1"));
        src.insert(QStringLiteral("CLAUDE_CODE_USE_BEDROCK"), QStringLiteral("1"));
        src.insert(QStringLiteral("NODE_OPTIONS"), QStringLiteral("--require /p/x.js"));
        src.insert(QStringLiteral("HTTPS_PROXY"), QStringLiteral("http://proxy"));
        src.insert(QStringLiteral("EDITOR"), QStringLiteral("vi"));
        src.insert(QStringLiteral("PATH"), QStringLiteral("/p/node_modules/.bin::bin:/usr/bin:/usr/bin:/opt/x/bin"));
        const RuntimeEnvironment r = runtimeEnvironment(src, {QStringLiteral("/p")});
        const QProcessEnvironment &e = r.environment;
        QCOMPARE(e.value(QStringLiteral("HOME")), QStringLiteral("/home/u"));
        QVERIFY(e.contains(QStringLiteral("LANG")) && e.contains(QStringLiteral("LC_TIME")));
        QCOMPARE(e.value(QStringLiteral("TERM")), QStringLiteral("dumb"));
        for (const char *k : {"ANTHROPIC_API_KEY", "ANTHROPIC_BASE_URL", "CLAUDE_CODE_USE_BEDROCK", "NODE_OPTIONS",
                              "HTTPS_PROXY", "EDITOR"})
            QVERIFY2(!e.contains(QLatin1StringView(k)), k);
        QCOMPARE(e.value(QStringLiteral("PATH")), QStringLiteral("/usr/bin:/opt/x/bin"));
        QCOMPARE(r.droppedRuntimeVariables,
                 (QStringList{QStringLiteral("ANTHROPIC_API_KEY"), QStringLiteral("ANTHROPIC_BASE_URL"),
                              QStringLiteral("CLAUDE_CODE_USE_BEDROCK"), QStringLiteral("HTTPS_PROXY"),
                              QStringLiteral("NODE_OPTIONS")}));
        QCOMPARE(r.droppedPathEntries.size(), 3);
        // Nothing usable on PATH: a fixed system PATH.
        QProcessEnvironment bare;
        bare.insert(QStringLiteral("PATH"), QStringLiteral("relative"));
        QCOMPARE(runtimeEnvironment(bare, {}).environment.value(QStringLiteral("PATH")),
                 QStringLiteral("/usr/local/bin:/usr/bin:/bin"));
    }

    void claudeVersions()
    {
        QCOMPARE(parseClaudeVersion(QStringLiteral("2.1.346 (Claude Code)"))->text(), QStringLiteral("2.1.346"));
        QVERIFY(!parseClaudeVersion(QStringLiteral("Claude Code")));
        QVERIFY(!parseClaudeVersion(QStringLiteral("2.1.346-beta")));
        QVERIFY(!parseClaudeVersion(QStringLiteral("2.1.99999999999999999999")));
        const QStringList versions = claudeTestedVersions();
        QCOMPARE(classifyVersion(2, 1, 346, versions), VersionStatus::Verified);
        QCOMPARE(classifyVersion(2, 1, 347, versions), VersionStatus::Unverified);
        QCOMPARE(classifyVersion(2, 1, 300, versions), VersionStatus::Refused);
        QCOMPARE(classifyVersion(2, 2, 0, versions), VersionStatus::Unverified);
        QCOMPARE(classifyVersion(3, 0, 0, versions), VersionStatus::Unverified);
        QCOMPARE(classifyVersion(2, 0, 999, versions), VersionStatus::Refused);
    }

    // No weaker fallback: unsupported modes stay unsupported.
    void claudeModeSupport()
    {
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::Manual).supported);
        QCOMPARE(claudeHeadlessModeSupport(PermissionMode::Manual).reportedMode, QStringLiteral("default"));
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::AcceptEdits).supported);
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::Plan).supported);
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::Auto).supported);
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::Bypass).supported);
        QVERIFY(claudeHeadlessModeSupport(PermissionMode::Auto).reason.isEmpty());
    }

    void outcomes_data()
    {
        QTest::addColumn<QJsonObject>("result");
        QTest::addColumn<bool>("hasResult");
        QTest::addColumn<bool>("interrupted");
        QTest::addColumn<int>("code");
        const auto ok = QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")}, {QStringLiteral("is_error"), false}};
        auto valid = [](QJsonObject o) {
            o.insert(QStringLiteral("permission_denials"), QJsonArray{});
            if (!o.contains(QStringLiteral("subtype")))
                o.insert(QStringLiteral("subtype"), QStringLiteral("error_during_execution"));
            return o;
        };
        QTest::newRow("success") << valid(ok) << true << false << 0;
        QTest::newRow("recovered-denial")
            << QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")}, {QStringLiteral("is_error"), false},
                           {QStringLiteral("permission_denials"), QJsonArray{QJsonObject{{QStringLiteral("tool_name"), QStringLiteral("Edit")}}}}}
            << true << false << 0;
        QTest::newRow("success-flag-but-error")
            << valid(QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")}, {QStringLiteral("is_error"), true}})
            << true << false << 1;
        QTest::newRow("auth")
            << valid(QJsonObject{{QStringLiteral("is_error"), true}, {QStringLiteral("api_error"), QStringLiteral("no_credential")}})
            << true << false << 4;
        const auto aborted = valid(QJsonObject{{QStringLiteral("subtype"), QStringLiteral("error_during_execution")},
                                               {QStringLiteral("is_error"), true},
                                               {QStringLiteral("terminal_reason"), QStringLiteral("aborted_streaming")}});
        QTest::newRow("interrupted") << aborted << true << true << 130;
        QTest::newRow("aborted-not-by-us") << aborted << true << false << 1;
        QTest::newRow("success-despite-interrupt") << valid(ok) << true << true << 0;
        QTest::newRow("no-result") << QJsonObject{} << false << false << 1;
        QTest::newRow("no-result-interrupted") << QJsonObject{} << false << true << 130;
        QTest::newRow("malformed-result-empty") << QJsonObject{{QStringLiteral("type"), QStringLiteral("result")}}
                                                << true << false << 1;
        QTest::newRow("malformed-is_error-string")
            << QJsonObject{{QStringLiteral("subtype"), QStringLiteral("success")}, {QStringLiteral("is_error"), QStringLiteral("false")},
                           {QStringLiteral("permission_denials"), QJsonArray{}}}
            << true << false << 1;
        QTest::newRow("malformed-no-denials") << ok << true << false << 1;
        QTest::newRow("malformed-interrupted") << QJsonObject{} << true << true << 130;
        QTest::newRow("unknown-api-error")
            << valid(QJsonObject{{QStringLiteral("is_error"), true}, {QStringLiteral("api_error"), QStringLiteral("overloaded")}})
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
        QTest::newRow("effort-print") << QStringList{QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--effort"), QStringLiteral("high")} << int(K::Print) << false;
        QTest::newRow("effort-interactive") << QStringList{QStringLiteral("--effort=max")} << int(K::Interactive) << false;
        QTest::newRow("bad-effort") << QStringList{QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--effort"), QStringLiteral("extreme")} << 0 << true;
        QTest::newRow("missing-effort") << QStringList{QStringLiteral("--effort")} << 0 << true;
        QTest::newRow("bad-format") << QStringList{QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--output-format=xml")} << 0 << true;
        QTest::newRow("empty-prompt") << QStringList{QStringLiteral("-p"), QString()} << 0 << true;
        QTest::newRow("missing-prompt") << QStringList{QStringLiteral("-p")} << 0 << true;
        QTest::newRow("extra-positional") << QStringList{QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("y")} << 0 << true;
        QTest::newRow("bad-dir") << QStringList{QStringLiteral("-C"), QStringLiteral("/no/such/dir"), QStringLiteral("-p"), QStringLiteral("x")} << 0 << true;
        QTest::newRow("interactive") << QStringList{} << int(K::Interactive) << false;
        QTest::newRow("mode-interactive") << QStringList{QStringLiteral("--permission-mode"), QStringLiteral("plan")} << int(K::Interactive) << false;
        QTest::newRow("format-without-p") << QStringList{QStringLiteral("--output-format"), QStringLiteral("json")} << 0 << true;
        QTest::newRow("prompt") << QStringList{QStringLiteral("fix the sidebar")} << int(K::Interactive) << false;
        QTest::newRow("doctor-not-first") << QStringList{QStringLiteral("--model"), QStringLiteral("x"), QStringLiteral("doctor")} << 0 << true;
        QTest::newRow("path-typo") << QStringList{QStringLiteral("./no-such-licode-dir"), QStringLiteral("hi")} << 0 << true;
        QTest::newRow("root-dir") << QStringList{QStringLiteral("/"), QStringLiteral("hi")} << int(K::Interactive) << false;
        QTest::newRow("desktop") << QStringList{QStringLiteral("--desktop")} << int(K::Desktop) << false;
        QTest::newRow("desktop-folder") << QStringList{QStringLiteral("--desktop"), QStringLiteral(".")} << int(K::Desktop) << false;
        QTest::newRow("desktop-with-p") << QStringList{QStringLiteral("--desktop"), QStringLiteral("-p"), QStringLiteral("hi")} << 0 << true;
        QTest::newRow("app-server") << QStringList{QStringLiteral("app-server")} << int(K::AppServer) << false;
        QTest::newRow("app-server-extra") << QStringList{QStringLiteral("app-server"), QStringLiteral(".")} << 0 << true;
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
        QVERIFY(!r.effort.has_value());
        const cli::Request s = cli::parseArguments({QStringLiteral("--permission-mode=plan"), QStringLiteral("--effort"),
                                                    QStringLiteral("xhigh"), QStringLiteral("-p"), QStringLiteral("x"),
                                                    QStringLiteral("--output-format"), QStringLiteral("stream-json")});
        QCOMPARE(s.mode, PermissionMode::Plan);
        QCOMPARE(s.format, cli::OutputFormat::StreamJson);
        QCOMPARE(s.effort, ReasoningEffort::XHigh);
    }

    void sessionStoreCrudAndValidation()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        SessionStore store(tmp.path() + QStringLiteral("/sessions"));

        // Invalid ids rejected.
        QVERIFY(!isValidSavedSessionId(QString()));
        QVERIFY(!isValidSavedSessionId(QStringLiteral("../escape")));
        QVERIFY(!isValidSavedSessionId(QStringLiteral("AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE")));
        QVERIFY(!isValidSavedSessionId(QStringLiteral("not-a-uuid")));
        const QString id1 = QStringLiteral("11111111-1111-1111-1111-111111111111");
        const QString id2 = QStringLiteral("22222222-2222-2222-2222-222222222222");
        const QString id3 = QStringLiteral("33333333-3333-3333-3333-333333333333");
        QVERIFY(isValidSavedSessionId(id1));

        QString error;
        SavedSession bad;
        bad.id = QStringLiteral("../bad");
        bad.directory = tmp.path();
        QVERIFY(!store.save(bad, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!store.find(QStringLiteral("../bad")).has_value());
        QVERIFY(!store.saveEvents(QStringLiteral("bad"), QJsonArray{}, &error));
        QVERIFY(store.readEvents(QStringLiteral("bad")).isEmpty());
        QVERIFY(!store.remove(QStringLiteral("bad"), &error));

        // Save, find, and list ordering (newest updated first).
        auto makeSession = [&](const QString &id, const QString &title, const QDateTime &updated, Runtime rt) {
            SavedSession s;
            s.id = id;
            s.title = title;
            s.directory = tmp.path();
            s.runtime = rt;
            s.runtimeSessionId = QStringLiteral("rt-") + id;
            s.model = QStringLiteral("sonnet");
            s.effort = QStringLiteral("high");
            s.mode = QStringLiteral("manual");
            s.trusted = true;
            s.created = updated.addSecs(-60);
            s.updated = updated;
            s.turns = 3;
            return s;
        };
        const QDateTime base = QDateTime::fromString(QStringLiteral("2026-12-19T12:00:00.000Z"), Qt::ISODateWithMs);
        QVERIFY(store.save(makeSession(id1, QStringLiteral("oldest"), base, Runtime::Claude), &error));
        QVERIFY(store.save(makeSession(id2, QStringLiteral("newest"), base.addSecs(120), Runtime::Codex), &error));
        QVERIFY(store.save(makeSession(id3, QStringLiteral("middle"), base.addSecs(60), Runtime::Claude), &error));

        const auto found = store.find(id2);
        QVERIFY(found.has_value());
        QCOMPARE(found->title, QStringLiteral("newest"));
        QCOMPARE(found->runtime, Runtime::Codex);
        QCOMPARE(found->runtimeSessionId, QStringLiteral("rt-") + id2);
        QCOMPARE(found->model, QStringLiteral("sonnet"));
        QCOMPARE(found->effort, QStringLiteral("high"));
        QCOMPARE(found->mode, QStringLiteral("manual"));
        QCOMPARE(found->trusted, true);
        QCOMPARE(found->turns, 3);
        QJsonObject legacy = found->toJson();
        legacy.remove(QStringLiteral("archived"));
        const auto legacySession = SavedSession::fromJson(legacy);
        QVERIFY(legacySession.has_value());
        QVERIFY(!legacySession->archived);

        const QList<SavedSession> listed = store.list();
        QCOMPARE(listed.size(), 3);
        QCOMPARE(listed.at(0).id, id2);
        QCOMPARE(listed.at(1).id, id3);
        QCOMPARE(listed.at(2).id, id1);

        // Malformed and unreadable records are skipped.
        const QString badJsonId = QStringLiteral("44444444-4444-4444-4444-444444444444");
        const QString mismatchId = QStringLiteral("55555555-5555-5555-5555-555555555555");
        const QString unreadableId = QStringLiteral("66666666-6666-6666-6666-666666666666");
        {
            QFile f(store.directory() + QLatin1Char('/') + badJsonId + QStringLiteral(".json"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("{not valid json");
        }
        {
            SavedSession wrong = makeSession(id1, QStringLiteral("wrong-id"), base, Runtime::Claude);
            QFile f(store.directory() + QLatin1Char('/') + mismatchId + QStringLiteral(".json"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QJsonDocument(wrong.toJson()).toJson());
        }
        const QString unreadablePath = store.directory() + QLatin1Char('/') + unreadableId + QStringLiteral(".json");
        QVERIFY(store.save(makeSession(unreadableId, QStringLiteral("unreadable"), base.addSecs(200), Runtime::Claude), &error));
        const bool nonRoot = ::geteuid() != 0;
        if (nonRoot)
            QVERIFY(QFile::setPermissions(unreadablePath, QFileDevice::Permissions{}));

        QVERIFY(!store.find(badJsonId).has_value());
        QVERIFY(!store.find(mismatchId).has_value());
        if (nonRoot) {
            QVERIFY(!store.find(unreadableId).has_value());
            QCOMPARE(store.list().size(), 3);
            QVERIFY(QFile::setPermissions(unreadablePath, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        }

        // saveEvents / readEvents and truncation to kMaxEventsBytes (keeps newest).
        const QJsonArray smallEvents{
            QJsonObject{{QStringLiteral("seq"), 1}, {QStringLiteral("type"), QStringLiteral("text")}},
            QJsonObject{{QStringLiteral("seq"), 2}, {QStringLiteral("type"), QStringLiteral("text")}},
        };
        QVERIFY(store.saveEvents(id1, smallEvents, &error));
        bool truncated = true;
        QCOMPARE(store.readEvents(id1, &truncated), smallEvents);
        QVERIFY(!truncated);

        QJsonArray bigEvents;
        const QString chunk(1024 * 1024, QLatin1Char('a')); // 1 MiB per event
        for (int i = 0; i < 20; ++i)
            bigEvents.append(QJsonObject{{QStringLiteral("seq"), i}, {QStringLiteral("text"), chunk}});
        QVERIFY(store.saveEvents(id1, bigEvents, &error));
        const QJsonArray kept = store.readEvents(id1, &truncated);
        QVERIFY(truncated);
        QVERIFY(!kept.isEmpty());
        QVERIFY(kept.size() < bigEvents.size());
        QCOMPARE(kept.last().toObject().value(QStringLiteral("seq")).toInt(), 19);
        QCOMPARE(kept.first().toObject().value(QStringLiteral("seq")).toInt(), 20 - kept.size());

        // remove deletes record and events.
        QVERIFY(store.remove(id1, &error));
        QVERIFY(!store.find(id1).has_value());
        QVERIFY(store.readEvents(id1).isEmpty());
        QVERIFY(store.remove(id1, &error)); // idempotent
    }

    void recentFoldersOrderLimitAndRemove()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QString error;

        for (int i = 1; i <= 25; ++i) {
            const QString path = QStringLiteral("/tmp/licode-recent-test-%1").arg(i, 2, 10, QLatin1Char('0'));
            QVERIFY(touchRecentFolder(path, &error, tmp.path()));
            QThread::msleep(2);
        }

        QList<RecentFolder> folders = readRecentFolders(tmp.path());
        QCOMPARE(folders.size(), kMaxRecentFolders);
        QCOMPARE(folders.first().path, QStringLiteral("/tmp/licode-recent-test-25"));
        QCOMPARE(folders.last().path, QStringLiteral("/tmp/licode-recent-test-06"));

        // Touching an existing entry moves it to the front without duplicating.
        QVERIFY(touchRecentFolder(QStringLiteral("/tmp/licode-recent-test-10"), &error, tmp.path()));
        folders = readRecentFolders(tmp.path());
        QCOMPARE(folders.size(), kMaxRecentFolders);
        QCOMPARE(folders.first().path, QStringLiteral("/tmp/licode-recent-test-10"));

        // Removing deletes only that entry.
        QVERIFY(removeRecentFolder(QStringLiteral("/tmp/licode-recent-test-10"), &error, tmp.path()));
        folders = readRecentFolders(tmp.path());
        QCOMPARE(folders.size(), kMaxRecentFolders - 1);
        for (const RecentFolder &f : folders)
            QVERIFY(f.path != QLatin1String("/tmp/licode-recent-test-10"));
    }

    void removeRuntimeCopyIsolation()
    {
        QTemporaryDir home;
        QVERIFY(home.isValid());
        auto writeFile = [](const QString &path) {
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("data");
        };

        const QString projectDir = QStringLiteral("/tmp/licode-project");
        const QString claudeId = QStringLiteral("aaaaaaaa-1111-2222-3333-bbbbbbbbbbbb");
        const QString otherId = QStringLiteral("cccccccc-1111-2222-3333-dddddddddddd");
        const QString key = claudeProjectKey(projectDir);
        const QString claudeTargetFile = home.path() + QStringLiteral("/.claude/projects/") + key + QLatin1Char('/') + claudeId + QStringLiteral(".jsonl");
        const QString claudeTargetDirFile = home.path() + QStringLiteral("/.claude/projects/") + key + QLatin1Char('/') + claudeId + QStringLiteral("/notes.txt");
        const QString claudeOtherSession = home.path() + QStringLiteral("/.claude/projects/") + key + QLatin1Char('/') + otherId + QStringLiteral(".jsonl");
        const QString claudeOtherProject = home.path() + QStringLiteral("/.claude/projects/-tmp-other/") + claudeId + QStringLiteral(".jsonl");
        const QString outsideFile = home.path() + QStringLiteral("/keep.txt");
        writeFile(claudeTargetFile);
        writeFile(claudeTargetDirFile);
        writeFile(claudeOtherSession);
        writeFile(claudeOtherProject);
        writeFile(outsideFile);

        int removed = -1;
        QString error;
        QVERIFY(removeRuntimeCopy(Runtime::Claude, claudeId, projectDir, home.path(), &removed, &error));
        QCOMPARE(removed, 2);
        QVERIFY(!QFileInfo::exists(claudeTargetFile));
        QVERIFY(!QFileInfo::exists(home.path() + QStringLiteral("/.claude/projects/") + key + QLatin1Char('/') + claudeId));
        QVERIFY(QFileInfo::exists(claudeOtherSession));
        QVERIFY(QFileInfo::exists(claudeOtherProject));
        QVERIFY(QFileInfo::exists(outsideFile));

        // Codex rollout files in sessions/ and archived_sessions/.
        const QString codexId = QStringLiteral("01960000-0000-7000-8000-000000000001");
        const QString codexOtherId = QStringLiteral("01960000-0000-7000-8000-000000000002");
        const QString codexLive = home.path() + QStringLiteral("/.codex/sessions/2026/12/19/rollout-2026-12-19-") + codexId + QStringLiteral(".jsonl");
        const QString codexArchived = home.path() + QStringLiteral("/.codex/archived_sessions/rollout-2026-12-18-") + codexId + QStringLiteral(".jsonl");
        const QString codexOther = home.path() + QStringLiteral("/.codex/sessions/2026/12/19/rollout-2026-12-19-") + codexOtherId + QStringLiteral(".jsonl");
        const QString codexNonRollout = home.path() + QStringLiteral("/.codex/sessions/2026/12/19/other-") + codexId + QStringLiteral(".jsonl");
        const QString codexOutside = home.path() + QStringLiteral("/rollout-2026-12-19-") + codexId + QStringLiteral(".jsonl");
        writeFile(codexLive);
        writeFile(codexArchived);
        writeFile(codexOther);
        writeFile(codexNonRollout);
        writeFile(codexOutside);

        QVERIFY(removeRuntimeCopy(Runtime::Codex, codexId, projectDir, home.path(), &removed, &error));
        QCOMPARE(removed, 2);
        QVERIFY(!QFileInfo::exists(codexLive));
        QVERIFY(!QFileInfo::exists(codexArchived));
        QVERIFY(QFileInfo::exists(codexOther));
        QVERIFY(QFileInfo::exists(codexNonRollout));
        QVERIFY(QFileInfo::exists(codexOutside));

        // Empty id is a no-op; invalid id is rejected.
        QVERIFY(removeRuntimeCopy(Runtime::Claude, QString(), projectDir, home.path(), &removed, &error));
        QCOMPARE(removed, 0);
        QVERIFY(!removeRuntimeCopy(Runtime::Claude, QStringLiteral("../escape"), projectDir, home.path(), &removed, &error));
        QCOMPARE(removed, 0);
        QVERIFY(QFileInfo::exists(outsideFile));
    }
};

QTEST_GUILESS_MAIN(TestCore)
#include "test_core.moc"
