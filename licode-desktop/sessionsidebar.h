// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QWidget>

class QListWidget;
class QPushButton;

namespace licode::desktop {

// Left translucent vibrancy sidebar matching the Codex macOS aesthetic:
// flat top actions (New chat, Open project), Projects and Chats sections,
// and a pinned Settings row at the bottom.
class SessionSidebar : public QWidget
{
    Q_OBJECT
public:
    explicit SessionSidebar(QWidget *parent = nullptr);

    void addSessionItem(int id, const QString &title, const QString &subtitle, bool isProject = true);
    void updateSessionItem(int id, const QString &title, const QString &subtitle);
    void removeSessionItem(int id);
    void selectSession(int id);
    int selectedSessionId() const;
    int count() const;

Q_SIGNALS:
    void sessionSelected(int id);
    void newChatRequested();
    void openProjectRequested();
    void settingsRequested();

private:
    QListWidget *m_projectsList = nullptr;
    QListWidget *m_chatsList = nullptr;
    QPushButton *m_newChatBtn = nullptr;
    QPushButton *m_openProjectBtn = nullptr;
    QPushButton *m_settingsBtn = nullptr;
    bool m_syncingSelection = false;
};

} // namespace licode::desktop
