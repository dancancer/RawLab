#include "ToneCurveCanvasItem.h"
#include "HistogramCurves.h"
#include "../Bridge/Ui/LocalMaskCurveController.h"
#include "../Bridge/Ui/ToneCurveController.h"

#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPen>

#include <algorithm>
#include <cmath>

namespace rawlab {
namespace {

QColor curveStrokeColor(ToneCurveChannel ch) {
    switch (ch) {
        case ToneCurveChannel::Red: return QColor(245, 92, 87);
        case ToneCurveChannel::Green: return QColor(87, 219, 112);
        case ToneCurveChannel::Blue: return QColor(97, 158, 250);
        case ToneCurveChannel::Rgb:
        default: return QColor(255, 255, 255);
    }
}

void fillHistogramPolygon(QPainter& p, const std::array<double, 256>& heights, const QSize& size, const QColor& color) {
    bool anyPositive = false;
    for (double h : heights) {
        if (h > 0.0) { anyPositive = true; break; }
    }
    if (!anyPositive) return;
    const qreal w = static_cast<qreal>(size.width());
    const qreal h = static_cast<qreal>(size.height());
    const qreal scaleX = w / 255.0;
    QPainterPath path;
    path.moveTo(0.0, h);
    for (size_t i = 0; i < 256u; ++i) {
        path.lineTo(static_cast<qreal>(i) * scaleX, (1.0 - static_cast<qreal>(heights[i])) * h);
    }
    path.lineTo(w, h);
    path.closeSubpath();
    p.fillPath(path, color);
}

QImage renderHistogramBackdropImage(const SolidHistogramCurves& curves, ToneCurveChannel ch, const QSize& pxSize) {
    QImage img(pxSize, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    if (!curves.hasData || pxSize.width() <= 0 || pxSize.height() <= 0) return img;

    if (ch == ToneCurveChannel::Rgb) {
        QImage layer(pxSize, QImage::Format_ARGB32_Premultiplied);
        layer.fill(Qt::transparent);
        {
            QPainter lp(&layer);
            lp.setRenderHint(QPainter::Antialiasing, true);
            lp.setPen(Qt::NoPen);
            const QColor softGray(170, 170, 176, 115);
            for (size_t c = 0; c < 3u; ++c) {
                fillHistogramPolygon(lp, curves.heights[c], pxSize, softGray);
            }
            std::array<double, 256> env{};
            for (size_t i = 0; i < 256u; ++i) {
                env[i] = std::min({curves.heights[0][i], curves.heights[1][i], curves.heights[2][i]});
            }
            fillHistogramPolygon(lp, env, pxSize, QColor(196, 196, 202, 115));
        }
        QPainter out(&img);
        out.setOpacity(0.20);
        out.drawImage(0, 0, layer);
        return img;
    }

    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    if (ch == ToneCurveChannel::Red) {
        fillHistogramPolygon(p, curves.heights[0], pxSize, QColor(204, 78, 70, 51));
    } else if (ch == ToneCurveChannel::Green) {
        fillHistogramPolygon(p, curves.heights[1], pxSize, QColor(84, 166, 92, 51));
    } else {
        fillHistogramPolygon(p, curves.heights[2], pxSize, QColor(70, 122, 204, 56));
    }
    return img;
}

}  // namespace

void ToneCurveCanvasItem::drawChannelCornerTint(QPainter* painter, const QRectF& plot, ToneCurveChannel ch) const {
    if (ch == ToneCurveChannel::Rgb || plot.width() <= 0.0 || plot.height() <= 0.0) return;
    QColor topLeft;
    QColor bottomRight;
    if (ch == ToneCurveChannel::Red) {
        topLeft = QColor::fromRgbF(0.92f, 0.28f, 0.26f, 0.16f);
        bottomRight = QColor::fromRgbF(0.20f, 0.78f, 0.84f, 0.16f);
    } else if (ch == ToneCurveChannel::Green) {
        topLeft = QColor::fromRgbF(0.26f, 0.82f, 0.36f, 0.16f);
        bottomRight = QColor::fromRgbF(0.86f, 0.28f, 0.78f, 0.16f);
    } else {
        topLeft = QColor::fromRgbF(0.28f, 0.52f, 0.96f, 0.16f);
        bottomRight = QColor::fromRgbF(0.92f, 0.80f, 0.22f, 0.16f);
    }

    QPainterPath upperTri;
    upperTri.moveTo(plot.topLeft());
    upperTri.lineTo(plot.topRight());
    upperTri.lineTo(plot.bottomLeft());
    upperTri.closeSubpath();
    QLinearGradient g1(plot.topLeft(), plot.center());
    g1.setColorAt(0.0, topLeft);
    g1.setColorAt(1.0, Qt::transparent);
    painter->fillPath(upperTri, g1);

    QPainterPath lowerTri;
    lowerTri.moveTo(plot.bottomRight());
    lowerTri.lineTo(plot.bottomLeft());
    lowerTri.lineTo(plot.topRight());
    lowerTri.closeSubpath();
    QLinearGradient g2(plot.bottomRight(), plot.center());
    g2.setColorAt(0.0, bottomRight);
    g2.setColorAt(1.0, Qt::transparent);
    painter->fillPath(lowerTri, g2);
}

void ToneCurveCanvasItem::drawHistogramBackdrop(QPainter* painter, const QRectF& plot, ToneCurveChannel ch) const {
    if (!controller_) return;
    const auto frame = controller_->latestFrame();
    if (!frame || !frame->hasHistogram) return;

    const qreal dpr = std::max<qreal>(1.0, painter->deviceTransform().m11());
    const QSize pxSize(std::max(1, qRound(plot.width() * dpr)), std::max(1, qRound(plot.height() * dpr)));
    const int chIdx = static_cast<int>(ch);
    if (!cachedHistHasData_ || cachedHistChannel_ != chIdx ||
        cachedHistPixelSize_ != pxSize || cachedHistBins_ != frame->rgbBins) {
        const SolidHistogramCurves curves = computeSolidHistogramCurves(frame->rgbBins);
        cachedHistBins_ = frame->rgbBins;
        cachedHistChannel_ = chIdx;
        cachedHistPixelSize_ = pxSize;
        cachedHistImage_ = renderHistogramBackdropImage(curves, ch, pxSize);
        cachedHistImage_.setDevicePixelRatio(dpr);
        cachedHistHasData_ = true;
    }
    if (!cachedHistImage_.isNull()) {
        painter->drawImage(plot, cachedHistImage_);
    }
}

void ToneCurveCanvasItem::drawParametricBandHighlight(
    QPainter* painter,
    const QRectF& plot,
    const ToneCurveState& tc,
    double legacyPct
) const {
    const auto* ui = curveUi();
    if (!ui || ui->activeBand() < 0 || ui->activeBand() > 3) return;
    const auto band = static_cast<ToneCurveParametricBand>(ui->activeBand());
    const auto [loX, hiX] = parametricBandInterval(tc.parametric, band);
    const qreal x0 = plot.left() + loX * plot.width();
    const qreal x1 = plot.left() + hiX * plot.width();
    if (x1 > x0) {
        painter->fillRect(QRectF(x0, plot.top(), x1 - x0, plot.height()), QColor(255, 255, 255, 14));
    }

    ToneCurveState lowState = tc;
    lowState.parametric = settingParametricBand(tc.parametric, band, -100.0);
    ToneCurveState highState = tc;
    highState.parametric = settingParametricBand(tc.parametric, band, 100.0);
    const auto lowSamples = sampleDisplayToneCurve(lowState, ToneCurveChannel::Rgb, true, legacyPct, false, 65);
    const auto highSamples = sampleDisplayToneCurve(highState, ToneCurveChannel::Rgb, true, legacyPct, false, 65);
    if (highSamples.size() >= 2u && lowSamples.size() == highSamples.size()) {
        QPainterPath env;
        env.moveTo(normToPixel(highSamples[0].x, highSamples[0].y, plot));
        for (size_t i = 1; i < highSamples.size(); ++i) {
            env.lineTo(normToPixel(highSamples[i].x, highSamples[i].y, plot));
        }
        for (size_t i = lowSamples.size(); i-- > 0;) {
            env.lineTo(normToPixel(lowSamples[i].x, lowSamples[i].y, plot));
        }
        env.closeSubpath();
        painter->fillPath(env, QColor(255, 255, 255, 23));
    }
}

void ToneCurveCanvasItem::drawGridAndBaseline(
    QPainter* painter,
    const QRectF& plot,
    const ToneCurveParametricState& param
) const {
    painter->setPen(QPen(QColor(255, 255, 255, 36), 1.0));
    for (int i = 0; i <= 4; ++i) {
        const qreal gx = plot.left() + plot.width() * (static_cast<qreal>(i) / 4.0);
        const qreal gy = plot.top() + plot.height() * (static_cast<qreal>(i) / 4.0);
        painter->drawLine(QPointF(gx, plot.top()), QPointF(gx, plot.bottom()));
        painter->drawLine(QPointF(plot.left(), gy), QPointF(plot.right(), gy));
    }

    if (!localMaskMode_ && parametricMode_) {
        QPen splitPen(QColor(255, 255, 255, 76), 1.0, Qt::CustomDashLine);
        splitPen.setDashPattern({2.0, 3.0});
        painter->setPen(splitPen);
        const double splits[3] = {param.splitShadow, param.splitMidtone, param.splitHighlight};
        for (double s : splits) {
            const qreal sx = plot.left() + std::clamp(s, 0.0, 1.0) * plot.width();
            painter->drawLine(QPointF(sx, plot.top()), QPointF(sx, plot.bottom()));
        }
    }

    painter->setPen(QPen(QColor(255, 255, 255, 76), 1.0));
    painter->drawLine(plot.bottomLeft(), plot.topRight());
}

void ToneCurveCanvasItem::drawActiveCurve(
    QPainter* painter,
    const QRectF& plot,
    const std::vector<ToneCurvePoint>& samples,
    const QColor& stroke
) const {
    if (samples.size() < 2u) return;
    QPainterPath path;
    path.moveTo(normToPixel(samples[0].x, samples[0].y, plot));
    for (size_t i = 1; i < samples.size(); ++i) {
        path.lineTo(normToPixel(samples[i].x, samples[i].y, plot));
    }
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(QColor(0, 0, 0, 115), 3.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->drawPath(path);
    painter->setPen(QPen(stroke, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->drawPath(path);
}

void ToneCurveCanvasItem::drawPointHandlesAndHover(
    QPainter* painter,
    const QRectF& plot,
    const ToneCurveShape& rawShape,
    double legacyPct,
    const std::vector<ToneCurvePoint>& samples,
    const QColor& stroke
) const {
    const bool hasUnconvertedLegacy = (rawShape.mode == ToneCurveMode::Legacy && std::abs(legacyPct) > 1e-6);
    std::vector<ToneCurvePoint> pts;
    if (rawShape.mode == ToneCurveMode::Custom) {
        pts = rawShape.points;
    } else if (!hasUnconvertedLegacy) {
        pts = ToneCurveShape::identityCustom().points;
    }

    int selected = -1;
    bool hasHover = false;
    double hoverVal = 0.0;
    if (localMaskMode_) {
        if (const auto* mui = maskCurveUi()) {
            selected = mui->selectedPoint();
            hasHover = mui->hasHover();
            hoverVal = mui->hoverX();
        }
    } else if (const auto* ui = curveUi()) {
        selected = !hasUnconvertedLegacy ? ui->selectedPoint() : -1;
        hasHover = ui->hasHover();
        hoverVal = ui->hoverX();
    }

    for (size_t i = 0; i < pts.size(); ++i) {
        const bool isSel = (static_cast<int>(i) == selected);
        const QPointF center = normToPixel(pts[i].x, pts[i].y, plot);
        const qreal radius = isSel ? 5.5 : 3.8;
        painter->setPen(QPen(QColor(0, 0, 0, 217), 1.2));
        painter->setBrush(isSel ? QColor(242, 206, 72) : stroke);
        painter->drawEllipse(center, radius, radius);
    }

    if (hasHover && std::isfinite(hoverVal)) {
        const double hx = std::clamp(hoverVal, 0.0, 1.0);
        const double hy = interpolateSampledCurveY(samples, hx);
        const QPointF hoverCenter = normToPixel(hx, hy, plot);
        bool overlaps = false;
        for (const auto& pt : pts) {
            const QPointF c = normToPixel(pt.x, pt.y, plot);
            if (std::hypot(c.x() - hoverCenter.x(), c.y() - hoverCenter.y()) <= 8.0) {
                overlaps = true;
                break;
            }
        }
        if (!overlaps) {
            painter->setBrush(Qt::NoBrush);
            painter->setPen(QPen(QColor(0, 0, 0, 217), 2.6));
            painter->drawEllipse(hoverCenter, 4.0, 4.0);
            painter->setPen(QPen(stroke, 1.5));
            painter->drawEllipse(hoverCenter, 4.0, 4.0);
        }
    }
}

void ToneCurveCanvasItem::drawSplitTriangles(
    QPainter* painter,
    const QRectF& plot,
    const ToneCurveParametricState& param
) const {
    const auto* ui = curveUi();
    const int selSplit = ui ? ui->selectedSplit() : -1;
    const double splits[3] = {param.splitShadow, param.splitMidtone, param.splitHighlight};
    for (int i = 0; i < 3; ++i) {
        const qreal sx = plot.left() + std::clamp(splits[i], 0.0, 1.0) * plot.width();
        QPainterPath tri;
        tri.moveTo(sx, plot.bottom() - 3.5);
        tri.lineTo(sx - 5.2, plot.bottom() + 4.8);
        tri.lineTo(sx + 5.2, plot.bottom() + 4.8);
        tri.closeSubpath();
        painter->setPen(QPen(QColor(0, 0, 0, 217), 1.0));
        painter->setBrush(selSplit == i ? QColor(242, 206, 72) : QColor(214, 214, 218));
        painter->drawPath(tri);
    }
}

void ToneCurveCanvasItem::paint(QPainter* painter) {
    if (!painter || width() < 4.0 || height() < 4.0) return;
    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setOpacity(interactiveEnabled_ ? 1.0 : 0.4);

    const QRectF bounds(0.5, 0.5, width() - 1.0, height() - 1.0);
    const QColor borderColor = hasActiveFocus() ? QColor(242, 206, 72, 165) : QColor(255, 255, 255, 26);
    painter->setPen(QPen(borderColor, 1.0));
    painter->setBrush(QColor(22, 23, 27));
    painter->drawRoundedRect(bounds, 6.0, 6.0);

    const QRectF plot = plotRect();
    const bool isParamView = !localMaskMode_ && parametricMode_;
    const ToneCurveChannel viewCh = (localMaskMode_ || isParamView)
        ? ToneCurveChannel::Rgb
        : channelFromIndex(activeChannel_);

    ToneCurveState tc{};
    double legacyPct = 0.0;
    if (localMaskMode_) {
        if (const auto* mui = maskCurveUi()) {
            tc.master = mui->activeShape();
        }
    } else if (controller_) {
        tc = controller_->darkroomState().params.toneCurve;
        if (isParamView || activeChannel_ == 0) {
            legacyPct = static_cast<double>(controller_->darkroomState().params.sCurve) * 100.0;
        }
    }

    if (!isParamView && viewCh != ToneCurveChannel::Rgb) {
        drawChannelCornerTint(painter, plot, viewCh);
    }
    drawHistogramBackdrop(painter, plot, viewCh);
    if (isParamView) {
        drawParametricBandHighlight(painter, plot, tc, legacyPct);
    }
    drawGridAndBaseline(painter, plot, tc.parametric);

    const std::vector<ToneCurvePoint> samples = sampleDisplayToneCurve(
        tc, viewCh, isParamView, legacyPct, false, 257
    );
    const QColor stroke = curveStrokeColor(viewCh);
    drawActiveCurve(painter, plot, samples, stroke);

    if (!isParamView) {
        drawPointHandlesAndHover(painter, plot, tc.shape(viewCh), legacyPct, samples, stroke);
    } else {
        drawSplitTriangles(painter, plot, tc.parametric);
    }
}

}  // namespace rawlab
