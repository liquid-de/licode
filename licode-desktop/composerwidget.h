// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "claude/claudesession.h"
#include "effort.h"
#include "permissionmode.h"

#include <QWidget>

#include <optional>

class QComboBox;
class QPlainTextEdit;
class QPushButton;

namespace licode::desktop {

// Prompt input and session controls (model, permission mode, reasoning effort,
// send and interrupt). Draft text stays editable while a turn runs or while an
// approval card is open.
class ComposerWidget : public QWidget
{
    Q_OBJECT
public:
    explicit ComposerWidget(QWidget *parent = nullptr);

    void setSessionState(ClaudeSession::State state);
    void setModels(const QList<ClaudeModelInfo> &models, bool reported, const QString &currentModel);
    void setCurrentModel(const QString &model);
    void setCurrentMode(PermissionMode mode, bool allowBypass);
    void setSupportedEfforts(const QList<ReasoningEffort> &efforts, std::optional<ReasoningEffort> current);

    QString draftText() const;
    void setDraftText(const QString &text);
    void focusInput();

    QComboBox *modelPicker() const { return m_modelCombo; }
    QComboBox *modePicker() const { return m_modeCombo; }
    QComboBox *effortPicker() const { return m_effortCombo; }
    QPushButton *sendButton() const { return m_sendButton; }
    QPushButton *interruptButton() const { return m_interruptButton; }

Q_SIGNALS:
    void promptSubmitted(const QString &text);
    void interruptRequested();
    void modelSelected(const QString &modelValue);
    void modeSelected(licode::PermissionMode mode);
    void effortSelected(std::optional<licode::ReasoningEffort> effort);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void submit();
    void updateControlStates();

    QPlainTextEdit *m_input = nullptr;
    QComboBox *m_modelCombo = nullptr;
    QComboBox *m_modeCombo = nullptr;
    QComboBox *m_effortCombo = nullptr;
    QPushButton *m_sendButton = nullptr;
    QPushButton *m_interruptButton = nullptr;

    ClaudeSession::State m_state = ClaudeSession::State::NotStarted;
    bool m_modelsReported = false;
    bool m_effortsSupported = false;
    bool m_updatingCombos = false;
};

} // namespace licode::desktop
