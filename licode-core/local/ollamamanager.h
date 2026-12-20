// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

#include <functional>

class QNetworkReply;

namespace licode {

struct LocalModelInfo {
    QString name;
    qint64 sizeBytes = 0;
    QString parameterSize;
    QString quantization;
    QString family;
    QString modifiedAt;
    bool supportsTools = true;
    bool supportsVision = false;
};

struct CatalogModelInfo {
    QString name;
    QString displayName;
    QString family;
    QString parameterSize;
    QString downloadSize;
    QString category; // "coding", "general", "reasoning"
    QString description;
    bool supportsTools = true;
    bool supportsVision = false;
};

// Manages local models via Ollama's REST API or Open WebUI's /ollama/api proxy.
class OllamaManager : public QObject
{
    Q_OBJECT
public:
    explicit OllamaManager(QObject *parent = nullptr);
    ~OllamaManager() override;

    void configure(const QString &backend, const QUrl &ollamaUrl, const QUrl &openWebUiUrl,
                   const QString &openWebUiApiKey);
    QString backend() const { return m_backend; }
    QUrl activeBaseUrl() const;

    static QList<CatalogModelInfo> curatedCatalog();

    void listInstalled(std::function<void(bool reachable, const QList<LocalModelInfo> &models, const QString &error)> callback);
    QString startPull(const QString &modelName);
    bool cancelPull(const QString &pullId);
    void deleteModel(const QString &modelName, std::function<void(bool ok, const QString &error)> callback);
    void abortAll();

Q_SIGNALS:
    void pullProgress(const QString &pullId, const QString &model, const QString &status,
                      qint64 completed, qint64 total, int percent,
                      bool done, bool ok, const QString &error);

private:
    struct ActivePull {
        QString pullId;
        QString model;
        QPointer<QNetworkReply> reply;
        QByteArray buffer;
        QString lastStatus;
        qint64 lastCompleted = 0;
        qint64 lastTotal = 0;
        int lastPercent = 0;
        QString streamError;
        bool cancelled = false;
    };

    QUrl apiUrl(const QString &ollamaPath, const QString &openWebUiPath) const;
    void applyAuth(class QNetworkRequest &req) const;
    void processPullChunk(const QString &pullId, const QByteArray &chunk);
    void processPullLine(ActivePull &pull, const QByteArray &line);

    QNetworkAccessManager m_nam;
    QString m_backend = QStringLiteral("ollama");
    QUrl m_ollamaUrl = QUrl(QStringLiteral("http://127.0.0.1:11434"));
    QUrl m_openWebUiUrl = QUrl(QStringLiteral("http://127.0.0.1:8080"));
    QString m_openWebUiApiKey;

    int m_nextPull = 1;
    QMap<QString, ActivePull> m_pulls;
};

} // namespace licode
