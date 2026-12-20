// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "local/ollamamanager.h"

#include "openai/openaicompatclient.h"
#include "redactor.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace licode {

namespace {

bool inferSupportsVision(const QString &name, const QString &family)
{
    const QString lower = (name + QLatin1Char(' ') + family).toLower();
    return lower.contains(QLatin1String("vision")) || lower.contains(QLatin1String("vl"))
        || lower.contains(QLatin1String("llava")) || lower.contains(QLatin1String("gemma3"));
}

bool inferSupportsTools(const QString &name, const QString &family)
{
    const QString lower = (name + QLatin1Char(' ') + family).toLower();
    // Known chat-only / non-tool models can still be attempted, while common coding/general families support tools.
    if (lower.contains(QLatin1String("embed")) || lower.contains(QLatin1String("nomic")))
        return false;
    return true;
}

QString extractErrorText(const QByteArray &body, const QString &fallback)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        const QJsonObject o = doc.object();
        const QString err = o.value(QStringLiteral("error")).toString().trimmed();
        if (!err.isEmpty())
            return err;
        const QString detail = o.value(QStringLiteral("detail")).toString().trimmed();
        if (!detail.isEmpty())
            return detail;
    }
    const QString text = QString::fromUtf8(body).trimmed();
    if (!text.isEmpty() && text.size() <= 400)
        return text;
    return fallback;
}

} // namespace

OllamaManager::OllamaManager(QObject *parent)
    : QObject(parent)
{
}

OllamaManager::~OllamaManager()
{
    abortAll();
}

void OllamaManager::configure(const QString &backend, const QUrl &ollamaUrl, const QUrl &openWebUiUrl,
                              const QString &openWebUiApiKey)
{
    m_backend = backend == QLatin1String("open-webui") ? QStringLiteral("open-webui") : QStringLiteral("ollama");
    if (ollamaUrl.isValid() && !ollamaUrl.host().isEmpty())
        m_ollamaUrl = ollamaUrl;
    if (openWebUiUrl.isValid() && !openWebUiUrl.host().isEmpty())
        m_openWebUiUrl = openWebUiUrl;
    m_openWebUiApiKey = openWebUiApiKey;
}

QUrl OllamaManager::activeBaseUrl() const
{
    return m_backend == QLatin1String("open-webui") ? m_openWebUiUrl : m_ollamaUrl;
}

QUrl OllamaManager::apiUrl(const QString &ollamaPath, const QString &openWebUiPath) const
{
    if (m_backend == QLatin1String("open-webui"))
        return OpenAICompatClient::endpointUrl(m_openWebUiUrl, openWebUiPath);
    return OpenAICompatClient::endpointUrl(m_ollamaUrl, ollamaPath);
}

void OllamaManager::applyAuth(QNetworkRequest &req) const
{
    if (m_backend == QLatin1String("open-webui") && !m_openWebUiApiKey.isEmpty())
        req.setRawHeader(QByteArrayLiteral("Authorization"), QByteArrayLiteral("Bearer ") + m_openWebUiApiKey.toUtf8());
}

QList<CatalogModelInfo> OllamaManager::curatedCatalog()
{
    return {
        {QStringLiteral("qwen2.5-coder:3b"), QStringLiteral("Qwen 2.5 Coder 3B"), QStringLiteral("qwen"),
         QStringLiteral("3B"), QStringLiteral("1.9 GB"), QStringLiteral("coding"),
         QStringLiteral("Fast, lightweight local coding model for quick edits and laptops."), true, false},
        {QStringLiteral("qwen2.5-coder:7b"), QStringLiteral("Qwen 2.5 Coder 7B"), QStringLiteral("qwen"),
         QStringLiteral("7B"), QStringLiteral("4.7 GB"), QStringLiteral("coding"),
         QStringLiteral("Recommended everyday local coding model with strong tool calling."), true, false},
        {QStringLiteral("qwen2.5-coder:14b"), QStringLiteral("Qwen 2.5 Coder 14B"), QStringLiteral("qwen"),
         QStringLiteral("14B"), QStringLiteral("9.0 GB"), QStringLiteral("coding"),
         QStringLiteral("High-accuracy local coding model for complex refactors (16+ GB RAM/VRAM)."), true, false},
        {QStringLiteral("qwen3:4b"), QStringLiteral("Qwen 3 4B"), QStringLiteral("qwen"),
         QStringLiteral("4B"), QStringLiteral("2.6 GB"), QStringLiteral("general"),
         QStringLiteral("Compact Qwen 3 model with reasoning and tool support."), true, false},
        {QStringLiteral("qwen3:8b"), QStringLiteral("Qwen 3 8B"), QStringLiteral("qwen"),
         QStringLiteral("8B"), QStringLiteral("5.2 GB"), QStringLiteral("general"),
         QStringLiteral("Balanced Qwen 3 model for general tasks, reasoning, and coding."), true, false},
        {QStringLiteral("qwen3:14b"), QStringLiteral("Qwen 3 14B"), QStringLiteral("qwen"),
         QStringLiteral("14B"), QStringLiteral("9.3 GB"), QStringLiteral("general"),
         QStringLiteral("Strong Qwen 3 reasoning and coding model."), true, false},
        {QStringLiteral("gemma3:4b"), QStringLiteral("Gemma 3 4B"), QStringLiteral("gemma"),
         QStringLiteral("4B"), QStringLiteral("3.3 GB"), QStringLiteral("general"),
         QStringLiteral("Fast Google Gemma 3 multimodal model for local chat and code."), true, true},
        {QStringLiteral("gemma3:12b"), QStringLiteral("Gemma 3 12B"), QStringLiteral("gemma"),
         QStringLiteral("12B"), QStringLiteral("8.1 GB"), QStringLiteral("general"),
         QStringLiteral("Capable Google Gemma 3 multimodal model."), true, true},
        {QStringLiteral("gemma3:27b"), QStringLiteral("Gemma 3 27B"), QStringLiteral("gemma"),
         QStringLiteral("27B"), QStringLiteral("17 GB"), QStringLiteral("general"),
         QStringLiteral("Flagship local Google Gemma 3 model (24+ GB RAM/VRAM)."), true, true},
        {QStringLiteral("deepseek-r1:8b"), QStringLiteral("DeepSeek R1 8B"), QStringLiteral("deepseek"),
         QStringLiteral("8B"), QStringLiteral("4.9 GB"), QStringLiteral("reasoning"),
         QStringLiteral("Local reasoning-focused model distilled from DeepSeek R1."), true, false},
    };
}

void OllamaManager::listInstalled(
    std::function<void(bool reachable, const QList<LocalModelInfo> &models, const QString &error)> callback)
{
    QNetworkRequest req(apiUrl(QStringLiteral("/api/tags"), QStringLiteral("/api/models")));
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/json"));
    applyAuth(req);
    req.setTransferTimeout(15000);

    const bool openWebUi = m_backend == QLatin1String("open-webui");
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [reply, openWebUi, cb = std::move(callback)] {
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        if (netErr != QNetworkReply::NoError || status >= 400) {
            cb(false, {}, Redactor::redact(extractErrorText(body, errStr)));
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(body);
        QList<LocalModelInfo> out;
        if (doc.isObject()) {
            const QJsonObject root = doc.object();
            const QJsonArray arr = openWebUi ? root.value(QStringLiteral("data")).toArray()
                                             : root.value(QStringLiteral("models")).toArray();
            for (const QJsonValue &v : arr) {
                const QJsonObject o = v.toObject();
                LocalModelInfo info;
                if (openWebUi) {
                    info.name = o.value(QStringLiteral("id")).toString().trimmed();
                    if (info.name.isEmpty())
                        info.name = o.value(QStringLiteral("name")).toString().trimmed();
                    const QJsonObject ollama = o.value(QStringLiteral("ollama")).toObject();
                    info.sizeBytes = qint64(ollama.value(QStringLiteral("size")).toDouble(0));
                    info.modifiedAt = ollama.value(QStringLiteral("modified_at")).toString();
                    const QJsonObject details = ollama.value(QStringLiteral("details")).toObject();
                    info.parameterSize = details.value(QStringLiteral("parameter_size")).toString();
                    info.quantization = details.value(QStringLiteral("quantization_level")).toString();
                    info.family = details.value(QStringLiteral("family")).toString();
                } else {
                    info.name = o.value(QStringLiteral("name")).toString().trimmed();
                    if (info.name.isEmpty())
                        info.name = o.value(QStringLiteral("model")).toString().trimmed();
                    info.sizeBytes = qint64(o.value(QStringLiteral("size")).toDouble(0));
                    info.modifiedAt = o.value(QStringLiteral("modified_at")).toString();
                    const QJsonObject details = o.value(QStringLiteral("details")).toObject();
                    info.parameterSize = details.value(QStringLiteral("parameter_size")).toString();
                    info.quantization = details.value(QStringLiteral("quantization_level")).toString();
                    info.family = details.value(QStringLiteral("family")).toString();
                }
                if (info.name.isEmpty())
                    continue;
                info.supportsTools = inferSupportsTools(info.name, info.family);
                info.supportsVision = inferSupportsVision(info.name, info.family);
                out.append(info);
            }
        }
        cb(true, out, {});
    });
}

QString OllamaManager::startPull(const QString &modelName)
{
    const QString pullId = QStringLiteral("pull-%1").arg(m_nextPull++);
    QNetworkRequest req(apiUrl(QStringLiteral("/api/pull"), QStringLiteral("/ollama/api/pull")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader(QByteArrayLiteral("Accept"), QByteArrayLiteral("application/x-ndjson"));
    applyAuth(req);
    // Model downloads can be large; do not use a short transfer timeout.
    req.setTransferTimeout(0);

    const QJsonObject body{{QStringLiteral("name"), modelName}, {QStringLiteral("stream"), true}};
    QNetworkReply *reply = m_nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));

    ActivePull pull;
    pull.pullId = pullId;
    pull.model = modelName;
    pull.reply = reply;
    pull.lastStatus = QStringLiteral("starting");
    m_pulls.insert(pullId, pull);

    connect(reply, &QNetworkReply::readyRead, this, [this, pullId] {
        auto it = m_pulls.find(pullId);
        if (it == m_pulls.end() || !it->reply || it->cancelled)
            return;
        const QByteArray chunk = it->reply->readAll();
        processPullChunk(pullId, chunk);
    });

    connect(reply, &QNetworkReply::finished, this, [this, pullId] {
        auto it = m_pulls.find(pullId);
        if (it == m_pulls.end())
            return;
        ActivePull pull = it.value();
        m_pulls.erase(it);

        QNetworkReply *r = pull.reply;
        QByteArray tail;
        int status = 0;
        QNetworkReply::NetworkError netErr = QNetworkReply::NoError;
        QString errStr;
        if (r) {
            tail = r->readAll();
            status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            netErr = r->error();
            errStr = r->errorString();
            r->deleteLater();
        }
        if (pull.cancelled)
            return;

        if (!tail.isEmpty()) {
            pull.buffer.append(tail);
            for (;;) {
                const qsizetype nl = pull.buffer.indexOf('\n');
                if (nl < 0)
                    break;
                QByteArray line = pull.buffer.left(nl).trimmed();
                pull.buffer.remove(0, nl + 1);
                if (!line.isEmpty())
                    processPullLine(pull, line);
            }
        }
        if (!pull.buffer.trimmed().isEmpty())
            processPullLine(pull, pull.buffer.trimmed());

        const bool ok = netErr == QNetworkReply::NoError && status < 400 && pull.streamError.isEmpty();
        QString finalError;
        if (!ok) {
            finalError = !pull.streamError.isEmpty() ? pull.streamError : extractErrorText(tail, errStr);
            finalError = Redactor::redact(finalError);
        }
        Q_EMIT pullProgress(pull.pullId, pull.model,
                            ok ? QStringLiteral("success") : QStringLiteral("failed"),
                            pull.lastCompleted, pull.lastTotal, ok ? 100 : pull.lastPercent,
                            true, ok, finalError);
    });

    return pullId;
}

void OllamaManager::processPullChunk(const QString &pullId, const QByteArray &chunk)
{
    auto it = m_pulls.find(pullId);
    if (it == m_pulls.end())
        return;
    it->buffer.append(chunk);
    for (;;) {
        it = m_pulls.find(pullId);
        if (it == m_pulls.end() || it->cancelled)
            return;
        const qsizetype nl = it->buffer.indexOf('\n');
        if (nl < 0)
            break;
        QByteArray line = it->buffer.left(nl).trimmed();
        it->buffer.remove(0, nl + 1);
        if (!line.isEmpty())
            processPullLine(*it, line);
    }
}

void OllamaManager::processPullLine(ActivePull &pull, const QByteArray &line)
{
    const QJsonDocument doc = QJsonDocument::fromJson(line);
    if (!doc.isObject())
        return;
    const QJsonObject obj = doc.object();
    const QString err = obj.value(QStringLiteral("error")).toString().trimmed();
    if (!err.isEmpty()) {
        pull.streamError = err;
        return;
    }
    const QString status = obj.value(QStringLiteral("status")).toString();
    const qint64 completed = qint64(obj.value(QStringLiteral("completed")).toDouble(0));
    const qint64 total = qint64(obj.value(QStringLiteral("total")).toDouble(0));
    int percent = pull.lastPercent;
    if (total > 0)
        percent = qBound(0, int((completed * 100) / total), 100);
    else if (status == QLatin1String("success"))
        percent = 100;

    pull.lastStatus = status;
    pull.lastCompleted = completed;
    pull.lastTotal = total;
    pull.lastPercent = percent;

    Q_EMIT pullProgress(pull.pullId, pull.model, status, completed, total, percent, false, true, {});
}

bool OllamaManager::cancelPull(const QString &pullId)
{
    auto it = m_pulls.find(pullId);
    if (it == m_pulls.end())
        return false;
    ActivePull pull = it.value();
    pull.cancelled = true;
    m_pulls.erase(it);
    if (pull.reply) {
        pull.reply->disconnect(this);
        pull.reply->abort();
        pull.reply->deleteLater();
    }
    Q_EMIT pullProgress(pull.pullId, pull.model, QStringLiteral("cancelled"),
                        pull.lastCompleted, pull.lastTotal, pull.lastPercent,
                        true, false, QStringLiteral("cancelled"));
    return true;
}

void OllamaManager::deleteModel(const QString &modelName, std::function<void(bool ok, const QString &error)> callback)
{
    QNetworkRequest req(apiUrl(QStringLiteral("/api/delete"), QStringLiteral("/ollama/api/delete")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    applyAuth(req);
    req.setTransferTimeout(20000);

    const QByteArray payload = QJsonDocument(QJsonObject{{QStringLiteral("name"), modelName}}).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = m_nam.sendCustomRequest(req, QByteArrayLiteral("DELETE"), payload);
    connect(reply, &QNetworkReply::finished, this, [reply, cb = std::move(callback)] {
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        if (netErr != QNetworkReply::NoError || status >= 400) {
            cb(false, Redactor::redact(extractErrorText(body, errStr)));
            return;
        }
        cb(true, {});
    });
}

void OllamaManager::abortAll()
{
    const QStringList ids = m_pulls.keys();
    for (const QString &id : ids)
        cancelPull(id);
}

} // namespace licode
