// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "usagedialog.h"

#include <KLocalizedString>

#include <QDateTime>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QVBoxLayout>

#include <cmath>

namespace licode::desktop {

static QString limitLabel(const QString &kind)
{
    if (kind == QLatin1String("session"))
        return i18n("Current session");
    if (kind == QLatin1String("weekly_all"))
        return i18n("Weekly (all models)");
    if (kind == QLatin1String("weekly_sonnet"))
        return i18n("Weekly (Sonnet)");
    if (kind == QLatin1String("weekly_opus"))
        return i18n("Weekly (Opus)");
    return kind;
}

UsageDialog::UsageDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(i18n("Claude Code Usage"));
    setMinimumSize(420, 260);

    auto *vbox = new QVBoxLayout(this);
    m_content = new QWidget(this);
    m_contentLayout = new QVBoxLayout(m_content);
    m_contentLayout->setContentsMargins(0, 0, 0, 0);
    m_contentLayout->setSpacing(10);
    vbox->addWidget(m_content, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    vbox->addWidget(buttons);

    setLoading();
}

void UsageDialog::clearContent()
{
    while (QLayoutItem *item = m_contentLayout->takeAt(0)) {
        if (item->widget())
            item->widget()->deleteLater();
        if (item->layout())
            item->layout()->deleteLater();
        delete item;
    }
}

void UsageDialog::setLoading()
{
    clearContent();
    auto *label = new QLabel(i18n("Fetching live usage limits from Claude Code…"), m_content);
    label->setWordWrap(true);
    m_contentLayout->addWidget(label);
    m_contentLayout->addStretch(1);
}

void UsageDialog::setError(const QString &message)
{
    clearContent();
    auto *label = new QLabel(i18n("Could not fetch usage: %1", message), m_content);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    m_contentLayout->addWidget(label);
    m_contentLayout->addStretch(1);
}

void UsageDialog::setReport(const ClaudeUsageReport &report)
{
    clearContent();

    if (!report.subscriptionType.isEmpty()) {
        auto *sub = new QLabel(i18n("Plan: %1", report.subscriptionType), m_content);
        QFont f = sub->font();
        f.setBold(true);
        sub->setFont(f);
        m_contentLayout->addWidget(sub);
    }

    if (!report.rateLimitsAvailable) {
        auto *unavail = new QLabel(
            report.rateLimitsUnavailableReason.isEmpty()
                ? i18n("Rate limits are not reported for this account.")
                : report.rateLimitsUnavailableReason,
            m_content);
        unavail->setWordWrap(true);
        m_contentLayout->addWidget(unavail);
    } else {
        for (const ClaudeUsageLimit &lim : report.limits) {
            auto *row = new QVBoxLayout;
            row->setSpacing(2);

            QString title = limitLabel(lim.kind);
            if (!lim.resetsAt.isEmpty()) {
                const QDateTime dt = QDateTime::fromString(lim.resetsAt, Qt::ISODate);
                if (dt.isValid())
                    title += i18n(" — resets %1", dt.toLocalTime().toString(QStringLiteral("ddd hh:mm")));
            }
            auto *lbl = new QLabel(title, m_content);
            row->addWidget(lbl);

            auto *bar = new QProgressBar(m_content);
            bar->setRange(0, 100);
            bar->setValue(qBound(0, int(std::lround(lim.usedPercent)), 100));
            bar->setFormat(i18n("%1% used", QString::number(lim.usedPercent, 'f', lim.hasPrecise ? 1 : 0)));
            row->addWidget(bar);

            m_contentLayout->addLayout(row);
        }
    }

    if (report.hasSessionCost) {
        auto *cost = new QLabel(
            i18n("Session cost: $%1 (estimated by Claude Code)", QString::number(report.sessionCostUsd, 'f', 4)),
            m_content);
        cost->setForegroundRole(QPalette::PlaceholderText);
        m_contentLayout->addWidget(cost);
    }

    m_contentLayout->addStretch(1);
}

} // namespace licode::desktop
