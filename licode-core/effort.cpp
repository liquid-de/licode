// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "effort.h"

#include <array>
#include <utility>

namespace licode {

namespace {
constexpr std::array<std::pair<ReasoningEffort, const char *>, 5> kNames{{
    {ReasoningEffort::Low, "low"},
    {ReasoningEffort::Medium, "medium"},
    {ReasoningEffort::High, "high"},
    {ReasoningEffort::XHigh, "xhigh"},
    {ReasoningEffort::Max, "max"},
}};
} // namespace

std::optional<ReasoningEffort> parseReasoningEffort(const QString &name)
{
    for (const auto &[effort, text] : kNames) {
        if (name == QLatin1StringView(text))
            return effort;
    }
    return std::nullopt;
}

QString reasoningEffortName(ReasoningEffort effort)
{
    for (const auto &[e, text] : kNames) {
        if (e == effort)
            return QString::fromLatin1(text);
    }
    return {};
}

QStringList reasoningEffortNames()
{
    QStringList out;
    for (const auto &entry : kNames)
        out << QString::fromLatin1(entry.second);
    return out;
}

} // namespace licode
