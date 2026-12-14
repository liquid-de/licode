#include "framelesshelper.h"
#include "theme/theme.h"

#include <QApplication>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWidget>
#include <QWindow>

#include <KWindowEffects>
#include <KWindowShadow>

#include <cmath>
#include <vector>

namespace
{
// Three-pass box blur on an ARGB32_Premultiplied image (approximates a gaussian).
void boxBlur(QImage &img, int radius)
{
    if (radius < 1) {
        return;
    }
    const int w = img.width();
    const int h = img.height();
    std::vector<int> tmp(std::max(w, h) * 4);
    for (int pass = 0; pass < 3; ++pass) {
        // horizontal
        for (int y = 0; y < h; ++y) {
            auto *line = reinterpret_cast<QRgb *>(img.scanLine(y));
            int sum[4] = {0, 0, 0, 0};
            const int win = radius * 2 + 1;
            for (int x = -radius; x <= radius; ++x) {
                const QRgb px = line[std::clamp(x, 0, w - 1)];
                sum[0] += qAlpha(px);
                sum[1] += qRed(px);
                sum[2] += qGreen(px);
                sum[3] += qBlue(px);
            }
            for (int x = 0; x < w; ++x) {
                tmp[x * 4 + 0] = sum[0] / win;
                tmp[x * 4 + 1] = sum[1] / win;
                tmp[x * 4 + 2] = sum[2] / win;
                tmp[x * 4 + 3] = sum[3] / win;
                const QRgb out = line[std::clamp(x - radius, 0, w - 1)];
                const QRgb in = line[std::clamp(x + radius + 1, 0, w - 1)];
                sum[0] += qAlpha(in) - qAlpha(out);
                sum[1] += qRed(in) - qRed(out);
                sum[2] += qGreen(in) - qGreen(out);
                sum[3] += qBlue(in) - qBlue(out);
            }
            for (int x = 0; x < w; ++x) {
                line[x] = qRgba(tmp[x * 4 + 1], tmp[x * 4 + 2], tmp[x * 4 + 3], tmp[x * 4 + 0]);
            }
        }
        // vertical
        for (int x = 0; x < w; ++x) {
            int sum[4] = {0, 0, 0, 0};
            const int win = radius * 2 + 1;
            auto px = [&](int y) {
                return reinterpret_cast<const QRgb *>(img.constScanLine(std::clamp(y, 0, h - 1)))[x];
            };
            for (int y = -radius; y <= radius; ++y) {
                const QRgb p = px(y);
                sum[0] += qAlpha(p);
                sum[1] += qRed(p);
                sum[2] += qGreen(p);
                sum[3] += qBlue(p);
            }
            for (int y = 0; y < h; ++y) {
                tmp[y * 4 + 0] = sum[0] / win;
                tmp[y * 4 + 1] = sum[1] / win;
                tmp[y * 4 + 2] = sum[2] / win;
                tmp[y * 4 + 3] = sum[3] / win;
                const QRgb out = px(y - radius);
                const QRgb in = px(y + radius + 1);
                sum[0] += qAlpha(in) - qAlpha(out);
                sum[1] += qRed(in) - qRed(out);
                sum[2] += qGreen(in) - qGreen(out);
                sum[3] += qBlue(in) - qBlue(out);
            }
            for (int y = 0; y < h; ++y) {
                reinterpret_cast<QRgb *>(img.scanLine(y))[x] = qRgba(tmp[y * 4 + 1], tmp[y * 4 + 2], tmp[y * 4 + 3], tmp[y * 4 + 0]);
            }
        }
    }
}

KWindowShadowTile::Ptr makeTile(const QImage &src, const QRect &r)
{
    auto tile = KWindowShadowTile::Ptr::create();
    tile->setImage(src.copy(r));
    return tile;
}
} // namespace

FramelessHelper::FramelessHelper(QWidget *window)
    : QObject(window)
    , m_window(window)
{
    qApp->installEventFilter(this);
    connect(Theme::self(), &Theme::changed, this, &FramelessHelper::updateShadow);
}

void FramelessHelper::ensureShadow()
{
    if (!m_shadow) {
        m_shadow = new KWindowShadow(this);
    }
}

void FramelessHelper::updateShadow()
{
    QWindow *handle = m_window->windowHandle();
    if (!handle) {
        return;
    }
    ensureShadow();
    m_shadow->destroy();

    if (m_window->isMaximized() || m_window->isFullScreen()) {
        return;
    }

    const bool dark = Theme::self()->isDark();
    const qreal dpr = 1.0; // tiles are in logical pixels
    Q_UNUSED(dpr)
    const int P = 44; // shadow extent outside the window
    const int R = Theme::windowRadius;
    const int inner = 2 * R + 1;
    const int size = 2 * P + inner;

    QImage img(size, size, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        // Large soft ambient shadow, offset downward like macOS.
        p.setBrush(QColor(0, 0, 0, dark ? 150 : 95));
        p.drawRoundedRect(QRectF(P + 2, P + 12, inner - 4, inner - 6), R, R);
    }
    boxBlur(img, 9);
    {
        // Tight contact shadow plus 1px outline ring (dark mode: light hairline).
        QImage contact(size, size, QImage::Format_ARGB32_Premultiplied);
        contact.fill(Qt::transparent);
        QPainter p(&contact);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, dark ? 120 : 50));
        p.drawRoundedRect(QRectF(P, P + 1, inner, inner), R, R);
        p.end();
        boxBlur(contact, 1);
        QPainter q(&img);
        q.drawImage(0, 0, contact);
        q.setRenderHint(QPainter::Antialiasing);
        q.setPen(QPen(dark ? QColor(255, 255, 255, 40) : QColor(0, 0, 0, 40), 1.0));
        q.setBrush(Qt::NoBrush);
        q.drawRoundedRect(QRectF(P - 0.5, P - 0.5, inner + 1, inner + 1), R + 0.5, R + 0.5);
        // Cut out the window shape so translucent corners don't show shadow.
        q.setCompositionMode(QPainter::CompositionMode_Clear);
        q.setPen(Qt::NoPen);
        q.setBrush(Qt::black);
        q.drawRoundedRect(QRectF(P, P, inner, inner), R, R);
    }

    const int c = P + R; // corner tile extent
    m_shadow->setTopLeftTile(makeTile(img, QRect(0, 0, c, c)));
    m_shadow->setTopTile(makeTile(img, QRect(c, 0, 1, c)));
    m_shadow->setTopRightTile(makeTile(img, QRect(c + 1, 0, c, c)));
    m_shadow->setLeftTile(makeTile(img, QRect(0, c, c, 1)));
    m_shadow->setRightTile(makeTile(img, QRect(c + 1, c, c, 1)));
    m_shadow->setBottomLeftTile(makeTile(img, QRect(0, c + 1, c, c)));
    m_shadow->setBottomTile(makeTile(img, QRect(c, c + 1, 1, c)));
    m_shadow->setBottomRightTile(makeTile(img, QRect(c + 1, c + 1, c, c)));
    m_shadow->setPadding(QMargins(P, P, P, P));
    m_shadow->setWindow(handle);
    m_shadow->create();
}

void FramelessHelper::setBlurRegion(const QRegion &region)
{
    if (region == m_blurRegion) {
        return;
    }
    m_blurRegion = region;
    if (QWindow *handle = m_window->windowHandle()) {
        KWindowEffects::enableBlurBehind(handle, !region.isEmpty(), region);
        // Background contrast (as used by Plasma panels) deepens the frosted look:
        // lower contrast + higher saturation reads like macOS vibrancy.
        KWindowEffects::enableBackgroundContrast(handle, !region.isEmpty(), 0.75, 1.0, 1.7, region);
    }
}

Qt::Edges FramelessHelper::edgesAt(const QPoint &pos) const
{
    if (m_window->isMaximized() || m_window->isFullScreen()) {
        return {};
    }
    Qt::Edges edges;
    const int w = m_window->width();
    const int h = m_window->height();
    const int corner = border + 8;
    if (pos.x() < border) edges |= Qt::LeftEdge;
    if (pos.x() >= w - border) edges |= Qt::RightEdge;
    if (pos.y() < border) edges |= Qt::TopEdge;
    if (pos.y() >= h - border) edges |= Qt::BottomEdge;
    // Larger grab area near corners.
    if (edges) {
        if (pos.x() < corner) edges |= (pos.y() < corner ? Qt::TopEdge : pos.y() >= h - corner ? Qt::BottomEdge : Qt::Edges());
        if (pos.x() >= w - corner) edges |= (pos.y() < corner ? Qt::TopEdge : pos.y() >= h - corner ? Qt::BottomEdge : Qt::Edges());
        if (pos.y() < corner) edges |= (pos.x() < corner ? Qt::LeftEdge : pos.x() >= w - corner ? Qt::RightEdge : Qt::Edges());
        if (pos.y() >= h - corner) edges |= (pos.x() < corner ? Qt::LeftEdge : pos.x() >= w - corner ? Qt::RightEdge : Qt::Edges());
    }
    return edges;
}

void FramelessHelper::setEdgeCursor(Qt::Edges edges)
{
    if (edges == m_cursorEdges) {
        return;
    }
    m_cursorEdges = edges;
    if (m_overrideCursor) {
        QGuiApplication::restoreOverrideCursor();
        m_overrideCursor = false;
    }
    if (!edges) {
        return;
    }
    Qt::CursorShape shape = Qt::ArrowCursor;
    if (edges == (Qt::LeftEdge | Qt::TopEdge) || edges == (Qt::RightEdge | Qt::BottomEdge)) {
        shape = Qt::SizeFDiagCursor;
    } else if (edges == (Qt::RightEdge | Qt::TopEdge) || edges == (Qt::LeftEdge | Qt::BottomEdge)) {
        shape = Qt::SizeBDiagCursor;
    } else if (edges & (Qt::LeftEdge | Qt::RightEdge)) {
        shape = Qt::SizeHorCursor;
    } else {
        shape = Qt::SizeVerCursor;
    }
    QGuiApplication::setOverrideCursor(shape);
    m_overrideCursor = true;
}

bool FramelessHelper::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type()) {
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress: {
        auto *w = qobject_cast<QWidget *>(watched);
        if (!w || w->window() != m_window) {
            break;
        }
        auto *me = static_cast<QMouseEvent *>(event);
        const QPoint pos = m_window->mapFromGlobal(me->globalPosition().toPoint());
        const Qt::Edges edges = edgesAt(pos);
        if (event->type() == QEvent::MouseMove) {
            if (me->buttons() == Qt::NoButton) {
                setEdgeCursor(edges);
            }
        } else if (edges && me->button() == Qt::LeftButton) {
            if (QWindow *handle = m_window->windowHandle()) {
                handle->startSystemResize(edges);
                setEdgeCursor({});
                return true;
            }
        }
        break;
    }
    case QEvent::Leave:
        if (watched == m_window) {
            setEdgeCursor({});
        }
        break;
    case QEvent::WindowStateChange:
        if (watched == m_window) {
            updateShadow();
        }
        break;
    case QEvent::Show:
        if (watched == m_window) {
            updateShadow();
            if (!m_blurRegion.isEmpty()) {
                KWindowEffects::enableBlurBehind(m_window->windowHandle(), true, m_blurRegion);
            }
        }
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}
