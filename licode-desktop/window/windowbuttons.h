#pragma once

#include <QHash>
#include <QSvgRenderer>
#include <QWidget>

class QMainWindow;

// Traffic-light buttons rendered from the active Aurorae SVG decoration theme
// (kwinrc [org.kde.kdecoration2] theme=__aurorae__svg__<Name>), or LDE's LiquidGlass
// Aurorae theme when the decoration isn't an Aurorae one, so they match the other windows'
// title bars. In light mode the "<Name>-light" sibling is preferred when it exists. Without
// any, glossy discs are painted in the same colours. Order follows ButtonsOnLeft.
// Size and placement are the app's own (same as Scouter), from macOS Tahoe: 14 px discs
// 23 px apart, the first centred in the toolbar 26 px from the window's left and top edges
// (Theme::trafficLight*), scaled by the decoration's "Button size" setting. The disc's place
// inside a theme cell is measured from its SVG, so it keeps that size whatever the theme draws.
class WindowButtons : public QWidget
{
    Q_OBJECT
public:
    explicit WindowButtons(QMainWindow *window, QWidget *parent = nullptr);

    QSize sizeHint() const override;
    void reloadTheme();
    // Moves the widget so the first disc's centre is at `centre` (parent coordinates).
    void placeFirstCentre(const QPoint &centre);

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void leaveEvent(QEvent *) override;
    void enterEvent(QEnterEvent *) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class Kind { Close, Minimize, Maximize };
    struct Button {
        Kind kind;
        QRectF disc; // the visible disc, widget coordinates
    };

    QString themeDir() const;
    void layoutButtons();
    int buttonAt(const QPoint &pos) const;
    QString svgName(Kind kind) const;
    void trigger(Kind kind);
    QRectF cellFor(const QRectF &disc) const;
    int margin() const;
    void paintDisc(QPainter &p, const QRectF &box, Kind kind, bool active, bool pressed) const;
    void paintGlyph(QPainter &p, const QRectF &cell, Kind kind) const;

    QMainWindow *m_window;
    QList<Button> m_buttons;
    QHash<QString, QSvgRenderer *> m_renderers;
    int m_pressed = -1;
    bool m_groupHover = false;
    QRectF m_discInCell{0, 0, 1, 1}; // the disc's box inside a theme cell, as fractions of the cell
    qreal m_diameter = 14;
    qreal m_pitch = 23;
};
