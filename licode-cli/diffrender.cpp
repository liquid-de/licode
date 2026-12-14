// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "diffrender.h"

#include "redactor.h"
#include "terminal/screen.h"
#include "terminal/textwidth.h"

namespace licode::cli {

using namespace licode::term;

namespace {

QString sgr(const char *s)
{
    return QString::fromLatin1(s);
}

QString sizeText(qint64 bytes)
{
    if (bytes < 0)
        return QStringLiteral("—");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KiB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MiB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
}

QString statusLetter(const QString &status)
{
    if (status == QLatin1String("added"))
        return sgr(style::green) + QStringLiteral("A") + sgr(style::reset);
    if (status == QLatin1String("deleted"))
        return sgr(style::red) + QStringLiteral("D") + sgr(style::reset);
    if (status == QLatin1String("type changed"))
        return sgr(style::yellow) + QStringLiteral("T") + sgr(style::reset);
    if (status == QLatin1String("conflicted"))
        return sgr(style::red) + QStringLiteral("U") + sgr(style::reset);
    return sgr(style::yellow) + QStringLiteral("M") + sgr(style::reset);
}

QString counts(const FileChange &f)
{
    if (!f.hasTextDiff) {
        QString note = f.note;
        if (f.binary || f.oldSize >= 0 || f.newSize >= 0)
            note += QStringLiteral(", %1 → %2").arg(sizeText(f.oldSize), sizeText(f.newSize));
        return sgr(style::dim) + note + sgr(style::reset);
    }
    QStringList parts;
    if (f.diff.added)
        parts << sgr(style::green) + QStringLiteral("+%1").arg(f.diff.added) + sgr(style::reset);
    if (f.diff.removed)
        parts << sgr(style::red) + QStringLiteral("−%1").arg(f.diff.removed) + sgr(style::reset);
    if (parts.isEmpty())
        parts << sgr(style::dim) + QStringLiteral("no line changes") + sgr(style::reset);
    return parts.join(QLatin1Char(' '));
}

QString sectionTitle(const QString &section)
{
    if (section == QLatin1String("staged"))
        return QStringLiteral("Staged");
    if (section == QLatin1String("unstaged"))
        return QStringLiteral("Unstaged");
    if (section == QLatin1String("untracked"))
        return QStringLiteral("Untracked");
    return {};
}

} // namespace

QStringList renderDiffOverview(const DiffView &view, int width)
{
    QStringList rows;
    const bool session = view.name == QLatin1String("Session");
    if (!view.available) {
        rows << sgr(style::bold) + view.name + sgr(style::reset) + sgr(style::dim)
                    + QStringLiteral(" · unavailable: ") + Redactor::redact(sanitizeForTerminal(view.unavailableReason))
                    + sgr(style::reset);
        return rows;
    }
    QString summary;
    if (view.files.isEmpty()) {
        summary = session ? QStringLiteral("no changes since the session started") : QStringLiteral("no changes");
    } else {
        summary = QStringLiteral("%1 file%2").arg(view.files.size()).arg(view.files.size() == 1 ? QString() : QStringLiteral("s"));
        summary += view.countsComplete() ? QStringLiteral(", +%1 −%2").arg(view.added()).arg(view.removed())
                                         : QStringLiteral(", +%1 −%2 in files with line counts").arg(view.added()).arg(view.removed());
    }
    rows << sgr(style::bold) + view.name + QStringLiteral(" diff") + sgr(style::reset) + QStringLiteral(" · ") + summary
                + sgr(style::dim)
                + (session ? QStringLiteral("  (Working tree: /diff tree)") : QStringLiteral("  (Session: /diff)"))
                + sgr(style::reset);

    // Column for the path: as wide as the widest, within reason.
    int pathWidth = 0;
    for (const FileChange &f : view.files)
        pathWidth = qMax(pathWidth, displayWidth(sanitizeForTerminal(f.path)));
    pathWidth = qMin(pathWidth, qMax(12, width / 2));

    QString section;
    int n = 0;
    for (const FileChange &f : view.files) {
        ++n;
        if (!session && f.section != section) {
            section = f.section;
            rows << QStringLiteral("  ") + sgr(style::bold) + sectionTitle(section) + sgr(style::reset);
        }
        QString path = elide(Redactor::redact(sanitizeForTerminal(f.path)), pathWidth);
        path += QString(qMax(0, pathWidth - displayWidth(path)), QLatin1Char(' '));
        QString row = QStringLiteral("  %1  %2  %3  %4").arg(n, 3).arg(statusLetter(f.status), path, counts(f));
        rows << row;
    }
    for (const QString &note : view.notes)
        rows << sgr(style::dim) + QStringLiteral("  Note: ") + note + sgr(style::reset);
    if (view.incomplete && !view.files.isEmpty())
        rows << sgr(style::dim)
                    + QStringLiteral("  Some files are compared by metadata only; their line counts are left out.")
                    + sgr(style::reset);
    if (!view.files.isEmpty()) {
        const QString prefix = session ? QStringLiteral("/diff") : QStringLiteral("/diff tree");
        rows << sgr(style::dim)
                    + QStringLiteral("  Show a file: %1 N or %1 PATH · all files: %1 all").arg(prefix)
                    + sgr(style::reset);
    }
    return rows;
}

QStringList renderFileDiff(const FileChange &f, int width)
{
    QStringList rows;
    QString header = sgr(style::bold) + Redactor::redact(sanitizeForTerminal(f.path)) + sgr(style::reset) + QStringLiteral("  ")
                     + sgr(style::dim) + f.status;
    if (!f.section.isEmpty() && f.section != QLatin1String("session"))
        header += QStringLiteral(" · ") + f.section;
    header += sgr(style::reset) + QStringLiteral("  ") + counts(f);
    rows << header;
    if (!f.hasTextDiff)
        return rows;
    const int textWidth = qMax(8, width - 2);
    for (const DiffHunk &h : f.diff.hunks) {
        rows << sgr(style::cyan)
                    + QStringLiteral("@@ -%1,%2 +%3,%4 @@").arg(h.oldStart).arg(h.oldCount).arg(h.newStart).arg(h.newCount)
                    + sgr(style::reset);
        for (const DiffLine &l : h.lines) {
            const char *color = l.kind == '+' ? style::green : l.kind == '-' ? style::red : style::dim;
            const QStringList wrapped = wrapLine(sanitizeForTerminal(l.text), textWidth);
            bool first = true;
            for (const QString &w : wrapped) {
                rows << sgr(color) + (first ? QString(QLatin1Char(l.kind == '-' ? '-' : l.kind)) : QStringLiteral(" "))
                            + QLatin1Char(' ') + w + sgr(style::reset);
                first = false;
            }
        }
    }
    if (f.diff.oldMissingNewline || f.diff.newMissingNewline)
        rows << sgr(style::dim) + QStringLiteral("  \\ no newline at end of file") + sgr(style::reset);
    return rows;
}

} // namespace licode::cli
