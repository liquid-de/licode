// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "permissionmode.h"

#include <array>
#include <utility>

namespace licode {

namespace {
constexpr std::array<std::pair<PermissionMode, const char *>, 5> kNames{{
    {PermissionMode::Manual, "manual"},
    {PermissionMode::AcceptEdits, "accept-edits"},
    {PermissionMode::Auto, "auto"},
    {PermissionMode::Plan, "plan"},
    {PermissionMode::Bypass, "bypass"},
}};
}

std::optional<PermissionMode> parsePermissionMode(const QString &name)
{
    for (const auto &[mode, text] : kNames) {
        if (name == QLatin1StringView(text))
            return mode;
    }
    return std::nullopt;
}

QString permissionModeName(PermissionMode mode)
{
    for (const auto &[m, text] : kNames) {
        if (m == mode)
            return QString::fromLatin1(text);
    }
    return {};
}

QStringList permissionModeNames()
{
    QStringList out;
    for (const auto &entry : kNames)
        out << QString::fromLatin1(entry.second);
    return out;
}

} // namespace licode
