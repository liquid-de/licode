// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "claudeoutcome.h"

#include "redactor.h"

#include <QJsonArray>

namespace licode {

ClaudeOutcome classifyClaudeOutcome(const ClaudeOutcomeInput &in)
{
    ClaudeOutcome out;
    auto fail = [&](ExitCode code, const QString &kind, const QString &message) {
        out.code = code;
        out.status = QStringLiteral("error");
        out.errorKind = kind;
        out.errorMessage = Redactor::redact(message);
        return out;
    };

    if (in.startFailed)
        return fail(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                    in.detail.isEmpty() ? QStringLiteral("Claude Code could not be started") : in.detail);
    if (in.handshakeTimedOut)
        return fail(ExitBackendUnavailable, QStringLiteral("backend_unavailable"),
                    QStringLiteral("Claude Code did not answer the startup handshake in time"));
    if (in.modeNotPreserved)
        return fail(ExitModeUnsupported, QStringLiteral("mode_not_preserved"), in.detail);

    if (!in.result) {
        if (in.interruptRequested) {
            out.code = ExitInterrupted;
            out.status = QStringLiteral("interrupted");
            out.errorKind = QStringLiteral("interrupted");
            out.errorMessage = QStringLiteral("Interrupted; Claude Code ended without a result");
            return out;
        }
        return fail(ExitFailure, QStringLiteral("missing_result"),
                    in.detail.isEmpty() ? QStringLiteral("Claude Code ended without a result") : in.detail);
    }

    const QJsonObject &r = *in.result;
    if (!r.value(QStringLiteral("is_error")).toBool()) {
        out.code = ExitSuccess;
        out.status = QStringLiteral("success");
        return out;
    }

    const QString terminalReason = r.value(QStringLiteral("terminal_reason")).toString();
    if (in.interruptRequested && terminalReason == QLatin1String("aborted_streaming")) {
        out.code = ExitInterrupted;
        out.status = QStringLiteral("interrupted");
        out.errorKind = QStringLiteral("interrupted");
        out.errorMessage = QStringLiteral("Interrupted");
        return out;
    }

    QString message = r.value(QStringLiteral("result")).toString();
    if (message.isEmpty()) {
        const QJsonArray errors = r.value(QStringLiteral("errors")).toArray();
        if (!errors.isEmpty())
            message = errors.first().toString();
    }
    if (message.isEmpty())
        message = QStringLiteral("Claude Code reported an error (%1)").arg(r.value(QStringLiteral("subtype")).toString());

    if (r.value(QStringLiteral("api_error")).toString() == QLatin1String("no_credential"))
        return fail(ExitAuthFailed, QStringLiteral("auth_failed"), message);

    return fail(ExitFailure, QStringLiteral("runtime_error"), message);
}

} // namespace licode
