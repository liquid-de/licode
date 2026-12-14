// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "events.h"

#include <QList>
#include <QWidget>

class QCheckBox;
class QListWidget;
class QPlainTextEdit;

namespace licode::desktop {

// Sanitized in-memory Developer mode event inspector. Shows all canonical
// events (including Raw unknown runtime events) for the active session and
// never writes anything to disk.
class DeveloperPanel : public QWidget
{
    Q_OBJECT
public:
    explicit DeveloperPanel(QWidget *parent = nullptr);

    void setEvents(const QList<Event> &events);
    void appendEvent(const Event &event);
    void clearEvents();

    int visibleEventCount() const;
    QCheckBox *rawOnlyCheckBox() const { return m_rawOnlyCheck; }

private:
    void rebuildList();
    bool matchesFilter(const Event &event) const;

    QList<Event> m_events;
    QCheckBox *m_rawOnlyCheck = nullptr;
    QListWidget *m_list = nullptr;
    QPlainTextEdit *m_detail = nullptr;
};

} // namespace licode::desktop
