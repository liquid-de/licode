// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "approvalcard.h"

#include <KLocalizedString>

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace licode::desktop {

static QString modeLabel(PermissionMode mode)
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

ApprovalCard::ApprovalCard(QWidget *parent)
    : QFrame(parent)
{
    setFrameShape(QFrame::StyledPanel);
    setObjectName(QStringLiteral("licodeApprovalCard"));

    auto *vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(12, 10, 12, 10);
    vbox->setSpacing(6);

    m_titleLabel = new QLabel(this);
    QFont f = m_titleLabel->font();
    f.setBold(true);
    m_titleLabel->setFont(f);
    m_titleLabel->setWordWrap(true);
    vbox->addWidget(m_titleLabel);

    m_reasonLabel = new QLabel(this);
    m_reasonLabel->setWordWrap(true);
    m_reasonLabel->setTextFormat(Qt::PlainText);
    vbox->addWidget(m_reasonLabel);

    m_inputView = new QPlainTextEdit(this);
    m_inputView->setObjectName(QStringLiteral("LicodeMonoView"));
    m_inputView->setReadOnly(true);
    m_inputView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_inputView->setMaximumHeight(140);
    vbox->addWidget(m_inputView);

    m_otherSuggestionsLabel = new QLabel(this);
    m_otherSuggestionsLabel->setWordWrap(true);
    m_otherSuggestionsLabel->setForegroundRole(QPalette::PlaceholderText);
    m_otherSuggestionsLabel->setTextFormat(Qt::PlainText);
    vbox->addWidget(m_otherSuggestionsLabel);

    m_buttonsLayout = new QHBoxLayout;
    m_buttonsLayout->setSpacing(8);
    vbox->addLayout(m_buttonsLayout);

    setVisible(false);
}

void ApprovalCard::clearApproval()
{
    m_requestId.clear();
    while (QLayoutItem *item = m_buttonsLayout->takeAt(0)) {
        if (item->widget())
            item->widget()->deleteLater();
        delete item;
    }
    setVisible(false);
}

void ApprovalCard::setApproval(const ClaudeApproval &approval)
{
    clearApproval();
    m_requestId = approval.requestId;

    const bool isPlan = approval.tool == QLatin1String("ExitPlanMode");
    const bool isQuestion = approval.tool == QLatin1String("AskUserQuestion");

    if (isPlan)
        m_titleLabel->setText(i18n("Plan ready for approval"));
    else if (isQuestion)
        m_titleLabel->setText(i18n("Question from Claude (not yet supported)"));
    else
        m_titleLabel->setText(i18n("Approval requested: %1", approval.tool));

    QStringList reasonParts;
    if (!approval.description.isEmpty())
        reasonParts << approval.description;
    if (!approval.decisionReason.isEmpty())
        reasonParts << approval.decisionReason;
    if (isQuestion)
        reasonParts << i18n("Interactive answers to AskUserQuestion are not verified yet; Licode can only decline.");
    m_reasonLabel->setText(reasonParts.join(QStringLiteral("\n")));
    m_reasonLabel->setVisible(!reasonParts.isEmpty());

    if (!approval.input.isEmpty()) {
        QString formatted;
        if (approval.tool == QLatin1String("Bash") && approval.input.contains(QStringLiteral("command"))) {
            formatted = approval.input.value(QStringLiteral("command")).toString();
        } else {
            formatted = QString::fromUtf8(QJsonDocument(approval.input).toJson(QJsonDocument::Indented)).trimmed();
        }
        m_inputView->setPlainText(formatted);
        m_inputView->setVisible(true);
    } else {
        m_inputView->setVisible(false);
    }

    if (!approval.otherSuggestions.isEmpty()) {
        m_otherSuggestionsLabel->setText(
            i18n("Not offered (Licode does not modify Claude Code settings files): %1",
                 approval.otherSuggestions.join(QStringLiteral("; "))));
        m_otherSuggestionsLabel->setVisible(true);
    } else {
        m_otherSuggestionsLabel->setVisible(false);
    }

    const QString reqId = approval.requestId;
    if (isPlan) {
        auto *approveManual = new QPushButton(i18n("Approve & continue in Manual"), this);
        approveManual->setObjectName(QStringLiteral("LicodePrimaryButton"));
        auto *approveAccept = new QPushButton(i18n("Approve & continue in Accept edits"), this);
        approveAccept->setObjectName(QStringLiteral("LicodeSecondaryButton"));
        auto *denyBtn = new QPushButton(i18n("Keep planning"), this);
        denyBtn->setObjectName(QStringLiteral("LicodeSecondaryButton"));
        connect(approveManual, &QPushButton::clicked, this, [this, reqId]() {
            Q_EMIT answered(reqId, ApprovalChoice::AllowAndSwitchMode, PermissionMode::Manual);
        });
        connect(approveAccept, &QPushButton::clicked, this, [this, reqId]() {
            Q_EMIT answered(reqId, ApprovalChoice::AllowAndSwitchMode, PermissionMode::AcceptEdits);
        });
        connect(denyBtn, &QPushButton::clicked, this, [this, reqId]() {
            Q_EMIT answered(reqId, ApprovalChoice::Deny, PermissionMode::Plan);
        });
        m_buttonsLayout->addWidget(approveManual);
        m_buttonsLayout->addWidget(approveAccept);
        m_buttonsLayout->addWidget(denyBtn);
    } else if (isQuestion) {
        auto *declineBtn = new QPushButton(i18n("Decline"), this);
        declineBtn->setObjectName(QStringLiteral("LicodeSecondaryButton"));
        connect(declineBtn, &QPushButton::clicked, this, [this, reqId]() {
            Q_EMIT answered(reqId, ApprovalChoice::Deny, PermissionMode::Manual);
        });
        m_buttonsLayout->addWidget(declineBtn);
    } else {
        auto *allowBtn = new QPushButton(i18n("Allow"), this);
        allowBtn->setObjectName(QStringLiteral("LicodePillAllowButton"));
        allowBtn->setDefault(true);
        connect(allowBtn, &QPushButton::clicked, this, [this, reqId]() {
            Q_EMIT answered(reqId, ApprovalChoice::Allow, PermissionMode::Manual);
        });
        m_buttonsLayout->addWidget(allowBtn);

        for (PermissionMode suggested : approval.modeSuggestions) {
            auto *switchBtn = new QPushButton(i18n("Allow && switch to %1", modeLabel(suggested)), this);
            switchBtn->setObjectName(QStringLiteral("LicodeSecondaryButton"));
            connect(switchBtn, &QPushButton::clicked, this, [this, reqId, suggested]() {
                Q_EMIT answered(reqId, ApprovalChoice::AllowAndSwitchMode, suggested);
            });
            m_buttonsLayout->addWidget(switchBtn);
        }

        auto *denyBtn = new QPushButton(i18n("Deny"), this);
        denyBtn->setObjectName(QStringLiteral("LicodeDangerButton"));
        connect(denyBtn, &QPushButton::clicked, this, [this, reqId]() {
            Q_EMIT answered(reqId, ApprovalChoice::Deny, PermissionMode::Manual);
        });
        m_buttonsLayout->addWidget(denyBtn);
    }
    m_buttonsLayout->addStretch(1);
    setVisible(true);
}

} // namespace licode::desktop
