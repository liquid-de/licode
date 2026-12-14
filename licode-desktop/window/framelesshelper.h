#pragma once

#include <QObject>
#include <QPointer>
#include <QRegion>

class QWidget;
class KWindowShadow;

// Client-side window chrome for a frameless top-level: edge resizing through
// QWindow::startSystemResize, a compositor-drawn drop shadow (KWindowShadow) and
// blur-behind for translucent regions (KWindowEffects).
class FramelessHelper : public QObject
{
    Q_OBJECT
public:
    explicit FramelessHelper(QWidget *window);

    void setBlurRegion(const QRegion &region);
    void updateShadow();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    Qt::Edges edgesAt(const QPoint &windowPos) const;
    void setEdgeCursor(Qt::Edges edges);
    void ensureShadow();

    QWidget *m_window;
    KWindowShadow *m_shadow = nullptr;
    Qt::Edges m_cursorEdges;
    bool m_overrideCursor = false;
    QRegion m_blurRegion;
    static constexpr int border = 6;
};
