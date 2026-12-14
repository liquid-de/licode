// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "diff/workspacesnapshot.h"

#include <QWidget>

class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QVBoxLayout;

namespace licode::desktop {

// Right-hand diff panel showing the active session's Session diff (default)
// and Working tree diff (in Git repositories). Never modifies files or Git.
class DiffPanel : public QWidget
{
    Q_OBJECT
public:
    explicit DiffPanel(QWidget *parent = nullptr);

    void setSnapshot(WorkspaceSnapshot *snapshot);
    void setTopInset(int px);
    void refresh();

    bool isWorkingTreeSelected() const;
    void selectSessionView();
    void selectWorkingTreeView();

    const DiffView &currentView() const { return m_view; }
    QListWidget *fileList() const { return m_fileList; }
    QPlainTextEdit *diffViewer() const { return m_diffViewer; }
    QRadioButton *workingTreeButton() const { return m_workingTreeRadio; }

private:
    void renderSelectedFile(int row);
    void appendFileDiff(const FileChange &fc);

    WorkspaceSnapshot *m_snapshot = nullptr;
    DiffView m_view;
    QVBoxLayout *m_layout = nullptr;

    QRadioButton *m_sessionRadio = nullptr;
    QRadioButton *m_workingTreeRadio = nullptr;
    QPushButton *m_refreshButton = nullptr;
    QLabel *m_summaryLabel = nullptr;
    QLabel *m_notesLabel = nullptr;
    QListWidget *m_fileList = nullptr;
    QPlainTextEdit *m_diffViewer = nullptr;
};

} // namespace licode::desktop
