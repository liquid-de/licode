// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "agentsession.h"
#include "redactor.h"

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

QJsonObject attachmentSummary(const PromptAttachment &attachment)
{
    QJsonObject o{{QStringLiteral("type"), attachment.kind == PromptAttachment::Kind::Image ? QStringLiteral("image") : QStringLiteral("text")},
                  {QStringLiteral("name"), Redactor::redact(attachment.name)},
                  {QStringLiteral("bytes"), attachment.bytes}};
    if (!attachment.mediaType.isEmpty())
        o.insert(QStringLiteral("media_type"), attachment.mediaType);
    return o;
}

QJsonArray attachmentSummaries(const QList<PromptAttachment> &attachments)
{
    QJsonArray out;
    for (const PromptAttachment &a : attachments)
        out.append(attachmentSummary(a));
    return out;
}

QString attachmentText(const PromptAttachment &attachment)
{
    return QStringLiteral("<attached_file name=\"%1\">\n%2\n</attached_file>").arg(attachment.name, attachment.data);
}

} // namespace licode
