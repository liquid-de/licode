#include "windowbuttons.h"
#include "theme/theme.h"

#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QImage>
#include <QtMath>
#include <QStandardPaths>

#include <KConfigGroup>
#include <KSharedConfig>

namespace
{
// Where the opaque disc sits in a theme cell, as fractions of the cell: renders the
// element and takes the box of the pixels at least half opaque, which leaves out the
// faint glow around the disc. (Same as Scouter.)
QRectF measureDisc(QSvgRenderer *renderer, const QString &element)
{
    constexpr int N = 128;
    QImage img(N, N, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        renderer->render(&p, element, QRectF(0, 0, N, N));
    }
    int left = N, top = N, right = -1, bottom = -1;
    for (int y = 0; y < N; ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        for (int x = 0; x < N; ++x) {
            if (qAlpha(line[x]) >= 128) {
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
    }
    if (right < 0 || right - left < N / 4 || bottom - top < N / 4) {
        return {0, 0, 1, 1}; // nothing disc-like: treat the whole cell as the disc
    }
    return QRectF(qreal(left) / N, qreal(top) / N, qreal(right - left + 1) / N, qreal(bottom - top + 1) / N);
}
} // namespace

WindowButtons::WindowButtons(QMainWindow *window, QWidget *parent)
    : QWidget(parent)
    , m_window(window)
{
    setMouseTracking(true);
    setAttribute(Qt::WA_TranslucentBackground);
    window->installEventFilter(this);
    connect(Theme::self(), &Theme::changed, this, &WindowButtons::reloadTheme);
    reloadTheme();
}

QString WindowButtons::themeDir() const
{
    const KConfig kwinrc(QStringLiteral("kwinrc"));
    const KConfigGroup deco(&kwinrc, QStringLiteral("org.kde.kdecoration2"));
    QString theme = deco.readEntry("theme", QString());
    theme.remove(QStringLiteral("__aurorae__svg__"));

    auto locate = [](const QString &name) -> QString {
        if (name.isEmpty()) {
            return {};
        }
        return QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                      QStringLiteral("aurorae/themes/") + name,
                                      QStandardPaths::LocateDirectory);
    };

    const bool dark = Theme::self()->isDark();
    QStringList candidates;
    if (!theme.isEmpty()) {
        QString base = theme;
        // Normalise "X-light"/"X-dark" to a base and pick the variant for the mode.
        for (const QString &suffix : {QStringLiteral("-light"), QStringLiteral("-Light"), QStringLiteral("-dark"), QStringLiteral("-Dark")}) {
            if (base.endsWith(suffix)) {
                base.chop(suffix.size());
                break;
            }
        }
        if (dark) {
            candidates << base + QStringLiteral("-dark") << base + QStringLiteral("-Dark") << theme << base;
        } else {
            candidates << base + QStringLiteral("-light") << base + QStringLiteral("-Light") << theme << base;
        }
    }
    // Breeze or another non-Aurorae decoration: LDE's own title-bar buttons, if installed.
    candidates << (dark ? QStringLiteral("LiquidGlass-Dark") : QStringLiteral("LiquidGlass-Light"));
    for (const QString &c : std::as_const(candidates)) {
        const QString dir = locate(c);
        if (!dir.isEmpty() && QFileInfo::exists(dir + QStringLiteral("/close.svg"))) {
            return dir;
        }
    }
    return {};
}

void WindowButtons::reloadTheme()
{
    qDeleteAll(m_renderers);
    m_renderers.clear();

    const QString dir = themeDir();
    if (!dir.isEmpty()) {
        for (const QString &name : {QStringLiteral("close"), QStringLiteral("minimize"), QStringLiteral("maximize"), QStringLiteral("restore")}) {
            const QString path = dir + QLatin1Char('/') + name + QStringLiteral(".svg");
            if (QFileInfo::exists(path)) {
                auto *r = new QSvgRenderer(path, this);
                if (r->isValid()) {
                    m_renderers.insert(name, r);
                } else {
                    delete r;
                }
            }
        }
    }

    // Button order from kwinrc ButtonsOnLeft (X close, I minimize, A maximize).
    const KConfig kwinrc(QStringLiteral("kwinrc"));
    const KConfigGroup deco(&kwinrc, QStringLiteral("org.kde.kdecoration2"));

    // Where the disc sits in a theme cell, so it can be drawn at the toolbar's own size
    // whatever size the theme draws it at. The painted discs: 15.2 of 16 units, centred.
    m_discInCell = QRectF(0.4 / 16, 0.4 / 16, 15.2 / 16, 15.2 / 16);
    for (const QString &name : {QStringLiteral("close"), QStringLiteral("minimize"), QStringLiteral("maximize")}) {
        if (QSvgRenderer *r = m_renderers.value(name); r && r->elementExists(QStringLiteral("active-center"))) {
            m_discInCell = measureDisc(r, QStringLiteral("active-center"));
            break;
        }
    }

    // macOS Tahoe's toolbar metrics (same as Scouter), scaled by the "Button size"
    // decoration setting like KWin's own title bar buttons.
    static const QHash<QString, qreal> factors = {
        {QStringLiteral("Tiny"), 0.8}, {QStringLiteral("Small"), 0.9}, {QStringLiteral("Normal"), 1.0},
        {QStringLiteral("Large"), 1.2}, {QStringLiteral("VeryLarge"), 1.4}, {QStringLiteral("Huge"), 1.6},
        {QStringLiteral("VeryHuge"), 1.8}, {QStringLiteral("Oversized"), 2.0}};
    const qreal factor = factors.value(deco.readEntry("ButtonSize", QStringLiteral("Normal")), 1.0);
    m_diameter = Theme::trafficLightDiameter * factor;
    m_pitch = Theme::trafficLightPitch * factor;
    QString order = deco.readEntry("ButtonsOnLeft", QStringLiteral("XIA"));
    m_buttons.clear();
    for (const QChar c : order) {
        if (c == QLatin1Char('X')) m_buttons.append({Kind::Close, {}});
        else if (c == QLatin1Char('I')) m_buttons.append({Kind::Minimize, {}});
        else if (c == QLatin1Char('A')) m_buttons.append({Kind::Maximize, {}});
    }
    if (m_buttons.isEmpty()) {
        m_buttons = {{Kind::Close, {}}, {Kind::Minimize, {}}, {Kind::Maximize, {}}};
    }
    layoutButtons();
    updateGeometry();
    resize(sizeHint());
    update();
}

// Room around each disc centre: half the pitch, so the hit areas meet between the
// discs, and enough for the theme's glow below them.
int WindowButtons::margin() const
{
    return qCeil(m_pitch / 2);
}

QSize WindowButtons::sizeHint() const
{
    const int n = std::max<int>(m_buttons.size(), 1);
    return {qCeil((n - 1) * m_pitch) + 2 * margin(), 2 * margin()};
}

void WindowButtons::placeFirstCentre(const QPoint &centre)
{
    move(centre - QPoint(margin(), margin()));
}

void WindowButtons::layoutButtons()
{
    const qreal m = margin();
    for (int i = 0; i < m_buttons.size(); ++i) {
        const QPointF c(m + i * m_pitch, m);
        m_buttons[i].disc = QRectF(c.x() - m_diameter / 2, c.y() - m_diameter / 2, m_diameter, m_diameter);
    }
}

// The theme cell to render so its disc lands on `disc`.
QRectF WindowButtons::cellFor(const QRectF &disc) const
{
    const qreal w = disc.width() / m_discInCell.width();
    const qreal h = disc.height() / m_discInCell.height();
    return QRectF(disc.x() - m_discInCell.x() * w, disc.y() - m_discInCell.y() * h, w, h);
}

int WindowButtons::buttonAt(const QPoint &pos) const
{
    const qreal pad = (m_pitch - m_diameter) / 2;
    for (int i = 0; i < m_buttons.size(); ++i) {
        if (m_buttons[i].disc.adjusted(-pad, -pad, pad, pad).contains(pos)) {
            return i;
        }
    }
    return -1;
}

QString WindowButtons::svgName(Kind kind) const
{
    switch (kind) {
    case Kind::Close:
        return QStringLiteral("close");
    case Kind::Minimize:
        return QStringLiteral("minimize");
    case Kind::Maximize:
        return m_window->isMaximized() && m_renderers.contains(QStringLiteral("restore")) ? QStringLiteral("restore") : QStringLiteral("maximize");
    }
    return {};
}

void WindowButtons::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const bool active = m_window->isActiveWindow();

    for (int i = 0; i < m_buttons.size(); ++i) {
        const Button &b = m_buttons[i];
        QSvgRenderer *r = m_renderers.value(svgName(b.kind));
        QString element;
        if (m_pressed == i) {
            element = QStringLiteral("pressed-center");
        } else if (m_groupHover) {
            element = QStringLiteral("hover-center");
        } else if (active) {
            element = QStringLiteral("active-center");
        } else {
            element = QStringLiteral("inactive-center");
        }
        if (r && r->elementExists(element)) {
            r->render(&p, element, cellFor(b.disc));
            continue;
        }
        if (r && r->elementExists(QStringLiteral("active-center"))) {
            r->render(&p, QStringLiteral("active-center"), cellFor(b.disc));
            continue;
        }
        // Painted discs use the same 16-unit cell as the theme's SVGs.
        const QRectF cell = cellFor(b.disc);
        paintDisc(p, cell, b.kind, active || m_groupHover, m_pressed == i);
        if (m_groupHover) {
            paintGlyph(p, cell, b.kind);
        }
    }
}

void WindowButtons::paintGlyph(QPainter &p, const QRectF &cell, Kind kind) const
{
    // The LiquidGlass theme's hover glyphs (tools/gen-aurorae-buttons.py in liquid-glass-theme),
    // drawn around (8, 7.5) in the 16-unit cell and moved to the disc's centre (8, 8).
    p.save();
    p.translate(cell.topLeft());
    p.scale(cell.width() / 16.0, cell.height() / 16.0);
    p.translate(0, 0.5);
    p.setPen(Qt::NoPen);
    switch (kind) {
    case Kind::Close: {
        QPen pen(QColor::fromRgb(0x8f0f0au), 1.4);
        pen.setCapStyle(Qt::FlatCap);
        p.setPen(pen);
        p.drawLine(QPointF(5.2, 4.7), QPointF(10.8, 10.3));
        p.drawLine(QPointF(10.8, 4.7), QPointF(5.2, 10.3));
        break;
    }
    case Kind::Minimize:
        p.fillRect(QRectF(4.6, 6.8, 6.8, 1.4), QColor::fromRgb(0x985712u));
        break;
    case Kind::Maximize: {
        p.setBrush(QColor::fromRgb(0x0b650du));
        QPainterPath path;
        if (m_window->isMaximized()) { // restore: two triangles pointing in at the centre
            path.addPolygon(QPolygonF({{8.7, 6.8}, {8.7, 3.7}, {11.8, 6.8}}));
            path.addPolygon(QPolygonF({{7.3, 8.2}, {7.3, 11.3}, {4.2, 8.2}}));
        } else { // a square split along its top-left to bottom-right diagonal
            path.addPolygon(QPolygonF({{5.6, 4.3}, {11.2, 4.3}, {11.2, 9.9}}));
            path.addPolygon(QPolygonF({{4.8, 5.1}, {10.4, 10.7}, {4.8, 10.7}}));
        }
        p.drawPath(path);
        break;
    }
    }
    p.restore();
}

void WindowButtons::paintDisc(QPainter &p, const QRectF &box, Kind kind, bool active, bool pressed) const
{
    // Same drawing as LDE's LiquidGlass Aurorae buttons, in a 16-unit box: a soft coloured glow,
    // a disc with a vertical gradient and a thin rim that is darkest low on the sides.
    struct Colors {
        QColor fill[3]; // top, middle, bottom
        QColor rim[5];
        QColor glow;
        qreal glowAlpha;
    };
    static const Colors red{{QColor::fromRgb(0xfd6f6bu), QColor::fromRgb(0xf77368u), QColor::fromRgb(0xf2827au)},
                            {QColor::fromRgb(0xd9605fu), QColor::fromRgb(0xb83a38u), QColor::fromRgb(0xa32a27u), QColor::fromRgb(0xc0504cu), QColor::fromRgb(0xcc6d68u)},
                            QColor::fromRgb(0xff3b30u), 0.12};
    static const Colors yellow{{QColor::fromRgb(0xfdbd2cu), QColor::fromRgb(0xfec432u), QColor::fromRgb(0xfdd142u)},
                               {QColor::fromRgb(0xdba640u), QColor::fromRgb(0xb98420u), QColor::fromRgb(0x996707u), QColor::fromRgb(0xb8891eu), QColor::fromRgb(0xd4ad45u)},
                               QColor::fromRgb(0xffaa00u), 0.12};
    static const Colors green{{QColor::fromRgb(0x69cf39u), QColor::fromRgb(0x78d24cu), QColor::fromRgb(0x95d872u)},
                              {QColor::fromRgb(0x63b343u), QColor::fromRgb(0x52983au), QColor::fromRgb(0x4b9325u), QColor::fromRgb(0x5e9e3eu), QColor::fromRgb(0x7cbc62u)},
                              QColor::fromRgb(0x34c030u), 0.12};
    static const Colors greyLight{{QColor::fromRgb(0xd2d2d6u), QColor::fromRgb(0xd6d6dau), QColor::fromRgb(0xdedee2u)},
                                  {QColor::fromRgb(0xc6c6cbu), QColor::fromRgb(0xb8b8beu), QColor::fromRgb(0xb0b0b6u), QColor::fromRgb(0xc2c2c7u), QColor::fromRgb(0xd6d6dau)},
                                  QColor::fromRgb(0x8e8e96u), 0.08};
    static const Colors greyDark{{QColor::fromRgb(0x575761u), QColor::fromRgb(0x5a5a64u), QColor::fromRgb(0x62626cu)},
                                 {QColor::fromRgb(0x4c4c55u), QColor::fromRgb(0x43434cu), QColor::fromRgb(0x3e3e46u), QColor::fromRgb(0x494952u), QColor::fromRgb(0x5e5e68u)},
                                 QColor::fromRgb(0x000000u), 0.12};
    const Colors &c = !active ? (Theme::self()->isDark() ? greyDark : greyLight)
                              : kind == Kind::Close ? red
                              : kind == Kind::Minimize ? yellow
                                                       : green;
    // Geometry as in tools/gen-aurorae-buttons.py: disc r 7.2 with a 0.8 rim (15.2 across)
    // centred in the cell, glow r 7.6 a little lower.
    const qreal u = box.width() / 16.0;
    const QPointF o = box.topLeft();
    p.save();
    p.setPen(Qt::NoPen);

    const QPointF gc = o + QPointF(8, 8.4) * u;
    QRadialGradient glow(gc, 7.6 * u);
    QColor g = c.glow;
    g.setAlphaF(c.glowAlpha);
    glow.setColorAt(0.8, g);
    g.setAlphaF(c.glowAlpha * 0.4);
    glow.setColorAt(0.9, g);
    g.setAlphaF(0);
    glow.setColorAt(1, g);
    glow.setColorAt(0, Qt::transparent);
    glow.setColorAt(0.79, Qt::transparent);
    p.setBrush(glow);
    p.drawEllipse(gc, 7.6 * u, 7.6 * u);

    const QPointF dc = o + QPointF(8, 8) * u;
    const qreal r = 7.2 * u;
    QLinearGradient fill(dc.x(), dc.y() - r, dc.x(), dc.y() + r);
    fill.setColorAt(0, c.fill[0]);
    fill.setColorAt(0.45, c.fill[1]);
    fill.setColorAt(0.85, c.fill[2]);
    fill.setColorAt(1, c.fill[2]);
    QLinearGradient rim(dc.x(), dc.y() - r, dc.x(), dc.y() + r);
    const qreal stops[5] = {0, 0.22, 0.6, 0.8, 1};
    for (int i = 0; i < 5; ++i) {
        rim.setColorAt(stops[i], c.rim[i]);
    }
    p.setBrush(fill);
    p.setPen(QPen(QBrush(rim), 0.8 * u));
    p.drawEllipse(dc, r, r);
    if (pressed) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 51));
        p.drawEllipse(dc, r + 0.4 * u, r + 0.4 * u);
    }
    p.restore();
}

void WindowButtons::mouseMoveEvent(QMouseEvent *e)
{
    const bool hover = buttonAt(e->position().toPoint()) >= 0 || QRect(QPoint(), sizeHint()).contains(e->position().toPoint());
    if (hover != m_groupHover) {
        m_groupHover = hover;
        update();
    }
}

void WindowButtons::enterEvent(QEnterEvent *)
{
    m_groupHover = true;
    update();
}

void WindowButtons::leaveEvent(QEvent *)
{
    m_groupHover = false;
    update();
}

void WindowButtons::mousePressEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton) {
        m_pressed = buttonAt(e->position().toPoint());
        update();
    }
    e->accept();
}

void WindowButtons::mouseReleaseEvent(QMouseEvent *e)
{
    const int idx = buttonAt(e->position().toPoint());
    const int pressed = m_pressed;
    m_pressed = -1;
    update();
    if (e->button() == Qt::LeftButton && idx >= 0 && idx == pressed) {
        trigger(m_buttons[idx].kind);
    }
    e->accept();
}

void WindowButtons::trigger(Kind kind)
{
    switch (kind) {
    case Kind::Close:
        m_window->close();
        break;
    case Kind::Minimize:
        m_window->showMinimized();
        break;
    case Kind::Maximize:
        if (m_window->isMaximized()) {
            m_window->showNormal();
        } else {
            m_window->showMaximized();
        }
        break;
    }
}

bool WindowButtons::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_window && (event->type() == QEvent::ActivationChange || event->type() == QEvent::WindowStateChange)) {
        update();
    }
    return QWidget::eventFilter(watched, event);
}
