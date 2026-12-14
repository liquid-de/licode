// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "sessionsidebar.h"

#include "theme/icons.h"
#include "theme/theme.h"

#include <KLocalizedString>

#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace licode::desktop {

static QPushButton *makeNavRow(const QString &iconName, const QString &label, QWidget *parent)
{
    auto *btn = new QPushButton(label, parent);
    btn->setObjectName(QStringLiteral("LicodeNavButton"));
    btn->setCursor(Qt::PointingHandCursor);
    btn->setFlat(true);
    auto updateIcon = [btn, iconName]() {
        btn->setIcon(QIcon(Icons::tinted(iconName, Theme::self()->text(), 16, btn->devicePixelRatioF())));
        btn->setIconSize(QSize(16, 16));
    };
    QObject::connect(Theme::self(), &Theme::changed, btn, updateIcon);
    updateIcon();
    return btn;
}

static QListWidget *makeSectionList(QWidget *parent)
{
    auto *list = new QListWidget(parent);
    list->setObjectName(QStringLiteral("LicodeSessionList"));
    list->setFrameShape(QFrame::NoFrame);
    list->setAlternatingRowColors(false);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    return list;
}

SessionSidebar::SessionSidebar(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TranslucentBackground);

    auto *vbox = new QVBoxLayout(this);
    vbox->setContentsMargins(0, 0, 4, 0);
    vbox->setSpacing(2);

    m_newChatBtn = makeNavRow(QStringLiteral("document-edit"), i18n("New chat"), this);
    m_newChatBtn->setToolTip(i18n("Start a new chat without selecting a folder (Ctrl+N)"));
    connect(m_newChatBtn, &QPushButton::clicked, this, &SessionSidebar::newChatRequested);
    vbox->addWidget(m_newChatBtn);

    m_openProjectBtn = makeNavRow(QStringLiteral("folder-open"), i18n("Open project"), this);
    m_openProjectBtn->setToolTip(i18n("Open a project folder (Ctrl+O)"));
    connect(m_openProjectBtn, &QPushButton::clicked, this, &SessionSidebar::openProjectRequested);
    vbox->addWidget(m_openProjectBtn);

    auto *projectsHdr = new QLabel(i18n("Projects"), this);
    projectsHdr->setObjectName(QStringLiteral("LicodeSidebarSection"));
    vbox->addWidget(projectsHdr);

    m_projectsList = makeSectionList(this);
    vbox->addWidget(m_projectsList, 1);

    auto *chatsHdr = new QLabel(i18n("Chats"), this);
    chatsHdr->setObjectName(QStringLiteral("LicodeSidebarSection"));
    vbox->addWidget(chatsHdr);

    m_chatsList = makeSectionList(this);
    vbox->addWidget(m_chatsList, 1);

    auto wireList = [this](QListWidget *list, QListWidget *other) {
        connect(list, &QListWidget::currentItemChanged, this, [this, other](QListWidgetItem *current, QListWidgetItem *) {
            if (m_syncingSelection || !current)
                return;
            m_syncingSelection = true;
            other->clearSelection();
            other->setCurrentRow(-1);
            m_syncingSelection = false;
            Q_EMIT sessionSelected(current->data(Qt::UserRole).toInt());
        });
    };
    wireList(m_projectsList, m_chatsList);
    wireList(m_chatsList, m_projectsList);

    m_settingsBtn = makeNavRow(QStringLiteral("configure"), i18n("Settings"), this);
    m_settingsBtn->setToolTip(i18n("Configure Licode and providers (Ctrl+,)"));
    connect(m_settingsBtn, &QPushButton::clicked, this, &SessionSidebar::settingsRequested);
    vbox->addWidget(m_settingsBtn);
}

void SessionSidebar::addSessionItem(int id, const QString &title, const QString &subtitle, bool isProject)
{
    QListWidget *target = isProject ? m_projectsList : m_chatsList;
    QListWidget *other = isProject ? m_chatsList : m_projectsList;

    auto *item = new QListWidgetItem(target);
    item->setData(Qt::UserRole, id);
    item->setText(title);
    item->setToolTip(subtitle.isEmpty() ? title : QStringLiteral("%1 — %2").arg(title, subtitle));

    m_syncingSelection = true;
    other->clearSelection();
    other->setCurrentRow(-1);
    target->setCurrentItem(item);
    m_syncingSelection = false;
}

void SessionSidebar::updateSessionItem(int id, const QString &title, const QString &subtitle)
{
    for (QListWidget *list : {m_projectsList, m_chatsList}) {
        for (int i = 0; i < list->count(); ++i) {
            QListWidgetItem *item = list->item(i);
            if (item->data(Qt::UserRole).toInt() == id) {
                item->setText(title);
                item->setToolTip(subtitle.isEmpty() ? title : QStringLiteral("%1 — %2").arg(title, subtitle));
                return;
            }
        }
    }
}

void SessionSidebar::removeSessionItem(int id)
{
    for (QListWidget *list : {m_projectsList, m_chatsList}) {
        for (int i = 0; i < list->count(); ++i) {
            if (list->item(i)->data(Qt::UserRole).toInt() == id) {
                delete list->takeItem(i);
                return;
            }
        }
    }
}

void SessionSidebar::selectSession(int id)
{
    for (QListWidget *list : {m_projectsList, m_chatsList}) {
        for (int i = 0; i < list->count(); ++i) {
            if (list->item(i)->data(Qt::UserRole).toInt() == id) {
                m_syncingSelection = true;
                (list == m_projectsList ? m_chatsList : m_projectsList)->clearSelection();
                list->setCurrentRow(i);
                m_syncingSelection = false;
                return;
            }
        }
    }
}

int SessionSidebar::selectedSessionId() const
{
    if (QListWidgetItem *item = m_projectsList->currentItem())
        return item->data(Qt::UserRole).toInt();
    if (QListWidgetItem *item = m_chatsList->currentItem())
        return item->data(Qt::UserRole).toInt();
    return -1;
}

int SessionSidebar::count() const
{
    return m_projectsList->count() + m_chatsList->count();
}

} // namespace licode::desktop
