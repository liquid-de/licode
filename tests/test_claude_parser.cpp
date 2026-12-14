// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// Recorded Claude Code 2.1.346 fixtures (protocol/claude/2.1.346) through the
// translator: every message maps to an event or a Raw event, private
// reasoning never appears, and outcomes match docs/capabilities.md (E05).

#include "claude/claudeoutcome.h"
#include "claude/claudetranslator.h"
#include "testutil.h"

#include <QDir>
#include <QJsonDocument>
#include <QTest>

using namespace licode;

namespace {

struct Replay {
    QList<std::pair<EventType, QJsonObject>> events;
    QList<QJsonObject> results;
    int approvals = 0;
    int cancels = 0;
};

Replay replay(const QString &path)
{
    Replay r;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return r;
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (qsizetype i = 1; i < lines.size(); ++i) {
        const QJsonObject rec = QJsonDocument::fromJson(lines.at(i)).object();
        if (rec.value(QStringLiteral("dir")).toString() != QLatin1String("out"))
            continue;
        const QByteArray msg = QJsonDocument(rec.value(QStringLiteral("msg")).toObject()).toJson(QJsonDocument::Compact);
        const ClaudeTranslation t = ClaudeTranslator::translateLine(msg);
        r.events += t.events;
        if (t.result)
            r.results << *t.result;
        if (t.approvalRequest)
            ++r.approvals;
    }
    for (const auto &e : r.events)
        r.cancels += e.first == EventType::ApprovalCancelled;
    return r;
}

int countOf(const Replay &r, EventType type)
{
    int n = 0;
    for (const auto &e : r.events)
        n += e.first == type;
    return n;
}

} // namespace

class TestClaudeParser : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void everyRecordedFixtureParses_data()
    {
        QTest::addColumn<QString>("path");
        const QDir dir(QStringLiteral(PROTOCOL_DIR));
        for (const QString &name : dir.entryList({QStringLiteral("*.jsonl")}))
            QTest::newRow(qPrintable(name)) << dir.filePath(name);
    }

    void everyRecordedFixtureParses()
    {
        QFETCH(QString, path);
        const Replay r = replay(path);
        QVERIFY(!r.events.isEmpty());
        QCOMPARE(countOf(r, EventType::SessionStarted) > 0, true);
        for (const auto &[type, data] : r.events) {
            const QByteArray json = QJsonDocument(data).toJson();
            // Private reasoning never becomes an event.
            QVERIFY2(!json.contains("\"thinking\""), json.constData());
            if (type == EventType::Raw)
                QVERIFY(data.contains(QStringLiteral("runtime_type")) || data.contains(QStringLiteral("malformed")));
        }
    }

    void manualDenyFixture()
    {
        const Replay r = replay(testutil::recorded("e05-manual-deny.jsonl"));
        QCOMPARE(r.approvals, 1);
        QCOMPARE(countOf(r, EventType::ApprovalRequested), 1);
        QVERIFY(countOf(r, EventType::ToolCall) >= 1);
        QVERIFY(countOf(r, EventType::ToolResult) >= 1);
        QCOMPARE(r.results.size(), 1);
        ClaudeOutcomeInput in;
        in.result = r.results.first();
        QCOMPARE(int(classifyClaudeOutcome(in).code), 0); // recovered denial
        QCOMPARE(r.results.first().value(QStringLiteral("permission_denials")).toArray().size(), 1);
    }

    void unattendedDenialIsReported()
    {
        const Replay r = replay(testutil::recorded("e05-unattended-manual.jsonl"));
        QCOMPARE(countOf(r, EventType::ApprovalDenied), 1);
        ClaudeOutcomeInput in;
        in.result = r.results.first();
        QCOMPARE(int(classifyClaudeOutcome(in).code), 0);
    }

    void planDelivery()
    {
        const Replay r = replay(testutil::recorded("e05-plan.jsonl"));
        ClaudeOutcomeInput in;
        in.result = r.results.last();
        QCOMPARE(int(classifyClaudeOutcome(in).code), 0);
        const QJsonArray denials = r.results.last().value(QStringLiteral("permission_denials")).toArray();
        QCOMPARE(denials.first().toObject().value(QStringLiteral("tool_name")).toString(), QStringLiteral("ExitPlanMode"));
    }

    void interruptedStream()
    {
        const Replay r = replay(testutil::recorded("e05-interrupt-stream.jsonl"));
        QVERIFY(countOf(r, EventType::TextDelta) >= 1); // partial messages
        ClaudeOutcomeInput in;
        in.result = r.results.first();
        in.interruptRequested = true;
        QCOMPARE(int(classifyClaudeOutcome(in).code), 130);
    }

    void interruptWithPendingApproval()
    {
        const Replay r = replay(testutil::recorded("e05-interrupt-approval.jsonl"));
        QCOMPARE(r.approvals, 1);
        QCOMPARE(r.cancels, 1);
    }

    void sdkMcpRequestIsNotAnApproval()
    {
        const Replay r = replay(testutil::recorded("e08-sdk-mcp.jsonl"));
        // mcp_message control requests become Raw, never approvals.
        QCOMPARE(r.approvals, 1); // the tool's own can_use_tool
    }

    void malformedAndUnknownLines()
    {
        const auto bad = ClaudeTranslator::translateLine("not json {");
        QCOMPARE(bad.events.size(), 1);
        QCOMPARE(bad.events.first().first, EventType::Raw);
        QVERIFY(bad.events.first().second.value(QStringLiteral("malformed")).toBool());
        const auto unknown = ClaudeTranslator::translateLine(R"({"type":"something_new","x":{"api_key":"k"}})");
        QCOMPARE(unknown.events.first().first, EventType::Raw);
        QVERIFY(!QJsonDocument(unknown.events.first().second).toJson().contains("\"k\""));
        const auto array = ClaudeTranslator::translateLine("[1,2]");
        QCOMPARE(array.events.first().first, EventType::Raw);
    }

    void lineSplitter()
    {
        LineSplitter s;
        QCOMPARE(s.push("{\"a\":").size(), 0);
        const auto lines = s.push("1}\n\n{\"b\":2}\r\n{\"c\"");
        QCOMPARE(lines.size(), 2);
        QCOMPARE(lines.at(0), QByteArray("{\"a\":1}"));
        QCOMPARE(lines.at(1), QByteArray("{\"b\":2}"));
        QCOMPARE(s.takeRemainder(), QByteArray("{\"c\""));
    }
};

QTEST_GUILESS_MAIN(TestClaudeParser)
#include "test_claude_parser.moc"
