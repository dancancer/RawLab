#include "LocalMaskTypes.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace rawlab {
namespace {

constexpr double kPi = 3.14159265358979323846;

template <typename Mapper>
std::optional<ProjectedPoint> tryExtrapolateAt(
    double x,
    double y,
    double ax,
    double ay,
    double eps,
    const Mapper& mapper
) noexcept {
    const auto o0 = mapper(ax, ay);
    if (!o0.has_value()) return std::nullopt;

    auto diffAxis = [&](bool alongX, double& outStep) noexcept -> std::optional<ProjectedPoint> {
        const double steps[4] = {eps, -eps, eps * 0.25, -eps * 0.25};
        for (double s : steps) {
            const auto pt = alongX ? mapper(ax + s, ay) : mapper(ax, ay + s);
            if (pt.has_value()) {
                outStep = s;
                return pt;
            }
        }
        return std::nullopt;
    };

    double stepX = 0.0;
    double stepY = 0.0;
    const auto ox = diffAxis(true, stepX);
    const auto oy = diffAxis(false, stepY);
    if (!ox.has_value() || !oy.has_value() || std::abs(stepX) < 1e-12 || std::abs(stepY) < 1e-12) {
        return std::nullopt;
    }
    const double dx = x - ax;
    const double dy = y - ay;
    return ProjectedPoint{
        o0->x + ((ox->x - o0->x) / stepX) * dx + ((oy->x - o0->x) / stepY) * dy,
        o0->y + ((ox->y - o0->y) / stepX) * dx + ((oy->y - o0->y) / stepY) * dy
    };
}

template <typename Mapper>
std::optional<ProjectedPoint> findVisibleSourceAnchor(
    uint32_t srcW,
    uint32_t srcH,
    const sony2fuji_geometry_config& gCfg,
    const sony2fuji_perspective_config& pCfg,
    const Mapper& forwardMapper
) noexcept {
    static constexpr double kProbes[5][2] = {
        {0.5, 0.5}, {0.35, 0.35}, {0.65, 0.35}, {0.35, 0.65}, {0.65, 0.65}
    };
    for (const auto& p : kProbes) {
        double sx = 0.0;
        double sy = 0.0;
        int32_t valid = 0;
        if (sony2fuji_geometry_output_norm_to_source_norm(srcW, srcH, &gCfg, &pCfg, p[0], p[1], &sx, &sy, &valid) ==
                SONY2FUJI_STATUS_OK &&
            valid != 0 && std::isfinite(sx) && std::isfinite(sy) && forwardMapper(sx, sy).has_value()) {
            return ProjectedPoint{sx, sy};
        }
    }
    return std::nullopt;
}

template <typename Mapper>
std::optional<ProjectedPoint> mapWithJacobianExtrapolation(
    double x,
    double y,
    const Mapper& mapper,
    double anchorMin,
    double anchorMax,
    std::optional<ProjectedPoint> visibleAnchor = std::nullopt
) noexcept {
    if (!std::isfinite(x) || !std::isfinite(y)) return std::nullopt;
    if (const auto direct = mapper(x, y); direct.has_value()) {
        return direct;
    }
    constexpr double kEps = 0.01;
    const double ax = std::clamp(x, anchorMin, anchorMax);
    const double ay = std::clamp(y, anchorMin, anchorMax);
    if (const auto ext = tryExtrapolateAt(x, y, ax, ay, kEps, mapper); ext.has_value()) {
        return ext;
    }
    const ProjectedPoint fallbackAnchor = visibleAnchor.value_or(ProjectedPoint{0.5, 0.5});
    if (mapper(fallbackAnchor.x, fallbackAnchor.y).has_value()) {
        double lo = 0.0;
        double hi = 1.0;
        for (int i = 0; i < 8; ++i) {
            const double mid = 0.5 * (lo + hi);
            const double mx = fallbackAnchor.x + (x - fallbackAnchor.x) * mid;
            const double my = fallbackAnchor.y + (y - fallbackAnchor.y) * mid;
            if (mapper(mx, my).has_value()) lo = mid;
            else hi = mid;
        }
        const double bx = fallbackAnchor.x + (x - fallbackAnchor.x) * lo;
        const double by = fallbackAnchor.y + (y - fallbackAnchor.y) * lo;
        if (const auto edgeExt = tryExtrapolateAt(x, y, bx, by, kEps, mapper); edgeExt.has_value()) {
            return edgeExt;
        }
        if (const auto centerExt = tryExtrapolateAt(x, y, fallbackAnchor.x, fallbackAnchor.y, kEps, mapper);
            centerExt.has_value()) {
            return centerExt;
        }
    }
    return std::nullopt;
}

}  // namespace

std::pair<uint32_t, uint32_t> inferSourceSizeForGeometry(
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry
) noexcept {
    const uint32_t w = std::max<uint32_t>(1u, outputWidth);
    const uint32_t h = std::max<uint32_t>(1u, outputHeight);
    if (geometry.isDefault()) {
        return {w, h};
    }
    const sony2fuji_geometry_config gCfg = geometry.toFfiGeometryConfig();
    const sony2fuji_perspective_config pCfg = geometry.toFfiPerspectiveConfig();
    uint32_t srcW = 0u;
    uint32_t srcH = 0u;
    if (sony2fuji_geometry_infer_source_size(w, h, &gCfg, &pCfg, &srcW, &srcH) == SONY2FUJI_STATUS_OK &&
        srcW > 0u && srcH > 0u) {
        return {srcW, srcH};
    }
    return {w, h};
}

ProjectedPoint projectSourceNormToOutputNorm(
    double srcX,
    double srcY,
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry
) noexcept {
    if (geometry.isDefault()) {
        return ProjectedPoint{srcX, srcY};
    }
    const auto [srcW, srcH] = inferSourceSizeForGeometry(outputWidth, outputHeight, geometry);
    const sony2fuji_geometry_config gCfg = geometry.toFfiGeometryConfig();
    const sony2fuji_perspective_config pCfg = geometry.toFfiPerspectiveConfig();
    const auto mapper = [&](double px, double py) noexcept -> std::optional<ProjectedPoint> {
        double ox = 0.0;
        double oy = 0.0;
        int32_t valid = 0;
        if (sony2fuji_geometry_source_norm_to_output_norm(srcW, srcH, &gCfg, &pCfg, px, py, &ox, &oy, &valid) ==
                SONY2FUJI_STATUS_OK &&
            valid != 0 && std::isfinite(ox) && std::isfinite(oy)) {
            return ProjectedPoint{ox, oy};
        }
        return std::nullopt;
    };
    const auto visibleAnchor = findVisibleSourceAnchor(srcW, srcH, gCfg, pCfg, mapper);
    const auto mapped = mapWithJacobianExtrapolation(srcX, srcY, mapper, 0.01, 0.99, visibleAnchor);
    return mapped.value_or(ProjectedPoint{srcX, srcY});
}

ProjectedPoint projectOutputNormToSourceNorm(
    double outX,
    double outY,
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry
) noexcept {
    if (geometry.isDefault()) {
        return ProjectedPoint{outX, outY};
    }
    const auto [srcW, srcH] = inferSourceSizeForGeometry(outputWidth, outputHeight, geometry);
    const sony2fuji_geometry_config gCfg = geometry.toFfiGeometryConfig();
    const sony2fuji_perspective_config pCfg = geometry.toFfiPerspectiveConfig();
    const auto mapper = [&](double px, double py) noexcept -> std::optional<ProjectedPoint> {
        double sx = 0.0;
        double sy = 0.0;
        int32_t valid = 0;
        if (sony2fuji_geometry_output_norm_to_source_norm(srcW, srcH, &gCfg, &pCfg, px, py, &sx, &sy, &valid) ==
                SONY2FUJI_STATUS_OK &&
            valid != 0 && std::isfinite(sx) && std::isfinite(sy)) {
            return ProjectedPoint{sx, sy};
        }
        return std::nullopt;
    };
    const auto mapped = mapWithJacobianExtrapolation(outX, outY, mapper, 0.02, 0.98);
    return mapped.value_or(ProjectedPoint{outX, outY});
}

double projectSourceNormRadiusToCanvas(
    double srcX,
    double srcY,
    double srcRadiusNorm,
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry,
    double canvasWidth,
    double canvasHeight
) noexcept {
    const auto [srcW, srcH] = inferSourceSizeForGeometry(outputWidth, outputHeight, geometry);
    const double srcMax = static_cast<double>(std::max(srcW, srcH));
    const double dx = srcRadiusNorm * srcMax / static_cast<double>(srcW);
    const double dy = srcRadiusNorm * srcMax / static_cast<double>(srcH);

    const ProjectedPoint o0 = projectSourceNormToOutputNorm(srcX, srcY, outputWidth, outputHeight, geometry);
    const ProjectedPoint o1 = projectSourceNormToOutputNorm(srcX + dx, srcY, outputWidth, outputHeight, geometry);
    const ProjectedPoint o2 = projectSourceNormToOutputNorm(srcX, srcY + dy, outputWidth, outputHeight, geometry);

    const double rx = std::hypot((o1.x - o0.x) * canvasWidth, (o1.y - o0.y) * canvasHeight);
    const double ry = std::hypot((o2.x - o0.x) * canvasWidth, (o2.y - o0.y) * canvasHeight);
    return std::max(3.0, 0.5 * (rx + ry));
}

std::vector<ProjectedPoint> projectRadialEllipsePoints(
    const RadialGradientMaskParams& radial,
    uint32_t outputWidth,
    uint32_t outputHeight,
    const GeometryState& geometry,
    int segments
) {
    const int n = std::max(8, segments);
    const double rad = static_cast<double>(radial.rotationDeg) * (kPi / 180.0);
    const double cs = std::cos(rad);
    const double sn = std::sin(rad);
    std::vector<ProjectedPoint> out;
    out.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const double theta = (2.0 * kPi * static_cast<double>(i)) / static_cast<double>(n);
        const double lx = std::cos(theta) * static_cast<double>(radial.radiusX);
        const double ly = std::sin(theta) * static_cast<double>(radial.radiusY);
        const double sx = static_cast<double>(radial.center.x) + lx * cs - ly * sn;
        const double sy = static_cast<double>(radial.center.y) + lx * sn + ly * cs;
        out.push_back(projectSourceNormToOutputNorm(sx, sy, outputWidth, outputHeight, geometry));
    }
    return out;
}

std::vector<MaskPoint> decimateMaskStrokePoints(const std::vector<MaskPoint>& points, size_t maxPoints) {
    if (points.size() <= maxPoints || maxPoints == 0u) return points;
    if (maxPoints == 1u) return {points.front()};
    if (maxPoints == 2u) return {points.front(), points.back()};
    std::vector<MaskPoint> out;
    out.reserve(maxPoints);
    out.push_back(points.front());
    const double step = static_cast<double>(points.size() - 1u) / static_cast<double>(maxPoints - 1u);
    for (size_t i = 1u; i + 1u < maxPoints; ++i) {
        size_t idx = static_cast<size_t>(std::llround(static_cast<double>(i) * step));
        idx = std::clamp<size_t>(idx, 1u, points.size() - 2u);
        out.push_back(points[idx]);
    }
    out.push_back(points.back());
    return out;
}

double stepLocalToolRadius(double current, bool increase, double minVal, double maxVal) noexcept {
    const double factor = increase ? 1.18 : (1.0 / 1.18);
    const double delta = increase
        ? std::max(0.002, current * (factor - 1.0))
        : -std::max(0.002, current * (1.0 - factor));
    const double rounded = std::round((current + delta) * 10000.0) / 10000.0;
    return std::clamp(rounded, minVal, maxVal);
}

double stepLocalToolFeather(double current, bool increase) noexcept {
    const double next = std::round((current + (increase ? 5.0 : -5.0)) * 10.0) / 10.0;
    return std::clamp(next, 0.0, 100.0);
}

}  // namespace rawlab
