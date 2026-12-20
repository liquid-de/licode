// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "openai/geminiusagetracker.h"

#include "privatefiles.h"

#include <QFileInfo>
#include <QJsonObject>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTime>
#include <QTimeZone>

#include <algorithm>
#include <cmath>

namespace licode {

namespace {

constexpr qint64 kMinuteWindowMs = 60 * 1000;

QString formatIsoUtc(const QDateTime &dt)
{
    return dt.isValid() ? dt.toUTC().toString(Qt::ISODate) : QString();
}

QDateTime parseIsoUtc(const QString &s)
{
    if (s.isEmpty())
        return {};
    QDateTime dt = QDateTime::fromString(s, Qt::ISODateWithMs);
    if (!dt.isValid())
        dt = QDateTime::fromString(s, Qt::ISODate);
    return dt.isValid() ? dt.toUTC() : QDateTime();
}

} // namespace

GeminiUsageTracker &GeminiUsageTracker::instance()
{
    static GeminiUsageTracker tracker(defaultStoragePath());
    return tracker;
}

QString GeminiUsageTracker::defaultStoragePath()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/licode/gemini-usage.json");
}

GeminiUsageTracker::GeminiUsageTracker(const QString &storagePath)
    : m_storagePath(storagePath)
{
    QMutexLocker lock(&m_mutex);
    loadLocked();
}

QString GeminiUsageTracker::normalizeModel(const QString &model)
{
    QString m = model.trimmed();
    if (m.startsWith(QLatin1String("models/")))
        m = m.mid(7);
    if (m.isEmpty())
        return QStringLiteral("gemini-2.5-flash");
    return m;
}

GeminiUsageTracker::Baseline GeminiUsageTracker::baselineForModel(const QString &model)
{
    const QString lower = model.toLower();
    if (lower.startsWith(QLatin1String("gemini-2.5-pro")))
        return {5, 250000, 100};
    if (lower.startsWith(QLatin1String("gemini-2.0-flash")))
        return {15, 1000000, 200};
    if (lower.startsWith(QLatin1String("gemini-2.5-flash")))
        return {10, 250000, 250};
    return {10, 250000, 250};
}

QString GeminiUsageTracker::severityForPercent(double usedPercent)
{
    if (usedPercent >= 90.0)
        return QStringLiteral("critical");
    if (usedPercent >= 75.0)
        return QStringLiteral("warning");
    return QStringLiteral("normal");
}

QDateTime GeminiUsageTracker::parseResetTime(const QString &raw, const QDateTime &now)
{
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};

    const QDateTime nowUtc = now.toUTC();

    // Plain numeric seconds (or epoch seconds if >= 1e9).
    bool ok = false;
    const double num = trimmed.toDouble(&ok);
    if (ok && std::isfinite(num) && num >= 0.0) {
        if (num >= 1000000000.0)
            return QDateTime::fromSecsSinceEpoch(qint64(num), QTimeZone::utc());
        return nowUtc.addMSecs(qint64(std::llround(num * 1000.0)));
    }

    // Go/OpenAI duration strings like "1m30s", "60s", "500ms", "2h3m".
    static const QRegularExpression durRe(QStringLiteral("(\\d+(?:\\.\\d+)?)(ms|s|m|h|d)"));
    auto it = durRe.globalMatch(trimmed.toLower());
    if (it.hasNext()) {
        double totalMs = 0.0;
        qsizetype matchedLen = 0;
        while (it.hasNext()) {
            const QRegularExpressionMatch match = it.next();
            matchedLen += match.capturedLength(0);
            const double val = match.captured(1).toDouble();
            const QString unit = match.captured(2);
            if (unit == QLatin1String("ms"))
                totalMs += val;
            else if (unit == QLatin1String("s"))
                totalMs += val * 1000.0;
            else if (unit == QLatin1String("m"))
                totalMs += val * 60.0 * 1000.0;
            else if (unit == QLatin1String("h"))
                totalMs += val * 3600.0 * 1000.0;
            else if (unit == QLatin1String("d"))
                totalMs += val * 86400.0 * 1000.0;
        }
        if (matchedLen == trimmed.size())
            return nowUtc.addMSecs(qint64(std::llround(totalMs)));
    }

    // ISO-8601 or RFC-2822 timestamp.
    QDateTime dt = parseIsoUtc(trimmed);
    if (dt.isValid())
        return dt;
    dt = QDateTime::fromString(trimmed, Qt::RFC2822Date);
    if (dt.isValid())
        return dt.toUTC();
    return {};
}

QDateTime GeminiUsageTracker::nextMidnightUtc(const QDateTime &now)
{
    const QDate nextDay = now.toUTC().date().addDays(1);
    return QDateTime(nextDay, QTime(0, 0, 0), QTimeZone::utc());
}

void GeminiUsageTracker::pruneMinuteEvents(ModelState &state, qint64 nowMs) const
{
    while (!state.minuteEvents.isEmpty() && (nowMs - state.minuteEvents.first().timestampMs) >= kMinuteWindowMs)
        state.minuteEvents.removeFirst();
}

void GeminiUsageTracker::recordRequest(const QString &model, qint64 promptTokens, qint64 completionTokens,
                                       const QDateTime &now)
{
    const QDateTime nowUtc = now.isValid() ? now.toUTC() : QDateTime::currentDateTimeUtc();
    const qint64 nowMs = nowUtc.toMSecsSinceEpoch();
    const QString key = normalizeModel(model);
    const QString day = nowUtc.date().toString(Qt::ISODate);
    const qint64 tokens = std::max<qint64>(0, promptTokens) + std::max<qint64>(0, completionTokens);

    QMutexLocker lock(&m_mutex);
    ModelState &state = m_models[key];
    pruneMinuteEvents(state, nowMs);
    state.minuteEvents.append(MinuteEvent{nowMs, tokens});

    if (state.utcDay != day) {
        state.utcDay = day;
        state.dailyRequests = 0;
    }
    ++state.dailyRequests;

    saveLocked();
}

void GeminiUsageTracker::recordRateLimitHeaders(const QString &model, int httpStatus,
                                                const QMap<QString, QString> &headers,
                                                const QDateTime &now)
{
    const QDateTime nowUtc = now.isValid() ? now.toUTC() : QDateTime::currentDateTimeUtc();
    const QString key = normalizeModel(model);

    QMap<QString, QString> lower;
    for (auto it = headers.cbegin(); it != headers.cend(); ++it)
        lower.insert(it.key().trimmed().toLower(), it.value().trimmed());

    QMutexLocker lock(&m_mutex);
    ModelState &state = m_models[key];
    HeaderSnapshot &snap = state.snapshot;

    bool changed = false;

    const QString limitReqStr = lower.value(QStringLiteral("x-ratelimit-limit-requests"));
    const QString remReqStr = lower.value(QStringLiteral("x-ratelimit-remaining-requests"));
    const QString resetReqStr = lower.value(QStringLiteral("x-ratelimit-reset-requests"));
    if (!limitReqStr.isEmpty() && !remReqStr.isEmpty()) {
        bool okL = false, okR = false;
        const qint64 lim = limitReqStr.toLongLong(&okL);
        const qint64 rem = remReqStr.toLongLong(&okR);
        if (okL && okR && lim > 0) {
            snap.hasRequests = true;
            snap.limitRequests = lim;
            snap.remainingRequests = std::clamp<qint64>(rem, 0, lim);
            const QDateTime parsedReset = parseResetTime(resetReqStr, nowUtc);
            snap.resetRequestsAt = parsedReset.isValid() ? parsedReset : nowUtc.addSecs(60);
            changed = true;
        }
    }

    const QString limitTokStr = lower.value(QStringLiteral("x-ratelimit-limit-tokens"));
    const QString remTokStr = lower.value(QStringLiteral("x-ratelimit-remaining-tokens"));
    const QString resetTokStr = lower.value(QStringLiteral("x-ratelimit-reset-tokens"));
    if (!limitTokStr.isEmpty() && !remTokStr.isEmpty()) {
        bool okL = false, okR = false;
        const qint64 lim = limitTokStr.toLongLong(&okL);
        const qint64 rem = remTokStr.toLongLong(&okR);
        if (okL && okR && lim > 0) {
            snap.hasTokens = true;
            snap.limitTokens = lim;
            snap.remainingTokens = std::clamp<qint64>(rem, 0, lim);
            const QDateTime parsedReset = parseResetTime(resetTokStr, nowUtc);
            snap.resetTokensAt = parsedReset.isValid() ? parsedReset : nowUtc.addSecs(60);
            changed = true;
        }
    }

    const QDateTime retryAfter = parseResetTime(lower.value(QStringLiteral("retry-after")), nowUtc);

    if (httpStatus == 429) {
        snap.rateLimited429 = true;
        if (retryAfter.isValid())
            snap.rateLimitedUntil = retryAfter;
        else if (snap.hasTokens && snap.remainingTokens == 0 && snap.resetTokensAt.isValid())
            snap.rateLimitedUntil = snap.resetTokensAt;
        else if (snap.hasRequests && snap.remainingRequests == 0 && snap.resetRequestsAt.isValid())
            snap.rateLimitedUntil = snap.resetRequestsAt;
        else
            snap.rateLimitedUntil = nowUtc.addSecs(60);
        changed = true;
    } else if (httpStatus >= 200 && httpStatus < 300) {
        if (snap.rateLimited429) {
            snap.rateLimited429 = false;
            snap.rateLimitedUntil = {};
            changed = true;
        }
    }

    if (changed) {
        snap.observedAt = nowUtc;
        saveLocked();
    }
}

UsageReport GeminiUsageTracker::buildReport(const QString &defaultModel, bool apiKeyConfigured,
                                            const QDateTime &now) const
{
    UsageReport report;
    if (!apiKeyConfigured) {
        report.subscriptionType = QStringLiteral("gemini_api");
        report.rateLimitsAvailable = false;
        report.rateLimitsUnavailableReason =
            QStringLiteral("Configure a Gemini API key in Settings \u2192 Models to track Gemini usage.");
        return report;
    }

    const QDateTime nowUtc = now.isValid() ? now.toUTC() : QDateTime::currentDateTimeUtc();
    const qint64 nowMs = nowUtc.toMSecsSinceEpoch();
    const QString today = nowUtc.date().toString(Qt::ISODate);
    const QDateTime midnight = nextMidnightUtc(nowUtc);
    const QString primaryModel = normalizeModel(defaultModel);

    report.subscriptionType = QStringLiteral("gemini_api");
    report.rateLimitsAvailable = true;

    QMutexLocker lock(&m_mutex);

    QStringList orderedModels;
    orderedModels.append(primaryModel);
    for (auto it = m_models.cbegin(); it != m_models.cend(); ++it) {
        if (it.key() != primaryModel)
            orderedModels.append(it.key());
    }

    for (const QString &model : orderedModels) {
        const Baseline base = baselineForModel(model);
        ModelState state = m_models.value(model);
        pruneMinuteEvents(state, nowMs);

        const qint64 rpmCount = state.minuteEvents.size();
        qint64 tpmCount = 0;
        for (const MinuteEvent &ev : state.minuteEvents)
            tpmCount += ev.tokens;
        const int rpdCount = (state.utcDay == today) ? state.dailyRequests : 0;

        const QDateTime rollingReset = !state.minuteEvents.isEmpty()
            ? QDateTime::fromMSecsSinceEpoch(state.minuteEvents.first().timestampMs + kMinuteWindowMs, QTimeZone::utc())
            : nowUtc.addSecs(60);

        const HeaderSnapshot &snap = state.snapshot;
        const bool active429 = snap.rateLimited429
            && (!snap.rateLimitedUntil.isValid() || nowUtc < snap.rateLimitedUntil);
        const bool tpm429 = active429 && snap.hasTokens && snap.remainingTokens == 0;
        const bool rpm429 = active429 && (!tpm429 || (snap.hasRequests && snap.remainingRequests == 0));

        // 1. RPM
        UsageLimit rpm;
        rpm.kind = QStringLiteral("rpm");
        rpm.group = QStringLiteral("minute");
        rpm.scope = model;
        rpm.hasPrecise = true;
        rpm.isActive = true;
        rpm.bucketId = model;
        rpm.bucketName = model;
        rpm.model = model;
        rpm.windowMinutes = 1;

        const bool useReqHeaders = snap.hasRequests && snap.limitRequests > 0
            && (!snap.resetRequestsAt.isValid() || nowUtc < snap.resetRequestsAt);
        if (useReqHeaders) {
            rpm.usedPercent = std::clamp(
                100.0 * double(snap.limitRequests - snap.remainingRequests) / double(snap.limitRequests),
                0.0, 100.0);
            rpm.resetsAt = formatIsoUtc(snap.resetRequestsAt.isValid() ? snap.resetRequestsAt : rollingReset);
        } else {
            rpm.usedPercent = std::clamp(100.0 * double(rpmCount) / double(base.rpm), 0.0, 100.0);
            rpm.resetsAt = formatIsoUtc(rollingReset);
        }
        if (rpm429) {
            rpm.usedPercent = 100.0;
            if (snap.rateLimitedUntil.isValid())
                rpm.resetsAt = formatIsoUtc(snap.rateLimitedUntil);
        }
        rpm.severity = severityForPercent(rpm.usedPercent);

        // 2. TPM
        UsageLimit tpm;
        tpm.kind = QStringLiteral("tpm");
        tpm.group = QStringLiteral("minute");
        tpm.scope = model;
        tpm.hasPrecise = true;
        tpm.isActive = true;
        tpm.bucketId = model;
        tpm.bucketName = model;
        tpm.model = model;
        tpm.windowMinutes = 1;

        const bool useTokHeaders = snap.hasTokens && snap.limitTokens > 0
            && (!snap.resetTokensAt.isValid() || nowUtc < snap.resetTokensAt);
        if (useTokHeaders) {
            tpm.usedPercent = std::clamp(
                100.0 * double(snap.limitTokens - snap.remainingTokens) / double(snap.limitTokens),
                0.0, 100.0);
            tpm.resetsAt = formatIsoUtc(snap.resetTokensAt.isValid() ? snap.resetTokensAt : rollingReset);
        } else {
            tpm.usedPercent = std::clamp(100.0 * double(tpmCount) / double(base.tpm), 0.0, 100.0);
            tpm.resetsAt = formatIsoUtc(rollingReset);
        }
        if (tpm429) {
            tpm.usedPercent = 100.0;
            if (snap.rateLimitedUntil.isValid())
                tpm.resetsAt = formatIsoUtc(snap.rateLimitedUntil);
        }
        tpm.severity = severityForPercent(tpm.usedPercent);

        // 3. RPD
        UsageLimit rpd;
        rpd.kind = QStringLiteral("rpd");
        rpd.group = QStringLiteral("daily");
        rpd.scope = model;
        rpd.hasPrecise = true;
        rpd.isActive = true;
        rpd.bucketId = model;
        rpd.bucketName = model;
        rpd.model = model;
        rpd.windowMinutes = 1440;
        rpd.usedPercent = std::clamp(100.0 * double(rpdCount) / double(base.rpd), 0.0, 100.0);
        rpd.resetsAt = formatIsoUtc(midnight);
        rpd.severity = severityForPercent(rpd.usedPercent);

        report.limits.append(rpm);
        report.limits.append(tpm);
        report.limits.append(rpd);
    }

    return report;
}

void GeminiUsageTracker::loadLocked()
{
    if (m_storagePath.isEmpty())
        return;

    const PrivateFiles::ReadResult res = PrivateFiles::readJson(m_storagePath);
    if (!res.ok)
        return;

    const QJsonObject modelsObj = res.object.value(QStringLiteral("models")).toObject();
    for (auto it = modelsObj.begin(); it != modelsObj.end(); ++it) {
        if (!it.value().isObject())
            continue;
        const QString key = normalizeModel(it.key());
        const QJsonObject mo = it.value().toObject();
        ModelState state;
        state.utcDay = mo.value(QStringLiteral("utc_day")).toString();
        state.dailyRequests = std::max(0, mo.value(QStringLiteral("daily_requests")).toInt(0));

        const QJsonObject so = mo.value(QStringLiteral("snapshot")).toObject();
        if (!so.isEmpty()) {
            HeaderSnapshot &snap = state.snapshot;
            snap.hasRequests = so.value(QStringLiteral("has_requests")).toBool(false);
            snap.limitRequests = so.value(QStringLiteral("limit_requests")).toInteger(0);
            snap.remainingRequests = so.value(QStringLiteral("remaining_requests")).toInteger(0);
            snap.resetRequestsAt = parseIsoUtc(so.value(QStringLiteral("reset_requests_at")).toString());

            snap.hasTokens = so.value(QStringLiteral("has_tokens")).toBool(false);
            snap.limitTokens = so.value(QStringLiteral("limit_tokens")).toInteger(0);
            snap.remainingTokens = so.value(QStringLiteral("remaining_tokens")).toInteger(0);
            snap.resetTokensAt = parseIsoUtc(so.value(QStringLiteral("reset_tokens_at")).toString());

            snap.rateLimited429 = so.value(QStringLiteral("rate_limited_429")).toBool(false);
            snap.rateLimitedUntil = parseIsoUtc(so.value(QStringLiteral("rate_limited_until")).toString());
            snap.observedAt = parseIsoUtc(so.value(QStringLiteral("observed_at")).toString());
        }
        m_models.insert(key, state);
    }
}

void GeminiUsageTracker::saveLocked() const
{
    if (m_storagePath.isEmpty())
        return;

    const QString dir = QFileInfo(m_storagePath).absolutePath();
    QString err;
    if (!PrivateFiles::ensureDirectory(dir, &err))
        return;

    QJsonObject modelsObj;
    for (auto it = m_models.cbegin(); it != m_models.cend(); ++it) {
        const ModelState &state = it.value();
        const HeaderSnapshot &snap = state.snapshot;
        QJsonObject snapObj{
            {QStringLiteral("has_requests"), snap.hasRequests},
            {QStringLiteral("limit_requests"), snap.limitRequests},
            {QStringLiteral("remaining_requests"), snap.remainingRequests},
            {QStringLiteral("reset_requests_at"), formatIsoUtc(snap.resetRequestsAt)},
            {QStringLiteral("has_tokens"), snap.hasTokens},
            {QStringLiteral("limit_tokens"), snap.limitTokens},
            {QStringLiteral("remaining_tokens"), snap.remainingTokens},
            {QStringLiteral("reset_tokens_at"), formatIsoUtc(snap.resetTokensAt)},
            {QStringLiteral("rate_limited_429"), snap.rateLimited429},
            {QStringLiteral("rate_limited_until"), formatIsoUtc(snap.rateLimitedUntil)},
            {QStringLiteral("observed_at"), formatIsoUtc(snap.observedAt)},
        };
        modelsObj.insert(it.key(), QJsonObject{
            {QStringLiteral("utc_day"), state.utcDay},
            {QStringLiteral("daily_requests"), state.dailyRequests},
            {QStringLiteral("snapshot"), snapObj},
        });
    }

    const QJsonObject root{
        {QStringLiteral("version"), 1},
        {QStringLiteral("models"), modelsObj},
    };
    PrivateFiles::writeJson(m_storagePath, root, &err);
}

} // namespace licode
