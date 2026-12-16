// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "diff/diffjson.h"

#include <QJsonArray>

namespace licode {

QJsonObject diffViewToJson(const DiffView &view)
{
    QJsonArray files;
    for (const FileChange &f : view.files) {
        const bool counted = f.hasTextDiff && f.diff.complete;
        QJsonArray hunks;
        if (counted) {
            for (const DiffHunk &h : f.diff.hunks) {
                QJsonArray lines;
                for (const DiffLine &l : h.lines)
                    lines.append(QJsonArray{QString(QLatin1Char(l.kind)), l.text});
                hunks.append(QJsonObject{{QStringLiteral("old_start"), h.oldStart},
                                         {QStringLiteral("old_count"), h.oldCount},
                                         {QStringLiteral("new_start"), h.newStart},
                                         {QStringLiteral("new_count"), h.newCount},
                                         {QStringLiteral("lines"), lines}});
            }
        }
        files.append(QJsonObject{
            {QStringLiteral("path"), f.path},
            {QStringLiteral("status"), f.status},
            {QStringLiteral("section"), f.section},
            {QStringLiteral("old_size"), f.oldSize},
            {QStringLiteral("new_size"), f.newSize},
            {QStringLiteral("binary"), f.binary},
            {QStringLiteral("note"), f.note},
            {QStringLiteral("complete"), counted},
            {QStringLiteral("added"), counted ? QJsonValue(f.diff.added) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("removed"), counted ? QJsonValue(f.diff.removed) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("old_missing_newline"), counted && f.diff.oldMissingNewline},
            {QStringLiteral("new_missing_newline"), counted && f.diff.newMissingNewline},
            {QStringLiteral("hunks"), hunks},
        });
    }
    QJsonArray notes;
    for (const QString &n : view.notes)
        notes.append(n);
    const bool counts = view.countsComplete();
    return {{QStringLiteral("name"), view.name},
            {QStringLiteral("available"), view.available},
            {QStringLiteral("unavailable_reason"), view.unavailableReason},
            {QStringLiteral("incomplete"), view.incomplete},
            {QStringLiteral("notes"), notes},
            {QStringLiteral("added"), counts ? QJsonValue(view.added()) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("removed"), counts ? QJsonValue(view.removed()) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("files"), files}};
}

} // namespace licode
