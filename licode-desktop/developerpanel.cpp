// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "developerpanel.h"

#include <KLocalizedString>

#include <QCheckBox>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QVBoxLayout>

namespace licode::desktop {

DeveloperPanel::DeveloperPanel(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("LicodeDeveloperPanel"));
    setMinimumHeight(160);

    auto *vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(8, 6, 8, 8);
    vbox->setSpacing(6);

    auto *bar = new QHBoxLayout;
    auto *title = new QLabel(i18n("Developer Mode — Sanitized Events (in-memory only)"), this);
    QFont f = title->font();
    f.setBold(true);
    title->setFont(f);
    bar->addWidget(title);

    bar->addStretch(1);

    m_rawOnlyCheck = new QCheckBox(i18n("Raw / unknown events only"), this);
    connect(m_rawOnlyCheck, &QCheckBox::toggled, this, &DeveloperPanel::rebuildList);
    bar->addWidget(m_rawOnlyCheck);

    vbox->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Horizontal, this);

    m_list = new QListWidget(splitter);
    m_list->setObjectName(QStringLiteral("LicodeList"));
    connect(m_list, &QListWidget::currentRowChanged, this, [this](int row) {
        m_detail->clear();
        if (row < 0)
            return;
        QListWidgetItem *item = m_list->item(row);
        if (!item)
            return;
        const int idx = item->data(Qt::UserRole).toInt();
        if (idx >= 0 && idx < m_events.size()) {
            const QJsonObject json = m_events.at(idx).toJson();
            m_detail->setPlainText(QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Indented)));
        }
    });

    m_detail = new QPlainTextEdit(splitter);
    m_detail->setObjectName(QStringLiteral("LicodeMonoView"));
    m_detail->setReadOnly(true);
    m_detail->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));

    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    vbox->addWidget(splitter, 1);
}

void DeveloperPanel::setEvents(const QList<Event> &events)
{
    m_events = events;
    rebuildList();
}

void DeveloperPanel::appendEvent(const Event &event)
{
    const int idx = m_events.size();
    m_events.append(event);
    if (matchesFilter(event)) {
        auto *item = new QListWidgetItem(QStringLiteral("#%1  %2").arg(event.seq).arg(eventTypeName(event.type)), m_list);
        item->setData(Qt::UserRole, idx);
    }
}

void DeveloperPanel::clearEvents()
{
    m_events.clear();
    m_list->clear();
    m_detail->clear();
}

int DeveloperPanel::visibleEventCount() const
{
    return m_list->count();
}

bool DeveloperPanel::matchesFilter(const Event &event) const
{
    if (m_rawOnlyCheck->isChecked())
        return event.type == EventType::Raw;
    return true;
}

void DeveloperPanel::rebuildList()
{
    m_list->clear();
    m_detail->clear();
    for (int i = 0; i < m_events.size(); ++i) {
        const Event &e = m_events.at(i);
        if (!matchesFilter(e))
            continue;
        auto *item = new QListWidgetItem(QStringLiteral("#%1  %2").arg(e.seq).arg(eventTypeName(e.type)), m_list);
        item->setData(Qt::UserRole, i);
    }
}

} // namespace licode::desktop
