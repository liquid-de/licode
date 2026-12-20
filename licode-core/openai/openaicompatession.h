// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"
#include "local/modelparams.h"
#include "local/ollamamanager.h"
#include "openai/openaicompatclient.h"
#include "openai/openterminalexecutor.h"
#include "redactor.h"
#include "runtimelaunch.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QProcessEnvironment>
#include <QString>
#include <QUrl>

#include <functional>
#include <optional>

namespace licode {

struct OpenAICompatOptions {
    Runtime runtime = Runtime::Local; // Runtime::Gemini or Runtime::Local
    bool allowBypassPermissions = false;
    bool headless = false;
    QString workingDirectory;
    PermissionMode mode = PermissionMode::Manual;
    QString model;
    QString systemPrompt;
    QString savedSessionId;
    // Started by another session as a worker: the system prompt leaves out the
    // enabled skills, which are written for the user's own conversations.
    bool worker = false;
    QUrl baseUrl;        // OpenAI-compatible base URL (/v1beta/openai, /v1, or /api)
    QString apiKey;
    QString localBackend = QStringLiteral("ollama"); // "ollama" or "open-webui"
    QUrl ollamaUrl = QUrl(QStringLiteral("http://127.0.0.1:11434"));
    QUrl openWebUiUrl = QUrl(QStringLiteral("http://127.0.0.1:8080"));
    QString openWebUiApiKey;
    // providers.json local.modelParams; applied per request for the current model.
    QMap<QString, LocalModelParams> localModelParams;
    QString openTerminalPath;
    QString openTerminalUrl;
    QString openTerminalApiKey;
    QProcessEnvironment environment;
    std::function<QPair<bool, QString>(const QString &, const QJsonObject &)> imageTool;
};

// Prompt plus completion tokens of one model step, from OpenAI-style or
// Ollama-style usage fields; 0 when the backend sent none.
qint64 usedContextTokens(const QJsonObject &usage);

OpenAICompatOptions openAICompatOptionsFromLaunch(const RuntimeLaunch &launch, PermissionMode mode,
                                                  const QString &model, const QString &systemPrompt,
                                                  bool headless = false);

// Filters out non-chat Gemini models, classifies flagship vs. legacy entries,
// sorts them newest-first, and formats display names. Non-Google custom base
// URLs are passed through unfiltered.
QList<ModelInfo> classifyGeminiModels(const QList<OpenAIModelEntry> &entries,
                                      const QUrl &baseUrl,
                                      const QString &configuredDefault = {});

// The request for a side question (`/btw`): the system prompt with a note
// that this is a side question, the conversation as plain text turns, the
// earlier side questions and the new one. Tool calls and results become text
// (the request has no tools, and a running turn may be half-way through a
// tool round) and consecutive text turns of one role are merged.
QJsonArray sideQuestionMessages(const QString &systemPrompt, const QJsonArray &conversation,
                                const QList<SideExchange> &history, const QString &question);

// AgentSession implementation shared by Runtime::Gemini and Runtime::Local
// (Ollama / Open WebUI). Drives OpenAICompatClient for streaming chat
// completions and OpenTerminalExecutor for approval-gated coding tools.
class OpenAICompatSession : public AgentSession
{
    Q_OBJECT
public:
    explicit OpenAICompatSession(const OpenAICompatOptions &options, QObject *parent = nullptr);
    ~OpenAICompatSession() override;

    Runtime runtime() const override { return m_options.runtime; }
    void start() override;
    bool sendPrompt(const QString &text, const QList<PromptAttachment> &attachments = {}) override;
    bool canRewind() const override { return true; }
    bool rewindToTurn(int turn, QString *error) override;
    bool requestCompact(QString *error) override;
    bool answer(const QString &requestId, ApprovalChoice choice,
                PermissionMode mode = PermissionMode::Manual, const QJsonArray &answers = {},
                const QString &message = {}) override;
    void interrupt() override;
    bool requestModel(const QString &value, QString *error) override;
    bool requestMode(PermissionMode mode, QString *error) override;
    void setBypassPermissionsAllowed(bool allowed) override;
    bool requestEffort(std::optional<ReasoningEffort> effort, QString *error) override;
    bool requestUsage(QString *error) override;
    // A separate request beside the conversation, with no tools.
    bool askSideQuestion(const QString &id, const QString &question, const QList<SideExchange> &history,
                         QString *error) override;
    void stop() override;

    State state() const override { return m_state; }
    PermissionMode mode() const override { return m_mode; }
    QString model() const override { return m_model; }
    std::optional<ReasoningEffort> effort() const override { return std::nullopt; }
    QList<ReasoningEffort> supportedEfforts() const override { return {}; }
    QList<ModelInfo> models() const override { return m_models; }
    bool modelsReported() const override { return m_modelsReported; }
    QString runtimeVersion() const override;
    QString runtimeSessionId() const override { return m_sessionId; }
    QList<Approval> openApprovals() const override;
    QStringList stderrTail() const override { return {}; }

private:
    struct PendingTool {
        OpenAIToolCall call;
        QJsonObject parsedArgs;
    };

    void recordEvent(EventType type, QJsonObject data);
    void finishStartup(const QList<ModelInfo> &models);
    void failStartup(const QString &error);

    QJsonArray buildRequestMessages() const;
    // Local runtime only: the merged "*" + current-model params for the backend.
    QJsonObject requestParams() const;
    int contextLimit() const; // the local model's num_ctx, 0 when unknown
    void startModelStep();
    void processNextTool();
    void executeCurrentTool();
    void appendToolResultAndContinue(const QString &callId, const QString &toolName, bool ok, const QString &output);
    void closeOpenApproval(const QString &reason);
    void finishTurn(const QString &status, const QString &resultText = {},
                    const QString &errorKind = {}, const QString &errorMessage = {});

    OpenAICompatOptions m_options;
    OpenAICompatClient m_client;
    OpenAICompatClient m_sideClient;
    QString m_sideId; // the side question being answered, if any
    OllamaManager m_ollama;
    OpenTerminalExecutor m_executor;

    State m_state = State::NotStarted;
    PermissionMode m_mode = PermissionMode::Manual;
    bool m_allowBypass = false;
    QString m_model;
    QString m_sessionId;
    QList<ModelInfo> m_models;
    bool m_modelsReported = false;

    QJsonArray m_messages;
    StreamRedactor m_streamRedactor;
    QJsonObject m_turnUsage;
    QJsonObject m_stepUsage;
    int m_turnDenials = 0;
    int m_toolRounds = 0;
    // Loop guard: the tool calls of the previous step and how many steps in a
    // row repeated them exactly.
    QString m_lastToolSignature;
    int m_toolRepeats = 0;
    bool m_repeatNudgePending = false;
    bool m_toolsDisabled = false;
    bool m_retriedWithoutTools = false;
    bool m_compacting = false;

    QList<PendingTool> m_pendingTools;
    qsizetype m_toolIndex = 0;
    std::optional<Approval> m_openApproval;
    int m_nextApprovalId = 1;
};

} // namespace licode
