// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QJsonValue>
#include <QString>

namespace licode {

// Shared redaction (docs/PLAN.md, "Redaction"). Replaces detected API keys,
// authentication tokens, passwords and authorization header values with
// [REDACTED]. Detection is pattern based: it cannot recognise every secret,
// for example an unlabelled random password.
class Redactor
{
public:
    static inline const QString kMask = QStringLiteral("[REDACTED]");

    static QString redact(const QString &text);

    // Redacts string values recursively; values under sensitive keys
    // (password, api_key, access_token, authorization, ...) are masked whole.
    static QJsonValue redact(const QJsonValue &value);

    static bool isSensitiveKey(const QString &key);
};

// Redacts text that arrives in chunks, so a secret split across chunks is
// still caught. Text is released a line at a time; an unterminated private
// key block is held until it ends. Call finish() at the end of the stream.
class StreamRedactor
{
public:
    QString push(const QString &chunk);
    QString finish();

private:
    QString m_pending;
};

} // namespace licode
