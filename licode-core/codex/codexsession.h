// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"
#include "exitcode.h"
#include "claude/claudetranslator.h" // LineSplitter
#include "redactor.h"
#include "runtimeenvironment.h"

#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QSet>
#include <QTimer>

#include <optional>

namespace licode {

struct CodexRunOptions {
    QString executable;
    QString workingDirectory;
    // Folders that must count as untrusted for Codex whatever the user's own
    // Codex config says: the project root and every folder of the user's
    // `[projects]` trust list that contains it (codexUserTrustedRoots()).
    QStringList untrustedRoots;
    PermissionMode mode = PermissionMode::Manual;
    bool allowBypassPermissions = false;
    QString model;                         // empty: Codex's default
    bool requireListedModel = false;       // Explicit model IDs for agent-launched workers.
    QString systemPrompt;
    std::optional<ReasoningEffort> effort; // nullopt: Codex's default
    // Headless (`licode -p`): every host approval request is denied.
    bool headless = false;
    // Account-only query: initialize and list models without starting a thread.
    bool usageOnly = false;
    bool imageWorker = false;
    // An existing thread in the user's CODEX_HOME to continue. It is forked
    // with `ephemeral: true`, so the original rollout file is never written
    // (verified, spikes/codex/user_home.py fork-ephemeral-path).
    QString forkThreadId;
    // A session Licode saved (sessionstore.h): the thread is not ephemeral,
    // so Codex keeps its rollout file, and resumeThreadId (a thread this
    // saved session started) is continued with thread/resume.
    bool persistThread = false;
    QString resumeThreadId;
    // User-level skill folders of other runtimes (e.g. ~/.claude/skills),
    // added with skills/extraRoots/set before the thread starts.
    QStringList extraSkillRoots;
    int handshakeTimeoutMs = 30000;
    int interruptGraceMs = 10000;
    QProcessEnvironment environment = defaultRuntimeEnvironment();
};

// The `config` overrides every thread gets. Each one is pinned outside
// project control:
//  - shell_environment_policy.exclude = ["ACCESS_TOKEN"] (E06);
//  - project_doc_max_bytes = 0: project AGENTS.md stays inactive, as in
//    Licode's restricted launch (E04);
//  - projects.<root>.trust_level = "untrusted" for each untrusted root, so a
//    folder the user trusted in their own Codex does not load project config,
//    MCP servers or hooks here (spikes/codex/user_home.py).
QJsonObject codexThreadConfig(const QStringList &untrustedRoots);

// The parameters of thread/start (or thread/fork when forking): read-only
// sandbox, never workspace-write (E04: that writes folder trust), an
// ephemeral thread (no session file), approvals routed to the user.
QJsonObject codexThreadParams(const CodexRunOptions &options);

// The exit code of a finished Codex turn: 0, 130 interrupted, 4 auth,
// 8 provider-side failures (from codexErrorInfo), 1 otherwise.
ExitCode codexTurnExitCode(const TurnOutcome &outcome);

// A Codex conversation over `codex app-server` (JSON-RPC 2.0 over stdio).
//
// Startup: initialize → initialized → model/list → skills/extraRoots/set
// (when given) → thread/start or thread/fork. The prompt goes out with
// turn/start, which also carries the turn's approval policy, sandbox,
// model and effort. Approvals arrive as server requests and are answered
// with accept or decline; Codex sends no withdrawal when a turn is
// interrupted, so the adapter closes them itself (workflow interrupt-approval).
class CodexSession : public AgentSession
{
    Q_OBJECT
public:
    explicit CodexSession(CodexRunOptions options, QObject *parent = nullptr);
    ~CodexSession() override;

    using AgentSession::record;

    Runtime runtime() const override { return Runtime::Codex; }
    void start() override;
    bool sendPrompt(const QString &text, const QList<PromptAttachment> &attachments = {}) override;
    bool canRewind() const override { return m_options.persistThread; }
    bool rewindToTurn(int turn, QString *error) override;
    bool requestCompact(QString *error) override;
    bool answer(const QString &requestId, ApprovalChoice choice, PermissionMode mode = PermissionMode::Manual, const QJsonArray &answers = {},
                const QString &message = {}) override;
    void interrupt() override;
    bool requestModel(const QString &value, QString *error) override;
    bool requestMode(PermissionMode mode, QString *error) override;
    void setBypassPermissionsAllowed(bool allowed) override;
    bool requestEffort(std::optional<ReasoningEffort> effort, QString *error) override;
    bool requestUsage(QString *error) override;
    void stop() override;

    State state() const override { return m_state; }
    PermissionMode mode() const override { return m_options.mode; }
    QString model() const override { return m_model; }
    std::optional<ReasoningEffort> effort() const override { return m_effort; }
    QList<ReasoningEffort> supportedEfforts() const override;
    QList<ModelInfo> models() const override { return m_models; }
    bool modelsReported() const override { return m_modelsReported; }
    QString runtimeVersion() const override { return m_runtimeVersion; }
    QString runtimeSessionId() const override { return m_threadId; }
    QList<Approval> openApprovals() const override;
    QStringList stderrTail() const override { return m_stderrTail; }

Q_SIGNALS:
    void imageGenerated(const QJsonObject &item);

private:
    // After a Plan turn that delivered a plan: an ExitPlanMode-style
    // approval, answered between turns.
    void requestPlanReview();
    bool answerPlanReview(const QString &requestId, ApprovalChoice choice, PermissionMode mode, const QString &message);

    struct OpenRequest {
        QJsonValue rpcId;     // the server request's id, echoed in the reply; null for a plan review
        QString method;
        QString turnId;
        Approval approval;
        QJsonObject rawInput;
    };

    void onStdout();
    void onStderr();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);
    void onProcessError(QProcess::ProcessError error);
    void handleLine(const QByteArray &line);
    void handleResponse(const QJsonObject &message);
    void handleNotification(const QString &method, const QJsonObject &params);
    void handleServerRequest(const QJsonObject &message);
    void handleItem(bool completed, const QJsonObject &item);
    void finishTurn(const QJsonObject &turn);
    void beginTurn(const QString &text, bool compact, const QList<PromptAttachment> &attachments = {});
    void startThread();
    void sendRequest(const QString &method, const QJsonObject &params, const QString &purpose);
    void reply(const QJsonValue &id, const QJsonObject &result);
    void replyError(const QJsonValue &id, int code, const QString &message);
    void send(const QJsonObject &message);
    void record(EventType type, QJsonObject data);
    void closeApprovals(const QString &reason);
    void flushDeltas();
    void sendInterrupt();
    void fail(int exitCode, const QString &kind, const QString &message);
    void stopProcess();
    void endSession(int exitCode, const QString &message);

    CodexRunOptions m_options;
    bool m_planModeActive = false;
    QProcess m_process;
    LineSplitter m_lines;
    StreamRedactor m_deltaRedactor;
    QString m_deltaItem;
    bool m_deltaSeen = false;
    QTimer m_handshakeTimer;
    QTimer m_interruptTimer;
    QTimer m_killTimer;

    State m_state = State::NotStarted;
    QString m_model;
    QString m_turnModel; // a model change waiting for the next turn/start
    std::optional<ReasoningEffort> m_effort;
    bool m_effortChanged = false;
    QList<ModelInfo> m_models;
    bool m_modelsReported = false;
    QSet<QString> m_modelCursors; // model/list pages already requested
    QString m_runtimeVersion;
    QString m_threadId;
    QString m_turnId;
    QString m_lastAgentText;
    QString m_lastPlan;
    QJsonObject m_lastUsage;
    QJsonObject m_lastError;
    QMap<int, QString> m_pendingRequests; // our request id -> purpose
    QMap<QString, OpenRequest> m_open;    // Licode request id -> request
    QMap<QString, QJsonObject> m_items;   // item id -> started item (for file-change descriptions)
    int m_nextId = 1;
    int m_nextApproval = 1;
    void indexEvent(const Event &event) override;
    int m_rewindTurn = 0;
    bool m_indexTurn = false;
    // The mode /plan switched away from; an approved plan offers it first.
    std::optional<PermissionMode> m_modeBeforePlan;
    int m_turnDenials = 0;
    bool m_interruptRequested = false;
    bool m_compactionRequested = false;
    bool m_compactionSeen = false;
    bool m_interruptPending = false; // asked before the turn id was known
    bool m_inputClosed = false;
    bool m_endedEmitted = false;
    int m_endCode = 1;
    QString m_endMessage;
    QStringList m_stderrTail;
    QByteArray m_stderrPartial;
};

} // namespace licode
