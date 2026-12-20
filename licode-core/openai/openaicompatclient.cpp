// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "openai/openaicompatclient.h"

#include "redactor.h"

#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace licode {

namespace {

QString extractApiError(const QByteArray &body, const QString &fallback)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        const QJsonObject obj = doc.object();
        const QJsonValue errVal = obj.value(QStringLiteral("error"));
        if (errVal.isObject()) {
            const QString msg = errVal.toObject().value(QStringLiteral("message")).toString().trimmed();
            if (!msg.isEmpty())
                return msg;
        } else if (errVal.isString() && !errVal.toString().trimmed().isEmpty()) {
            return errVal.toString().trimmed();
        }
        const QString detail = obj.value(QStringLiteral("detail")).toString().trimmed();
        if (!detail.isEmpty())
            return detail;
    } else if (doc.isArray() && !doc.array().isEmpty()) {
        const QJsonObject first = doc.array().first().toObject();
        const QString msg = first.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString().trimmed();
        if (!msg.isEmpty())
            return msg;
    }
    const QString trimmed = QString::fromUtf8(body).trimmed();
    if (!trimmed.isEmpty() && trimmed.size() <= 400)
        return trimmed;
    return fallback;
}

bool looksLikeToolsUnsupported(const QString &message)
{
    const QString lower = message.toLower();
    return lower.contains(QLatin1String("does not support tools"))
        || lower.contains(QLatin1String("doesn't support tools"))
        || lower.contains(QLatin1String("tools are not supported"))
        || lower.contains(QLatin1String("tool use is not supported"))
        || lower.contains(QLatin1String("function calling is not supported"))
        || lower.contains(QLatin1String("not support function calling"));
}

QString classifyHttpError(int status, QNetworkReply::NetworkError netErr, const QString &message)
{
    if (looksLikeToolsUnsupported(message))
        return QStringLiteral("tools_unsupported");
    if (status == 401 || status == 403)
        return QStringLiteral("auth_error");
    if (status == 404)
        return QStringLiteral("not_found");
    if (status == 429)
        return QStringLiteral("rate_limit");
    if (status >= 400 && status < 500)
        return QStringLiteral("invalid_request");
    if (status >= 500)
        return QStringLiteral("server_error");
    if (netErr == QNetworkReply::ConnectionRefusedError || netErr == QNetworkReply::HostNotFoundError
        || netErr == QNetworkReply::TimeoutError || netErr == QNetworkReply::RemoteHostClosedError)
        return QStringLiteral("backend_unavailable");
    return QStringLiteral("network_error");
}

} // namespace

OpenAICompatClient::OpenAICompatClient(QObject *parent)
    : QObject(parent)
{
}

OpenAICompatClient::~OpenAICompatClient()
{
    abort();
}

QUrl OpenAICompatClient::endpointUrl(const QUrl &baseUrl, const QString &suffix)
{
    QUrl url = baseUrl;
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    if (!suffix.startsWith(QLatin1Char('/')))
        path += QLatin1Char('/');
    path += suffix;
    url.setPath(path);
    return url;
}

bool OpenAICompatClient::isBusy() const
{
    return m_chatReply != nullptr;
}

void OpenAICompatClient::abort()
{
    m_aborted = true;
    if (m_chatReply) {
        QNetworkReply *reply = m_chatReply;
        m_chatReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (m_modelsReply) {
        QNetworkReply *reply = m_modelsReply;
        m_modelsReply = nullptr;
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

void OpenAICompatClient::sendChatCompletion(const OpenAIChatRequest &request)
{
    if (m_chatReply)
        abort();

    m_aborted = false;
    m_sawSse = false;
    m_rawBuffer.clear();
    m_sseBuffer.clear();
    m_fullText.clear();
    m_finishReason.clear();
    m_streamError.clear();
    m_toolCalls.clear();
    m_toolIndexMap.clear();

    QNetworkRequest netReq(endpointUrl(request.baseUrl, QStringLiteral("/chat/completions")));
    netReq.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    netReq.setRawHeader(QByteArrayLiteral("Accept"),
                        request.stream ? QByteArrayLiteral("text/event-stream") : QByteArrayLiteral("application/json"));
    if (!request.apiKey.isEmpty())
        netReq.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer ") + request.apiKey.toUtf8());
    netReq.setTransferTimeout(180000);

    QJsonObject body = request.extraBody;
    body.insert(QStringLiteral("model"), request.model);
    body.insert(QStringLiteral("messages"), request.messages);
    body.insert(QStringLiteral("stream"), request.stream);
    if (request.stream)
        body.insert(QStringLiteral("stream_options"), QJsonObject{{QStringLiteral("include_usage"), true}});
    else
        body.remove(QStringLiteral("stream_options"));
    if (!request.tools.isEmpty())
        body.insert(QStringLiteral("tools"), request.tools);
    else
        body.remove(QStringLiteral("tools"));

    const QByteArray payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
    m_chatReply = m_nam.post(netReq, payload);

    connect(m_chatReply, &QNetworkReply::readyRead, this, [this] {
        if (!m_chatReply || m_aborted)
            return;
        const QByteArray chunk = m_chatReply->readAll();
        if (chunk.isEmpty())
            return;
        if (m_rawBuffer.size() < 256 * 1024)
            m_rawBuffer.append(chunk);
        processSseBytes(chunk);
    });
    connect(m_chatReply, &QNetworkReply::finished, this, &OpenAICompatClient::handleChatFinished);
}

void OpenAICompatClient::processSseBytes(const QByteArray &chunk)
{
    m_sseBuffer.append(chunk);
    for (;;) {
        const qsizetype nl = m_sseBuffer.indexOf('\n');
        if (nl < 0)
            break;
        QByteArray line = m_sseBuffer.left(nl);
        m_sseBuffer.remove(0, nl + 1);
        if (line.endsWith('\r'))
            line.chop(1);
        processSseLine(line);
    }
}

void OpenAICompatClient::processSseLine(const QByteArray &line)
{
    if (line.isEmpty() || line.startsWith(':'))
        return;
    if (!line.startsWith(QByteArrayLiteral("data:")))
        return;
    m_sawSse = true;
    const QByteArray payload = line.mid(5).trimmed();
    if (payload.isEmpty() || payload == QByteArrayLiteral("[DONE]"))
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(payload);
    if (doc.isObject())
        processJsonChunk(doc.object());
}

void OpenAICompatClient::processJsonChunk(const QJsonObject &obj)
{
    if (obj.contains(QStringLiteral("error"))) {
        const QJsonValue err = obj.value(QStringLiteral("error"));
        if (err.isObject())
            m_streamError = err.toObject().value(QStringLiteral("message")).toString();
        else if (err.isString())
            m_streamError = err.toString();
    }

    const QJsonValue usageVal = obj.value(QStringLiteral("usage"));
    if (usageVal.isObject() && !usageVal.toObject().isEmpty())
        Q_EMIT usageReceived(usageVal.toObject());

    const QJsonArray choices = obj.value(QStringLiteral("choices")).toArray();
    if (choices.isEmpty())
        return;
    const QJsonObject choice = choices.first().toObject();
    const QJsonValue reason = choice.value(QStringLiteral("finish_reason"));
    if (reason.isString() && !reason.toString().isEmpty())
        m_finishReason = reason.toString();

    // Streaming delta or non-streaming message.
    const bool isDelta = choice.contains(QStringLiteral("delta"));
    const QJsonObject msg = isDelta ? choice.value(QStringLiteral("delta")).toObject()
                                    : choice.value(QStringLiteral("message")).toObject();

    const QJsonValue contentVal = msg.value(QStringLiteral("content"));
    if (contentVal.isString() && !contentVal.toString().isEmpty()) {
        const QString text = contentVal.toString();
        m_fullText += text;
        Q_EMIT textDelta(text);
    }

    const QJsonArray toolCalls = msg.value(QStringLiteral("tool_calls")).toArray();
    for (qsizetype i = 0; i < toolCalls.size(); ++i) {
        const QJsonObject tc = toolCalls.at(i).toObject();
        const int index = tc.value(QStringLiteral("index")).toInt(int(i));
        const QString id = tc.value(QStringLiteral("id")).toString();
        const QJsonObject fn = tc.value(QStringLiteral("function")).toObject();
        const QString name = fn.value(QStringLiteral("name")).toString();

        // Some servers (Gemini's OpenAI endpoint) send each parallel call as a
        // complete chunk, all at index 0. A new id, or a new name after the slot's
        // arguments already form a complete JSON value, starts a new call.
        int key = m_toolIndexMap.value(index, index);
        if (m_toolCalls.contains(key)) {
            const OpenAIToolCall &cur = m_toolCalls[key];
            const bool newId = !id.isEmpty() && !cur.id.isEmpty() && id != cur.id;
            const bool newName = !name.isEmpty() && !cur.name.isEmpty()
                && !QJsonDocument::fromJson(cur.arguments.toUtf8()).isNull();
            if (newId || newName) {
                key = m_toolCalls.lastKey() + 1;
                m_toolIndexMap.insert(index, key);
            }
        }
        OpenAIToolCall &slot = m_toolCalls[key];
        if (!id.isEmpty())
            slot.id = id;
        const QJsonObject extra = tc.value(QStringLiteral("extra_content")).toObject();
        for (auto e = extra.begin(); e != extra.end(); ++e) {
            if (e->isObject() && slot.extraContent.value(e.key()).isObject()) {
                QJsonObject merged = slot.extraContent.value(e.key()).toObject();
                const QJsonObject add = e->toObject();
                for (auto a = add.begin(); a != add.end(); ++a)
                    merged.insert(a.key(), a.value());
                slot.extraContent.insert(e.key(), merged);
            } else {
                slot.extraContent.insert(e.key(), e.value());
            }
        }
        if (!name.isEmpty())
            slot.name += name;
        const QJsonValue argsVal = fn.value(QStringLiteral("arguments"));
        if (argsVal.isString()) {
            slot.arguments += argsVal.toString();
        } else if (argsVal.isObject()) {
            slot.arguments = QString::fromUtf8(QJsonDocument(argsVal.toObject()).toJson(QJsonDocument::Compact));
        }
    }
}

void OpenAICompatClient::handleChatFinished()
{
    QNetworkReply *reply = m_chatReply;
    m_chatReply = nullptr;
    if (!reply)
        return;

    const QByteArray tail = reply->readAll();
    if (!tail.isEmpty()) {
        if (m_rawBuffer.size() < 256 * 1024)
            m_rawBuffer.append(tail);
        processSseBytes(tail);
    }
    if (!m_sseBuffer.isEmpty()) {
        QByteArray rest = m_sseBuffer;
        m_sseBuffer.clear();
        if (rest.endsWith('\r'))
            rest.chop(1);
        processSseLine(rest);
    }

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrStr = reply->errorString();
    QMap<QString, QString> rateLimitHeaders;
    const auto rawHeaders = reply->rawHeaderPairs();
    for (const auto &pair : rawHeaders) {
        const QString key = QString::fromLatin1(pair.first).trimmed().toLower();
        if (key.startsWith(QLatin1String("x-ratelimit-")) || key == QLatin1String("retry-after"))
            rateLimitHeaders.insert(key, QString::fromLatin1(pair.second).trimmed());
    }
    reply->deleteLater();

    if (m_aborted)
        return;

    if (status > 0)
        Q_EMIT rateLimitObserved(status, rateLimitHeaders);

    if (netErr != QNetworkReply::NoError || (status >= 400)) {
        const QString rawMsg = extractApiError(m_rawBuffer, netErrStr);
        const QString kind = classifyHttpError(status, netErr, rawMsg);
        Q_EMIT chatFailed(kind, Redactor::redact(rawMsg), status);
        return;
    }

    if (!m_streamError.isEmpty()) {
        const QString kind = classifyHttpError(status, netErr, m_streamError);
        Q_EMIT chatFailed(kind, Redactor::redact(m_streamError), status);
        return;
    }

    // Handle non-streaming JSON response (e.g. if a server ignored stream: true).
    if (!m_sawSse && !m_rawBuffer.trimmed().isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(m_rawBuffer);
        if (doc.isObject())
            processJsonChunk(doc.object());
    }

    QList<OpenAIToolCall> ordered;
    ordered.reserve(m_toolCalls.size());
    int fallbackIdx = 1;
    for (auto it = m_toolCalls.begin(); it != m_toolCalls.end(); ++it) {
        OpenAIToolCall call = it.value();
        if (call.id.isEmpty())
            call.id = QStringLiteral("call_%1").arg(fallbackIdx);
        ++fallbackIdx;
        if (!call.name.isEmpty())
            ordered.append(call);
    }
    Q_EMIT chatFinished(m_finishReason.isEmpty() ? QStringLiteral("stop") : m_finishReason, m_fullText, ordered);
}

void OpenAICompatClient::listModels(const QUrl &baseUrl, const QString &apiKey)
{
    if (m_modelsReply) {
        QNetworkReply *prev = m_modelsReply;
        m_modelsReply = nullptr;
        prev->disconnect(this);
        prev->abort();
        prev->deleteLater();
    }

    QNetworkRequest netReq(endpointUrl(baseUrl, QStringLiteral("/models")));
    netReq.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
    if (!apiKey.isEmpty())
        netReq.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer ") + apiKey.toUtf8());
    netReq.setTransferTimeout(20000);

    m_modelsReply = m_nam.get(netReq);
    connect(m_modelsReply, &QNetworkReply::finished, this, [this] {
        QNetworkReply *reply = m_modelsReply;
        m_modelsReply = nullptr;
        if (!reply)
            return;

        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString netErrStr = reply->errorString();
        reply->deleteLater();

        if (netErr != QNetworkReply::NoError || status >= 400) {
            Q_EMIT modelsListFailed(Redactor::redact(extractApiError(body, netErrStr)));
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(body);
        QList<OpenAIModelEntry> models;
        if (doc.isObject()) {
            const QJsonArray arr = doc.object().value(QStringLiteral("data")).toArray();
            for (const QJsonValue &v : arr) {
                const QJsonObject o = v.toObject();
                QString id = o.value(QStringLiteral("id")).toString().trimmed();
                if (id.isEmpty())
                    continue;
                // Gemini OpenAI-compat endpoint returns "models/gemini-2.5-flash" in some versions.
                if (id.startsWith(QLatin1String("models/")))
                    id = id.mid(7);
                QString display = o.value(QStringLiteral("name")).toString().trimmed();
                if (display.isEmpty())
                    display = id;
                models.append({id, display});
            }
        }
        Q_EMIT modelsListed(models);
    });
}

} // namespace licode
