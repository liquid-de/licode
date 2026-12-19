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
    return {QStringLiteral("2.1.346"), QStringLiteral("2.1.353")};
}

bool isClaudeVersionTested(const ClaudeVersion &version)
{
    return claudeTestedVersions().contains(version.text());
}

ClaudeModeSupport claudeHeadlessModeSupport(PermissionMode mode)
{
    // Claude reports the effective mode during initialization. Host approval
    // requests are denied immediately in headless runs.
    switch (mode) {
    case PermissionMode::Manual:
        return {true, QStringLiteral("manual"), QStringLiteral("default"), {}};
    case PermissionMode::AcceptEdits:
        return {true, QStringLiteral("acceptEdits"), QStringLiteral("acceptEdits"), {}};
    case PermissionMode::Plan:
        return {true, QStringLiteral("plan"), QStringLiteral("plan"), {}};
    case PermissionMode::Auto:
        return {true, QStringLiteral("auto"), QStringLiteral("auto"), {}};
    case PermissionMode::Bypass:
        return {true, QStringLiteral("bypassPermissions"), QStringLiteral("bypassPermissions"), {}};
    }
    return {};
}

ClaudeModeSupport claudeInteractiveModeSupport(PermissionMode mode)
{
    return claudeHeadlessModeSupport(mode);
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
