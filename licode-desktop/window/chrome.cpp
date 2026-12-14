// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "chrome.h"
#include "theme/theme.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWindow>

static qreal windowRadiusFor(const QWidget *w)
{
    const QWidget *win = w->window();
    return (win->isMaximized() || win->isFullScreen()) ? 0 : Theme::windowRadius;
}

static QPainterPath windowPath(const QWidget *w)
{
    const QWidget *win = w->window();
    const QPoint off = w->mapTo(win, QPoint(0, 0));
    QPainterPath path;
    const qreal r = windowRadiusFor(w);
    path.addRoundedRect(QRectF(-off.x(), -off.y(), win->width(), win->height()), r, r);
    return path;
}

RootFrame::RootFrame(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setMouseTracking(true);
    connect(Theme::self(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

void RootFrame::setHole(const QRect &rect, qreal radius)
{
    m_hole = rect;
    m_holeRadius = radius;
    update();
}

void RootFrame::resizeEvent(QResizeEvent *)
{
    Q_EMIT resized();
}

void RootFrame::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath path = windowPath(this);
    if (!m_hole.isNull() && Theme::self()->translucentSidebar()) {
        QPainterPath hole;
        hole.addRoundedRect(QRectF(m_hole), m_holeRadius, m_holeRadius);
        path = path.subtracted(hole);
    }
    p.fillPath(path, Theme::self()->windowBg());
}

SidebarPanel::SidebarPanel(QWidget *parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_TranslucentBackground);
    setMouseTracking(true);
    connect(Theme::self(), &Theme::changed, this, qOverload<>(&QWidget::update));
}

void SidebarPanel::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const Theme *t = Theme::self();
    QPainterPath side;
    side.addRect(QRectF(rect()));
    const QPainterPath shape = windowPath(this).intersected(side);
    p.fillPath(shape, t->sidebarBg());
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(t->sidebarBorder());
    p.drawLine(width() - 1, 0, width() - 1, height());
}

void SidebarPanel::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton && e->position().y() < Theme::toolbarHeight) {
        if (QWindow *w = window()->windowHandle())
            w->startSystemMove();
    }
}

void SidebarPanel::mouseDoubleClickEvent(QMouseEvent *e)
{
    if (e->position().y() < Theme::toolbarHeight)
        window()->isMaximized() ? window()->showNormal() : window()->showMaximized();
}

SidebarHandle::SidebarHandle(QWidget *parent)
    : QWidget(parent)
{
    setCursor(Qt::SizeHorCursor);
    setAttribute(Qt::WA_TranslucentBackground);
}

void SidebarHandle::mousePressEvent(QMouseEvent *e)
{
    e->accept();
}

void SidebarHandle::mouseMoveEvent(QMouseEvent *e)
{
    if (e->buttons() & Qt::LeftButton)
        Q_EMIT dragged(int(e->globalPosition().x()));
}

void SidebarHandle::mouseReleaseEvent(QMouseEvent *)
{
    Q_EMIT released();
}
