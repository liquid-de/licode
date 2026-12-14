// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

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

// A model Claude Code offers in its `initialize` response (`models`).
struct ClaudeModelInfo {
    QString value;         // what set_model and --model take, e.g. "haiku"
    QString resolvedModel; // e.g. "claude-haiku-5-5"
    QString displayName;   // e.g. "Haiku 5.5"
    QString description;
    bool supportsEffort = false;
    QList<ReasoningEffort> supportedEfforts;
};

// One `can_use_tool` request as the person sees it. Everything shown is
// redacted; the raw input stays in the session (memory only) because an
// allow answer echoes it back as `updatedInput`.
struct ClaudeApproval {
    QString requestId;
    QString toolUseId;
    QString tool;
    QString description;      // Claude's short description, redacted
    QString decisionReason;   // why Claude asks, redacted, may be empty
    QJsonObject input;        // redacted
    // Claude's `permission_suggestions` of type setMode for this session
    // that Licode can honour, as Licode modes (e.g. Accept edits).
    QList<PermissionMode> modeSuggestions;
    // Suggestions Licode does not offer (rules written to Claude's settings
    // files), described for the card. Redacted.
    QStringList otherSuggestions;
    bool requiresUserInteraction = false; // e.g. ExitPlanMode, AskUserQuestion
};

enum class ApprovalChoice {
    Allow,
    Deny,
    // Allow, then switch the session to `mode` (a setMode suggestion, or
    // the mode to continue in after approving a plan).
    AllowAndSwitchMode,
};

struct ClaudeTurnOutcome {
    QString status;       // "success", "error" or "interrupted"
    QString errorKind;
    QString errorMessage; // redacted
    QJsonObject usage;
    int denials = 0;
};

struct ClaudeUsageLimit {
    QString kind;          // e.g. "session", "weekly_all", "weekly_sonnet", "weekly_opus"
    QString group;         // e.g. "session", "weekly"
    QString scope;         // optional scope
    double usedPercent = 0.0;
    bool hasPrecise = false;
    QString severity;      // "normal", "warning", "critical"
    QString resetsAt;      // ISO-8601 timestamp, may be empty
    bool isActive = false;
};

struct ClaudeExtraUsage {
    bool enabled = false;
    bool spendLimitReached = false;
    std::optional<double> usedAmount;
    std::optional<double> limitAmount;
    std::optional<double> usedPercent;
    QString currency;
    QString disabledReason;
};

struct ClaudeUsageReport {
    QString subscriptionType; // e.g. "pro", "max", "team", "enterprise"
    bool rateLimitsAvailable = false;
    QString rateLimitsUnavailableReason;
    QList<ClaudeUsageLimit> limits;
    std::optional<ClaudeExtraUsage> extraUsage;
    bool hasSessionCost = false;
    double sessionCostUsd = 0.0;
    qint64 sessionDurationMs = 0;
    qint64 sessionApiDurationMs = 0;
};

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
class ClaudeSession : public QObject
{
    Q_OBJECT
public:
    enum class State {
        NotStarted,
        Starting,     // waiting for the initialize response
        Idle,         // ready for a prompt
        Busy,         // a turn is running
        Interrupting, // interrupt sent, waiting for the turn's result
        Ended,        // the runtime is gone; start a new session to continue
    };

    explicit ClaudeSession(ClaudeRunOptions options, QObject *parent = nullptr);
    ~ClaudeSession() override;

    void start();
    // Idle only. Returns false (and does nothing) otherwise.
    bool sendPrompt(const QString &text);
    // Answers an open approval. `mode` is used with AllowAndSwitchMode.
    // Answers for a request that is no longer open are dropped.
    void answer(const QString &requestId, ApprovalChoice choice, PermissionMode mode = PermissionMode::Manual);
    // Busy: ask Claude to stop the turn and cancel its open approvals.
    // Interrupting, or no result within the grace period: stop the runtime.
    void interrupt();
    // Between turns only. On success the change is applied when Claude
    // confirms it (modelChanged / modeChanged / effortChanged); `error` says why not.
    bool requestModel(const QString &value, QString *error);
    bool requestMode(PermissionMode mode, QString *error);
    bool requestEffort(std::optional<ReasoningEffort> effort, QString *error);
    // Fetches live account usage and rate limits from Claude Code (`get_usage`).
    // Works between turns, and during a turn when Claude advertises
    // `get_usage_detached_v1`. Emits `usageReceived` or `controlFailed`.
    bool requestUsage(QString *error);
    // Closes stdin and stops the runtime.
    void stop();

    State state() const { return m_state; }
    bool isTurnActive() const { return m_state == State::Busy || m_state == State::Interrupting; }
    PermissionMode mode() const { return m_mode; }
    QString model() const { return m_model; }               // as Claude reports it
    std::optional<ReasoningEffort> effort() const { return m_effort; }
    QList<ReasoningEffort> supportedEfforts() const;
    QList<ClaudeModelInfo> models() const { return m_models; }
    bool modelsReported() const { return m_modelsReported; }
    QString runtimeVersion() const { return m_runtimeVersion; }
    QList<ClaudeApproval> openApprovals() const { return m_open.values(); }
    const SessionRecord &record() const { return m_record; }
    QStringList stderrTail() const { return m_stderrTail; }
    int turnCount() const { return m_turns; }

Q_SIGNALS:
    void eventRecorded(const licode::Event &event);
    void ready();
    void turnStarted();
    void turnFinished(const licode::ClaudeTurnOutcome &outcome);
    void approvalRequested(const licode::ClaudeApproval &approval);
    // reason: "cancelled_by_runtime", "interrupted", "turn_ended", "runtime_exited"
    void approvalClosed(const QString &requestId, const QString &reason);
    void modelChanged(const QString &model);
    void modeChanged(licode::PermissionMode mode);
    void effortChanged(std::optional<licode::ReasoningEffort> effort);
    void usageReceived(const licode::ClaudeUsageReport &report);
    // A model or mode change Claude refused, or a control request that failed.
    void controlFailed(const QString &message);
    // The runtime is gone. `exitCode` follows the headless codes: 5 for a
    // failed start or handshake, 6 for a mode not preserved, 1 otherwise.
    void ended(int exitCode, const QString &message);

private:
    struct Pending {
        QString kind; // "model", "mode", "effort"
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
    void record(EventType type, QJsonObject data);
    void send(const QJsonObject &message);
    void sendControl(const QString &id, const QJsonObject &request);
    void fail(int exitCode, const QString &kind, const QString &message);
    void stopProcess();
    void endSession(int exitCode, const QString &message);
    QStringList allowedReportedModes() const;
    std::optional<ClaudeModelInfo> activeModelInfo() const;

    ClaudeRunOptions m_options;
    QProcess m_process;
    SessionRecord m_record;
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
    // A mode the person chose on an approval card, applied when the turn ends.
    std::optional<PermissionMode> m_modeAfterTurn;
    QString m_model;
    QString m_requestedModel;
    std::optional<ReasoningEffort> m_effort;
    QList<ClaudeModelInfo> m_models;
    bool m_modelsReported = false;
    bool m_effortCapabilitiesReported = false;
    bool m_usageDetachedSupported = false;
    QString m_runtimeVersion;
    QMap<QString, ClaudeApproval> m_open;
    QMap<QString, QJsonObject> m_rawInputs; // request id -> raw tool input, memory only
    QSet<QString> m_closed;                 // request ids no longer open
    QMap<QString, Pending> m_pending;       // control request id -> change
    int m_nextId = 1;
    int m_turns = 0;
    int m_turnDenials = 0;
    bool m_interruptRequested = false;
    bool m_inputClosed = false;
    bool m_endedEmitted = false;
    int m_endCode = 1;
    QString m_endMessage;
    QStringList m_stderrTail;
    QByteArray m_stderrPartial;
};

} // namespace licode
