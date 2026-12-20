// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "effort.h"
#include "events.h"
#include "permissionmode.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>
#include <utility>

namespace licode {

// The runtimes Licode drives. Each has its own adapter behind AgentSession.
enum class Runtime {
    Claude, // Claude Code (`claude -p` stream-json)
    Codex,  // Codex (`codex app-server` JSON-RPC)
    Gemini, // Google Gemini (OpenAI-compatible endpoint)
    Local,  // Local models (Ollama / Open WebUI)
};

QString runtimeName(Runtime runtime);  // "claude", "codex", "gemini", "local"
QString runtimeTitle(Runtime runtime); // "Claude Code", "Codex", "Gemini", "Local Models"
std::optional<Runtime> parseRuntime(const QString &name);
QList<Runtime> allRuntimes();

// Splits "codex:gpt-6.3-astra" into runtime and model at the first colon
// (docs/PLAN.md, "--model <provider>:<model-id>"). A model without a known
// runtime prefix is returned whole, with no runtime.
struct QualifiedModel {
    std::optional<Runtime> runtime;
    QString model;
};
QualifiedModel splitQualifiedModel(const QString &value);

// A model a runtime offers: Claude's `initialize.models`, Codex's `model/list`.
struct ModelInfo {
    QString value;         // what --model / set_model / turn/start.model take
    QString resolvedModel; // e.g. "claude-haiku-5-5"
    QString displayName;
    QString description;
    bool isDefault = false;
    bool supportsEffort = false;
    QList<ReasoningEffort> supportedEfforts;
    bool legacy = false;
};

// One approval request as the person sees it. Everything shown is redacted;
// raw input the runtime needs back stays inside the adapter (memory only).
struct Approval {
    Runtime runtime = Runtime::Claude;
    QString requestId;
    QString toolUseId;        // Claude tool_use_id, Codex itemId
    QString tool;             // Claude tool name; Codex "command", "file_change", "mcp_tool"
    QString description;      // redacted
    QString decisionReason;   // why the runtime asks, redacted, may be empty
    QJsonObject input;        // redacted
    // Session modes Licode can honour that the runtime suggests (Claude setMode).
    QList<PermissionMode> modeSuggestions;
    // Suggestions Licode does not offer, described for the card. Redacted.
    QStringList otherSuggestions;
    bool requiresUserInteraction = false; // e.g. ExitPlanMode, AskUserQuestion
    // ExitPlanMode: the mode the session was in before Plan, offered first.
    std::optional<PermissionMode> modeBeforePlan;
};

bool isQuestionRequest(const Approval &approval);
// A question request Licode can show and answer: a non-empty list of
// questions, each with its key and options that have labels. Anything else
// can only be skipped.
bool questionsAnswerable(const Approval &approval);
// Custom text is allowed unless the question has options and says
// "isOther": false (Codex).
bool questionAllowsCustomText(const QJsonObject &question);
// Answers are ordered by question, with zero-based option indices or custom text.
std::optional<QJsonObject> questionAnswers(const Approval &approval, const QJsonArray &answers);

enum class ApprovalChoice {
    Allow,
    Deny,
    // Allow, then switch the session to `mode` (a setMode suggestion, or
    // the mode to continue in after approving a plan).
    AllowAndSwitchMode,
};

struct TurnOutcome {
    QString status;       // "success", "error" or "interrupted"
    QString errorKind;
    QString errorMessage; // redacted
    QJsonObject usage;
    int denials = 0;
    // False when the runtime does not report every denial (Codex under
    // approvalPolicy "never" refuses escalations without telling Licode).
    bool denialsComplete = true;
    bool planDelivered = false;
    QString resultText;   // the turn's final assistant text, redacted
};

struct UsageLimit {
    QString kind;          // e.g. "session", "weekly_all"
    QString group;         // e.g. "session", "weekly"
    QString scope;
    double usedPercent = 0.0;
    bool hasPrecise = false;
    QString severity;      // "normal", "warning", "critical"
    QString resetsAt;      // ISO-8601, may be empty
    bool isActive = false;
    QString bucketId;      // provider quota identifier
    QString bucketName;
    QString model;         // model slug for a dedicated quota, if reported
    int windowMinutes = 0;
};

struct ExtraUsage {
    bool enabled = false;
    bool spendLimitReached = false;
    std::optional<double> usedAmount;
    std::optional<double> limitAmount;
    std::optional<double> usedPercent;
    QString currency;
    QString disabledReason;
};

struct UsageCredits {
    QString balance;
    bool unlimited = false;
    bool hasCredits = false;
};

struct UsageReport {
    QString subscriptionType;
    bool rateLimitsAvailable = false;
    QString rateLimitsUnavailableReason;
    QList<UsageLimit> limits;
    std::optional<ExtraUsage> extraUsage;
    std::optional<UsageCredits> credits;
    bool hasSessionCost = false;
    double sessionCostUsd = 0.0;
    qint64 sessionDurationMs = 0;
    qint64 sessionApiDurationMs = 0;
};

// A picture or text file sent with a prompt (app-server `turn/start`). The
// app-server checks the type, encoding and size before it gets here.
struct PromptAttachment {
    enum class Kind { Image, Text };
    Kind kind = Kind::Image;
    QString name;      // shown to the person and the model, no control characters
    QString mediaType; // images: image/png, image/jpeg, image/gif or image/webp
    QString data;      // images: base64; text: the file's text
    qint64 bytes = 0;  // decoded size
};

// An earlier side question and its answer (`/btw`), sent back as context for
// the next one. Never part of the conversation itself.
struct SideExchange {
    QString question;
    QString response;
};

// What events record about an attachment: never its contents.
QJsonObject attachmentSummary(const PromptAttachment &attachment);
QJsonArray attachmentSummaries(const QList<PromptAttachment> &attachments);
// A text attachment as the model reads it: the text inside a named tag.
QString attachmentText(const PromptAttachment &attachment);

// An interactive conversation with one runtime process: several turns,
// approvals answered by a person, interruption, model, mode and effort
// changes between turns. Both clients (terminal and app-server) drive
// sessions only through this interface, so a runtime cannot get different
// checks in different products.
class AgentSession : public QObject
{
    Q_OBJECT
public:
    enum class State {
        NotStarted,
        Starting,     // waiting for the runtime's handshake
        Idle,         // ready for a prompt
        Busy,         // a turn is running
        Interrupting, // interrupt sent, waiting for the turn to end
        Ended,        // the runtime is gone; start a new session to continue
    };

    using QObject::QObject;
    ~AgentSession() override = default;

    virtual Runtime runtime() const = 0;
    virtual void start() = 0;
    // Idle only. Returns false (and does nothing) otherwise. The text may be
    // empty when there are attachments.
    virtual bool sendPrompt(const QString &text, const QList<PromptAttachment> &attachments = {}) = 0;
    // Idle only. Runs the runtime’s own compaction as an interruptible turn.
    virtual bool requestCompact(QString *error) = 0;
    // Answers an open approval. Answers for a closed request, and question
    // answers that don't fit the request, are dropped: false, nothing sent.
    // `message` goes back to the runtime with a denial (e.g. plan feedback);
    // runtimes without that ignore it.
    virtual bool answer(const QString &requestId, ApprovalChoice choice,
                        PermissionMode mode = PermissionMode::Manual, const QJsonArray &answers = {},
                        const QString &message = {}) = 0;
    // Busy: stop the turn and cancel its open approvals. Again: stop the runtime.
    virtual void interrupt() = 0;
    virtual bool requestModel(const QString &value, QString *error) = 0;
    virtual bool requestMode(PermissionMode mode, QString *error) = 0;
    // The settings opt-in changed while the session runs. Turning it off
    // refuses later switches to Bypass; it doesn't leave Bypass.
    virtual void setBypassPermissionsAllowed(bool allowed) = 0;
    virtual bool requestEffort(std::optional<ReasoningEffort> effort, QString *error) = 0;
    virtual bool requestUsage(QString *error) = 0;
    // Idle or Busy: asks a quick question about the conversation without
    // adding it (`/btw`). No tools, nothing recorded, one at a time. The
    // answer arrives as sideQuestionAnswered or sideQuestionFailed with `id`.
    virtual bool askSideQuestion(const QString &id, const QString &question, const QList<SideExchange> &history,
                                 QString *error)
    {
        Q_UNUSED(id)
        Q_UNUSED(question)
        Q_UNUSED(history)
        if (error)
            *error = QStringLiteral("side questions are not supported by %1 yet").arg(runtimeTitle(runtime()));
        return false;
    }
    virtual void stop() = 0;

    virtual State state() const = 0;
    bool isTurnActive() const { return state() == State::Busy || state() == State::Interrupting; }
    virtual PermissionMode mode() const = 0;
    virtual QString model() const = 0;
    virtual std::optional<ReasoningEffort> effort() const = 0;
    virtual QList<ReasoningEffort> supportedEfforts() const = 0;
    virtual QList<ModelInfo> models() const = 0;
    virtual bool modelsReported() const = 0;
    virtual QJsonArray commands() const { return {}; }
    virtual QString runtimeVersion() const = 0;
    // The runtime's own ID for this conversation (Claude session_id, Codex thread id).
    virtual QString runtimeSessionId() const = 0;
    virtual QList<Approval> openApprovals() const = 0;
    const SessionRecord &record() const { return m_record; }
    void reportImageError(const QString &message)
    {
        emit eventRecorded(m_record.append(EventType::Error, {{QStringLiteral("kind"), QStringLiteral("image_generation")},
                                                              {QStringLiteral("message"), message}}));
    }
    void publishImage(QJsonObject image)
    {
        emit eventRecorded(m_record.append(EventType::Image, std::move(image)));
    }
    virtual QStringList stderrTail() const = 0;
    int turnCount() const { return m_turns; }
    void restoreHistory(const QJsonArray &events, int turns);
    virtual bool canRewind() const = 0;
    // Success accepts the request. Wait for rewindFinished (possibly
    // synchronous) or ended before sending the replacement prompt.
    virtual bool rewindToTurn(int turn, QString *error) = 0;
    QList<int> rewindTurns() const { return m_rewindPoints.keys(); }

Q_SIGNALS:
    void eventRecorded(const licode::Event &event);
    void ready();
    void rewindFinished(const QString &error);
    void turnStarted();
    void turnFinished(const licode::TurnOutcome &outcome);
    void approvalRequested(const licode::Approval &approval);
    // reason: "allowed", "denied", "cancelled_by_runtime", "interrupted",
    // "turn_ended", "runtime_exited"
    void approvalClosed(const QString &requestId, const QString &reason);
    void modelChanged(const QString &model);
    void modeChanged(licode::PermissionMode mode);
    void effortChanged(std::optional<licode::ReasoningEffort> effort);
    void usageReceived(const licode::UsageReport &report);
    // A model, mode or effort change the runtime refused, or a failed control request.
    void controlFailed(const QString &message);
    // The answer to askSideQuestion, redacted.
    void sideQuestionAnswered(const QString &id, const QString &answer);
    void sideQuestionFailed(const QString &id, const QString &message);
    // The runtime is gone. `exitCode` follows the headless codes: 5 for a
    // failed start or handshake, 6 for a mode not preserved, 1 otherwise.
    void ended(int exitCode, const QString &message);

protected:
    void completeRewind(int turn);
    virtual void indexEvent(const Event &) {}
    void appendEvent(EventType type, QJsonObject data);
    SessionRecord m_record;
    int m_turns = 0;
    // Runtime-specific resume markers, indexed by the prompt to replace.
    QMap<int, QJsonValue> m_rewindPoints;
};

} // namespace licode
