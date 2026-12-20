// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

class QNetworkReply;

namespace licode {

struct OpenAIToolCall {
    QString id;
    QString name;
    QString arguments;
    // Provider data to send back unchanged with the call, e.g. Gemini's
    // {"google":{"thought_signature":...}}, which Gemini requires on replay.
    QJsonObject extraContent;
};

struct OpenAIModelEntry {
    QString id;
    QString displayName;
};

struct OpenAIChatRequest {
    QUrl baseUrl;
    QString apiKey;
    QString model;
    QJsonArray messages;
    QJsonArray tools;
    bool stream = true;
    // Extra top-level body fields (e.g. sampling params). They never replace
    // model, messages, stream, stream_options or tools.
    QJsonObject extraBody;
};

// Qt6 Network streaming SSE client for OpenAI-compatible endpoints
// (Google Gemini /v1beta/openai, Ollama /v1, Open WebUI /api).
class OpenAICompatClient : public QObject
{
    Q_OBJECT
public:
    explicit OpenAICompatClient(QObject *parent = nullptr);
    ~OpenAICompatClient() override;

    void sendChatCompletion(const OpenAIChatRequest &request);
    void listModels(const QUrl &baseUrl, const QString &apiKey);
    void abort();
    bool isBusy() const;

    static QUrl endpointUrl(const QUrl &baseUrl, const QString &suffix);

Q_SIGNALS:
    void textDelta(const QString &delta);
    void usageReceived(const QJsonObject &usage);
    void rateLimitObserved(int httpStatus, const QMap<QString, QString> &headers);
    void chatFinished(const QString &finishReason, const QString &fullText,
                      const QList<licode::OpenAIToolCall> &toolCalls);
    void chatFailed(const QString &errorKind, const QString &message, int httpStatus);
    void modelsListed(const QList<licode::OpenAIModelEntry> &models);
    void modelsListFailed(const QString &error);

private:
    void processSseBytes(const QByteArray &chunk);
    void processSseLine(const QByteArray &line);
    void processJsonChunk(const QJsonObject &obj);
    void handleChatFinished();

    QNetworkAccessManager m_nam;
    QPointer<QNetworkReply> m_chatReply;
    QPointer<QNetworkReply> m_modelsReply;

    bool m_aborted = false;
    bool m_sawSse = false;
    QByteArray m_rawBuffer;
    QByteArray m_sseBuffer;
    QString m_fullText;
    QString m_finishReason;
    QString m_streamError;
    QMap<int, OpenAIToolCall> m_toolCalls;
    QHash<int, int> m_toolIndexMap; // wire index -> m_toolCalls key
};

} // namespace licode
