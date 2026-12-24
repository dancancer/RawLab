#include "HistogramItem.h"

#include <QColor>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QPen>

#include <algorithm>
#include <cmath>
#include <vector>

namespace rawlab {
namespace {

constexpr qreal kCurveMargin = 1.0;  // Room for the outline above the peak and below the base line.

// Fills and outlines the three curves, computing coverage per device column. QPainter paths take up to
// 90 ms on the comb-shaped histograms of stretched 8-bit photos, while the UI thread waits.
QImage renderCurves(const std::array<uint32_t, 768>& bins, double peak, qreal plotW, qreal plotH, qreal dpr) {
    constexpr int kSubColumns = 4;
    constexpr float kStrokeAlpha = 220.0f / 255.0f;
    constexpr float kFillAlpha = 56.0f / 255.0f;
    static const std::array<QColor, 3> kColors = {{{224, 90, 90}, {94, 194, 126}, {91, 155, 232}}};

    const int width = std::max(1, qRound(plotW * dpr));
    const int height = std::max(1, qRound((plotH + 2.0 * kCurveMargin) * dpr));
    QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    const float base = static_cast<float>((kCurveMargin + plotH) * dpr);
    const float plot = static_cast<float>(plotH * dpr);
    const float halfStroke = static_cast<float>(0.6 * dpr);
    const float binWidth = static_cast<float>(width) / 255.0f;
    std::vector<float> stroke(static_cast<size_t>(height));
    std::vector<float> fill(static_cast<size_t>(height));
    const auto addSpan = [height](std::vector<float>& rows, float top, float bottom) {
        top = std::max(top, 0.0f);
        for (int row = static_cast<int>(top); row < height && static_cast<float>(row) < bottom; ++row) {
            const float r = static_cast<float>(row);
            rows[static_cast<size_t>(row)] += std::min(r + 1.0f, bottom) - std::max(r, top);
        }
    };

    for (size_t ch = 0; ch < 3; ++ch) {
        std::array<float, 256> curve{};
        for (size_t bin = 0; bin < 256; ++bin) {
            curve[bin] = base - static_cast<float>(std::min(1.0, bins[ch * 256u + bin] / peak)) * plot;
        }
        for (int x = 0; x < width; ++x) {
            std::fill(stroke.begin(), stroke.end(), 0.0f);
            std::fill(fill.begin(), fill.end(), 0.0f);
            for (int sub = 0; sub < kSubColumns; ++sub) {
                const float t = (static_cast<float>(x) + (static_cast<float>(sub) + 0.5f) / kSubColumns) / binWidth;
                const size_t bin = std::min<size_t>(254u, static_cast<size_t>(t));
                const float left = curve[bin];
                const float right = curve[bin + 1];
                const float y = left + (right - left) * (t - static_cast<float>(bin));
                const float reach = halfStroke * std::hypot(1.0f, (right - left) / binWidth);
                addSpan(stroke, std::max(y - reach, std::min(left, right) - halfStroke),
                        std::min(y + reach, std::max(left, right) + halfStroke));
                addSpan(fill, y, base);
            }
            for (int row = 0; row < height; ++row) {
                const size_t r = static_cast<size_t>(row);
                const float alpha = std::min(
                    1.0f, (stroke[r] * kStrokeAlpha + fill[r] * kFillAlpha) / static_cast<float>(kSubColumns));
                if (alpha <= 0.0f) {
                    continue;
                }
                QRgb& pixel = reinterpret_cast<QRgb*>(image.scanLine(row))[x];
                const auto add = [alpha](int current, int colour) {
                    return std::min(255, current + static_cast<int>(static_cast<float>(colour) * alpha + 0.5f));
                };
                pixel = qRgba(add(qRed(pixel), kColors[ch].red()), add(qGreen(pixel), kColors[ch].green()),
                              add(qBlue(pixel), kColors[ch].blue()), add(qAlpha(pixel), 255));
            }
        }
    }
    return image;
}

}  // namespace

HistogramItem::HistogramItem(QQuickItem* parent) : QQuickPaintedItem(parent) {
    setAntialiasing(true);
    setOpaquePainting(false);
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

    // Qt scales the painter for HiDPI and leaves the device ratio at 1.
    const qreal dpr = std::max<qreal>(1.0, painter->deviceTransform().m11());
    QImage curves = renderCurves(rgbBins_, peak, plotW, plotH, dpr);
    curves.setDevicePixelRatio(dpr);
    painter->setCompositionMode(QPainter::CompositionMode_Plus);
    painter->drawImage(QPointF(padX, padTop - kCurveMargin), curves);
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
