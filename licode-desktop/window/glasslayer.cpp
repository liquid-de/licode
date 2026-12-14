#include "glasslayer.h"
#include "theme/theme.h"

#include <QApplication>
#include <QFile>
#include <QPainter>
#include <QPaintEvent>
#include <rhi/qrhi.h>

#include <cstring>

namespace
{
constexpr int MaxShapes = 8;
constexpr int UboSize = 64 + 7 * 16 + MaxShapes * 16 * 2;

QShader loadShader(const QString &name)
{
    QFile f(name);
    if (f.open(QIODevice::ReadOnly)) {
        return QShader::fromSerialized(f.readAll());
    }
    qWarning("liquid-settings: cannot load shader %s", qPrintable(name));
    return {};
}

void putVec4(char *dst, float a, float b, float c, float d)
{
    const float v[4] = {a, b, c, d};
    std::memcpy(dst, v, sizeof(v));
}
} // namespace

GlassLayer::GlassLayer(QWidget *parent)
    : QRhiWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
        m_failed = true;
        return;
    }
    m_captureTimer.setSingleShot(true);
    m_captureTimer.setInterval(8);
    connect(&m_captureTimer, &QTimer::timeout, this, &GlassLayer::capture);
    connect(this, &QRhiWidget::renderFailed, this, [this]() {
        m_failed = true;
        Q_EMIT glassFailed();
    });
    connect(Theme::self(), &Theme::changed, this, &GlassLayer::scheduleCapture);
    qApp->installEventFilter(this);
}

GlassLayer::~GlassLayer() = default;

void GlassLayer::setSource(QWidget *source)
{
    m_source = source;
    scheduleCapture();
}

void GlassLayer::setBackdropColor(std::function<QColor()> color)
{
    m_backdropColor = std::move(color);
    scheduleCapture();
}

void GlassLayer::setFrost(qreal blur, qreal extraTint)
{
    m_blur = blur;
    m_extraTint = extraTint;
    update();
}

void GlassLayer::setShapes(const QList<GlassShape> &shapes)
{
    m_shapes = shapes.mid(0, MaxShapes);
    update();
}

void GlassLayer::scheduleCapture()
{
    if (!isVisible() || m_capturing) {
        return;
    }
    if (!m_captureTimer.isActive()) {
        m_captureTimer.start();
    }
}

void GlassLayer::resizeEvent(QResizeEvent *e)
{
    QRhiWidget::resizeEvent(e);
    scheduleCapture();
}

void GlassLayer::showEvent(QShowEvent *e)
{
    QRhiWidget::showEvent(e);
    scheduleCapture();
}

bool GlassLayer::eventFilter(QObject *watched, QEvent *event)
{
    // Any repaint of a widget inside the source that overlaps the strip invalidates the
    // backdrop. Paints triggered by our own capture are ignored (m_capturing).
    if (event->type() == QEvent::Paint && !m_capturing && m_source && isVisible()) {
        auto *w = qobject_cast<QWidget *>(watched);
        if (w && (w == m_source || m_source->isAncestorOf(w))) {
            const QRect r = static_cast<QPaintEvent *>(event)->rect();
            const QPoint topLeft = w->mapTo(window(), r.topLeft());
            const QRect inWindow(topLeft, r.size());
            const QRect mine(mapTo(window(), QPoint(0, 0)), size());
            if (inWindow.intersects(mine)) {
                scheduleCapture();
            }
        }
    }
    return QRhiWidget::eventFilter(watched, event);
}

void GlassLayer::capture()
{
    if (!m_source || !isVisible() || width() <= 0 || height() <= 0) {
        return;
    }
    const qreal dpr = devicePixelRatioF();
    QImage img(QSize(qCeil(width() * dpr), qCeil(height() * dpr)), QImage::Format_RGBA8888_Premultiplied);
    img.setDevicePixelRatio(dpr);
    img.fill(m_backdropColor ? m_backdropColor() : Theme::self()->windowBg());

    const QPoint origin = m_source->mapFrom(window(), mapTo(window(), QPoint(0, 0)));
    const QRect srcRect(origin, size());
    m_capturing = true;
    {
        QPainter p(&img);
        m_source->render(&p, QPoint(0, 0), QRegion(srcRect), QWidget::DrawChildren);
    }
    m_capturing = false;
    m_backdrop = img;
    m_backdropDirty = true;
    update();
}

void GlassLayer::initialize(QRhiCommandBuffer *)
{
    if (m_rhi != rhi()) {
        m_pipeline.reset();
        m_rhi = rhi();
    }
    if (m_pipeline) {
        return;
    }

    m_ubuf.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, UboSize));
    m_ubuf->create();
    m_vbuf.reset(m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::VertexBuffer, 6 * 2 * sizeof(float)));
    m_vbuf->create();
    m_sampler.reset(m_rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                      QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
    m_sampler->create();
    m_tex.reset(m_rhi->newTexture(QRhiTexture::RGBA8, QSize(1, 1)));
    m_tex->create();
    m_texSize = QSize(1, 1);
    m_backdropDirty = true;

    m_srb.reset(m_rhi->newShaderResourceBindings());
    m_srb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, m_ubuf.get()),
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, m_tex.get(), m_sampler.get()),
    });
    m_srb->create();

    m_pipeline.reset(m_rhi->newGraphicsPipeline());
    QRhiGraphicsPipeline::TargetBlend blend;
    blend.enable = false;
    m_pipeline->setTargetBlends({blend});
    m_pipeline->setShaderStages({
        {QRhiShaderStage::Vertex, loadShader(QStringLiteral(":/shaders/glass.vert.qsb"))},
        {QRhiShaderStage::Fragment, loadShader(QStringLiteral(":/shaders/glass.frag.qsb"))},
    });
    QRhiVertexInputLayout layout;
    layout.setBindings({{2 * sizeof(float)}});
    layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0}});
    m_pipeline->setVertexInputLayout(layout);
    m_pipeline->setShaderResourceBindings(m_srb.get());
    m_pipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
    if (!m_pipeline->create()) {
        m_failed = true;
        Q_EMIT glassFailed();
    }
    m_vbufSize = QSize();
}

void GlassLayer::render(QRhiCommandBuffer *cb)
{
    if (!m_pipeline) {
        return;
    }
    QRhiResourceUpdateBatch *u = m_rhi->nextResourceUpdateBatch();
    const QSize px = renderTarget()->pixelSize();
    const float dpr = float(px.width()) / float(std::max(1, width()));

    if (m_backdropDirty && !m_backdrop.isNull()) {
        if (m_backdrop.size() != m_texSize) {
            m_tex->setPixelSize(m_backdrop.size());
            m_tex->create();
            m_texSize = m_backdrop.size();
            m_srb->create();
        }
        u->uploadTexture(m_tex.get(), m_backdrop);
        m_backdropDirty = false;
    }

    if (m_vbufSize != px) {
        const float w = px.width();
        const float h = px.height();
        const float verts[12] = {0, 0, w, 0, 0, h, w, 0, w, h, 0, h};
        u->updateDynamicBuffer(m_vbuf.get(), 0, sizeof(verts), verts);
        m_vbufSize = px;
    }

    const Theme *theme = Theme::self();
    char ubo[UboSize];
    std::memset(ubo, 0, sizeof(ubo));
    QMatrix4x4 mvp = m_rhi->clipSpaceCorrMatrix();
    mvp.ortho(0, px.width(), px.height(), 0, -1, 1);
    std::memcpy(ubo, mvp.constData(), 64);
    char *p = ubo + 64;

    putVec4(p, m_texSize.width(), m_texSize.height(), dpr, float(m_shapes.size()));
    p += 16;
    // Window rect in layer coordinates.
    const QPoint inWin = mapTo(window(), QPoint(0, 0));
    putVec4(p, -inWin.x() * dpr, -inWin.y() * dpr, window()->width() * dpr, window()->height() * dpr);
    p += 16;
    const bool dark = theme->isDark();
    putVec4(p, (window()->isMaximized() ? 0.0f : float(m_windowRadius)) * dpr, 2.0f, 11.0f * dpr, 9.0f * dpr);
    p += 16;
    putVec4(p, 0.22f, float(m_blur) * dpr, dark ? 1.28f : 1.22f, dark ? 0.46f : 0.56f);
    p += 16;
    const QColor tint = dark ? QColor(70, 70, 74) : QColor(255, 255, 255);
    putVec4(p, tint.redF(), tint.greenF(), tint.blueF(), (dark ? 0.30f : 0.42f) + float(m_extraTint));
    p += 16;
    const QColor bg = m_backdropColor ? m_backdropColor() : theme->windowBg();
    putVec4(p, bg.redF() * bg.alphaF(), bg.greenF() * bg.alphaF(), bg.blueF() * bg.alphaF(), bg.alphaF()); // premultiplied
    p += 16;
    putVec4(p, 0.78f, 3.0f * dpr, height() * dpr, dark ? 1.0f : 0.0f);
    p += 16;
    for (int i = 0; i < MaxShapes; ++i) {
        if (i < m_shapes.size()) {
            const QRectF r = m_shapes[i].rect;
            putVec4(p, r.center().x() * dpr, r.center().y() * dpr, r.width() * 0.5f * dpr, r.height() * 0.5f * dpr);
        }
        p += 16;
    }
    for (int i = 0; i < MaxShapes; ++i) {
        if (i < m_shapes.size()) {
            const QRectF r = m_shapes[i].rect;
            const qreal radius = m_shapes[i].radius < 0 ? std::min(r.width(), r.height()) * 0.5 : m_shapes[i].radius;
            putVec4(p, radius * dpr, m_shapes[i].lift, 0, 0);
        }
        p += 16;
    }
    u->updateDynamicBuffer(m_ubuf.get(), 0, UboSize, ubo);

    cb->beginPass(renderTarget(), QColor(0, 0, 0, 0), {1.0f, 0}, u);
    cb->setGraphicsPipeline(m_pipeline.get());
    cb->setViewport({0, 0, float(px.width()), float(px.height())});
    cb->setShaderResources();
    const QRhiCommandBuffer::VertexInput vbufBinding(m_vbuf.get(), 0);
    cb->setVertexInput(0, 1, &vbufBinding);
    cb->draw(6);
    cb->endPass();
}

void GlassLayer::releaseResources()
{
    m_pipeline.reset();
    m_srb.reset();
    m_sampler.reset();
    m_tex.reset();
    m_vbuf.reset();
    m_ubuf.reset();
    m_rhi = nullptr;
}
