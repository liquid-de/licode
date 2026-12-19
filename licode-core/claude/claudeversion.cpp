// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "claudeversion.h"

#include <QRegularExpression>

namespace licode {

QString ClaudeVersion::text() const
{
    return QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch);
}

std::optional<ClaudeVersion> parseClaudeVersion(const QString &output)
{
    static const QRegularExpression re(QStringLiteral("^\\s*v?(\\d+)\\.(\\d+)\\.(\\d+)(?:\\s|$)"));
    const auto m = re.match(output);
    if (!m.hasMatch())
        return std::nullopt;
    bool majorOk, minorOk, patchOk;
    const int major = m.captured(1).toInt(&majorOk);
    const int minor = m.captured(2).toInt(&minorOk);
    const int patch = m.captured(3).toInt(&patchOk);
    if (!majorOk || !minorOk || !patchOk)
        return std::nullopt;
    return ClaudeVersion{major, minor, patch};
}

QStringList claudeTestedVersions()
{
    return {QStringLiteral("2.1.346")};
}

bool isClaudeVersionTested(const ClaudeVersion &version)
{
    return claudeTestedVersions().contains(version.text());
}

ClaudeModeSupport claudeHeadlessModeSupport(PermissionMode mode)
{
    // Evidence: docs/capabilities.md, Claude 2.1.346 E05. Each supported mode
    // was verified with host approval requests answered by the host
    // (manual-deny, accept-edits, plan) and its reported mode recorded.
    switch (mode) {
    case PermissionMode::Manual:
        return {true, QStringLiteral("manual"), QStringLiteral("default"), {}};
    case PermissionMode::AcceptEdits:
        return {true, QStringLiteral("acceptEdits"), QStringLiteral("acceptEdits"), {}};
    case PermissionMode::Plan:
        return {true, QStringLiteral("plan"), QStringLiteral("plan"), {}};
    case PermissionMode::Auto:
        return {false, QStringLiteral("auto"), QStringLiteral("auto"),
                QStringLiteral("Auto is not verified for unattended runs: only an allowed action was observed, "
                               "never a blocked one (docs/capabilities.md, E05)")};
    case PermissionMode::Bypass:
        return {false, QStringLiteral("bypassPermissions"), QStringLiteral("bypassPermissions"),
                QStringLiteral("Bypass permissions has not been verified with Claude Code yet")};
    }
    return {};
}

ClaudeModeSupport claudeInteractiveModeSupport(PermissionMode mode)
{
    // Manual, Accept edits and Plan were verified with a person answering
    // (E05: manual-allow, manual-deny, accept-edits, plan), and a change of
    // mode between turns with set_permission_mode (manual-allow).
    ClaudeModeSupport s = claudeHeadlessModeSupport(mode);
    switch (mode) {
    case PermissionMode::Auto:
        s.reason = QStringLiteral("Auto is not verified yet: only an allowed action was observed, never one its "
                                  "reviewer blocks (docs/capabilities.md, E05)");
        break;
    default:
        break;
    }
    return s;
}

std::optional<PermissionMode> permissionModeFromClaude(const QString &reported)
{
    for (PermissionMode m : {PermissionMode::Manual, PermissionMode::AcceptEdits, PermissionMode::Plan,
                             PermissionMode::Auto, PermissionMode::Bypass}) {
        if (claudeHeadlessModeSupport(m).reportedMode == reported)
            return m;
    }
    return std::nullopt;
}

} // namespace licode
