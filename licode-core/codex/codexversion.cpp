// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "codex/codexversion.h"

#include <QRegularExpression>

namespace licode {

QString CodexVersion::text() const
{
    return QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch);
}

std::optional<CodexVersion> parseCodexVersion(const QString &output)
{
    static const QRegularExpression re(QStringLiteral("^\\s*codex(?:-cli)?\\s+(\\d+)\\.(\\d+)\\.(\\d+)(?:\\s|$)"));
    const QRegularExpressionMatch m = re.match(output);
    if (!m.hasMatch())
        return std::nullopt;
    bool majorOk, minorOk, patchOk;
    const int major = m.captured(1).toInt(&majorOk);
    const int minor = m.captured(2).toInt(&minorOk);
    const int patch = m.captured(3).toInt(&patchOk);
    if (!majorOk || !minorOk || !patchOk)
        return std::nullopt;
    return CodexVersion{major, minor, patch};
}

QStringList codexTestedVersions()
{
    return {QStringLiteral("0.177.4"), QStringLiteral("0.178.0")};
}

bool isCodexVersionTested(const CodexVersion &version)
{
    return codexTestedVersions().contains(version.text());
}

CodexModeSupport codexModeSupport(PermissionMode mode, bool interactive)
{
    switch (mode) {
    case PermissionMode::Manual:
        // Read-only thread and turn sandbox. Interactive: writes need an
        // escalation, which asks (workflow approval-accept/decline).
        // Headless: approvalPolicy "never" refuses the escalation without a
        // request (workflow overrides).
        return {true, interactive ? QStringLiteral("on-request") : QStringLiteral("never"), QStringLiteral("readOnly"), {}};
    case PermissionMode::AcceptEdits:
        return {true, interactive ? QStringLiteral("on-request") : QStringLiteral("never"), QStringLiteral("workspaceWrite"), {}};
    case PermissionMode::Auto:
        return {true, QStringLiteral("on-request"), QStringLiteral("workspaceWrite"), {}};
    case PermissionMode::Plan:
        return {true, QStringLiteral("never"), QStringLiteral("readOnly"), {}};
    case PermissionMode::Bypass:
        return {true, QStringLiteral("never"), QStringLiteral("dangerFullAccess"), {}};
    }
    return {};
}

} // namespace licode
