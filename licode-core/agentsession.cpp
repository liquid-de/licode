// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "agentsession.h"

namespace licode {

QString runtimeName(Runtime runtime)
{
    return runtime == Runtime::Codex ? QStringLiteral("codex") : QStringLiteral("claude");
}

QString runtimeTitle(Runtime runtime)
{
    return runtime == Runtime::Codex ? QStringLiteral("Codex") : QStringLiteral("Claude Code");
}

std::optional<Runtime> parseRuntime(const QString &name)
{
    if (name == QLatin1String("claude"))
        return Runtime::Claude;
    if (name == QLatin1String("codex"))
        return Runtime::Codex;
    return std::nullopt;
}

QList<Runtime> allRuntimes()
{
    return {Runtime::Claude, Runtime::Codex};
}

QualifiedModel splitQualifiedModel(const QString &value)
{
    const qsizetype colon = value.indexOf(QLatin1Char(':'));
    if (colon > 0) {
        if (const auto r = parseRuntime(value.left(colon)))
            return {r, value.mid(colon + 1)};
    }
    return {std::nullopt, value};
}

} // namespace licode
