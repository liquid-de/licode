// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudesession.h"

#include <QDialog>

class QLabel;
class QVBoxLayout;

namespace licode::desktop {

// Dialog displaying live usage limits and session cost reported by Claude Code.
class UsageDialog : public QDialog
{
    Q_OBJECT
public:
    explicit UsageDialog(QWidget *parent = nullptr);

    void setLoading();
    void setReport(const ClaudeUsageReport &report);
    void setError(const QString &message);

private:
    void clearContent();

    QWidget *m_content = nullptr;
    QVBoxLayout *m_contentLayout = nullptr;
};

} // namespace licode::desktop
