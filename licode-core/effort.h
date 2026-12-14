// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QString>
#include <QStringList>

#include <optional>

namespace licode {

// Reasoning effort levels (Claude Code 2.1.346 `--effort`, `supportedEffortLevels`
// in initialize.models, and `apply_flag_settings.effortLevel`).
enum class ReasoningEffort {
    Low,
    Medium,
    High,
    XHigh,
    Max,
};

// CLI spelling: low, medium, high, xhigh, max.
std::optional<ReasoningEffort> parseReasoningEffort(const QString &name);
QString reasoningEffortName(ReasoningEffort effort);
QStringList reasoningEffortNames();

} // namespace licode
