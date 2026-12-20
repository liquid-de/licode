// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"

#include <QDateTime>
#include <QList>
#include <QMap>
#include <QMutex>
#include <QString>

namespace licode {

// Thread-safe usage and rate-limit tracker for Google Gemini API requests.
// Persists daily request counts and server-reported rate-limit snapshots
// privately (0700 dir / 0600 file) in $XDG_DATA_HOME/licode/gemini-usage.json.
class GeminiUsageTracker
{
public:
    static GeminiUsageTracker &instance();
    static QString defaultStoragePath();

    explicit GeminiUsageTracker(const QString &storagePath = defaultStoragePath());

    void recordRequest(const QString &model, qint64 promptTokens, qint64 completionTokens,
                       const QDateTime &now = QDateTime::currentDateTimeUtc());

    void recordRateLimitHeaders(const QString &model, int httpStatus,
                                const QMap<QString, QString> &headers,
                                const QDateTime &now = QDateTime::currentDateTimeUtc());

    UsageReport buildReport(const QString &defaultModel, bool apiKeyConfigured,
                            const QDateTime &now = QDateTime::currentDateTimeUtc()) const;

private:
    struct MinuteEvent {
        qint64 timestampMs = 0;
        qint64 tokens = 0;
    };

    struct HeaderSnapshot {
        bool hasRequests = false;
        qint64 limitRequests = 0;
        qint64 remainingRequests = 0;
        QDateTime resetRequestsAt;

        bool hasTokens = false;
        qint64 limitTokens = 0;
        qint64 remainingTokens = 0;
        QDateTime resetTokensAt;

        bool rateLimited429 = false;
        QDateTime rateLimitedUntil;
        QDateTime observedAt;
    };

    struct ModelState {
        QList<MinuteEvent> minuteEvents;
        QString utcDay;
        int dailyRequests = 0;
        HeaderSnapshot snapshot;
    };

    struct Baseline {
        int rpm = 10;
        qint64 tpm = 250000;
        int rpd = 250;
    };

    static QString normalizeModel(const QString &model);
    static Baseline baselineForModel(const QString &model);
    static QString severityForPercent(double usedPercent);
    static QDateTime parseResetTime(const QString &raw, const QDateTime &now);
    static QDateTime nextMidnightUtc(const QDateTime &now);

    void pruneMinuteEvents(ModelState &state, qint64 nowMs) const;
    void loadLocked();
    void saveLocked() const;

    QString m_storagePath;
    mutable QMutex m_mutex;
    QMap<QString, ModelState> m_models;
};

} // namespace licode
