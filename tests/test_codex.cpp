// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

// The Codex adapter (0.2): `codex app-server` against the fake codex, which
// replays turns recorded from Codex 0.178.0 (protocol/codex/0.178.0/fixtures),
// and the requests Licode sends checked against every pinned schema.

#include "codex/codexprobe.h"
#include "codex/codexprotocol.h"
#include "claude/claudechoices.h"
#include "codex/codexsession.h"
#include "codex/codexversion.h"
#include "runtimeversion.h"
#include "codex/codexhome.h"
#include "runtimelaunch.h"
#include "arguments.h"

#include "testutil.h"

#include <QEventLoop>
#include <QSignalSpy>

using namespace licode;
using namespace testutil;

namespace {

const QString kCodexId = QStringLiteral("01a2b3c4-0000-7000-8000-00000000c0de");

QJsonObject requestFor(const QList<QJsonObject> &requests, const QString &method)
{
    for (const QJsonObject &r : requests) {
        if (r.value(QStringLiteral("method")).toString() == method)
            return r;
    }
    return {};
}

QStringList methodsOf(const QList<QJsonObject> &requests)
{
    QStringList out;
    for (const QJsonObject &r : requests) {
        if (r.contains(QStringLiteral("method")))
            out << r.value(QStringLiteral("method")).toString();
    }
    return out;
}

QJsonObject readJson(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

// Every enum value of method names in a ClientRequest/ServerNotification/
// ServerRequest schema file.
QSet<QString> schemaMethods(const QString &file)
{
    QSet<QString> out;
    const QJsonObject schema = readJson(file);
    std::function<void(const QJsonValue &)> walk = [&](const QJsonValue &v) {
        if (v.isObject()) {
            const QJsonObject o = v.toObject();
            const QJsonObject props = o.value(QStringLiteral("properties")).toObject();
            const QJsonArray methodEnum = props.value(QStringLiteral("method")).toObject().value(QStringLiteral("enum")).toArray();
            for (const QJsonValue &m : methodEnum)
                out.insert(m.toString());
            for (const QJsonValue &c : o)
                walk(c);
        } else if (v.isArray()) {
            for (const QJsonValue &c : v.toArray())
                walk(c);
        }
    };
    walk(schema);
    return out;
}

struct SessionRun {
    QList<Event> events;
    QList<Approval> approvals;
    std::optional<TurnOutcome> outcome;
    int endCode = -1;
};

CodexRunOptions fakeOptions(const Sandbox &sb, const QString &fixture = {})
{
    CodexRunOptions o;
    o.executable = fakeCodex();
    o.workingDirectory = sb.project;
    o.untrustedRoots = {sb.project};
    QProcessEnvironment env;
    env.insert(QStringLiteral("HOME"), sb.home);
    env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
    env.insert(QStringLiteral("FAKE_CODEX_LOG"), sb.codexLog);
    if (!fixture.isEmpty())
        env.insert(QStringLiteral("FAKE_CODEX_FIXTURE"), fixture);
    o.environment = env;
    o.handshakeTimeoutMs = 10000;
    o.interruptGraceMs = 5000;
    return o;
}

bool waitFor(const std::function<bool()> &cond, int ms = 15000)
{
    QElapsedTimer t;
    t.start();
    while (!cond() && t.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    return cond();
}

} // namespace

class TestCodex : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    // ---- pinned decisions ---------------------------------------------------

    void versionsAndModes()
    {
        QCOMPARE(codexTestedVersions(), (QStringList{QStringLiteral("0.177.4"), QStringLiteral("0.178.0")}));
        QVERIFY(parseCodexVersion(QStringLiteral("codex-cli 0.178.0")).has_value());
        const QStringList versions = codexTestedVersions();
        QCOMPARE(classifyVersion(0, 178, 0, versions), VersionStatus::Verified);
        QCOMPARE(classifyVersion(0, 177, 4, versions), VersionStatus::Verified);
        QCOMPARE(classifyVersion(0, 177, 5, versions), VersionStatus::Unverified);
        QCOMPARE(classifyVersion(0, 177, 3, versions), VersionStatus::Refused);
        QCOMPARE(classifyVersion(0, 178, 1, versions), VersionStatus::Unverified);
        QCOMPARE(classifyVersion(0, 179, 0, versions), VersionStatus::Unverified);
        QCOMPARE(classifyVersion(0, 176, 9, versions), VersionStatus::Refused);
        QVERIFY(!parseCodexVersion(QStringLiteral("claude 0.178.0")).has_value());
        QVERIFY(!parseCodexVersion(QStringLiteral("codex-cli 0.178.0-beta")));
        QVERIFY(!parseCodexVersion(QStringLiteral("codex-cli 0.178.99999999999999999999")));

        const CodexModeSupport manual = codexModeSupport(PermissionMode::Manual, true);
        QVERIFY(manual.supported);
        QCOMPARE(manual.approvalPolicy, QStringLiteral("on-request"));
        QCOMPARE(manual.sandbox, QStringLiteral("readOnly"));
        QCOMPARE(codexModeSupport(PermissionMode::Manual, false).approvalPolicy, QStringLiteral("never"));
        for (PermissionMode m : {PermissionMode::AcceptEdits, PermissionMode::Auto, PermissionMode::Plan, PermissionMode::Bypass}) {
            QVERIFY(codexModeSupport(m, true).supported);
            QVERIFY(codexModeSupport(m, false).supported);
            QVERIFY(codexModeSupport(m, true).reason.isEmpty());
        }
    }

    void threadParamsPinTheSafeDefaults()
    {
        CodexRunOptions o;
        o.workingDirectory = QStringLiteral("/p/sub");
        o.untrustedRoots = {QStringLiteral("/p"), QStringLiteral("/")};
        o.model = QStringLiteral("gpt-fake-1");
        const QJsonObject p = codexThreadParams(o);
        QCOMPARE(p.value(QStringLiteral("sandbox")).toString(), QStringLiteral("read-only")); // never workspace-write
        QCOMPARE(p.value(QStringLiteral("approvalPolicy")).toString(), QStringLiteral("on-request"));
        QCOMPARE(p.value(QStringLiteral("approvalsReviewer")).toString(), QStringLiteral("user"));
        QVERIFY(p.value(QStringLiteral("ephemeral")).toBool());
        const QJsonObject config = p.value(QStringLiteral("config")).toObject();
        QCOMPARE(config.value(QStringLiteral("shell_environment_policy")).toObject().value(QStringLiteral("exclude")).toArray(),
                 QJsonArray{QStringLiteral("ACCESS_TOKEN")});
        QCOMPARE(config.value(QStringLiteral("project_doc_max_bytes")).toInt(-1), 0);
        const QJsonObject projects = config.value(QStringLiteral("projects")).toObject();
        QCOMPARE(projects.value(QStringLiteral("/p")).toObject().value(QStringLiteral("trust_level")).toString(),
                 QStringLiteral("untrusted"));
        QCOMPARE(projects.value(QStringLiteral("/")).toObject().value(QStringLiteral("trust_level")).toString(),
                 QStringLiteral("untrusted"));
        QVERIFY(!p.contains(QStringLiteral("threadId")));
        QVERIFY(!p.contains(QStringLiteral("developerInstructions")));

        o.forkThreadId = kCodexId;
        o.systemPrompt = QStringLiteral("Custom instructions");
        const QJsonObject f = codexThreadParams(o);
        QCOMPARE(f.value(QStringLiteral("threadId")).toString(), kCodexId);
        QVERIFY(f.value(QStringLiteral("excludeTurns")).toBool());
        QVERIFY(f.value(QStringLiteral("ephemeral")).toBool());
        QCOMPARE(f.value(QStringLiteral("developerInstructions")).toString(), o.systemPrompt);
    }

    void userTrustedFoldersAreFound()
    {
        QTemporaryDir home;
        QFile f(home.filePath(QStringLiteral("config.toml")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("model = \"x\"\n[projects.\"/work\"]\ntrust_level = \"trusted\"\n"
                "[projects.'/work/repo/sub']\ntrust_level = \"trusted\"\n[projects.\"relative\"]\n"
                "[projects.\"/elsewhere\"]\ntrust_level = \"trusted\"\n");
        f.close();
        QCOMPARE(codexUserTrustedRoots(home.path(), {QStringLiteral("/work/repo")}), QStringList{QStringLiteral("/work")});
        QCOMPARE(codexUserTrustedRoots(home.path(), {QStringLiteral("/work/repo/sub/x")}),
                 (QStringList{QStringLiteral("/work"), QStringLiteral("/work/repo/sub")}));
        QVERIFY(codexUserTrustedRoots(home.path(), {QStringLiteral("/other")}).isEmpty());
        QVERIFY(codexUserTrustedRoots(QStringLiteral("/no/such/home"), {QStringLiteral("/work")}).isEmpty());
    }

    void modelListDropsHiddenAndUnknownEfforts()
    {
        QJsonObject result = readJson(QString()); // empty
        QVERIFY(parseCodexModelList(result).isEmpty());
        const QJsonObject list{
            {QStringLiteral("data"),
             QJsonArray{QJsonObject{{QStringLiteral("model"), QStringLiteral("a")},
                                    {QStringLiteral("isDefault"), true},
                                    {QStringLiteral("supportedReasoningEfforts"),
                                     QJsonArray{QJsonObject{{QStringLiteral("reasoningEffort"), QStringLiteral("high")}},
                                                QJsonObject{{QStringLiteral("reasoningEffort"), QStringLiteral("ultra")}},
                                                QJsonObject{{QStringLiteral("reasoningEffort"), QStringLiteral("persistent")}}}}},
                        QJsonObject{{QStringLiteral("model"), QStringLiteral("b")}, {QStringLiteral("hidden"), true}}}}};
        const QList<ModelInfo> models = parseCodexModelList(list);
        QCOMPARE(models.size(), 1);
        QCOMPARE(models.first().supportedEfforts, QList<ReasoningEffort>{ReasoningEffort::High});
        QVERIFY(models.first().isDefault);
    }

    void qualifiedModels()
    {
        QualifiedModel q = splitQualifiedModel(QStringLiteral("codex:gpt-fake-1"));
        QCOMPARE(q.runtime, std::optional<Runtime>(Runtime::Codex));
        QCOMPARE(q.model, QStringLiteral("gpt-fake-1"));
        q = splitQualifiedModel(QStringLiteral("claude-opus[1m]"));
        QVERIFY(!q.runtime);
        q = splitQualifiedModel(QStringLiteral("us.anthropic.claude:0"));
        QVERIFY(!q.runtime);
        QCOMPARE(chooseRuntime(std::nullopt, QStringLiteral("codex:x")), Runtime::Codex);
        QCOMPARE(chooseRuntime(std::nullopt, QStringLiteral("sonnet")), Runtime::Claude);
    }

    void argumentParsing()
    {
        using cli::parseArguments;
        using K = cli::Request::Kind;
        auto args = [](std::initializer_list<const char *> l) {
            QStringList out;
            for (const char *a : l)
                out << QString::fromLatin1(a);
            return out;
        };
        cli::Request r = parseArguments(args({"-p", "x", "--model", "codex:gpt-fake-1"}));
        QVERIFY(r.error.isEmpty());
        QCOMPARE(r.runtime, std::optional<Runtime>(Runtime::Codex));
        QCOMPARE(r.model, QStringLiteral("gpt-fake-1"));
        r = parseArguments(args({"-p", "x", "--runtime", "codex"}));
        QCOMPARE(r.runtime, std::optional<Runtime>(Runtime::Codex));
        QVERIFY(r.model.isEmpty());
        QVERIFY(!parseArguments(args({"-p", "x", "--runtime", "unknown-runtime"})).error.isEmpty());
        QVERIFY(!parseArguments(args({"-p", "x", "--runtime", "claude", "--model", "codex:y"})).error.isEmpty());
        QVERIFY(!parseArguments(args({"-p", "x", "--model", "codex:"})).error.isEmpty());
        r = parseArguments(args({"--resume", "codex:01a2b3c4-0000-7000-8000-00000000c0de"}));
        QCOMPARE(r.kind, K::Interactive);
        QCOMPARE(r.runtime, std::optional<Runtime>(Runtime::Codex));
        QCOMPARE(r.resumeId, kCodexId);
        r = parseArguments(args({"-p", "x", "--resume", "claude:abc"}));
        QCOMPARE(r.kind, K::Print);
        QCOMPARE(r.runtime, std::optional<Runtime>(Runtime::Claude));
        QVERIFY(!parseArguments(args({"--resume", "codex:../x"})).error.isEmpty());
        QVERIFY(!parseArguments(args({"--resume", "codex:x", "--runtime", "claude"})).error.isEmpty());
        r = parseArguments(args({"import"}));
        QCOMPARE(r.kind, K::Import);
        QCOMPARE(r.importWhat, QStringLiteral("sessions"));
        r = parseArguments(args({"import", "skills", "--runtime", "codex", "--json"}));
        QCOMPARE(r.importWhat, QStringLiteral("skills"));
        QVERIFY(r.importJson);
        r = parseArguments(args({"import", "show", "claude:abc"}));
        QCOMPARE(r.importRef, QStringLiteral("claude:abc"));
        QVERIFY(!parseArguments(args({"import", "show"})).error.isEmpty());
        QVERIFY(!parseArguments(args({"import", "show", "nope"})).error.isEmpty());
        QVERIFY(!parseArguments(args({"import", "everything"})).error.isEmpty());
        QVERIFY(!parseArguments(args({"--model", "x", "import"})).error.isEmpty());
    }

    // ---- the pinned schemas ---------------------------------------------------

    void requestsConformToEveryTestedSchema()
    {
        for (const QString &version : codexTestedVersions()) {
            const QString dir = QStringLiteral(CODEX_PROTOCOL_ROOT "/") + version + QStringLiteral("/schema");
            QVERIFY2(QFileInfo(dir).isDir(), qPrintable(dir));
            const QSet<QString> client = schemaMethods(dir + QStringLiteral("/ClientRequest.json"));
            const QSet<QString> clientNotifications = schemaMethods(dir + QStringLiteral("/ClientNotification.json"));
            const QSet<QString> notifications = schemaMethods(dir + QStringLiteral("/ServerNotification.json"));
            const QSet<QString> requests = schemaMethods(dir + QStringLiteral("/ServerRequest.json"));
            QVERIFY(!client.isEmpty() && !notifications.isEmpty() && !requests.isEmpty());
            for (const QString &m : codex::clientRequests())
                QVERIFY2(client.contains(m), qPrintable(version + QStringLiteral(": client request ") + m));
            QVERIFY(clientNotifications.contains(QString::fromLatin1(codex::kInitialized)));
            for (const QString &m : codex::serverNotifications())
                QVERIFY2(notifications.contains(m), qPrintable(version + QStringLiteral(": notification ") + m));
            for (const QString &m : codex::serverRequests())
                QVERIFY2(requests.contains(m), qPrintable(version + QStringLiteral(": server request ") + m));
            for (const codex::ParamUse &use : codex::parameterUses()) {
                const QJsonObject schema = readJson(dir + QStringLiteral("/v2/") + QLatin1StringView(use.type)
                                                    + QStringLiteral(".json"));
                const QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
                if (props.isEmpty() && QLatin1StringView(use.type) == QLatin1String("InitializeParams")) {
                    const QJsonObject v1 = readJson(dir + QStringLiteral("/v1/InitializeParams.json"));
                    for (const QString &field : use.fields)
                        QVERIFY2(v1.value(QStringLiteral("properties")).toObject().contains(field), qPrintable(field));
                    continue;
                }
                QVERIFY2(!props.isEmpty(), qPrintable(version + QLatin1Char(' ') + QLatin1StringView(use.type)));
                for (const QString &field : use.fields)
                    QVERIFY2(props.contains(field),
                             qPrintable(version + QLatin1Char(' ') + QLatin1StringView(use.type) + QLatin1Char('.') + field));
            }
            // Experimental collaborationMode: its types exist in this version.
            const QJsonObject defs = readJson(dir + QStringLiteral("/codex_app_server_protocol.v2.schemas.json"))
                                         .value(QStringLiteral("definitions")).toObject();
            for (const codex::ParamUse &use : codex::experimentalTypeUses()) {
                const QJsonObject props = defs.value(QLatin1StringView(use.type)).toObject()
                                              .value(QStringLiteral("properties")).toObject();
                QVERIFY2(!props.isEmpty(), qPrintable(version + QLatin1Char(' ') + QLatin1StringView(use.type)));
                for (const QString &field : use.fields)
                    QVERIFY2(props.contains(field),
                             qPrintable(version + QLatin1Char(' ') + QLatin1StringView(use.type) + QLatin1Char('.') + field));
            }
            const QJsonArray modeKinds = defs.value(QStringLiteral("ModeKind")).toObject().value(QStringLiteral("enum")).toArray();
            for (const QString &mode : codex::collaborationModes())
                QVERIFY2(modeKinds.contains(mode), qPrintable(version + QStringLiteral(" ModeKind ") + mode));
            // The sandbox values Licode sends exist in the schema.
            const QByteArray turnStart = QJsonDocument(readJson(dir + QStringLiteral("/v2/TurnStartParams.json"))).toJson();
            QVERIFY(turnStart.contains("\"readOnly\""));
            QVERIFY(turnStart.contains("\"on-request\"") && turnStart.contains("\"never\""));
            const QByteArray threadStart = QJsonDocument(readJson(dir + QStringLiteral("/v2/ThreadStartParams.json"))).toJson();
            QVERIFY(threadStart.contains("\"read-only\""));
        }
    }

    // ---- the session against the fake --------------------------------------------

    void compactionTurns()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb, synthetic("synthetic-compaction-codex.jsonl")));
        QList<TurnOutcome> outcomes;
        QList<Approval> approvals;
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) { outcomes << o; });
        connect(&s, &AgentSession::approvalRequested, this, [&](const Approval &a) { approvals << a; });
        s.start();
        QVERIFY(waitFor([&] { return s.state() == AgentSession::State::Idle; }));
        QString error;
        QVERIFY(s.requestCompact(&error));
        QVERIFY(!s.requestCompact(&error));
        QVERIFY(waitFor([&] { return outcomes.size() == 1; }));
        QCOMPARE(outcomes.first().status, QStringLiteral("success"));
        QVERIFY(s.sendPrompt(QStringLiteral("after compact")));
        QVERIFY(waitFor([&] { return approvals.size() == 1; }));
        QCOMPARE(outcomes.size(), 1);
        QCOMPARE(s.openApprovals().size(), 1);
        s.answer(approvals.first().requestId, ApprovalChoice::Deny);
        QVERIFY(waitFor([&] { return outcomes.size() == 2; }));
        QCOMPARE(outcomes.last().status, QStringLiteral("success"));
        QCOMPARE(s.mode(), PermissionMode::Manual);
        QCOMPARE(s.model(), QStringLiteral("gpt-fake-1"));
        QList<QJsonObject> boundaries;
        for (const Event &e : s.record().events()) {
            if (e.type == EventType::Compaction)
                boundaries << e.data;
        }
        QCOMPARE(boundaries.size(), 2);
        QCOMPARE(boundaries.at(0).value(QStringLiteral("trigger")).toString(), QStringLiteral("manual"));
        QCOMPARE(boundaries.at(1).value(QStringLiteral("trigger")).toString(), QStringLiteral("auto"));
        QVERIFY(!boundaries.at(0).contains(QStringLiteral("tokens_before")));
        QVERIFY(s.requestCompact(&error));
        QVERIFY(waitFor([&] { return outcomes.size() == 3; }));
        QCOMPARE(outcomes.last().status, QStringLiteral("error"));
        QVERIFY(s.requestCompact(&error));
        s.interrupt();
        QVERIFY(waitFor([&] { return outcomes.size() == 4; }));
        QCOMPARE(outcomes.last().status, QStringLiteral("interrupted"));
        QVERIFY(s.sendPrompt(QStringLiteral("continue")));
        QVERIFY(waitFor([&] { return outcomes.size() == 5; }));
        QCOMPARE(outcomes.last().status, QStringLiteral("success"));
    }

    void permissionModesAcrossTurns()
    {
        Sandbox sb;
        CodexRunOptions options = fakeOptions(sb);
        options.allowBypassPermissions = true;
        CodexSession session(options);
        int finished = 0;
        connect(&session, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) {
            QCOMPARE(o.status, QStringLiteral("success"));
            ++finished;
        });
        session.start();
        QVERIFY(waitFor([&] { return session.state() == AgentSession::State::Idle; }));
        struct ModeCheck {
            PermissionMode mode;
            const char *sandbox;
            const char *policy;
            const char *reviewer;
            const char *collaboration;
        };
        const QList<ModeCheck> modes{
            {PermissionMode::AcceptEdits, "workspaceWrite", "on-request", "user", ""},
            {PermissionMode::Auto, "workspaceWrite", "on-request", "auto_review", ""},
            {PermissionMode::Plan, "readOnly", "never", "user", "plan"},
            {PermissionMode::Bypass, "dangerFullAccess", "never", "user", "default"},
            {PermissionMode::Manual, "readOnly", "on-request", "user", ""},
        };
        for (const ModeCheck &check : modes) {
            QString error;
            QVERIFY2(session.requestMode(check.mode, &error), qPrintable(error));
            QCOMPARE(session.mode(), check.mode);
            QVERIFY(session.sendPrompt(QStringLiteral("hello")));
            QVERIFY(!session.requestMode(PermissionMode::Manual, &error));
            const int expected = finished + 1;
            QVERIFY(waitFor([&] { return finished == expected; }));
            QJsonObject turn;
            for (const QJsonObject &request : sb.codexRequests()) {
                if (request.value(QStringLiteral("method")) == QLatin1String("turn/start"))
                    turn = request.value(QStringLiteral("params")).toObject();
            }
            QCOMPARE(turn.value(QStringLiteral("sandboxPolicy")).toObject().value(QStringLiteral("type")).toString(), QString::fromLatin1(check.sandbox));
            QCOMPARE(turn.value(QStringLiteral("approvalPolicy")).toString(), QString::fromLatin1(check.policy));
            QCOMPARE(turn.value(QStringLiteral("approvalsReviewer")).toString(), QString::fromLatin1(check.reviewer));
            QCOMPARE(turn.value(QStringLiteral("collaborationMode")).toObject().value(QStringLiteral("mode")).toString(), QString::fromLatin1(check.collaboration));
        }
        session.stop();
    }

    void planReviewRevisesThenImplements()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb, synthetic("synthetic-plan-codex.jsonl")));
        QList<Approval> approvals;
        QStringList closed;
        int finished = 0;
        QList<qsizetype> reviewsAtTurnEnd;
        connect(&s, &AgentSession::approvalRequested, this, [&](const Approval &a) { approvals << a; });
        connect(&s, &AgentSession::approvalClosed, this, [&](const QString &id, const QString &) { closed << id; });
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &) {
            ++finished;
            reviewsAtTurnEnd << s.openApprovals().size();
        });
        s.start();
        QVERIFY(waitFor([&] { return s.state() == AgentSession::State::Idle; }));
        QString error;
        QVERIFY2(s.requestMode(PermissionMode::Auto, &error), qPrintable(error));
        QVERIFY2(s.requestMode(PermissionMode::Plan, &error), qPrintable(error));
        auto lastTurn = [&] {
            QJsonObject turn;
            for (const QJsonObject &request : sb.codexRequests()) {
                if (request.value(QStringLiteral("method")) == QLatin1String("turn/start"))
                    turn = request.value(QStringLiteral("params")).toObject();
            }
            return turn;
        };
        auto lastText = [&] {
            const QJsonArray input = lastTurn().value(QStringLiteral("input")).toArray();
            return input.last().toObject().value(QStringLiteral("text")).toString();
        };
        auto collaboration = [&] {
            return lastTurn().value(QStringLiteral("collaborationMode")).toObject().value(QStringLiteral("mode")).toString();
        };

        QVERIFY(s.sendPrompt(QStringLiteral("plan it")));
        QVERIFY(waitFor([&] { return approvals.size() == 1; }));
        QCOMPARE(s.state(), AgentSession::State::Idle);
        const Approval first = approvals.first();
        QCOMPARE(first.tool, QStringLiteral("ExitPlanMode"));
        QCOMPARE(first.modeBeforePlan, std::optional<PermissionMode>(PermissionMode::Auto));
        QVERIFY(first.input.value(QStringLiteral("plan")).toString().contains(QStringLiteral("hello.txt")));
        QCOMPARE(s.openApprovals().size(), 1);
        QVERIFY(!s.answer(first.requestId, ApprovalChoice::AllowAndSwitchMode, PermissionMode::Plan));
        QCOMPARE(s.openApprovals().size(), 1);
        const QList<ApprovalOption> options = approvalOptions(first);
        QCOMPARE(options.first().key, QLatin1Char('y'));
        QCOMPARE(options.first().mode, PermissionMode::Auto);

        // Feedback: the next Plan turn carries it.
        QVERIFY(s.answer(first.requestId, ApprovalChoice::Deny, PermissionMode::Manual, {}, QStringLiteral("add a test")));
        QCOMPARE(closed, QStringList{first.requestId});
        QVERIFY(waitFor([&] { return lastText() == QLatin1String("add a test"); }));
        QCOMPARE(collaboration(), QStringLiteral("plan"));
        QVERIFY(waitFor([&] { return approvals.size() == 2; }));
        QCOMPARE(s.mode(), PermissionMode::Plan);

        // Approve: switch mode, then ask for the implementation.
        QVERIFY(s.answer(approvals.at(1).requestId, ApprovalChoice::AllowAndSwitchMode, PermissionMode::Auto));
        QCOMPARE(s.mode(), PermissionMode::Auto);
        QVERIFY(waitFor([&] { return lastText() == QLatin1String("Implement the plan."); }));
        QCOMPARE(collaboration(), QStringLiteral("default"));
        QVERIFY(waitFor([&] { return finished == 3; }));
        QCOMPARE(approvals.size(), 2); // no review after a non-Plan turn
        QCOMPARE(reviewsAtTurnEnd, (QList<qsizetype>{1, 1, 0}));
        QVERIFY(s.openApprovals().isEmpty());
        s.stop();
    }

    void syntheticTurnStreamsText()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb));
        QList<Event> events;
        connect(&s, &AgentSession::eventRecorded, this, [&](const Event &e) { events << e; });
        std::optional<TurnOutcome> outcome;
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) { outcome = o; });
        connect(&s, &AgentSession::ready, this, [&] { QVERIFY(s.sendPrompt(QStringLiteral("hello"))); });
        s.start();
        QVERIFY(waitFor([&] { return outcome.has_value(); }));
        QCOMPARE(outcome->status, QStringLiteral("success"));
        QCOMPARE(outcome->resultText, QStringLiteral("Hello from fake Codex."));
        QCOMPARE(outcome->usage.value(QStringLiteral("tokens")).toObject().value(QStringLiteral("input_tokens")).toInt(), 10);
        QCOMPARE(s.runtimeVersion(), QStringLiteral("0.178.0"));
        QCOMPARE(s.runtimeSessionId(), QStringLiteral("fake-thread-1"));
        QCOMPARE(s.models().size(), 2);
        QStringList types;
        for (const Event &e : events)
            types << eventTypeName(e.type);
        QVERIFY(types.contains(QStringLiteral("session_started")));
        QVERIFY(types.contains(QStringLiteral("text_delta")));
        QVERIFY(types.contains(QStringLiteral("turn_completed")));
        QVERIFY(types.contains(QStringLiteral("usage")));

        // A second turn with a model and effort change.
        QString err;
        QVERIFY2(s.requestModel(QStringLiteral("gpt-fake-mini"), &err), qPrintable(err));
        QVERIFY(!s.requestEffort(ReasoningEffort::High, &err)); // gpt-fake-mini: low only
        QVERIFY2(s.requestEffort(ReasoningEffort::Low, &err), qPrintable(err));
        QVERIFY(!s.requestModel(QStringLiteral("gpt-fake-hidden"), &err));
        QVERIFY(s.requestMode(PermissionMode::AcceptEdits, &err));
        std::optional<UsageReport> usage;
        connect(&s, &AgentSession::usageReceived, this, [&](const UsageReport &r) { usage = r; });
        QVERIFY(s.requestUsage(&err));
        QVERIFY(!s.requestUsage(&err)); // one account read in flight
        QVERIFY(waitFor([&] { return usage.has_value(); }));
        QCOMPARE(usage->limits.size(), 3);
        QCOMPARE(usage->limits.first().usedPercent, 27.0);
        QCOMPARE(usage->limits.last().model, QStringLiteral("gpt-fake-mini"));
        outcome.reset();
        QVERIFY(s.sendPrompt(QStringLiteral("again")));
        QVERIFY(waitFor([&] { return outcome.has_value(); }));
        const QList<QJsonObject> reqs = sb.codexRequests();
        QJsonObject secondTurn;
        for (const QJsonObject &r : reqs) {
            if (r.value(QStringLiteral("method")).toString() == QLatin1String("turn/start"))
                secondTurn = r.value(QStringLiteral("params")).toObject();
        }
        QCOMPARE(secondTurn.value(QStringLiteral("model")).toString(), QStringLiteral("gpt-fake-mini"));
        QCOMPARE(secondTurn.value(QStringLiteral("effort")).toString(), QStringLiteral("low"));
        QCOMPARE(secondTurn.value(QStringLiteral("approvalPolicy")).toString(), QStringLiteral("on-request"));
        QCOMPARE(secondTurn.value(QStringLiteral("sandboxPolicy")).toObject().value(QStringLiteral("type")).toString(),
                 QStringLiteral("workspaceWrite"));
        s.stop();
        QVERIFY(waitFor([&] { return s.state() == AgentSession::State::Ended; }));
    }

    void completedWebSearches()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb, synthetic("synthetic-web-search-codex.jsonl")));
        std::optional<TurnOutcome> outcome;
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) { outcome = o; });
        s.start();
        QVERIFY(waitFor([&] { return s.state() == AgentSession::State::Idle; }));
        QVERIFY(s.sendPrompt(QStringLiteral("search")));
        QVERIFY(waitFor([&] { return outcome.has_value(); }));
        QCOMPARE(outcome->status, QStringLiteral("success"));

        QList<QJsonObject> calls, results;
        for (const Event &e : s.record().events()) {
            if (e.type == EventType::ToolCall)
                calls << e.data;
            if (e.type == EventType::ToolResult)
                results << e.data;
        }
        QCOMPARE(calls.size(), 3);
        QCOMPARE(results.size(), 3);
        for (qsizetype i = 0; i < results.size(); ++i) {
            QCOMPARE(results[i].value(QStringLiteral("tool_use_id")), calls[i].value(QStringLiteral("tool_use_id")));
            QCOMPARE(results[i].value(QStringLiteral("status")).toString(), QStringLiteral("completed"));
            QCOMPARE(results[i].value(QStringLiteral("is_error")), QJsonValue(false));
            QVERIFY(!results[i].value(QStringLiteral("content")).toString().isEmpty());
        }
        QCOMPARE(results[0].value(QStringLiteral("input")).toObject().value(QStringLiteral("query")).toString(), QStringLiteral("Qt documentation"));
        const QString content = results[0].value(QStringLiteral("content")).toString();
        QVERIFY(content.contains(QStringLiteral("https://doc.qt.io/")));
        QVERIFY(content.contains(QStringLiteral("[REDACTED]")));
        QVERIFY(!content.contains(QStringLiteral("fixture-secret")));
        QCOMPARE(results[1].value(QStringLiteral("input")).toObject().value(QStringLiteral("queries")).toArray().size(), 2);
        QCOMPARE(results[2].value(QStringLiteral("input")).toObject().value(QStringLiteral("url")).toString(), QStringLiteral("https://doc.qt.io/"));
        QCOMPARE(results[2].value(QStringLiteral("content")).toString(), QStringLiteral("No result details reported by Codex."));
    }

    void recordedApprovalAccept()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb, codexRecorded("approval-accept.jsonl")));
        std::optional<TurnOutcome> outcome;
        QList<Approval> asked;
        QList<Event> events;
        connect(&s, &AgentSession::eventRecorded, this, [&](const Event &e) { events << e; });
        connect(&s, &AgentSession::approvalRequested, this, [&](const Approval &a) {
            asked << a;
            s.answer(a.requestId, ApprovalChoice::Allow);
        });
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) { outcome = o; });
        connect(&s, &AgentSession::ready, this, [&] { s.sendPrompt(QStringLiteral("Write the file.")); });
        s.start();
        QVERIFY(waitFor([&] { return outcome.has_value(); }));
        QCOMPARE(asked.size(), 1);
        QCOMPARE(asked.first().runtime, Runtime::Codex);
        QCOMPARE(asked.first().tool, QStringLiteral("command"));
        QVERIFY(asked.first().description.contains(QStringLiteral("approved.txt")));
        QCOMPARE(outcome->status, QStringLiteral("success"));
        QCOMPARE(outcome->resultText, QStringLiteral("done"));
        bool replied = false;
        for (const QJsonObject &r : sb.codexRequests()) {
            if (r.value(QStringLiteral("id")).toInt(-1) == 0 && r.contains(QStringLiteral("result")))
                replied = r.value(QStringLiteral("result")).toObject().value(QStringLiteral("decision")).toString()
                          == QLatin1String("accept");
        }
        QVERIFY(replied);
        bool toolCall = false, toolResult = false, allowed = false;
        for (const Event &e : events) {
            toolCall |= e.type == EventType::ToolCall && e.data.value(QStringLiteral("tool")).toString() == QLatin1String("command");
            toolResult |= e.type == EventType::ToolResult;
            allowed |= e.type == EventType::ApprovalAllowed;
        }
        QVERIFY(toolCall && toolResult && allowed);
        s.stop();
    }

    void recordedApprovalDecline()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb, codexRecorded("approval-decline.jsonl")));
        std::optional<TurnOutcome> outcome;
        connect(&s, &AgentSession::approvalRequested, this,
                [&](const Approval &a) { s.answer(a.requestId, ApprovalChoice::Deny); });
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) { outcome = o; });
        connect(&s, &AgentSession::ready, this, [&] { s.sendPrompt(QStringLiteral("Write the file.")); });
        s.start();
        QVERIFY(waitFor([&] { return outcome.has_value(); }));
        QVERIFY(outcome->denials >= 1);
        QVERIFY(outcome->denialsComplete);
        bool declined = false;
        for (const QJsonObject &r : sb.codexRequests())
            declined |= r.value(QStringLiteral("result")).toObject().value(QStringLiteral("decision")).toString()
                        == QLatin1String("decline");
        QVERIFY(declined);
        s.stop();
    }

    void recordedInterruptClosesApprovals()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb, codexRecorded("interrupt-approval.jsonl")));
        std::optional<TurnOutcome> outcome;
        QStringList closed;
        connect(&s, &AgentSession::approvalRequested, this, [&](const Approval &) { s.interrupt(); });
        connect(&s, &AgentSession::approvalClosed, this, [&](const QString &, const QString &reason) { closed << reason; });
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) { outcome = o; });
        connect(&s, &AgentSession::ready, this, [&] { s.sendPrompt(QStringLiteral("Write the file.")); });
        s.start();
        QVERIFY(waitFor([&] { return outcome.has_value(); }));
        QCOMPARE(closed, QStringList{QStringLiteral("interrupted")});
        QCOMPARE(outcome->status, QStringLiteral("interrupted"));
        QCOMPARE(codexTurnExitCode(*outcome), ExitInterrupted);
        // The open approval was never answered after the interrupt.
        for (const QJsonObject &r : sb.codexRequests())
            QVERIFY(!r.contains(QStringLiteral("result")));
        QCOMPARE(requestFor(sb.codexRequests(), QStringLiteral("turn/interrupt"))
                     .value(QStringLiteral("params")).toObject().value(QStringLiteral("turnId")).toString(),
                 QStringLiteral("01a28efb-1109-79e3-b15b-ab7779288162"));
        s.stop();
    }

    void recordedProviderError()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb, codexRecorded("provider-error.jsonl")));
        std::optional<TurnOutcome> outcome;
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) { outcome = o; });
        connect(&s, &AgentSession::ready, this, [&] { s.sendPrompt(QStringLiteral("Hello.")); });
        s.start();
        QVERIFY(waitFor([&] { return outcome.has_value(); }));
        QCOMPARE(outcome->status, QStringLiteral("error"));
        QCOMPARE(outcome->errorKind, QStringLiteral("codex_internalServerError"));
        QCOMPARE(codexTurnExitCode(*outcome), ExitProviderError);
        s.stop();
    }

    void recordedRuntimeExit()
    {
        Sandbox sb;
        CodexSession s(fakeOptions(sb, codexRecorded("runtime-exit.jsonl")));
        int endCode = -1;
        bool finished = false;
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &) { finished = true; });
        connect(&s, &AgentSession::ended, this, [&](int code, const QString &) { endCode = code; });
        connect(&s, &AgentSession::ready, this, [&] { s.sendPrompt(QStringLiteral("Wait.")); });
        s.start();
        QVERIFY(waitFor([&] { return endCode != -1; }));
        QVERIFY(!finished);
        QCOMPARE(endCode, int(ExitFailure));
    }

    void refusesAThreadThatIsNotEphemeral()
    {
        Sandbox sb;
        CodexRunOptions o = fakeOptions(sb);
        o.environment.insert(QStringLiteral("FAKE_CODEX_NOT_EPHEMERAL"), QStringLiteral("1"));
        CodexSession s(o);
        int endCode = -1;
        bool ready = false;
        connect(&s, &AgentSession::ready, this, [&] { ready = true; });
        connect(&s, &AgentSession::ended, this, [&](int code, const QString &) { endCode = code; });
        s.start();
        QVERIFY(waitFor([&] { return endCode != -1; }));
        QVERIFY(!ready);
        QCOMPARE(endCode, int(ExitBackendUnavailable));
    }

    void headlessDeclinesAtOnce()
    {
        Sandbox sb;
        CodexRunOptions o = fakeOptions(sb, codexRecorded("approval-accept.jsonl"));
        o.headless = true;
        CodexSession s(o);
        std::optional<TurnOutcome> outcome;
        int asked = 0;
        connect(&s, &AgentSession::approvalRequested, this, [&](const Approval &) { ++asked; });
        connect(&s, &AgentSession::turnFinished, this, [&](const TurnOutcome &o) { outcome = o; });
        connect(&s, &AgentSession::ready, this, [&] { s.sendPrompt(QStringLiteral("Write the file.")); });
        s.start();
        QVERIFY(waitFor([&] { return outcome.has_value(); }));
        QCOMPARE(asked, 0);
        QCOMPARE(outcome->denials, 1);
        QVERIFY(!outcome->denialsComplete); // approvalPolicy "never" refuses without asking
        QCOMPARE(requestFor(sb.codexRequests(), QStringLiteral("thread/start"))
                     .value(QStringLiteral("params")).toObject().value(QStringLiteral("approvalPolicy")).toString(),
                 QStringLiteral("never"));
        s.stop();
    }

    void probeReadsOnlyTheAccountType()
    {
        Sandbox sb;
        QProcessEnvironment env;
        env.insert(QStringLiteral("HOME"), sb.home);
        const CodexAccountProbe a = probeCodexAccount(fakeCodex(), 10000, env);
        QCOMPARE(a.loggedIn, std::optional<bool>(true));
        QCOMPARE(a.accountType, QStringLiteral("chatgpt"));
        QCOMPARE(a.models.size(), 2);
        const CodexVersionProbe v = probeCodexVersion(fakeCodex(), 10000, env);
        QVERIFY(v.version);
        QCOMPARE(v.version->text(), QStringLiteral("0.178.0"));
    }

    // ---- licode -p --------------------------------------------------------------

    void unverifiedPatchHeadless()
    {
        Sandbox sb;
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("FAKE_CODEX_VERSION"), QStringLiteral("0.178.1"));
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("hi"), QStringLiteral("--runtime"), QStringLiteral("codex"),
                                 QStringLiteral("--output-format"), QStringLiteral("json")},
                                env, sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject runtime = r.json().value(QStringLiteral("runtime")).toObject();
        QCOMPARE(runtime.value(QStringLiteral("version_status")).toString(), QStringLiteral("unverified"));
        QCOMPARE(runtime.value(QStringLiteral("version")).toString(), QStringLiteral("0.178.1"));
        QVERIFY(r.err.contains("not verified with Licode"));
    }

    void headlessRun()
    {
        Sandbox sb;
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("ACCESS_TOKEN"), QStringLiteral("SYNTHETIC-ACCESS-TOKEN"));
        env.insert(QStringLiteral("OPENAI_API_KEY"), QStringLiteral("sk-proj-SYNTHETICOPENAIKEY00000000000"));
        env.insert(QStringLiteral("CODEX_HOME"), sb.root.filePath(QStringLiteral("elsewhere")));
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("hi"), QStringLiteral("--runtime"), QStringLiteral("codex"),
                                 QStringLiteral("--output-format"), QStringLiteral("json")},
                                env, sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject result = r.json();
        QCOMPARE(result.value(QStringLiteral("result")).toString(), QStringLiteral("Hello from fake Codex."));
        QCOMPARE(result.value(QStringLiteral("runtime")).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("codex"));
        QCOMPARE(result.value(QStringLiteral("runtime")).toObject().value(QStringLiteral("version")).toString(),
                 QStringLiteral("0.178.0"));
        const QList<QJsonObject> reqs = sb.codexRequests();
        QCOMPARE(methodsOf(reqs), (QStringList{QStringLiteral("initialize"), QStringLiteral("initialized"),
                                               QStringLiteral("model/list"), QStringLiteral("thread/start"),
                                               QStringLiteral("turn/start")}));
        const QJsonObject thread = requestFor(reqs, QStringLiteral("thread/start")).value(QStringLiteral("params")).toObject();
        QCOMPARE(thread.value(QStringLiteral("sandbox")).toString(), QStringLiteral("read-only"));
        QVERIFY(thread.value(QStringLiteral("ephemeral")).toBool());
        QCOMPARE(thread.value(QStringLiteral("cwd")).toString(), QFileInfo(sb.project).canonicalFilePath());
        QVERIFY(thread.value(QStringLiteral("config")).toObject().value(QStringLiteral("projects")).toObject()
                    .contains(QFileInfo(sb.project).canonicalFilePath()));
        const QJsonObject turn = requestFor(reqs, QStringLiteral("turn/start")).value(QStringLiteral("params")).toObject();
        QCOMPARE(turn.value(QStringLiteral("approvalPolicy")).toString(), QStringLiteral("never"));
        // The clean environment: none of these reach Codex.
        for (const QJsonObject &l : sb.codexLogLines()) {
            const QJsonObject e = l.value(QStringLiteral("env")).toObject();
            if (l.contains(QStringLiteral("env"))) {
                QVERIFY(!e.contains(QStringLiteral("ACCESS_TOKEN")));
                QVERIFY(!e.contains(QStringLiteral("OPENAI_API_KEY")));
                QVERIFY(!e.contains(QStringLiteral("CODEX_HOME")));
                QCOMPARE(e.value(QStringLiteral("HOME")).toString(), sb.home);
            }
        }
        QVERIFY(!r.out.contains("SYNTHETIC"));
        QVERIFY(!r.err.contains("SYNTHETIC"));
    }

    void headlessModelAndEffort()
    {
        Sandbox sb;
        sb.setSettings({{QStringLiteral("sharedSystemPrompt"), QStringLiteral("Shared instructions")}});
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("hi"), QStringLiteral("--model"),
                                 QStringLiteral("codex:gpt-fake-1"), QStringLiteral("--effort"), QStringLiteral("high"),
                                 QStringLiteral("--output-format"), QStringLiteral("stream-json")},
                                sb.env(), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QList<QJsonObject> lines = r.jsonLines();
        QCOMPARE(lines.first().value(QStringLiteral("type")).toString(), QStringLiteral("run_started"));
        QCOMPARE(lines.last().value(QStringLiteral("type")).toString(), QStringLiteral("result"));
        const QJsonObject turn = requestFor(sb.codexRequests(), QStringLiteral("turn/start")).value(QStringLiteral("params")).toObject();
        QCOMPARE(turn.value(QStringLiteral("effort")).toString(), QStringLiteral("high"));
        QCOMPARE(requestFor(sb.codexRequests(), QStringLiteral("thread/start"))
                     .value(QStringLiteral("params")).toObject().value(QStringLiteral("model")).toString(),
                 QStringLiteral("gpt-fake-1"));
        QCOMPARE(requestFor(sb.codexRequests(), QStringLiteral("thread/start"))
                     .value(QStringLiteral("params")).toObject().value(QStringLiteral("developerInstructions")).toString(),
                 QStringLiteral("Shared instructions"));
    }

    void headlessRecordedOutcomes_data()
    {
        QTest::addColumn<QString>("fixture");
        QTest::addColumn<int>("exitCode");
        QTest::addColumn<QString>("errorKind");
        QTest::newRow("provider-error") << QStringLiteral("provider-error.jsonl") << 8 << QStringLiteral("codex_internalServerError");
        QTest::newRow("runtime-exit") << QStringLiteral("runtime-exit.jsonl") << 1 << QStringLiteral("missing_result");
        QTest::newRow("approval-denied") << QStringLiteral("approval-accept.jsonl") << 0 << QString();
    }

    void headlessRecordedOutcomes()
    {
        QFETCH(QString, fixture);
        QFETCH(int, exitCode);
        QFETCH(QString, errorKind);
        Sandbox sb;
        QProcessEnvironment env = sb.env();
        env.insert(QStringLiteral("FAKE_CODEX_FIXTURE"), codexRecorded(qPrintable(fixture)));
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--runtime"), QStringLiteral("codex"),
                                 QStringLiteral("--output-format"), QStringLiteral("json")},
                                env, sb.project);
        QCOMPARE(r.exitCode, exitCode);
        const QJsonObject result = r.json();
        QCOMPARE(result.value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(), errorKind);
        if (fixture == QLatin1String("approval-accept.jsonl")) {
            QCOMPARE(result.value(QStringLiteral("denials")).toArray().size(), 1);
            QVERIFY(!result.value(QStringLiteral("denials_complete")).toBool());
            QVERIFY(r.err.contains("headless runs cannot ask for approval"));
        }
    }

    void refusals_data()
    {
        QTest::addColumn<QStringList>("args");
        QTest::addColumn<QString>("setting");
        QTest::addColumn<int>("exitCode");
        QTest::addColumn<QString>("kind");
        const QStringList base{QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--runtime"), QStringLiteral("codex"),
                               QStringLiteral("--output-format"), QStringLiteral("json")};
        QTest::newRow("bypass-without-opt-in") << (base + QStringList{QStringLiteral("--permission-mode"), QStringLiteral("bypass")})
                                              << QString() << 3 << QStringLiteral("bypass_not_allowed");
        QTest::newRow("untested-version") << base << QStringLiteral("version") << 5 << QStringLiteral("unverified_version");
        QTest::newRow("repository-skills") << base << QStringLiteral("skills") << 7 << QStringLiteral("restricted_unavailable");
        QTest::newRow("unknown-resume") << (base + QStringList{QStringLiteral("--resume"), QStringLiteral("codex:nope")})
                                        << QString() << 2 << QStringLiteral("unknown_session");
    }

    void refusals()
    {
        QFETCH(QStringList, args);
        QFETCH(QString, setting);
        QFETCH(int, exitCode);
        QFETCH(QString, kind);
        Sandbox sb;
        QProcessEnvironment env = sb.env();
        if (setting == QLatin1String("version"))
            env.insert(QStringLiteral("FAKE_CODEX_VERSION"), QStringLiteral("0.176.0"));
        if (setting == QLatin1String("skills"))
            QDir().mkpath(sb.project + QStringLiteral("/.agents/skills/x"));
        const Run r = runLicode(args, env, sb.project);
        QCOMPARE(r.exitCode, exitCode);
        QCOMPARE(r.json().value(QStringLiteral("error")).toObject().value(QStringLiteral("kind")).toString(), kind);
        // Nothing was started past the version check.
        QVERIFY(!methodsOf(sb.codexRequests()).contains(QStringLiteral("turn/start")));
    }

    void userTrustIsPinnedUntrusted()
    {
        Sandbox sb;
        const QString project = QFileInfo(sb.project).canonicalFilePath();
        const QString parent = QFileInfo(project).path();
        QDir().mkpath(sb.home + QStringLiteral("/.codex"));
        QFile cfg(sb.home + QStringLiteral("/.codex/config.toml"));
        QVERIFY(cfg.open(QIODevice::WriteOnly));
        cfg.write(QStringLiteral("[projects.\"%1\"]\ntrust_level = \"trusted\"\n").arg(parent).toUtf8());
        cfg.close();
        QDir().mkpath(sb.home + QStringLiteral("/.claude/skills/release-notes"));
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("x"), QStringLiteral("--runtime"), QStringLiteral("codex")},
                                sb.env(), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QList<QJsonObject> reqs = sb.codexRequests();
        const QJsonObject projects = requestFor(reqs, QStringLiteral("thread/start"))
                                         .value(QStringLiteral("params")).toObject().value(QStringLiteral("config")).toObject()
                                         .value(QStringLiteral("projects")).toObject();
        QCOMPARE(projects.value(parent).toObject().value(QStringLiteral("trust_level")).toString(), QStringLiteral("untrusted"));
        QCOMPARE(projects.value(project).toObject().value(QStringLiteral("trust_level")).toString(), QStringLiteral("untrusted"));
        // ~/.claude/skills is offered to Codex.
        QCOMPARE(requestFor(reqs, QStringLiteral("skills/extraRoots/set")).value(QStringLiteral("params")).toObject()
                     .value(QStringLiteral("extraRoots")).toArray(),
                 QJsonArray{QString(sb.home + QStringLiteral("/.claude/skills"))});
    }

    void resumeForksTheImportedThread()
    {
        Sandbox sb;
        const QString dir = sb.home + QStringLiteral("/.codex/sessions/2026/11/03");
        QDir().mkpath(dir);
        QFile f(dir + QStringLiteral("/rollout-2026-11-03T08-00-00-") + kCodexId + QStringLiteral(".jsonl"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral("{\"type\":\"session_meta\",\"payload\":{\"id\":\"%1\",\"cwd\":\"/x\"}}\n").arg(kCodexId).toUtf8());
        f.close();
        const QByteArray before = [&] { QFile g(f.fileName()); g.open(QIODevice::ReadOnly); return g.readAll(); }();
        const Run r = runLicode({QStringLiteral("-p"), QStringLiteral("continue"), QStringLiteral("--resume"),
                                 QStringLiteral("codex:") + kCodexId, QStringLiteral("--output-format"), QStringLiteral("json")},
                                sb.env(), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject fork = requestFor(sb.codexRequests(), QStringLiteral("thread/fork")).value(QStringLiteral("params")).toObject();
        QCOMPARE(fork.value(QStringLiteral("threadId")).toString(), kCodexId);
        QVERIFY(fork.value(QStringLiteral("ephemeral")).toBool());
        QVERIFY(fork.value(QStringLiteral("excludeTurns")).toBool());
        QCOMPARE(fork.value(QStringLiteral("sandbox")).toString(), QStringLiteral("read-only"));
        QVERIFY(!methodsOf(sb.codexRequests()).contains(QStringLiteral("thread/start")));
        QCOMPARE(r.json().value(QStringLiteral("runtime")).toObject().value(QStringLiteral("forked_from")).toString(), kCodexId);
        QFile g(f.fileName());
        QVERIFY(g.open(QIODevice::ReadOnly));
        QCOMPARE(g.readAll(), before);
    }

    void doctorReportsCodexWithoutAccountDetails()
    {
        Sandbox sb;
        sb.setClaudePath(fakeClaude());
        const Run r = runLicode({QStringLiteral("doctor"), QStringLiteral("--json")}, sb.env(), sb.project);
        QCOMPARE(r.exitCode, 0);
        const QJsonObject codex = r.json().value(QStringLiteral("backends")).toObject().value(QStringLiteral("codex")).toObject();
        QCOMPARE(codex.value(QStringLiteral("status")).toString(), QStringLiteral("usable"));
        QCOMPARE(codex.value(QStringLiteral("version_status")).toString(), QStringLiteral("verified"));
        QCOMPARE(codex.value(QStringLiteral("auth")).toObject().value(QStringLiteral("method")).toString(), QStringLiteral("chatgpt"));
        QVERIFY(r.json().value(QStringLiteral("usable_backends")).toArray().contains(QStringLiteral("codex")));
        QVERIFY(!r.out.contains("fake.user@example.com"));
        QVERIFY(!r.out.contains("plus"));
    }
};

QTEST_GUILESS_MAIN(TestCodex)
#include "test_codex.moc"
