// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "redactor.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>

namespace licode {

namespace {

struct Rule {
    QRegularExpression re;
    // Text kept in front of the mask: capture group 1, or nothing.
    bool keepPrefix;
};

const QList<Rule> &rules()
{
    using RE = QRegularExpression;
    static const QList<Rule> list = {
        // PEM private keys, whole block.
        {RE(QStringLiteral("-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----[\\s\\S]*?(?:-----END [A-Z0-9 ]*PRIVATE KEY-----|\\z)")), false},
        // Authorization headers and similar "key: scheme value" pairs.
        {RE(QStringLiteral("((?:proxy-)?authorization[\"']?\\s*[:=]\\s*[\"']?(?:bearer|basic|token|digest)?\\s*)[^\\s\"',;]+"),
            RE::CaseInsensitiveOption), true},
        {RE(QStringLiteral("(\\bbearer\\s+)[A-Za-z0-9._~+/=-]{8,}"), RE::CaseInsensitiveOption), true},
        // Labelled secrets: password=..., api_key: ..., "client_secret": "...".
        {RE(QStringLiteral("(\\b(?:password|passwd|pwd|secret|api[_-]?key|access[_-]?token|refresh[_-]?token|"
                           "auth[_-]?token|session[_-]?token|client[_-]?secret|private[_-]?key)[\"']?\\s*[:=]\\s*[\"']?)"
                           "[^\\s\"',;]+"),
            RE::CaseInsensitiveOption), true},
        // Credentials inside URLs: scheme://user:pass@host
        {RE(QStringLiteral("([a-z][a-z0-9+.-]*://)[^/\\s:@]+:[^/\\s@]+@"), RE::CaseInsensitiveOption), true},
        // Well-known token shapes.
        {RE(QStringLiteral("\\bsk-ant-[A-Za-z0-9_-]{8,}")), false},
        {RE(QStringLiteral("\\bsk-(?:proj-|svcacct-)?[A-Za-z0-9_-]{20,}")), false},
        {RE(QStringLiteral("\\bgh[pousr]_[A-Za-z0-9]{20,}")), false},
        {RE(QStringLiteral("\\bgithub_pat_[A-Za-z0-9_]{20,}")), false},
        {RE(QStringLiteral("\\bglpat-[A-Za-z0-9_-]{20,}")), false},
        {RE(QStringLiteral("\\bxox[abprs]-[A-Za-z0-9-]{10,}")), false},
        {RE(QStringLiteral("\\bAKIA[0-9A-Z]{16}\\b")), false},
        {RE(QStringLiteral("\\bAIza[0-9A-Za-z_-]{35}")), false},
        {RE(QStringLiteral("\\beyJ[A-Za-z0-9_-]{10,}\\.[A-Za-z0-9_-]{10,}\\.[A-Za-z0-9_-]{10,}")), false},
    };
    return list;
}

QString applyRule(const QString &text, const Rule &rule)
{
    QString out;
    qsizetype last = 0;
    auto it = rule.re.globalMatch(text);
    bool any = false;
    while (it.hasNext()) {
        const auto m = it.next();
        any = true;
        out += QStringView(text).mid(last, m.capturedStart() - last);
        if (rule.keepPrefix)
            out += m.captured(1);
        out += Redactor::kMask;
        last = m.capturedEnd();
    }
    if (!any)
        return text;
    out += QStringView(text).mid(last);
    return out;
}

QMutex &secretMutex()
{
    static QMutex m;
    return m;
}

QSet<QString> &registeredSecrets()
{
    static QSet<QString> s;
    return s;
}

} // namespace

void Redactor::registerSecret(const QString &secret)
{
    const QString trimmed = secret.trimmed();
    if (trimmed.size() < 6)
        return;
    QMutexLocker lock(&secretMutex());
    registeredSecrets().insert(trimmed);
}

void Redactor::clearRegisteredSecrets()
{
    QMutexLocker lock(&secretMutex());
    registeredSecrets().clear();
}

QString Redactor::redact(const QString &text)
{
    QString out = text;
    {
        QMutexLocker lock(&secretMutex());
        for (const QString &secret : registeredSecrets()) {
            if (!secret.isEmpty() && out.contains(secret))
                out.replace(secret, kMask);
        }
    }
    for (const Rule &rule : rules())
        out = applyRule(out, rule);
    return out;
}

bool Redactor::isSensitiveKey(const QString &key)
{
    static const QRegularExpression re(
        QStringLiteral("^(token|.*(password|passwd|secret|api_?key|access_?token|refresh_?token|auth_?token|"
                       "id_?token|session_?token|bearer|authorization|cookie|private_?key|credentials?))$"));
    QString k = key.toLower();
    k.replace(QLatin1Char('-'), QLatin1Char('_'));
    return re.match(k).hasMatch();
}

QJsonValue Redactor::redact(const QJsonValue &value)
{
    switch (value.type()) {
    case QJsonValue::String:
        return redact(value.toString());
    case QJsonValue::Array: {
        QJsonArray out;
        for (const QJsonValue &v : value.toArray())
            out.append(redact(v));
        return out;
    }
    case QJsonValue::Object: {
        QJsonObject out;
        const QJsonObject obj = value.toObject();
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            if (isSensitiveKey(it.key()) && (it->isString() || it->isObject() || it->isArray())
                && !(it->isString() && it->toString().isEmpty()))
                out.insert(it.key(), kMask);
            else
                out.insert(it.key(), redact(*it));
        }
        return out;
    }
    default:
        return value;
    }
}

QString StreamRedactor::push(const QString &chunk)
{
    static const QRegularExpression keyStart(QStringLiteral("-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----"));
    static const QRegularExpression keyEnd(QStringLiteral("-----END [A-Z0-9 ]*PRIVATE KEY-----"));
    m_pending += chunk;
    QString out;

    for (;;) {
        // Withholding the rest of a span that could not be redacted safely.
        if (m_withhold == Withhold::ToNewline) {
            const qsizetype nl = m_pending.indexOf(QLatin1Char('\n'));
            if (nl < 0) {
                m_pending.clear();
                return out;
            }
            m_pending.remove(0, nl);
            m_withhold = Withhold::None;
        } else if (m_withhold == Withhold::ToKeyEnd) {
            const auto m = keyEnd.match(m_pending);
            if (!m.hasMatch()) {
                // Keep only enough to recognise an END line split across chunks.
                m_pending = m_pending.right(64);
                return out;
            }
            m_pending.remove(0, m.capturedEnd());
            m_withhold = Withhold::None;
        }

        qsizetype cut = m_pending.lastIndexOf(QLatin1Char('\n'));
        // An unterminated private key block is held back whole.
        qsizetype begin = -1;
        qsizetype offset = 0;
        for (auto start = keyStart.match(m_pending, offset); start.hasMatch();
             start = keyStart.match(m_pending, offset)) {
            const auto end = keyEnd.match(m_pending, start.capturedEnd());
            if (!end.hasMatch()) {
                begin = start.capturedStart();
                break;
            }
            offset = end.capturedEnd();
        }
        const bool openKey = begin >= 0;
        if (openKey)
            cut = begin > 0 ? m_pending.lastIndexOf(QLatin1Char('\n'), begin - 1) : -1;

        if (m_pending.size() - (cut + 1) < kMaxHold) {
            if (cut >= 0) {
                out += Redactor::redact(m_pending.left(cut + 1));
                m_pending.remove(0, cut + 1);
            }
            return out;
        }

        // The held span outgrew the buffer. Releasing it in pieces could
        // split a secret, so release what came before it, mask it and
        // withhold the rest of it as it arrives.
        if (openKey) {
            out += Redactor::redact(m_pending.left(begin)) + Redactor::kMask;
            m_pending.remove(0, begin);
            m_withhold = Withhold::ToKeyEnd;
        } else {
            out += Redactor::redact(m_pending.left(cut + 1)) + Redactor::kMask;
            m_pending.clear();
            m_withhold = Withhold::ToNewline;
        }
    }
}

QString StreamRedactor::finish()
{
    const QString rest = m_withhold == Withhold::None ? Redactor::redact(m_pending) : QString();
    m_pending.clear();
    m_withhold = Withhold::None;
    return rest;
}

} // namespace licode
