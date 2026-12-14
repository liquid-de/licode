// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QWidget>

// Central widget: paints the rounded window background, leaving the sidebar
// panel's area clear so the compositor's blur shows through (vibrancy).
class RootFrame : public QWidget
{
    Q_OBJECT
public:
    explicit RootFrame(QWidget *parent = nullptr);
    void setHole(const QRect &rect, qreal radius);

Q_SIGNALS:
    void resized();

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;

private:
    QRect m_hole;
    qreal m_holeRadius = 0;
};

// Floating rounded translucent sidebar panel with drag-to-move header.
class SidebarPanel : public QWidget
{
    Q_OBJECT
public:
    explicit SidebarPanel(QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
};

// Thin drag handle that resizes the sidebar.
class SidebarHandle : public QWidget
{
    Q_OBJECT
public:
    explicit SidebarHandle(QWidget *parent = nullptr);

Q_SIGNALS:
    void dragged(int globalX);
    void released();

protected:
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
};
