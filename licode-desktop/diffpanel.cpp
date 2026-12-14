// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "diffpanel.h"

#include <KLocalizedString>

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSplitter>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QVBoxLayout>

namespace licode::desktop {

static QString statusLetter(const QString &status)
{
    if (status == QLatin1String("added"))
        return QStringLiteral("A");
    if (status == QLatin1String("deleted"))
        return QStringLiteral("D");
    if (status == QLatin1String("type changed"))
        return QStringLiteral("T");
    return QStringLiteral("M");
}

DiffPanel::DiffPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("LicodeDiffPanel"));
    setMinimumWidth(300);

    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(12, 10, 12, 12);
    m_layout->setSpacing(8);

    auto *topRow = new QHBoxLayout;
    topRow->setSpacing(8);

    m_sessionRadio = new QRadioButton(i18n("Session"), this);
    m_sessionRadio->setChecked(true);
    m_sessionRadio->setToolTip(i18n("Net changes since this session started"));
    topRow->addWidget(m_sessionRadio);

    m_workingTreeRadio = new QRadioButton(i18n("Working tree"), this);
    m_workingTreeRadio->setToolTip(i18n("All current Git staged, unstaged, and untracked changes"));
    topRow->addWidget(m_workingTreeRadio);

    topRow->addStretch(1);

    m_refreshButton = new QPushButton(QIcon::fromTheme(QStringLiteral("view-refresh")), i18n("Refresh"), this);
    m_refreshButton->setObjectName(QStringLiteral("LicodeSecondaryButton"));
    connect(m_refreshButton, &QPushButton::clicked, this, &DiffPanel::refresh);
    topRow->addWidget(m_refreshButton);

    m_layout->addLayout(topRow);

    m_summaryLabel = new QLabel(i18n("No active session"), this);
    m_summaryLabel->setObjectName(QStringLiteral("LicodeSecondaryText"));
    m_summaryLabel->setWordWrap(true);
    m_summaryLabel->setTextFormat(Qt::PlainText);
    m_layout->addWidget(m_summaryLabel);

    m_notesLabel = new QLabel(this);
    m_notesLabel->setObjectName(QStringLiteral("LicodeSecondaryText"));
    m_notesLabel->setWordWrap(true);
    m_notesLabel->setTextFormat(Qt::PlainText);
    m_notesLabel->setVisible(false);
    m_layout->addWidget(m_notesLabel);

    auto *splitter = new QSplitter(Qt::Vertical, this);

    m_fileList = new QListWidget(splitter);
    m_fileList->setObjectName(QStringLiteral("LicodeList"));
    connect(m_fileList, &QListWidget::currentRowChanged, this, &DiffPanel::renderSelectedFile);

    m_diffViewer = new QPlainTextEdit(splitter);
    m_diffViewer->setObjectName(QStringLiteral("LicodeMonoView"));
    m_diffViewer->setReadOnly(true);
    m_diffViewer->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_diffViewer->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 3);
    m_layout->addWidget(splitter, 1);

    connect(m_sessionRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked)
            refresh();
    });
    connect(m_workingTreeRadio, &QRadioButton::toggled, this, [this](bool checked) {
        if (checked)
            refresh();
    });
}

void DiffPanel::setTopInset(int px)
{
    m_layout->setContentsMargins(12, px + 8, 12, 12);
}

void DiffPanel::setSnapshot(WorkspaceSnapshot *snapshot)
{
    m_snapshot = snapshot;
    if (!m_snapshot) {
        m_workingTreeRadio->setEnabled(false);
        m_fileList->clear();
        m_diffViewer->clear();
        m_summaryLabel->setText(i18n("No active session"));
        m_notesLabel->setVisible(false);
        return;
    }

    const QString unavailable = m_snapshot->workingTreeUnavailableReason();
    const bool gitOk = m_snapshot->isGit() && unavailable.isEmpty();
    m_workingTreeRadio->setEnabled(gitOk);
    if (!gitOk) {
        m_workingTreeRadio->setToolTip(unavailable.isEmpty() ? i18n("Working tree diff is only available in Git repositories.")
                                                             : unavailable);
        if (m_workingTreeRadio->isChecked())
            m_sessionRadio->setChecked(true);
    } else {
        m_workingTreeRadio->setToolTip(i18n("All current Git staged, unstaged, and untracked changes"));
    }
    refresh();
}

bool DiffPanel::isWorkingTreeSelected() const
{
    return m_workingTreeRadio->isChecked();
}

void DiffPanel::selectSessionView()
{
    m_sessionRadio->setChecked(true);
}

void DiffPanel::selectWorkingTreeView()
{
    if (m_workingTreeRadio->isEnabled())
        m_workingTreeRadio->setChecked(true);
}

void DiffPanel::refresh()
{
    m_fileList->clear();
    m_diffViewer->clear();
    m_notesLabel->setVisible(false);

    if (!m_snapshot) {
        m_summaryLabel->setText(i18n("No active session"));
        return;
    }

    m_view = isWorkingTreeSelected() ? m_snapshot->workingTreeView() : m_snapshot->sessionView();

    if (!m_view.available) {
        m_summaryLabel->setText(m_view.unavailableReason.isEmpty() ? i18n("Diff view unavailable") : m_view.unavailableReason);
        return;
    }

    if (m_view.files.isEmpty()) {
        m_summaryLabel->setText(i18n("%1: no changes", m_view.name));
    } else if (m_view.countsComplete() && !m_view.incomplete) {
        m_summaryLabel->setText(i18np("%2: %1 file (+%3 / -%4)", "%2: %1 files (+%3 / -%4)",
                                      m_view.files.size(), m_view.name, m_view.added(), m_view.removed()));
    } else {
        m_summaryLabel->setText(i18np("%2: %1 file (incomplete line counts)", "%2: %1 files (incomplete line counts)",
                                      m_view.files.size(), m_view.name));
    }

    if (!m_view.notes.isEmpty()) {
        m_notesLabel->setText(m_view.notes.join(QStringLiteral("\n")));
        m_notesLabel->setVisible(true);
    }

    if (m_view.files.isEmpty())
        return;

    // Row 0: All files overview.
    m_fileList->addItem(i18n("All files (%1)", m_view.files.size()));
    for (const FileChange &fc : m_view.files) {
        QString label = QStringLiteral("[%1] ").arg(statusLetter(fc.status));
        if (fc.section != QLatin1String("session") && !fc.section.isEmpty())
            label += QStringLiteral("(%1) ").arg(fc.section);
        label += fc.path;
        if (fc.hasTextDiff && fc.diff.complete)
            label += QStringLiteral("  +%1 -%2").arg(fc.diff.added).arg(fc.diff.removed);
        else if (!fc.note.isEmpty())
            label += QStringLiteral("  [%1]").arg(fc.note);
        m_fileList->addItem(label);
    }

    m_fileList->setCurrentRow(0);
}

void DiffPanel::appendFileDiff(const FileChange &fc)
{
    QTextCursor cur = m_diffViewer->textCursor();
    cur.movePosition(QTextCursor::End);

    const bool dark = palette().color(QPalette::Window).lightness() < 128;

    QTextCharFormat headerFmt;
    headerFmt.setFontWeight(QFont::Bold);

    QTextCharFormat hunkFmt;
    hunkFmt.setForeground(dark ? QColor(120, 180, 255) : QColor(0, 90, 180));

    QTextCharFormat addFmt;
    addFmt.setForeground(dark ? QColor(120, 230, 140) : QColor(0, 120, 30));

    QTextCharFormat delFmt;
    delFmt.setForeground(dark ? QColor(255, 130, 130) : QColor(175, 25, 25));

    QTextCharFormat plainFmt;

    QString header = QStringLiteral("=== %1 (%2").arg(fc.path, fc.status);
    if (fc.section != QLatin1String("session") && !fc.section.isEmpty())
        header += QStringLiteral(", %1").arg(fc.section);
    header += QStringLiteral(") ===\n");
    cur.insertText(header, headerFmt);

    if (!fc.hasTextDiff) {
        QString info = fc.note.isEmpty() ? i18n("(no text diff available)") : fc.note;
        if (fc.oldSize >= 0 || fc.newSize >= 0) {
            info += QStringLiteral(" (old: %1 B, new: %2 B)")
                        .arg(fc.oldSize >= 0 ? QString::number(fc.oldSize) : QStringLiteral("—"),
                             fc.newSize >= 0 ? QString::number(fc.newSize) : QStringLiteral("—"));
        }
        cur.insertText(info + QStringLiteral("\n\n"), plainFmt);
        return;
    }

    if (!fc.diff.complete) {
        cur.insertText(i18n("(file differs too much for a line-by-line diff within limits)\n\n"), plainFmt);
        return;
    }

    for (const DiffHunk &hunk : fc.diff.hunks) {
        const QString hLine = QStringLiteral("@@ -%1,%2 +%3,%4 @@\n")
                                  .arg(hunk.oldStart)
                                  .arg(hunk.oldCount)
                                  .arg(hunk.newStart)
                                  .arg(hunk.newCount);
        cur.insertText(hLine, hunkFmt);
        for (const DiffLine &line : hunk.lines) {
            const QString text = QLatin1Char(line.kind) + line.text + QLatin1Char('\n');
            if (line.kind == '+')
                cur.insertText(text, addFmt);
            else if (line.kind == '-')
                cur.insertText(text, delFmt);
            else
                cur.insertText(text, plainFmt);
        }
    }
    cur.insertText(QStringLiteral("\n"), plainFmt);
}

void DiffPanel::renderSelectedFile(int row)
{
    m_diffViewer->clear();
    if (row < 0 || m_view.files.isEmpty())
        return;

    if (row == 0) {
        for (const FileChange &fc : m_view.files)
            appendFileDiff(fc);
    } else if (row - 1 < m_view.files.size()) {
        appendFileDiff(m_view.files.at(row - 1));
    }
    m_diffViewer->moveCursor(QTextCursor::Start);
}

} // namespace licode::desktop
