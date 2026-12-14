// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QString>
#include <QStringList>
#include <optional>

namespace licode {

// Licode's permission modes (docs/PLAN.md, "Licode owns the permission mode definitions").
enum class PermissionMode {
    Manual,
    AcceptEdits,
    Auto,
    Plan,
    Bypass,
};

// CLI spelling: manual, accept-edits, auto, plan, bypass.
std::optional<PermissionMode> parsePermissionMode(const QString &name);
QString permissionModeName(PermissionMode mode);
QStringList permissionModeNames();

} // namespace licode
