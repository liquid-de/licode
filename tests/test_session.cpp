// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The interactive Claude session (0.1b) against the fake claude: several
// turns in one process, approvals answered by a person, interruption with
// open approvals, model and permission-mode changes, and the guarantees
// kept from 0.1a (strict handshake, result validation, mode preservation,
// restricted launch).

#include "claude/claudesession.h"
#include "testutil.h"

#include <QJsonDocument>
#include <QSignalSpy>
#include <QTest>

using namespace licode;
using namespace testutil;

namespace {

struct Harness {
    Sandbox sb;
    std::unique_ptr<ClaudeSession> session;
    QStringList deltas;
    QList<ClaudeApproval> approvals;
    QList<std::pair<QString, QString>> closed;
    QList<ClaudeTurnOutcome> turns;
    QStringList models;
    QList<PermissionMode> modes;
    QList<std::optional<ReasoningEffort>> efforts;
    QList<ClaudeUsageReport> usages;
    QStringList failures;
    std::optional<std::pair<int, QString>> ended;
    bool ready = false;

    explicit Harness(const QString &fixture, PermissionMode mode = PermissionMode::Manual, int handshakeMs = 30000,
                     const QByteArray &fakeMode = {})
    {
        ClaudeRunOptions o;
        o.executable = fakeClaude();
        o.workingDirectory = sb.project;
        o.mode = mode;
        o.model = QStringLiteral("haiku");
        o.handshakeTimeoutMs = handshakeMs;
        o.interruptGraceMs = 5000;
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("FAKE_CLAUDE_FIXTURE"), fixture);
        if (!fakeMode.isEmpty())
            env.insert(QStringLiteral("FAKE_CLAUDE_MODE"), QString::fromLatin1(fakeMode));
        o.environment = env;
        session = std::make_unique<ClaudeSession>(o);
        ClaudeSession *s = session.get();
        QObject::connect(s, &ClaudeSession::eventRecorded, [this](const Event &e) {
            if (e.type == EventType::TextDelta)
                deltas << e.data.value(QStringLiteral("text")).toString();
        });
        QObject::connect(s, &ClaudeSession::ready, [this] { ready = true; });
        QObject::connect(s, &ClaudeSession::approvalRequested, [this](const ClaudeApproval &a) { approvals << a; });
        QObject::connect(s, &ClaudeSession::approvalClosed,
                         [this](const QString &id, const QString &reason) { closed << std::pair{id, reason}; });
        QObject::connect(s, &ClaudeSession::turnFinished, [this](const ClaudeTurnOutcome &o) { turns << o; });
        QObject::connect(s, &ClaudeSession::modelChanged, [this](const QString &m) { models << m; });
        QObject::connect(s, &ClaudeSession::modeChanged, [this](PermissionMode m) { modes << m; });
        QObject::connect(s, &ClaudeSession::effortChanged, [this](std::optional<ReasoningEffort> e) { efforts << e; });
        QObject::connect(s, &ClaudeSession::usageReceived, [this](const ClaudeUsageReport &r) { usages << r; });
        QObject::connect(s, &ClaudeSession::controlFailed, [this](const QString &m) { failures << m; });
        QObject::connect(s, &ClaudeSession::ended, [this](int code, const QString &m) { ended = std::pair{code, m}; });
        s->start();
    }

    QList<QJsonObject> sent() const
    {
        QList<QJsonObject> out;
        for (const QJsonObject &l : sb.fakeLog()) {
            if (l.contains(QStringLiteral("stdin")))
                out << QJsonDocument::fromJson(l.value(QStringLiteral("stdin")).toString().toUtf8()).object();
        }
        return out;
    }
    QList<QJsonObject> mismatches() const
    {
        QList<QJsonObject> out;
        for (const QJsonObject &l : sb.fakeLog()) {
            if (l.contains(QStringLiteral("mismatch")))
                out << l;
        }
        return out;
    }
    QList<QJsonObject> controlResponses() const
    {
        QList<QJsonObject> out;
        for (const QJsonObject &m : sent()) {
            if (m.value(QStringLiteral("type")).toString() == QLatin1String("control_response"))
                out << m.value(QStringLiteral("response")).toObject();
        }
        return out;
    }
    QList<QJsonObject> controlRequests(const char *subtype) const
    {
        QList<QJsonObject> out;
        for (const QJsonObject &m : sent()) {
            const QJsonObject r = m.value(QStringLiteral("request")).toObject();
            if (m.value(QStringLiteral("type")).toString() == QLatin1String("control_request")
                && r.value(QStringLiteral("subtype")).toString() == QLatin1String(subtype))
                out << r;
        }
        return out;
    }
};

} // namespace

class TestSession : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void compactionTurns()
    {
        Harness h(synthetic("synthetic-compaction-claude.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        QString error;
        QVERIFY(h.session->requestCompact(&error));
        QVERIFY(!h.session->requestCompact(&error));
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 1; }, 10000));
        QCOMPARE(h.turns.first().status, QStringLiteral("success"));
        QVERIFY(h.session->sendPrompt(QStringLiteral("after compact")));
        QVERIFY(QTest::qWaitFor([&] { return h.approvals.size() == 1; }, 10000));
        QCOMPARE(h.turns.size(), 1);
        QCOMPARE(h.session->openApprovals().size(), 1);
        h.session->answer(h.approvals.first().requestId, ApprovalChoice::Deny);
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 2; }, 10000));
        QCOMPARE(h.turns.last().status, QStringLiteral("success"));
        QCOMPARE(h.session->mode(), PermissionMode::Manual);
        QCOMPARE(h.session->model(), QStringLiteral("claude-haiku-5-5"));
        QList<QJsonObject> boundaries;
        for (const Event &e : h.session->record().events()) {
            if (e.type == EventType::Compaction)
                boundaries << e.data;
        }
        QCOMPARE(boundaries.size(), 2);
        QCOMPARE(boundaries.at(0).value(QStringLiteral("trigger")).toString(), QStringLiteral("manual"));
        QCOMPARE(boundaries.at(0).value(QStringLiteral("tokens_before")).toInt(), 25000);
        QCOMPARE(boundaries.at(0).value(QStringLiteral("tokens_after")).toInt(), 8400);
        QCOMPARE(boundaries.at(1).value(QStringLiteral("trigger")).toString(), QStringLiteral("auto"));
        QVERIFY(h.session->requestCompact(&error));
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 3; }, 10000));
        QCOMPARE(h.turns.last().status, QStringLiteral("error"));
        QVERIFY(h.session->requestCompact(&error));
        h.session->interrupt();
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 4; }, 10000));
        QCOMPARE(h.turns.last().status, QStringLiteral("interrupted"));
        QVERIFY(h.session->sendPrompt(QStringLiteral("continue")));
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 5; }, 10000));
        QCOMPARE(h.turns.last().status, QStringLiteral("success"));
        QVERIFY(h.mismatches().isEmpty());
    }

    void twoTurnsApprovalModelAndMode()
    {
        Harness h(synthetic("synthetic-interactive.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        QVERIFY(h.session->modelsReported());
        QCOMPARE(h.session->models().size(), 3);
        QCOMPARE(h.session->models().at(1).value, QStringLiteral("haiku"));

        // Changes only between turns, and only to a model Claude offers.
        QVERIFY(h.session->sendPrompt(QStringLiteral("edit hello.txt")));
        QVERIFY(!h.session->sendPrompt(QStringLiteral("again"))); // busy
        QString why;
        QVERIFY(!h.session->requestModel(QStringLiteral("sonnet"), &why));
        QVERIFY(why.contains(QStringLiteral("between turns")));

        QVERIFY(QTest::qWaitFor([&] { return !h.approvals.isEmpty(); }, 10000));
        const ClaudeApproval a = h.approvals.first();
        QCOMPARE(a.tool, QStringLiteral("Edit"));
        QCOMPARE(a.toolUseId, QStringLiteral("toolu_e1"));
        QCOMPARE(a.modeSuggestions, QList<PermissionMode>{PermissionMode::AcceptEdits});
        QCOMPARE(a.otherSuggestions.size(), 1);
        QVERIFY(a.otherSuggestions.first().contains(QStringLiteral("localSettings")));
        // Text streamed before the approval, line by line, wide characters intact.
        QCOMPARE(h.deltas.join(QString()), QStringLiteral("Hello 世界, wide text works.\nSecond line ends here."));

        h.session->answer(a.requestId, ApprovalChoice::Allow);
        h.session->answer(a.requestId, ApprovalChoice::Deny); // a second answer is dropped
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 1; }, 10000));
        QCOMPARE(h.turns.first().status, QStringLiteral("success"));

        QVERIFY(h.session->sendPrompt(QStringLiteral("second")));
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 2; }, 10000));

        QVERIFY(!h.session->requestModel(QStringLiteral("claude-opus-9"), &why));
        QVERIFY(why.contains(QStringLiteral("not one of the models")));
        QVERIFY(h.session->requestModel(QStringLiteral("sonnet"), &why));
        QVERIFY(QTest::qWaitFor([&] { return !h.models.isEmpty(); }, 10000));
        QCOMPARE(h.models.first(), QStringLiteral("claude-sonnet-5-5"));
        QCOMPARE(h.session->model(), QStringLiteral("claude-sonnet-5-5"));

        QVERIFY(!h.session->requestMode(PermissionMode::Auto, &why));
        QVERIFY(why.contains(QStringLiteral("Auto")));
        QVERIFY(!h.session->requestMode(PermissionMode::Bypass, &why));
        QVERIFY(!h.session->requestMode(PermissionMode::Manual, &why)); // already
        QVERIFY(h.session->requestMode(PermissionMode::AcceptEdits, &why));
        QVERIFY(QTest::qWaitFor([&] { return !h.modes.isEmpty(); }, 10000));
        QCOMPARE(h.modes.first(), PermissionMode::AcceptEdits);
        QVERIFY(!h.ended); // the status report of the requested mode is accepted

        // What Licode sent: one allow echoing the raw input, Claude's own
        // mode name for set_permission_mode, and nothing out of order.
        const QList<QJsonObject> responses = h.controlResponses();
        QCOMPARE(responses.size(), 1);
        const QJsonObject allow = responses.first().value(QStringLiteral("response")).toObject();
        QCOMPARE(allow.value(QStringLiteral("behavior")).toString(), QStringLiteral("allow"));
        QCOMPARE(allow.value(QStringLiteral("updatedInput")).toObject().value(QStringLiteral("file_path")).toString(),
                 QStringLiteral("$PROJECT/hello.txt"));
        QCOMPARE(h.controlRequests("set_permission_mode").first().value(QStringLiteral("mode")).toString(),
                 QStringLiteral("acceptEdits"));
        QCOMPARE(h.controlRequests("set_model").first().value(QStringLiteral("model")).toString(), QStringLiteral("sonnet"));
        QVERIFY2(h.mismatches().isEmpty(), QJsonDocument(h.mismatches().value(0)).toJson().constData());

        // Restricted launch as in 0.1a, plus text deltas.
        QStringList argv;
        for (const QJsonObject &l : h.sb.fakeLog()) {
            if (l.contains(QStringLiteral("argv")) && argv.isEmpty())
                for (const QJsonValue &v : l.value(QStringLiteral("argv")).toArray())
                    argv << v.toString();
        }
        QCOMPARE(argv.value(argv.indexOf(QStringLiteral("--setting-sources")) + 1), QStringLiteral("user"));
        QVERIFY(argv.contains(QStringLiteral("--strict-mcp-config")));
        QVERIFY(argv.contains(QStringLiteral("--no-session-persistence")));
        QVERIFY(argv.contains(QStringLiteral("--include-partial-messages")));
        QCOMPARE(argv.value(argv.indexOf(QStringLiteral("--permission-prompts")) + 1), QStringLiteral("host"));

        h.session->stop();
        QVERIFY(QTest::qWaitFor([&] { return h.ended.has_value(); }, 10000));
        QCOMPARE(h.ended->first, 0);
    }

    void recordedAllowFollowUpAndModeChange()
    {
        // e05-manual-allow: the recorded models list was omitted, so /model
        // has nothing to offer; the mode change is the recorded one.
        Harness h(recorded("e05-manual-allow.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        QVERIFY(!h.session->modelsReported());
        QVERIFY(h.session->sendPrompt(QStringLiteral("edit")));
        QVERIFY(QTest::qWaitFor([&] { return !h.approvals.isEmpty(); }, 10000));
        QCOMPARE(h.approvals.first().modeSuggestions, QList<PermissionMode>{PermissionMode::AcceptEdits});
        h.session->answer(h.approvals.first().requestId, ApprovalChoice::Allow);
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 1; }, 10000));
        QCOMPARE(h.turns.first().status, QStringLiteral("success"));
        QVERIFY(h.session->sendPrompt(QStringLiteral("explain")));
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 2; }, 10000));
        QString why;
        QVERIFY(!h.session->requestModel(QStringLiteral("haiku"), &why));
        QVERIFY(why.contains(QStringLiteral("did not report")));
        QVERIFY(h.session->requestMode(PermissionMode::AcceptEdits, &why));
        QVERIFY(QTest::qWaitFor([&] { return !h.modes.isEmpty(); }, 10000));
        QCOMPARE(h.session->mode(), PermissionMode::AcceptEdits);
        QVERIFY(!h.ended);
        QVERIFY(h.mismatches().isEmpty());
    }

    void recordedDeny()
    {
        Harness h(recorded("e05-manual-deny.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        h.session->sendPrompt(QStringLiteral("edit"));
        QVERIFY(QTest::qWaitFor([&] { return !h.approvals.isEmpty(); }, 10000));
        h.session->answer(h.approvals.first().requestId, ApprovalChoice::Deny);
        QVERIFY(QTest::qWaitFor([&] { return !h.turns.isEmpty(); }, 10000));
        QCOMPARE(h.turns.first().status, QStringLiteral("success"));
        QVERIFY(h.turns.first().denials >= 1);
        const QJsonObject deny = h.controlResponses().first().value(QStringLiteral("response")).toObject();
        QCOMPARE(deny.value(QStringLiteral("behavior")).toString(), QStringLiteral("deny"));
        QVERIFY(deny.value(QStringLiteral("message")).toString().contains(QStringLiteral("user denied")));
    }

    void recordedInterruptWithOpenApproval()
    {
        Harness h(recorded("e05-interrupt-approval.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        h.session->sendPrompt(QStringLiteral("edit"));
        QVERIFY(QTest::qWaitFor([&] { return !h.approvals.isEmpty(); }, 10000));
        const QString id = h.approvals.first().requestId;
        h.session->interrupt();
        // Licode closes the open request itself, at once.
        QCOMPARE(h.closed.size(), 1);
        QCOMPARE(h.closed.first(), (std::pair{id, QStringLiteral("interrupted")}));
        h.session->answer(id, ApprovalChoice::Allow); // late: never sent
        QVERIFY(QTest::qWaitFor([&] { return !h.turns.isEmpty(); }, 10000));
        QCOMPARE(h.turns.first().status, QStringLiteral("interrupted"));
        QCOMPARE(h.closed.size(), 1); // Claude's control_cancel_request adds nothing
        QVERIFY(h.controlResponses().isEmpty());
        QCOMPARE(h.controlRequests("interrupt").size(), 1);
    }

    void interruptThenNextTurn()
    {
        Harness h(synthetic("synthetic-interactive-interrupt.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        h.session->sendPrompt(QStringLiteral("long"));
        QVERIFY(QTest::qWaitFor([&] { return !h.approvals.isEmpty(); }, 10000));
        QCOMPARE(h.approvals.first().decisionReason, QStringLiteral("This command requires approval"));
        h.session->interrupt();
        QCOMPARE(h.session->state(), ClaudeSession::State::Interrupting);
        QVERIFY(QTest::qWaitFor([&] { return !h.turns.isEmpty(); }, 10000));
        QCOMPARE(h.turns.first().status, QStringLiteral("interrupted"));
        QVERIFY(h.session->sendPrompt(QStringLiteral("next")));
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 2; }, 10000));
        QCOMPARE(h.turns.at(1).status, QStringLiteral("success"));
        QVERIFY(h.mismatches().isEmpty());
    }

    void approvalSwitchesModeAfterTurn()
    {
        Harness h(synthetic("synthetic-approval-switch.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        h.session->sendPrompt(QStringLiteral("edit"));
        QVERIFY(QTest::qWaitFor([&] { return !h.approvals.isEmpty(); }, 10000));
        h.session->answer(h.approvals.first().requestId, ApprovalChoice::AllowAndSwitchMode, PermissionMode::AcceptEdits);
        QCOMPARE(h.session->mode(), PermissionMode::Manual); // not before the turn ends
        QVERIFY(QTest::qWaitFor([&] { return !h.modes.isEmpty(); }, 10000));
        QCOMPARE(h.session->mode(), PermissionMode::AcceptEdits);
        QVERIFY(h.session->sendPrompt(QStringLiteral("next")));
        QVERIFY(QTest::qWaitFor([&] { return h.turns.size() == 2; }, 10000));
        QVERIFY(!h.ended);
        QVERIFY(h.mismatches().isEmpty());
    }

    void approvedPlanLeavesPlanMode()
    {
        Harness h(synthetic("synthetic-plan-approve.jsonl"), PermissionMode::Plan);
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        h.session->sendPrompt(QStringLiteral("plan it"));
        QVERIFY(QTest::qWaitFor([&] { return !h.approvals.isEmpty(); }, 10000));
        QCOMPARE(h.approvals.first().tool, QStringLiteral("ExitPlanMode"));
        QVERIFY(h.approvals.first().requiresUserInteraction);
        QVERIFY(h.approvals.first().input.value(QStringLiteral("plan")).toString().contains(QStringLiteral("hello")));
        h.session->answer(h.approvals.first().requestId, ApprovalChoice::AllowAndSwitchMode, PermissionMode::AcceptEdits);
        // Claude reports Manual on its own (allowed after an approved plan),
        // then Licode switches to the chosen mode once the turn ends.
        QVERIFY(QTest::qWaitFor([&] { return h.modes.size() == 2; }, 10000));
        QCOMPARE(h.modes.at(0), PermissionMode::Manual);
        QCOMPARE(h.modes.at(1), PermissionMode::AcceptEdits);
        QVERIFY(!h.ended);
    }

    void modeDriftStopsRuntime()
    {
        Harness h(synthetic("synthetic-interactive-mode-drift.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        h.session->sendPrompt(QStringLiteral("x"));
        QVERIFY(QTest::qWaitFor([&] { return h.ended.has_value(); }, 10000));
        QCOMPARE(h.ended->first, 6);
        QVERIFY(h.ended->second.contains(QStringLiteral("bypassPermissions")));
    }

    void malformedResultStopsRuntime()
    {
        Harness h(synthetic("synthetic-interactive-malformed.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        h.session->sendPrompt(QStringLiteral("x"));
        QVERIFY(QTest::qWaitFor([&] { return h.ended.has_value(); }, 10000));
        QCOMPARE(h.ended->first, 1);
        QVERIFY(h.ended->second.contains(QStringLiteral("malformed")));
        QVERIFY(h.turns.isEmpty()); // never reported as a finished turn
    }

    void strictHandshake_data()
    {
        QTest::addColumn<QString>("fixture");
        QTest::addColumn<QByteArray>("fakeMode");
        QTest::newRow("rejected") << synthetic("synthetic-init-error.jsonl") << QByteArray();
        QTest::newRow("result-before-prompt") << synthetic("synthetic-result-before-prompt.jsonl") << QByteArray();
        QTest::newRow("noise-no-init") << synthetic("synthetic-noise-no-init.jsonl") << QByteArray();
        QTest::newRow("hang") << QString() << QByteArray("hang");
    }

    void strictHandshake()
    {
        QFETCH(QString, fixture);
        QFETCH(QByteArray, fakeMode);
        Harness h(fixture, PermissionMode::Manual, 800, fakeMode);
        QVERIFY(QTest::qWaitFor([&] { return h.ended.has_value(); }, 10000));
        QVERIFY(!h.ready);
        QCOMPARE(h.ended->first, 5);
        for (const QJsonObject &m : h.sent())
            QVERIFY(m.value(QStringLiteral("type")).toString() != QLatin1String("user"));
    }

    void startedInWrongMode()
    {
        // e05-plan's initialize reports "plan"; a Manual session must refuse it.
        Harness h(recorded("e05-plan.jsonl"), PermissionMode::Manual);
        QVERIFY(QTest::qWaitFor([&] { return h.ended.has_value(); }, 10000));
        QCOMPARE(h.ended->first, 6);
        QVERIFY(!h.ready);
    }

    void eventsAreRedacted()
    {
        Harness h(synthetic("synthetic-secrets.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        h.session->sendPrompt(QStringLiteral("x"));
        QVERIFY(QTest::qWaitFor([&] { return !h.approvals.isEmpty(); }, 10000));
        QVERIFY(!h.approvals.first().input.value(QStringLiteral("command")).toString().contains(QStringLiteral("synthAbcdef")));
        h.session->answer(h.approvals.first().requestId, ApprovalChoice::Deny);
        QVERIFY(QTest::qWaitFor([&] { return !h.turns.isEmpty(); }, 10000));
        for (const Event &e : h.session->record().events()) {
            const QByteArray j = QJsonDocument(e.toJson()).toJson();
            QVERIFY2(!j.contains("SYNTHETICSECRET") && !j.contains("PRIVATE-REASONING") && !j.contains("hunter2"), j.constData());
        }
    }

    void reasoningEffortPerModelAndControl()
    {
        Harness h(synthetic("synthetic-effort.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));
        QCOMPARE(h.session->supportedEfforts().size(), 5);
        QVERIFY(!h.session->effort().has_value());

        QString why;
        // Already default -> refused without contacting Claude.
        QVERIFY(!h.session->requestEffort(std::nullopt, &why));
        QVERIFY(why.contains(QStringLiteral("already default")));

        // Set effort to high -> sends apply_flag_settings {"effortLevel": "high"}.
        QVERIFY(h.session->requestEffort(ReasoningEffort::High, &why));
        QVERIFY(QTest::qWaitFor([&] { return h.efforts.size() == 1; }, 10000));
        QCOMPARE(h.efforts.first(), ReasoningEffort::High);
        QCOMPARE(h.session->effort(), ReasoningEffort::High);

        // Reset to default -> sends apply_flag_settings {"effortLevel": null}.
        QVERIFY(h.session->requestEffort(std::nullopt, &why));
        QVERIFY(QTest::qWaitFor([&] { return h.efforts.size() == 2; }, 10000));
        QVERIFY(!h.efforts.at(1).has_value());
        QVERIFY(!h.session->effort().has_value());

        const auto reqs = h.controlRequests("apply_flag_settings");
        QCOMPARE(reqs.size(), 2);
        QCOMPARE(reqs.at(0).value(QStringLiteral("settings")).toObject().value(QStringLiteral("effortLevel")).toString(),
                 QStringLiteral("high"));
        QVERIFY(reqs.at(1).value(QStringLiteral("settings")).toObject().value(QStringLiteral("effortLevel")).isNull());

        // Switch to Sonnet 4.6 (no xhigh): xhigh is refused locally.
        QVERIFY(h.session->requestModel(QStringLiteral("claude-sonnet-4-6"), &why));
        QVERIFY(QTest::qWaitFor([&] { return h.models.size() == 1; }, 10000));
        QCOMPARE(h.session->supportedEfforts().size(), 4);
        QVERIFY(!h.session->requestEffort(ReasoningEffort::XHigh, &why));
        QVERIFY(why.contains(QStringLiteral("not supported")));

        // Switch to Haiku 4.5 (no supportsEffort): any effort level is refused.
        QVERIFY(h.session->requestModel(QStringLiteral("claude-haiku-4-5-20251001"), &why));
        QVERIFY(QTest::qWaitFor([&] { return h.models.size() == 2; }, 10000));
        QVERIFY(h.session->supportedEfforts().isEmpty());
        QVERIFY(!h.session->requestEffort(ReasoningEffort::Low, &why));
        QVERIFY(why.contains(QStringLiteral("does not support reasoning effort")));
        QVERIFY(h.mismatches().isEmpty());
    }

    void usageReportAndError()
    {
        Harness h(synthetic("synthetic-usage.jsonl"));
        QVERIFY(QTest::qWaitFor([&] { return h.ready; }, 10000));

        QString why;
        QVERIFY(h.session->requestUsage(&why));
        // A second concurrent request while one is in flight is refused locally.
        QVERIFY(!h.session->requestUsage(&why));
        QVERIFY(why.contains(QStringLiteral("already in flight")));

        QVERIFY(QTest::qWaitFor([&] { return h.usages.size() == 1; }, 10000));
        const ClaudeUsageReport &r = h.usages.first();
        QCOMPARE(r.subscriptionType, QStringLiteral("pro"));
        QVERIFY(r.rateLimitsAvailable);
        QCOMPARE(r.limits.size(), 2);
        QCOMPARE(r.limits.at(0).kind, QStringLiteral("session"));
        QCOMPARE(r.limits.at(0).usedPercent, 64.5);
        QVERIFY(r.limits.at(0).hasPrecise);
        QCOMPARE(r.limits.at(1).kind, QStringLiteral("weekly_all"));
        QCOMPARE(r.limits.at(1).usedPercent, 90.9);
        QCOMPARE(r.limits.at(1).severity, QStringLiteral("critical"));
        QVERIFY(r.extraUsage.has_value());
        QVERIFY(r.extraUsage->enabled);
        QCOMPARE(r.extraUsage->usedAmount, 4.20);
        QCOMPARE(r.extraUsage->limitAmount, 20.00);
        QCOMPARE(r.extraUsage->currency, QStringLiteral("USD"));
        QVERIFY(r.hasSessionCost);
        QCOMPARE(r.sessionCostUsd, 0.42);

        // Second request returns an error control_response.
        QVERIFY(h.session->requestUsage(&why));
        QVERIFY(QTest::qWaitFor([&] { return h.failures.size() == 1; }, 10000));
        QVERIFY(h.failures.first().contains(QStringLiteral("could not fetch usage")));
        QVERIFY(h.failures.first().contains(QStringLiteral("temporarily unavailable")));
        QCOMPARE(h.controlRequests("get_usage").size(), 2);
        QVERIFY(h.mismatches().isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestSession)
#include "test_session.moc"
