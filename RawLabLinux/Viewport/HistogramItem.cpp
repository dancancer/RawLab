#include "HistogramItem.h"

#include <QColor>
#include <QPainter>
#include <QPainterPath>
#include <QPen>

#include <algorithm>
#include <cmath>

namespace rawlab {

HistogramItem::HistogramItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAntialiasing(true);
    setOpaquePainting(false);
    setRenderTarget(QQuickPaintedItem::FramebufferObject);
}

void HistogramItem::setBins(
    const std::array<uint32_t, 768>& rgbBins,
    uint32_t shadowClip,
    uint32_t highlightClip,
    uint32_t totalPixels
) {
    rgbBins_ = rgbBins;
    shadowClipPixels_ = shadowClip;
    highlightClipPixels_ = highlightClip;
    totalPixels_ = totalPixels;
    hasData_ = totalPixels > 0u;
    emit histogramChanged();
    update();
}

void HistogramItem::clearBins() {
    rgbBins_.fill(0u);
    shadowClipPixels_ = 0u;
    highlightClipPixels_ = 0u;
    totalPixels_ = 0u;
    if (hasData_) {
        hasData_ = false;
        emit histogramChanged();
    }
    update();
}

void HistogramItem::paint(QPainter* painter) {
    if (painter == nullptr) {
        return;
    }

    const qreal w = width();
    const qreal h = height();
    if (w < 4.0 || h < 4.0) {
        return;
    }

    painter->setRenderHint(QPainter::Antialiasing, true);

    const QRectF bounds(0.5, 0.5, w - 1.0, h - 1.0);
    painter->setPen(QPen(QColor(QStringLiteral("#444449")), 1.0));
    painter->setBrush(QColor(QStringLiteral("#212124")));
    painter->drawRoundedRect(bounds, 4.0, 4.0);

    const qreal padX = 4.0;
    const qreal padTop = 5.0;
    const qreal padBottom = 3.0;
    const qreal plotW = std::max<qreal>(1.0, w - padX * 2.0);
    const qreal plotH = std::max<qreal>(1.0, h - padTop - padBottom);
    const qreal baseY = h - padBottom;

    // Subtle 25% / 50% / 75% tonal zone dividers.
    painter->setPen(QPen(QColor(QStringLiteral("#2e2e33")), 1.0));
    for (int zone = 1; zone <= 3; ++zone) {
        const qreal gx = padX + plotW * (static_cast<qreal>(zone) * 0.25);
        painter->drawLine(QPointF(gx, padTop), QPointF(gx, baseY));
    }

    if (!hasData_) {
        return;
    }

    uint32_t peakInterior = 0u;
    uint32_t peakAny = 0u;
    for (int ch = 0; ch < 3; ++ch) {
        const size_t offset = static_cast<size_t>(ch) * 256u;
        for (int bin = 0; bin < 256; ++bin) {
            const uint32_t count = rgbBins_[offset + static_cast<size_t>(bin)];
            peakAny = std::max(peakAny, count);
            if (bin >= 2 && bin <= 253) {
                peakInterior = std::max(peakInterior, count);
            }
        }
    }
    const double peak = static_cast<double>(peakInterior > 0u ? peakInterior : peakAny);
    if (peak <= 0.0) {
        return;
    }

    static const std::array<QColor, 3> kStrokeColors = {{
        QColor(224, 90, 90, 220),
        QColor(94, 194, 126, 220),
        QColor(91, 155, 232, 220)
    }};
    static const std::array<QColor, 3> kFillColors = {{
        QColor(224, 90, 90, 56),
        QColor(94, 194, 126, 56),
        QColor(91, 155, 232, 56)
    }};

    painter->setCompositionMode(QPainter::CompositionMode_Plus);
    for (int ch = 0; ch < 3; ++ch) {
        const size_t offset = static_cast<size_t>(ch) * 256u;
        QPainterPath fillPath;
        QPainterPath strokePath;
        fillPath.moveTo(padX, baseY);

        for (int bin = 0; bin < 256; ++bin) {
            const double norm = std::min(1.0, static_cast<double>(rgbBins_[offset + static_cast<size_t>(bin)]) / peak);
            const qreal px = padX + (static_cast<qreal>(bin) / 255.0) * plotW;
            const qreal py = baseY - static_cast<qreal>(norm) * plotH;
            fillPath.lineTo(px, py);
            if (bin == 0) {
                strokePath.moveTo(px, py);
            } else {
                strokePath.lineTo(px, py);
            }
        }
        fillPath.lineTo(padX + plotW, baseY);
        fillPath.closeSubpath();

        painter->fillPath(fillPath, kFillColors[static_cast<size_t>(ch)]);
        painter->setPen(QPen(kStrokeColors[static_cast<size_t>(ch)], 1.2));
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(strokePath);
    }

    painter->setCompositionMode(QPainter::CompositionMode_SourceOver);

    // Top-left shadow clipping triangle indicator.
    QPainterPath shadowTri;
    shadowTri.moveTo(4.0, 4.0);
    shadowTri.lineTo(10.0, 4.0);
    shadowTri.lineTo(4.0, 10.0);
    shadowTri.closeSubpath();
    painter->fillPath(
        shadowTri,
        shadowClipPixels_ > 0u ? QColor(QStringLiteral("#5b9be8")) : QColor(QStringLiteral("#34343a"))
    );

    // Top-right highlight clipping triangle indicator.
    QPainterPath hiTri;
    hiTri.moveTo(w - 4.0, 4.0);
    hiTri.lineTo(w - 10.0, 4.0);
    hiTri.lineTo(w - 4.0, 10.0);
    hiTri.closeSubpath();
    painter->fillPath(
        hiTri,
        highlightClipPixels_ > 0u ? QColor(QStringLiteral("#f2ce48")) : QColor(QStringLiteral("#34343a"))
    );
}

}  // namespace rawlab
