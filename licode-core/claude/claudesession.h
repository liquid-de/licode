// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"
#include "claude/claudeheadlessrun.h"
#include "claude/claudeoutcome.h"
#include "effort.h"
#include "events.h"
#include "permissionmode.h"
#include "redactor.h"
#include "claude/claudetranslator.h"

#include <QJsonArray>
#include <QMap>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QTimer>

#include <optional>

namespace licode {

// The shared session types under their 0.1 names.
using ClaudeModelInfo = ModelInfo;
using ClaudeApproval = Approval;
using ClaudeTurnOutcome = TurnOutcome;
using ClaudeUsageLimit = UsageLimit;
using ClaudeExtraUsage = ExtraUsage;
using ClaudeUsageReport = UsageReport;

// An interactive Claude Code session: one runtime process, several turns.
//
// Same restricted launch as ClaudeHeadlessRun (`--setting-sources user
// --strict-mcp-config --no-session-persistence`, host approval requests over
// stdio, the clean runtime environment) plus text deltas. The prompt goes
// out only after Claude accepts `initialize`; approvals wait for the person;
// Ctrl+C sends `interrupt` and cancels every open approval of the turn.
// Model and permission-mode changes use `set_model` and
// `set_permission_mode` between turns (Verified, E05 manual-allow).
//
// If Claude reports a permission mode Licode did not request (or, after an
// approved plan, one other than Manual or the chosen mode), or a result
// fails validation, the runtime is stopped: its guarantees no longer hold.
class ClaudeSession : public AgentSession
{
    Q_OBJECT
public:
    explicit ClaudeSession(ClaudeRunOptions options, QObject *parent = nullptr);
    ~ClaudeSession() override;

    using AgentSession::record;

    Runtime runtime() const override { return Runtime::Claude; }
    void start() override;
    // Idle only. Returns false (and does nothing) otherwise.
    bool sendPrompt(const QString &text, const QList<PromptAttachment> &attachments = {}) override;
    bool canRewind() const override { return m_options.persistSession; }
    bool rewindToTurn(int turn, QString *error) override;
    bool requestCompact(QString *error) override;
    // Answers an open approval. `mode` is used with AllowAndSwitchMode.
    // Answers for a request that is no longer open are dropped.
    bool answer(const QString &requestId, ApprovalChoice choice, PermissionMode mode = PermissionMode::Manual, const QJsonArray &answers = {},
                const QString &message = {}) override;
    // Busy: ask Claude to stop the turn and cancel its open approvals.
    // Interrupting, or no result within the grace period: stop the runtime.
    void interrupt() override;
    // Between turns only. On success the change is applied when Claude
    // confirms it (modelChanged / modeChanged / effortChanged); `error` says why not.
    bool requestModel(const QString &value, QString *error) override;
    bool requestMode(PermissionMode mode, QString *error) override;
    void setBypassPermissionsAllowed(bool allowed) override;
    bool requestEffort(std::optional<ReasoningEffort> effort, QString *error) override;
    // Fetches live account usage and rate limits from Claude Code (`get_usage`).
    // Works between turns, and during a turn when Claude advertises
    // `get_usage_detached_v1`. Emits `usageReceived` or `controlFailed`.
    bool requestUsage(QString *error) override;
    // Claude's `side_question` control request, between turns or during one.
    bool askSideQuestion(const QString &id, const QString &question, const QList<SideExchange> &history,
                         QString *error) override;
    // Closes stdin and stops the runtime.
    void stop() override;

    State state() const override { return m_state; }
    PermissionMode mode() const override { return m_mode; }
    QString model() const override { return m_model; }               // as Claude reports it
    std::optional<ReasoningEffort> effort() const override { return m_effort; }
    QList<ReasoningEffort> supportedEfforts() const override;
    QList<ModelInfo> models() const override { return m_models; }
    bool modelsReported() const override { return m_modelsReported; }
    QJsonArray commands() const override { return m_commands; }
    QString runtimeVersion() const override { return m_runtimeVersion; }
    QString runtimeSessionId() const override { return m_runtimeSessionId; }
    QList<Approval> openApprovals() const override { return m_open.values(); }
    QStringList stderrTail() const override { return m_stderrTail; }

private:
    struct Pending {
        QString kind; // "model", "mode", "effort", "usage", "side" (value: the caller's id)
        QString value;
        PermissionMode mode = PermissionMode::Manual;
        std::optional<ReasoningEffort> effort;
    };

    void onStdout();
    void onStderr();
    void onProcessFinished(int exitCode, QProcess::ExitStatus status);
    void onProcessError(QProcess::ProcessError error);
    void handleLine(const QByteArray &line);
    void handleInitialize(const QJsonObject &response);
    void handleControlResponse(const QJsonObject &message);
    void handleReportedMode(const QString &reported);
    void handleApprovalRequest(const QJsonObject &message);
    void finishTurn(const QJsonObject &result);
    void closeApprovals(const QString &reason);
    void failSideQuestions(const QString &message);
    void record(EventType type, QJsonObject data);
    void send(const QJsonObject &message);
    void sendControl(const QString &id, const QJsonObject &request);
    void fail(int exitCode, const QString &kind, const QString &message);
    void stopProcess();
    void endSession(int exitCode, const QString &message);
    QStringList allowedReportedModes() const;
    std::optional<ClaudeModelInfo> activeModelInfo() const;

    ClaudeRunOptions m_options;
    bool m_bypassLaunched = false; // launched with --allow-dangerously-skip-permissions
    QProcess m_process;
    LineSplitter m_lines;
    StreamRedactor m_deltaRedactor;
    bool m_deltaSeen = false;
    QTimer m_handshakeTimer;
    QTimer m_interruptTimer;
    QTimer m_killTimer;

    State m_state = State::NotStarted;
    PermissionMode m_mode = PermissionMode::Manual;
    // Set while an approved plan may switch Claude out of Plan mode: the
    // mode the person chose to continue in.
    std::optional<PermissionMode> m_planExitTarget;
    // The mode /plan switched away from; an approved plan offers it first.
    std::optional<PermissionMode> m_modeBeforePlan;
    // A mode the person chose on an approval card, applied when the turn ends.
    std::optional<PermissionMode> m_modeAfterTurn;
    QString m_model;
    QString m_requestedModel;
    std::optional<ReasoningEffort> m_effort;
    QList<ClaudeModelInfo> m_models;
    QJsonArray m_commands;
    bool m_modelsReported = false;
    bool m_effortCapabilitiesReported = false;
    bool m_usageDetachedSupported = false;
    QString m_runtimeVersion;
    QString m_runtimeSessionId;
    QMap<QString, ClaudeApproval> m_open;
    QMap<QString, QJsonObject> m_rawInputs; // request id -> raw tool input, memory only
    QSet<QString> m_closed;                 // request ids no longer open
    QMap<QString, Pending> m_pending;       // control request id -> change
    int m_nextId = 1;
    void indexEvent(const Event &event) override;
    int m_rewindTurn = 0;
    bool m_restarting = false;
    QString m_assistantUuid;
    int m_turnDenials = 0;
    bool m_interruptRequested = false;
    bool m_compactionRequested = false;
    bool m_acceptPromptSuggestion = false;
    bool m_compactionSeen = false;
    bool m_inputClosed = false;
    bool m_endedEmitted = false;
    int m_endCode = 1;
    QString m_endMessage;
    QStringList m_stderrTail;
    QByteArray m_stderrPartial;
};

} // namespace licode
