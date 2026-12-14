// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudesession.h"

#include <QFrame>

class QHBoxLayout;
class QLabel;
class QPlainTextEdit;

namespace licode::desktop {

// Inline approval card shown above the composer when Claude Code asks to run
// a tool, exit Plan mode, or ask a question. Reflects only the choices the
// runtime actually reported and Licode can honor.
class ApprovalCard : public QFrame
{
    Q_OBJECT
public:
    explicit ApprovalCard(QWidget *parent = nullptr);

    void setApproval(const ClaudeApproval &approval);
    void clearApproval();
    QString currentRequestId() const { return m_requestId; }

Q_SIGNALS:
    void answered(const QString &requestId, licode::ApprovalChoice choice, licode::PermissionMode mode);

private:
    QString m_requestId;
    QLabel *m_titleLabel = nullptr;
    QLabel *m_reasonLabel = nullptr;
    QPlainTextEdit *m_inputView = nullptr;
    QLabel *m_otherSuggestionsLabel = nullptr;
    QHBoxLayout *m_buttonsLayout = nullptr;
};

} // namespace licode::desktop
