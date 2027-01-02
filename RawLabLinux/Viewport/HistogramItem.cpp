#include "HistogramItem.h"
#include "HistogramCurves.h"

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

// 按像素列自算覆盖率并绘制实心直方图。Qt 路径在拉伸后的 8 位梳齿状直方图上
// 耗时可达 90 毫秒并阻塞界面线程，因此继续按列逐段计算：每一列有三条曲线的
// 高度，从下到上最多三段，每段使用固定实心配色，边缘按子列和垂直覆盖率抗锯齿，
// 最后以整体 94% 不透明度叠加到底色与格线上。
QImage renderCurves(const SolidHistogramCurves& curves, qreal plotW, qreal plotH, qreal dpr) {
    constexpr int kSubColumns = 4;
    constexpr float kOpacity = 0.94f;
    struct Rgb {
        float r;
        float g;
        float b;
    };
    // 位掩码：1=仅红，2=仅绿，3=红+绿，4=仅蓝，5=红+蓝，6=绿+蓝，7=三通道重叠。
    static constexpr std::array<Rgb, 8> kPalette = {{
        {0.0f, 0.0f, 0.0f},
        {204.0f, 78.0f, 70.0f},
        {84.0f, 166.0f, 92.0f},
        {206.0f, 182.0f, 84.0f},
        {70.0f, 122.0f, 204.0f},
        {182.0f, 92.0f, 170.0f},
        {84.0f, 174.0f, 186.0f},
        {158.0f, 158.0f, 162.0f},
    }};

    const int width = std::max(1, qRound(plotW * dpr));
    const int height = std::max(1, qRound(plotH * dpr));
    QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    const float heightF = static_cast<float>(height);
    const float xScale = 255.0f / static_cast<float>(width);
    const float invSub = 1.0f / static_cast<float>(kSubColumns);
    const float alphaScale = kOpacity * invSub;

    std::vector<float> sumR(static_cast<size_t>(height));
    std::vector<float> sumG(static_cast<size_t>(height));
    std::vector<float> sumB(static_cast<size_t>(height));
    std::vector<float> sumCov(static_cast<size_t>(height));

    const auto addBand = [&](float topY, float bottomY, int mask) {
        if (mask == 0 || bottomY <= topY) {
            return;
        }
        const float clampedTop = std::clamp(topY, 0.0f, heightF);
        const float clampedBottom = std::clamp(bottomY, 0.0f, heightF);
        if (clampedBottom <= clampedTop) {
            return;
        }
        const Rgb& col = kPalette[static_cast<size_t>(mask)];
        const int firstRow = std::clamp(static_cast<int>(std::floor(clampedTop)), 0, height - 1);
        const int lastRow = std::clamp(static_cast<int>(std::ceil(clampedBottom)) - 1, 0, height - 1);
        for (int row = firstRow; row <= lastRow; ++row) {
            const float r = static_cast<float>(row);
            const float cov = std::min(r + 1.0f, clampedBottom) - std::max(r, clampedTop);
            if (cov <= 0.0f) {
                continue;
            }
            const size_t idx = static_cast<size_t>(row);
            sumR[idx] += cov * col.r;
            sumG[idx] += cov * col.g;
            sumB[idx] += cov * col.b;
            sumCov[idx] += cov;
        }
    };

    for (int x = 0; x < width; ++x) {
        std::fill(sumR.begin(), sumR.end(), 0.0f);
        std::fill(sumG.begin(), sumG.end(), 0.0f);
        std::fill(sumB.begin(), sumB.end(), 0.0f);
        std::fill(sumCov.begin(), sumCov.end(), 0.0f);

        for (int sub = 0; sub < kSubColumns; ++sub) {
            const float t = (static_cast<float>(x) + (static_cast<float>(sub) + 0.5f) * invSub) * xScale;
            const size_t bin = std::min<size_t>(254u, static_cast<size_t>(t));
            const float frac = t - static_cast<float>(bin);

            struct ChannelTop {
                float y;
                int bit;
            };
            std::array<ChannelTop, 3> ch{};
            for (size_t c = 0; c < 3; ++c) {
                const double h0 = curves.heights[c][bin];
                const double h1 = curves.heights[c][bin + 1u];
                const float h = static_cast<float>(h0 + (h1 - h0) * static_cast<double>(frac));
                ch[c] = {(1.0f - h) * heightF, 1 << static_cast<int>(c)};
            }
            if (ch[0].y > ch[1].y) std::swap(ch[0], ch[1]);
            if (ch[1].y > ch[2].y) std::swap(ch[1], ch[2]);
            if (ch[0].y > ch[1].y) std::swap(ch[0], ch[1]);

            // 从顶到底（对应高度从高到低）最多三段，避免任何重叠累加或竖缝。
            addBand(ch[0].y, ch[1].y, ch[0].bit);
            addBand(ch[1].y, ch[2].y, ch[0].bit | ch[1].bit);
            addBand(ch[2].y, heightF, 7);
        }

        for (int row = 0; row < height; ++row) {
            const size_t idx = static_cast<size_t>(row);
            const float cov = sumCov[idx];
            if (cov <= 0.0f) {
                continue;
            }
            const int a = std::clamp(static_cast<int>(cov * 255.0f * alphaScale + 0.5f), 0, 255);
            const int r = std::clamp(static_cast<int>(sumR[idx] * alphaScale + 0.5f), 0, a);
            const int g = std::clamp(static_cast<int>(sumG[idx] * alphaScale + 0.5f), 0, a);
            const int b = std::clamp(static_cast<int>(sumB[idx] * alphaScale + 0.5f), 0, a);
            reinterpret_cast<QRgb*>(image.scanLine(row))[x] = qRgba(r, g, b, a);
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

    const SolidHistogramCurves curves = computeSolidHistogramCurves(rgbBins_);
    if (!curves.hasData) {
        return;
    }

    // Qt 按 HiDPI 缩放画家矩阵，设备比例保持为 1，此处从矩阵读取实际缩放倍数。
    const qreal dpr = std::max<qreal>(1.0, painter->deviceTransform().m11());
    QImage curveImage = renderCurves(curves, plotW, plotH, dpr);
    curveImage.setDevicePixelRatio(dpr);
    painter->drawImage(QRectF(padX, padTop, plotW, plotH), curveImage);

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
