#pragma once

#include <QAbstractButton>
#include <QPointer>
#include <QWidget>

class QAction;
class QHBoxLayout;
class QLabel;
class QMenu;
class GlassLayer;

// Icon-only button used inside toolbar pills. Mirrors a QAction (enabled/checked/
// tooltip) or pops up a menu.
class PillButton : public QAbstractButton
{
    Q_OBJECT
public:
    explicit PillButton(QWidget *parent = nullptr);
    void setAction(QAction *action);
    void setPopupMenu(QMenu *menu);
    void setIconName(const QString &name);
    void setSegmented(bool on) { m_segmented = on; }
    void setShowArrow(bool on) { m_arrow = on; }
    // Draws a thin macOS chevron (Qt::LeftArrow / Qt::RightArrow) instead of an icon.
    void setChevron(Qt::ArrowType arrow) { m_chevron = arrow; update(); }
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *) override;
    void enterEvent(QEnterEvent *) override;
    void leaveEvent(QEvent *) override;

private:
    void syncFromAction();
    QPointer<QAction> m_action;
    QPointer<QMenu> m_menu;
    QString m_iconName;
    bool m_hover = false;
    bool m_segmented = false;
    bool m_arrow = false;
    Qt::ArrowType m_chevron = Qt::NoArrow;
};

// Glass toolbar overlaid on the top of the content pane, so pages scroll under it:
// [back | forward] pill, then the page title (macOS System Settings). Pills are 34 px tall,
// centred on the traffic lights' line; buttons in one pill are split by thin dividers.
class ToolbarArea : public QWidget
{
    Q_OBJECT
public:
    explicit ToolbarArea(QWidget *parent = nullptr);

    QWidget *addPill(const QList<PillButton *> &buttons);
    void setTitle(const QString &title);
    QString title() const;
    void setLeadingSpace(int px);
    void setBackdropSource(QWidget *source);
    void refreshBackdrop();
    QHBoxLayout *trailingLayout() const { return m_trailing; }

protected:
    void mousePressEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void paintEvent(QPaintEvent *) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updateShapes();
    void updateBackgroundMode();
    QList<QRect> pillRects() const;

    GlassLayer *m_glass = nullptr;
    bool m_useGlass = true;
    QWidget *m_row = nullptr;
    QHBoxLayout *m_rowLayout = nullptr;
    QHBoxLayout *m_pillSlot = nullptr;
    QHBoxLayout *m_trailing = nullptr;
    QWidget *m_leading = nullptr;
    QLabel *m_title = nullptr;
    QList<QWidget *> m_pills;
};
