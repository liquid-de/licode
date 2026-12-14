// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "composerwidget.h"

#include "claude/claudeversion.h"

#include <KLocalizedString>

#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStandardItemModel>
#include <QVBoxLayout>

namespace licode::desktop {

static QString modeDisplayName(PermissionMode mode)
{
    switch (mode) {
    case PermissionMode::Manual:
        return i18n("Manual");
    case PermissionMode::AcceptEdits:
        return i18n("Accept edits");
    case PermissionMode::Auto:
        return i18n("Auto");
    case PermissionMode::Plan:
        return i18n("Plan");
    case PermissionMode::Bypass:
        return i18n("Bypass");
    }
    return permissionModeName(mode);
}

ComposerWidget::ComposerWidget(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TranslucentBackground);

    auto *outer = new QHBoxLayout(this);
    outer->setContentsMargins(24, 8, 24, 16);
    outer->addStretch(1);

    auto *box = new QFrame(this);
    box->setObjectName(QStringLiteral("LicodeComposerBox"));
    box->setFrameShape(QFrame::StyledPanel);
    box->setMaximumWidth(780);
    box->setMinimumWidth(360);
    box->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    auto *vbox = new QVBoxLayout(box);
    vbox->setContentsMargins(14, 12, 14, 10);
    vbox->setSpacing(8);

    m_input = new QPlainTextEdit(box);
    m_input->setObjectName(QStringLiteral("LicodeComposerInput"));
    m_input->setPlaceholderText(i18n("Ask for follow-up changes…"));
    m_input->setMinimumHeight(52);
    m_input->setMaximumHeight(160);
    m_input->installEventFilter(this);
    vbox->addWidget(m_input);

    auto *bar = new QHBoxLayout;
    bar->setSpacing(6);

    m_modeCombo = new QComboBox(box);
    m_modeCombo->setObjectName(QStringLiteral("LicodePicker"));
    m_modeCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    bar->addWidget(m_modeCombo);

    m_modelCombo = new QComboBox(box);
    m_modelCombo->setObjectName(QStringLiteral("LicodePicker"));
    m_modelCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_modelCombo->setMinimumWidth(120);
    bar->addWidget(m_modelCombo);

    m_effortCombo = new QComboBox(box);
    m_effortCombo->setObjectName(QStringLiteral("LicodePicker"));
    m_effortCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    bar->addWidget(m_effortCombo);

    bar->addStretch(1);

    m_interruptButton = new QPushButton(QIcon::fromTheme(QStringLiteral("process-stop")), i18n("Stop"), box);
    m_interruptButton->setObjectName(QStringLiteral("LicodeDangerButton"));
    m_interruptButton->setVisible(false);
    connect(m_interruptButton, &QPushButton::clicked, this, &ComposerWidget::interruptRequested);
    bar->addWidget(m_interruptButton);

    m_sendButton = new QPushButton(i18n("Send"), box);
    m_sendButton->setObjectName(QStringLiteral("LicodePrimaryButton"));
    m_sendButton->setDefault(true);
    connect(m_sendButton, &QPushButton::clicked, this, &ComposerWidget::submit);
    bar->addWidget(m_sendButton);

    vbox->addLayout(bar);
    outer->addWidget(box, 10);
    outer->addStretch(1);

    connect(m_modelCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_updatingCombos || idx < 0)
            return;
        const QString value = m_modelCombo->itemData(idx).toString();
        if (!value.isEmpty())
            Q_EMIT modelSelected(value);
    });

    connect(m_modeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_updatingCombos || idx < 0)
            return;
        const QVariant v = m_modeCombo->itemData(idx);
        if (v.isValid())
            Q_EMIT modeSelected(static_cast<PermissionMode>(v.toInt()));
    });

    connect(m_effortCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (m_updatingCombos || idx < 0)
            return;
        const QVariant v = m_effortCombo->itemData(idx);
        if (!v.isValid() || v.toInt() < 0)
            Q_EMIT effortSelected(std::nullopt);
        else
            Q_EMIT effortSelected(static_cast<ReasoningEffort>(v.toInt()));
    });

    setCurrentMode(PermissionMode::Manual, false);
    setModels({}, false, {});
    setSupportedEfforts({}, std::nullopt);
    updateControlStates();
}

bool ComposerWidget::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_input && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
            && !(ke->modifiers() & (Qt::ShiftModifier | Qt::AltModifier | Qt::ControlModifier))) {
            if (m_state == ClaudeSession::State::Idle) {
                submit();
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ComposerWidget::submit()
{
    if (m_state != ClaudeSession::State::Idle)
        return;
    const QString text = m_input->toPlainText().trimmed();
    if (text.isEmpty())
        return;
    m_input->clear();
    Q_EMIT promptSubmitted(text);
}

void ComposerWidget::setSessionState(ClaudeSession::State state)
{
    m_state = state;
    updateControlStates();
}

void ComposerWidget::setModels(const QList<ClaudeModelInfo> &models, bool reported, const QString &currentModel)
{
    m_updatingCombos = true;
    m_modelsReported = reported && !models.isEmpty();
    m_modelCombo->clear();

    if (!m_modelsReported) {
        const QString label = currentModel.isEmpty() ? i18n("Model (unavailable)") : currentModel;
        m_modelCombo->addItem(label, QString());
        m_modelCombo->setToolTip(i18n("Model switching is unavailable because the runtime did not report a model list."));
    } else {
        int currentIdx = -1;
        for (int i = 0; i < models.size(); ++i) {
            const ClaudeModelInfo &m = models.at(i);
            const QString text = m.displayName.isEmpty() ? m.value : m.displayName;
            m_modelCombo->addItem(text, m.value);
            if (!m.description.isEmpty())
                m_modelCombo->setItemData(i, m.description, Qt::ToolTipRole);
            if (m.value == currentModel || m.resolvedModel == currentModel)
                currentIdx = i;
        }
        if (currentIdx >= 0)
            m_modelCombo->setCurrentIndex(currentIdx);
        m_modelCombo->setToolTip(i18n("Switch model between turns"));
    }
    m_updatingCombos = false;
    updateControlStates();
}

void ComposerWidget::setCurrentModel(const QString &model)
{
    if (model.isEmpty())
        return;
    m_updatingCombos = true;
    for (int i = 0; i < m_modelCombo->count(); ++i) {
        if (m_modelCombo->itemData(i).toString() == model || m_modelCombo->itemText(i) == model) {
            m_modelCombo->setCurrentIndex(i);
            m_updatingCombos = false;
            return;
        }
    }
    if (!m_modelsReported) {
        m_modelCombo->clear();
        m_modelCombo->addItem(model, QString());
    }
    m_updatingCombos = false;
}

void ComposerWidget::setCurrentMode(PermissionMode mode, bool allowBypass)
{
    m_updatingCombos = true;
    m_modeCombo->clear();

    const QList<PermissionMode> modes = {
        PermissionMode::Manual,
        PermissionMode::AcceptEdits,
        PermissionMode::Plan,
        PermissionMode::Auto,
        PermissionMode::Bypass,
    };

    auto *model = qobject_cast<QStandardItemModel *>(m_modeCombo->model());
    int selectIdx = 0;
    for (int i = 0; i < modes.size(); ++i) {
        const PermissionMode m = modes.at(i);
        const ClaudeModeSupport support = claudeInteractiveModeSupport(m);
        const bool enabled = support.supported && (m != PermissionMode::Bypass || allowBypass);
        m_modeCombo->addItem(modeDisplayName(m), static_cast<int>(m));
        if (model) {
            if (QStandardItem *item = model->item(i)) {
                item->setEnabled(enabled);
                if (!enabled) {
                    const QString reason = (m == PermissionMode::Bypass && !allowBypass)
                        ? i18n("Requires allowBypassPermissions in Settings")
                        : support.reason;
                    item->setToolTip(reason);
                }
            }
        }
        if (m == mode)
            selectIdx = i;
    }
    m_modeCombo->setCurrentIndex(selectIdx);
    m_modeCombo->setToolTip(i18n("Permission mode (changes take effect between turns)"));
    m_updatingCombos = false;
    updateControlStates();
}

void ComposerWidget::setSupportedEfforts(const QList<ReasoningEffort> &efforts, std::optional<ReasoningEffort> current)
{
    m_updatingCombos = true;
    m_effortsSupported = !efforts.isEmpty();
    m_effortCombo->clear();

    if (!m_effortsSupported) {
        m_effortCombo->addItem(i18n("Effort: default"), -1);
        m_effortCombo->setToolTip(i18n("The active model does not report configurable reasoning effort."));
    } else {
        m_effortCombo->addItem(i18n("Effort: default"), -1);
        int selectIdx = 0;
        for (int i = 0; i < efforts.size(); ++i) {
            const ReasoningEffort e = efforts.at(i);
            m_effortCombo->addItem(i18n("Effort: %1", reasoningEffortName(e)), static_cast<int>(e));
            if (current && *current == e)
                selectIdx = i + 1;
        }
        m_effortCombo->setCurrentIndex(selectIdx);
        m_effortCombo->setToolTip(i18n("Reasoning effort (changes take effect between turns)"));
    }
    m_updatingCombos = false;
    updateControlStates();
}

void ComposerWidget::updateControlStates()
{
    const bool idle = (m_state == ClaudeSession::State::Idle);
    const bool busy = (m_state == ClaudeSession::State::Busy || m_state == ClaudeSession::State::Interrupting);

    m_sendButton->setEnabled(idle);
    m_interruptButton->setVisible(busy);
    m_interruptButton->setText(m_state == ClaudeSession::State::Interrupting ? i18n("Stop runtime") : i18n("Interrupt"));

    m_modeCombo->setEnabled(idle);
    m_modelCombo->setEnabled(idle && m_modelsReported);
    m_effortCombo->setEnabled(idle && m_effortsSupported);
}

QString ComposerWidget::draftText() const
{
    return m_input->toPlainText();
}

void ComposerWidget::setDraftText(const QString &text)
{
    m_input->setPlainText(text);
}

void ComposerWidget::focusInput()
{
    m_input->setFocus();
}

} // namespace licode::desktop
