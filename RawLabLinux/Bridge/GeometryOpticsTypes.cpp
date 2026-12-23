#include "GeometryOpticsTypes.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rawlab {
namespace {

inline double normZeroD(double v) noexcept {
    return v == 0.0 ? 0.0 : v;
}

inline float normZeroF(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

inline double roundDigitsD(double v, double scale) noexcept {
    if (!std::isfinite(v)) return 0.0;
    return normZeroD(std::round(v * scale) / scale);
}

inline float round4F(float v) noexcept {
    if (!std::isfinite(v)) return 0.0f;
    return normZeroF(static_cast<float>(std::round(static_cast<double>(v) * 10000.0) / 10000.0));
}

inline bool floatBitsEq(float a, float b) noexcept {
    uint32_t ua = 0u;
    uint32_t ub = 0u;
    const float na = normZeroF(a);
    const float nb = normZeroF(b);
    std::memcpy(&ua, &na, sizeof(ua));
    std::memcpy(&ub, &nb, sizeof(ub));
    return ua == ub;
}

inline double readNum(const QJsonObject& obj, const QString& primary, const QString& fallback, double def) {
    if (obj.contains(primary) && obj.value(primary).isDouble()) {
        return obj.value(primary).toDouble(def);
    }
    if (!fallback.isEmpty() && obj.contains(fallback) && obj.value(fallback).isDouble()) {
        return obj.value(fallback).toDouble(def);
    }
    return def;
}

inline bool readBool(const QJsonObject& obj, const QString& primary, const QString& fallback, bool def) {
    if (obj.contains(primary) && obj.value(primary).isBool()) {
        return obj.value(primary).toBool(def);
    }
    if (!fallback.isEmpty() && obj.contains(fallback) && obj.value(fallback).isBool()) {
        return obj.value(fallback).toBool(def);
    }
    return def;
}

void clampCropAxis(double& origin, double& span) noexcept {
    constexpr double kMin = GeometryState::kMinCropSpan;
    origin = std::isfinite(origin) ? std::clamp(origin, 0.0, 1.0 - kMin) : 0.0;
    span = std::isfinite(span) ? std::clamp(span, kMin, 1.0) : 1.0;
    origin = roundDigitsD(origin, 1e6);
    if (origin > 1.0 - kMin) {
        origin = roundDigitsD(1.0 - kMin, 1e6);
    }
    span = roundDigitsD(std::clamp(span, kMin, std::max(kMin, 1.0 - origin)), 1e6);

    auto exceedsBounds = [](double o, double s) noexcept {
        if (o + s > 1.0) return true;
        const float fo = static_cast<float>(o);
        const float fs = static_cast<float>(s);
        if (fo >= 1.0f || fs <= 0.0f) return true;
        return static_cast<double>(fo) + static_cast<double>(fs) > 1.0 + 1e-6;
    };

    int guard = 0;
    while (exceedsBounds(origin, span) && guard < 16) {
        if (span > kMin + 1e-6) {
            span = roundDigitsD(std::max(kMin, span - 1e-6), 1e6);
        } else if (origin >= 1e-6) {
            origin = roundDigitsD(std::max(0.0, origin - 1e-6), 1e6);
        } else {
            break;
        }
        ++guard;
    }
    origin = normZeroD(origin);
    span = normZeroD(span);
}

std::string sanitizeProfileId(const std::string& raw) {
    if (raw.empty()) return {};
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 511u));
    size_t i = 0u;
    while (i < raw.size()) {
        const unsigned char b0 = static_cast<unsigned char>(raw[i]);
        if (b0 < 0x80u) {
            ++i;
            if (b0 == 0 || (b0 < 32 && b0 != '\n') || b0 == 127) continue;
            if (out.size() + 1u > 511u) break;
            out.push_back(static_cast<char>(b0));
            continue;
        }
        size_t seqLen = 0u;
        if ((b0 & 0xE0u) == 0xC0u) seqLen = 2u;
        else if ((b0 & 0xF0u) == 0xE0u) seqLen = 3u;
        else if ((b0 & 0xF8u) == 0xF0u) seqLen = 4u;
        else { ++i; continue; }
        if (i + seqLen > raw.size()) break;
        bool validCont = true;
        for (size_t k = 1u; k < seqLen; ++k) {
            if ((static_cast<unsigned char>(raw[i + k]) & 0xC0u) != 0x80u) {
                validCont = false;
                break;
            }
        }
        if (!validCont) { ++i; continue; }
        if (out.size() + seqLen > 511u) break;
        out.append(raw, i, seqLen);
        i += seqLen;
    }
    return out;
}

}  // namespace

GeometryState GeometryState::normalized() const noexcept {
    GeometryState out = *this;
    clampCropAxis(out.cropX, out.cropWidth);
    clampCropAxis(out.cropY, out.cropHeight);
    out.quarterTurns = std::clamp(out.quarterTurns, 0, 3);
    out.straightenDegrees = roundDigitsD(
        std::clamp(std::isfinite(out.straightenDegrees) ? out.straightenDegrees : 0.0, kMinStraightenDeg, kMaxStraightenDeg),
        1e4
    );
    out.perspectiveHorizontal = roundDigitsD(
        std::clamp(std::isfinite(out.perspectiveHorizontal) ? out.perspectiveHorizontal : 0.0, kMinPerspective, kMaxPerspective),
        1e6
    );
    out.perspectiveVertical = roundDigitsD(
        std::clamp(std::isfinite(out.perspectiveVertical) ? out.perspectiveVertical : 0.0, kMinPerspective, kMaxPerspective),
        1e6
    );
    return out;
}

GeometryState GeometryState::uncroppedForFraming() const noexcept {
    GeometryState out = normalized();
    out.cropX = 0.0;
    out.cropY = 0.0;
    out.cropWidth = 1.0;
    out.cropHeight = 1.0;
    return out;
}

GeometryState GeometryState::rotatedByQuarterTurns(int deltaTurns) const noexcept {
    GeometryState cur = normalized();
    const int steps = ((deltaTurns % 4) + 4) % 4;
    for (int i = 0; i < steps; ++i) {
        GeometryState next = cur;
        next.quarterTurns = (cur.quarterTurns + 1) % 4;
        next.cropX = std::max(0.0, 1.0 - cur.cropY - cur.cropHeight);
        next.cropY = cur.cropX;
        next.cropWidth = cur.cropHeight;
        next.cropHeight = cur.cropWidth;
        cur = next.normalized();
    }
    return cur;
}

GeometryState GeometryState::toggledFlipHorizontal() const noexcept {
    GeometryState next = normalized();
    next.flipHorizontal = !next.flipHorizontal;
    next.cropX = std::max(0.0, 1.0 - next.cropX - next.cropWidth);
    return next.normalized();
}

GeometryState GeometryState::toggledFlipVertical() const noexcept {
    GeometryState next = normalized();
    next.flipVertical = !next.flipVertical;
    next.cropY = std::max(0.0, 1.0 - next.cropY - next.cropHeight);
    return next.normalized();
}

bool GeometryState::isCropDefault() const noexcept {
    const GeometryState n = normalized();
    return std::abs(n.cropX) <= 1e-6 &&
           std::abs(n.cropY) <= 1e-6 &&
           std::abs(n.cropWidth - 1.0) <= 1e-6 &&
           std::abs(n.cropHeight - 1.0) <= 1e-6;
}

bool GeometryState::isPerspectiveDefault() const noexcept {
    const GeometryState n = normalized();
    return std::abs(n.perspectiveHorizontal) <= 1e-6 &&
           std::abs(n.perspectiveVertical) <= 1e-6;
}

bool GeometryState::isDefault() const noexcept {
    const GeometryState n = normalized();
    return n.isCropDefault() &&
           n.quarterTurns == 0 &&
           !n.flipHorizontal &&
           !n.flipVertical &&
           std::abs(n.straightenDegrees) <= 1e-5 &&
           n.isPerspectiveDefault();
}

sony2fuji_geometry_config GeometryState::toFfiGeometryConfig() const noexcept {
    const GeometryState n = normalized();
    sony2fuji_geometry_config cfg{};
    cfg.version = SONY2FUJI_GEOMETRY_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.crop_x = static_cast<float>(n.cropX);
    cfg.crop_y = static_cast<float>(n.cropY);
    cfg.crop_width = static_cast<float>(n.cropWidth);
    cfg.crop_height = static_cast<float>(n.cropHeight);
    cfg.quarter_turns = n.quarterTurns;
    cfg.flip_horizontal = n.flipHorizontal ? 1 : 0;
    cfg.flip_vertical = n.flipVertical ? 1 : 0;
    cfg.straighten_degrees = static_cast<float>(n.straightenDegrees);
    return cfg;
}

sony2fuji_perspective_config GeometryState::toFfiPerspectiveConfig() const noexcept {
    const GeometryState n = normalized();
    sony2fuji_perspective_config cfg{};
    cfg.version = SONY2FUJI_PERSPECTIVE_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.horizontal = static_cast<float>(n.perspectiveHorizontal);
    cfg.vertical = static_cast<float>(n.perspectiveVertical);
    return cfg;
}

bool GeometryState::computeOutputSize(
    uint32_t sourceWidth,
    uint32_t sourceHeight,
    uint32_t& outWidth,
    uint32_t& outHeight
) const noexcept {
    outWidth = 0u;
    outHeight = 0u;
    if (sourceWidth == 0u || sourceHeight == 0u) return false;
    const sony2fuji_geometry_config g = toFfiGeometryConfig();
    const sony2fuji_perspective_config p = toFfiPerspectiveConfig();
    return sony2fuji_geometry_output_size(sourceWidth, sourceHeight, &g, &p, &outWidth, &outHeight) == SONY2FUJI_STATUS_OK &&
           outWidth > 0u && outHeight > 0u;
}

bool GeometryState::computeUncroppedCanvasSize(
    uint32_t sourceWidth,
    uint32_t sourceHeight,
    uint32_t& outWidth,
    uint32_t& outHeight
) const noexcept {
    return uncroppedForFraming().computeOutputSize(sourceWidth, sourceHeight, outWidth, outHeight);
}

QJsonObject GeometryState::toStoreJson() const {
    const GeometryState n = normalized();
    QJsonObject obj;
    obj.insert(QStringLiteral("cropX"), n.cropX);
    obj.insert(QStringLiteral("cropY"), n.cropY);
    obj.insert(QStringLiteral("cropWidth"), n.cropWidth);
    obj.insert(QStringLiteral("cropHeight"), n.cropHeight);
    obj.insert(QStringLiteral("quarterTurns"), n.quarterTurns);
    obj.insert(QStringLiteral("flipHorizontal"), n.flipHorizontal);
    obj.insert(QStringLiteral("flipVertical"), n.flipVertical);
    obj.insert(QStringLiteral("straightenDegrees"), n.straightenDegrees);
    obj.insert(QStringLiteral("perspectiveHorizontal"), n.perspectiveHorizontal);
    obj.insert(QStringLiteral("perspectiveVertical"), n.perspectiveVertical);
    return obj;
}

GeometryState GeometryState::fromStoreJson(const QJsonObject& obj) {
    GeometryState g{};
    g.cropX = readNum(obj, QStringLiteral("cropX"), QStringLiteral("crop_x"), 0.0);
    g.cropY = readNum(obj, QStringLiteral("cropY"), QStringLiteral("crop_y"), 0.0);
    g.cropWidth = readNum(obj, QStringLiteral("cropWidth"), QStringLiteral("crop_width"), 1.0);
    g.cropHeight = readNum(obj, QStringLiteral("cropHeight"), QStringLiteral("crop_height"), 1.0);
    const double qt = readNum(obj, QStringLiteral("quarterTurns"), QStringLiteral("quarter_turns"), 0.0);
    g.quarterTurns = static_cast<int32_t>(std::lround(std::isfinite(qt) ? std::clamp(qt, 0.0, 3.0) : 0.0));
    g.flipHorizontal = readBool(obj, QStringLiteral("flipHorizontal"), QStringLiteral("flip_horizontal"), false);
    g.flipVertical = readBool(obj, QStringLiteral("flipVertical"), QStringLiteral("flip_vertical"), false);
    g.straightenDegrees = readNum(obj, QStringLiteral("straightenDegrees"), QStringLiteral("straighten_degrees"), 0.0);
    g.perspectiveHorizontal = readNum(obj, QStringLiteral("perspectiveHorizontal"), QStringLiteral("perspective_horizontal"), 0.0);
    g.perspectiveVertical = readNum(obj, QStringLiteral("perspectiveVertical"), QStringLiteral("perspective_vertical"), 0.0);
    return g.normalized();
}

QJsonObject GeometryState::toCanonicalRecipeJson() const {
    const GeometryState n = normalized();
    QJsonObject crop;
    crop.insert(QStringLiteral("x"), n.cropX);
    crop.insert(QStringLiteral("y"), n.cropY);
    crop.insert(QStringLiteral("width"), n.cropWidth);
    crop.insert(QStringLiteral("height"), n.cropHeight);

    QJsonObject persp;
    persp.insert(QStringLiteral("horizontal"), n.perspectiveHorizontal);
    persp.insert(QStringLiteral("vertical"), n.perspectiveVertical);

    QJsonObject obj;
    obj.insert(QStringLiteral("crop"), crop);
    obj.insert(QStringLiteral("quarter_turns"), n.quarterTurns);
    obj.insert(QStringLiteral("flip_horizontal"), n.flipHorizontal);
    obj.insert(QStringLiteral("flip_vertical"), n.flipVertical);
    obj.insert(QStringLiteral("straighten_degrees"), n.straightenDegrees);
    obj.insert(QStringLiteral("perspective"), persp);
    return obj;
}

QVariantMap GeometryState::toVariantMap() const {
    const GeometryState n = normalized();
    QVariantMap m;
    m.insert(QStringLiteral("cropX"), n.cropX);
    m.insert(QStringLiteral("cropY"), n.cropY);
    m.insert(QStringLiteral("cropWidth"), n.cropWidth);
    m.insert(QStringLiteral("cropHeight"), n.cropHeight);
    m.insert(QStringLiteral("quarterTurns"), n.quarterTurns);
    m.insert(QStringLiteral("flipHorizontal"), n.flipHorizontal);
    m.insert(QStringLiteral("flipVertical"), n.flipVertical);
    m.insert(QStringLiteral("straightenDegrees"), n.straightenDegrees);
    m.insert(QStringLiteral("perspectiveHorizontal"), n.perspectiveHorizontal);
    m.insert(QStringLiteral("perspectiveVertical"), n.perspectiveVertical);
    m.insert(QStringLiteral("isDefault"), n.isDefault());
    m.insert(QStringLiteral("isCropDefault"), n.isCropDefault());
    m.insert(QStringLiteral("isPerspectiveDefault"), n.isPerspectiveDefault());
    return m;
}

bool GeometryState::operator==(const GeometryState& other) const noexcept {
    const GeometryState a = normalized();
    const GeometryState b = other.normalized();
    return std::abs(a.cropX - b.cropX) < 5e-7 &&
           std::abs(a.cropY - b.cropY) < 5e-7 &&
           std::abs(a.cropWidth - b.cropWidth) < 5e-7 &&
           std::abs(a.cropHeight - b.cropHeight) < 5e-7 &&
           a.quarterTurns == b.quarterTurns &&
           a.flipHorizontal == b.flipHorizontal &&
           a.flipVertical == b.flipVertical &&
           std::abs(a.straightenDegrees - b.straightenDegrees) < 5e-5 &&
           std::abs(a.perspectiveHorizontal - b.perspectiveHorizontal) < 5e-7 &&
           std::abs(a.perspectiveVertical - b.perspectiveVertical) < 5e-7;
}

std::optional<double> resolveCropAspectRatio(
    CropAspectPreset preset,
    double canvasWidth,
    double canvasHeight,
    std::optional<double> lockedRatio,
    bool swapped
) noexcept {
    if (canvasWidth <= 0.0 || canvasHeight <= 0.0) return std::nullopt;
    std::optional<double> ratio;
    if (lockedRatio.has_value() && std::isfinite(*lockedRatio) && *lockedRatio > 0.0) {
        ratio = *lockedRatio;
    } else {
        switch (preset) {
            case CropAspectPreset::Original: ratio = canvasWidth / canvasHeight; break;
            case CropAspectPreset::Square: ratio = 1.0; break;
            case CropAspectPreset::ThreeTwo: ratio = 3.0 / 2.0; break;
            case CropAspectPreset::FourThree: ratio = 4.0 / 3.0; break;
            case CropAspectPreset::SixteenNine: ratio = 16.0 / 9.0; break;
            case CropAspectPreset::Free:
            default: return std::nullopt;
        }
    }
    if (!ratio.has_value() || !std::isfinite(*ratio) || *ratio <= 0.0) return std::nullopt;
    return swapped ? (1.0 / *ratio) : *ratio;
}

GeometryState fitCropRectToAspect(
    const GeometryState& base,
    std::optional<double> aspectRatio,
    double canvasWidth,
    double canvasHeight,
    bool preserveArea
) noexcept {
    GeometryState cur = base.normalized();
    if (!aspectRatio.has_value() || !std::isfinite(*aspectRatio) || *aspectRatio <= 0.0 ||
        canvasWidth <= 0.0 || canvasHeight <= 0.0) {
        return cur;
    }
    const double n = (*aspectRatio) * canvasHeight / canvasWidth;
    if (!std::isfinite(n) || n <= 1e-6) return cur;
    const double cx = std::clamp(cur.cropX + cur.cropWidth * 0.5, 0.01, 0.99);
    const double cy = std::clamp(cur.cropY + cur.cropHeight * 0.5, 0.01, 0.99);
    const double maxW = 2.0 * std::min(cx, 1.0 - cx);
    const double maxH = 2.0 * std::min(cy, 1.0 - cy);
    double w = std::min(maxW, maxH * n);
    if (preserveArea) {
        w = std::min(w, std::sqrt(std::max(0.0, cur.cropWidth * cur.cropHeight * n)));
    }
    const double minW = std::min(w, std::max(GeometryState::kMinCropSpan, GeometryState::kMinCropSpan * n));
    w = std::clamp(w, minW, std::max(minW, maxW));
    const double h = w / n;
    cur.cropX = cx - w * 0.5;
    cur.cropY = cy - h * 0.5;
    cur.cropWidth = w;
    cur.cropHeight = h;
    return cur.normalized();
}

GeometryState dragCropRect(
    const GeometryState& baseline,
    CropHandle handle,
    double normDx,
    double normDy,
    double canvasWidth,
    double canvasHeight,
    std::optional<double> aspectRatio
) noexcept {
    GeometryState cur = baseline.normalized();
    if (handle == CropHandle::None || !std::isfinite(normDx) || !std::isfinite(normDy)) {
        return cur;
    }
    if (handle == CropHandle::Move) {
        cur.cropX = std::clamp(cur.cropX + normDx, 0.0, 1.0 - cur.cropWidth);
        cur.cropY = std::clamp(cur.cropY + normDy, 0.0, 1.0 - cur.cropHeight);
        return cur.normalized();
    }

    const bool isLeft = (handle == CropHandle::TopLeft || handle == CropHandle::Left || handle == CropHandle::BottomLeft);
    const bool isTop = (handle == CropHandle::TopLeft || handle == CropHandle::Top || handle == CropHandle::TopRight);
    const bool horizEdge = (handle == CropHandle::Left || handle == CropHandle::Right);
    const bool vertEdge = (handle == CropHandle::Top || handle == CropHandle::Bottom);

    const double right = cur.cropX + cur.cropWidth;
    const double bottom = cur.cropY + cur.cropHeight;
    const double anchorX = isLeft ? right : cur.cropX;
    const double anchorY = isTop ? bottom : cur.cropY;
    double w = cur.cropWidth + (isLeft ? -normDx : normDx);
    double h = cur.cropHeight + (isTop ? -normDy : normDy);
    double maxW = isLeft ? anchorX : (1.0 - anchorX);
    double maxH = isTop ? anchorY : (1.0 - anchorY);

    const bool hasAspect = aspectRatio.has_value() && std::isfinite(*aspectRatio) && *aspectRatio > 0.0 &&
                           canvasWidth > 0.0 && canvasHeight > 0.0;
    if (hasAspect) {
        const double n = (*aspectRatio) * canvasHeight / canvasWidth;
        if (horizEdge) {
            const double cy = cur.cropY + cur.cropHeight * 0.5;
            maxH = 2.0 * std::min(cy, 1.0 - cy);
            h = w / n;
        } else if (vertEdge) {
            const double cx = cur.cropX + cur.cropWidth * 0.5;
            maxW = 2.0 * std::min(cx, 1.0 - cx);
            w = h * n;
        } else if (std::abs(normDx) * canvasWidth >= std::abs(normDy) * canvasHeight) {
            h = w / n;
        } else {
            w = h * n;
        }
        const double maximum = std::min(maxW, maxH * n);
        const double minimum = std::min(maximum, std::max(GeometryState::kMinCropSpan, GeometryState::kMinCropSpan * n));
        w = std::clamp(w, minimum, maximum);
        h = w / n;
    } else {
        w = vertEdge ? cur.cropWidth : std::clamp(w, std::min(GeometryState::kMinCropSpan, maxW), maxW);
        h = horizEdge ? cur.cropHeight : std::clamp(h, std::min(GeometryState::kMinCropSpan, maxH), maxH);
    }

    cur.cropX = vertEdge ? (cur.cropX + (cur.cropWidth - w) * 0.5) : (isLeft ? anchorX - w : anchorX);
    cur.cropY = horizEdge ? (cur.cropY + (cur.cropHeight - h) * 0.5) : (isTop ? anchorY - h : anchorY);
    cur.cropWidth = w;
    cur.cropHeight = h;
    return cur.normalized();
}

GeometryState setCropComponentPercent(
    const GeometryState& baseline,
    int component,
    double percent,
    double canvasWidth,
    double canvasHeight,
    std::optional<double> aspectRatio
) noexcept {
    GeometryState cur = baseline.normalized();
    if (!std::isfinite(percent)) return cur;
    const double frac = std::clamp(percent / 100.0, 0.0, 1.0);
    const bool hasAspect = aspectRatio.has_value() && std::isfinite(*aspectRatio) && *aspectRatio > 0.0 &&
                           canvasWidth > 0.0 && canvasHeight > 0.0;
    const double n = hasAspect ? ((*aspectRatio) * canvasHeight / canvasWidth) : 0.0;

    if (component == 0) {
        cur.cropX = std::clamp(frac, 0.0, 1.0 - GeometryState::kMinCropSpan);
        cur.cropWidth = std::max(GeometryState::kMinCropSpan, std::min(cur.cropWidth, 1.0 - cur.cropX));
        if (hasAspect && n > 1e-6) {
            const double maxW = std::min(1.0 - cur.cropX, (1.0 - cur.cropY) * n);
            cur.cropWidth = std::min(cur.cropWidth, maxW);
            cur.cropHeight = cur.cropWidth / n;
        }
    } else if (component == 1) {
        cur.cropY = std::clamp(frac, 0.0, 1.0 - GeometryState::kMinCropSpan);
        cur.cropHeight = std::max(GeometryState::kMinCropSpan, std::min(cur.cropHeight, 1.0 - cur.cropY));
        if (hasAspect && n > 1e-6) {
            const double maxH = std::min(1.0 - cur.cropY, (1.0 - cur.cropX) / n);
            cur.cropHeight = std::min(cur.cropHeight, maxH);
            cur.cropWidth = cur.cropHeight * n;
        }
    } else if (component == 2) {
        const double maxW = hasAspect ? std::min(1.0 - cur.cropX, (1.0 - cur.cropY) * n) : (1.0 - cur.cropX);
        const double minW = hasAspect ? std::min(maxW, std::max(GeometryState::kMinCropSpan, GeometryState::kMinCropSpan * n))
                                      : std::min(maxW, GeometryState::kMinCropSpan);
        cur.cropWidth = std::clamp(frac, minW, maxW);
        if (hasAspect && n > 1e-6) {
            cur.cropHeight = cur.cropWidth / n;
        }
    } else if (component == 3) {
        const double maxH = hasAspect ? std::min(1.0 - cur.cropY, (1.0 - cur.cropX) / n) : (1.0 - cur.cropY);
        const double minH = hasAspect ? std::min(maxH, std::max(GeometryState::kMinCropSpan, GeometryState::kMinCropSpan / n))
                                      : std::min(maxH, GeometryState::kMinCropSpan);
        cur.cropHeight = std::clamp(frac, minH, maxH);
        if (hasAspect) {
            cur.cropWidth = cur.cropHeight * n;
        }
    }
    return cur.normalized();
}

LensCorrectionState LensCorrectionState::normalized(bool rasterInput) const {
    LensCorrectionState out = *this;
    if (rasterInput) {
        out.distortion = false;
        out.tca = false;
        out.vignetting = false;
        out.autoCrop = true;
        out.manual = false;
        out.profileId.clear();
    } else {
        out.profileId = sanitizeProfileId(out.profileId);
        if (!out.manual) {
            out.profileId.clear();
        }
    }
    out.defringePurpleAmount = round4F(std::clamp(
        std::isfinite(out.defringePurpleAmount) ? out.defringePurpleAmount : kDefaultDefringeAmount,
        kMinDefringeAmount, kMaxDefringeAmount));
    out.defringePurpleHue = round4F(std::clamp(
        std::isfinite(out.defringePurpleHue) ? out.defringePurpleHue : kDefaultDefringeHue,
        kMinDefringeHue, kMaxDefringeHue));
    out.defringeGreenAmount = round4F(std::clamp(
        std::isfinite(out.defringeGreenAmount) ? out.defringeGreenAmount : kDefaultDefringeAmount,
        kMinDefringeAmount, kMaxDefringeAmount));
    out.defringeGreenHue = round4F(std::clamp(
        std::isfinite(out.defringeGreenHue) ? out.defringeGreenHue : kDefaultDefringeHue,
        kMinDefringeHue, kMaxDefringeHue));
    return out;
}

std::string LensCorrectionState::coreProfileId(bool rasterInput) const {
    const LensCorrectionState n = normalized(rasterInput);
    if (rasterInput || !n.manual) return {};
    return n.profileId.empty() ? std::string(kManualRequiredSentinel) : n.profileId;
}

bool LensCorrectionState::hasProfileSettings() const noexcept {
    return distortion || tca || vignetting || !autoCrop || manual || !profileId.empty();
}

bool LensCorrectionState::hasDefringeSettings() const noexcept {
    return std::abs(defringePurpleAmount - kDefaultDefringeAmount) > 1e-5f ||
           std::abs(defringePurpleHue - kDefaultDefringeHue) > 1e-5f ||
           std::abs(defringeGreenAmount - kDefaultDefringeAmount) > 1e-5f ||
           std::abs(defringeGreenHue - kDefaultDefringeHue) > 1e-5f;
}

bool LensCorrectionState::isDefault() const noexcept {
    return !hasProfileSettings() && !hasDefringeSettings();
}

QJsonObject LensCorrectionState::toStoreJson(bool isRaster) const {
    const LensCorrectionState n = normalized(isRaster);
    QJsonObject obj;
    obj.insert(QStringLiteral("distortion"), n.distortion);
    obj.insert(QStringLiteral("tca"), n.tca);
    obj.insert(QStringLiteral("vignetting"), n.vignetting);
    obj.insert(QStringLiteral("autoCrop"), n.autoCrop);
    obj.insert(QStringLiteral("mode"), n.manual ? QStringLiteral("manual") : QStringLiteral("automatic"));
    if (n.manual && !n.profileId.empty()) {
        obj.insert(QStringLiteral("profileID"), QString::fromStdString(n.profileId));
    } else {
        obj.insert(QStringLiteral("profileID"), QJsonValue::Null);
    }
    if (std::abs(n.defringePurpleAmount - kDefaultDefringeAmount) > 1e-5f) {
        obj.insert(QStringLiteral("defringePurpleAmount"), static_cast<double>(n.defringePurpleAmount));
    }
    if (std::abs(n.defringePurpleHue - kDefaultDefringeHue) > 1e-5f) {
        obj.insert(QStringLiteral("defringePurpleHue"), static_cast<double>(n.defringePurpleHue));
    }
    if (std::abs(n.defringeGreenAmount - kDefaultDefringeAmount) > 1e-5f) {
        obj.insert(QStringLiteral("defringeGreenAmount"), static_cast<double>(n.defringeGreenAmount));
    }
    if (std::abs(n.defringeGreenHue - kDefaultDefringeHue) > 1e-5f) {
        obj.insert(QStringLiteral("defringeGreenHue"), static_cast<double>(n.defringeGreenHue));
    }
    return obj;
}

LensCorrectionState LensCorrectionState::fromStoreJson(const QJsonObject& obj) {
    LensCorrectionState s{};
    s.distortion = readBool(obj, QStringLiteral("distortion"), {}, false);
    s.tca = readBool(obj, QStringLiteral("tca"), {}, false);
    s.vignetting = readBool(obj, QStringLiteral("vignetting"), {}, false);
    s.autoCrop = readBool(obj, QStringLiteral("autoCrop"), QStringLiteral("auto_crop"), true);

    QString pid;
    if (obj.value(QStringLiteral("profileID")).isString()) {
        pid = obj.value(QStringLiteral("profileID")).toString();
    } else if (obj.value(QStringLiteral("profileId")).isString()) {
        pid = obj.value(QStringLiteral("profileId")).toString();
    } else if (obj.value(QStringLiteral("profile_id")).isString()) {
        pid = obj.value(QStringLiteral("profile_id")).toString();
    }
    const QString modeStr = obj.value(QStringLiteral("mode")).toString();
    s.manual = (modeStr == QStringLiteral("manual")) ||
               (modeStr.isEmpty() && !pid.isEmpty());
    if (s.manual && !pid.isEmpty()) {
        s.profileId = pid.toStdString();
    }

    s.defringePurpleAmount = static_cast<float>(readNum(obj, QStringLiteral("defringePurpleAmount"), QStringLiteral("defringe_purple_amount"), 0.0));
    s.defringePurpleHue = static_cast<float>(readNum(obj, QStringLiteral("defringePurpleHue"), QStringLiteral("defringe_purple_hue"), 50.0));
    s.defringeGreenAmount = static_cast<float>(readNum(obj, QStringLiteral("defringeGreenAmount"), QStringLiteral("defringe_green_amount"), 0.0));
    s.defringeGreenHue = static_cast<float>(readNum(obj, QStringLiteral("defringeGreenHue"), QStringLiteral("defringe_green_hue"), 50.0));
    return s.normalized(false);
}

QJsonObject LensCorrectionState::toCanonicalRecipeJson(bool isRaster) const {
    const LensCorrectionState n = normalized(isRaster);
    QJsonObject obj;
    obj.insert(QStringLiteral("distortion"), n.distortion);
    obj.insert(QStringLiteral("tca"), n.tca);
    obj.insert(QStringLiteral("vignetting"), n.vignetting);
    obj.insert(QStringLiteral("auto_crop"), n.autoCrop);
    const std::string cid = n.coreProfileId(isRaster);
    if (!cid.empty()) {
        obj.insert(QStringLiteral("profile_id"), QString::fromStdString(cid));
    }
    if (n.hasDefringeSettings()) {
        obj.insert(QStringLiteral("defringe_purple_amount"), static_cast<double>(n.defringePurpleAmount));
        obj.insert(QStringLiteral("defringe_purple_hue"), static_cast<double>(n.defringePurpleHue));
        obj.insert(QStringLiteral("defringe_green_amount"), static_cast<double>(n.defringeGreenAmount));
        obj.insert(QStringLiteral("defringe_green_hue"), static_cast<double>(n.defringeGreenHue));
    }
    return obj;
}

QVariantMap LensCorrectionState::toVariantMap() const {
    const LensCorrectionState n = normalized(false);
    QVariantMap m;
    m.insert(QStringLiteral("distortion"), n.distortion);
    m.insert(QStringLiteral("tca"), n.tca);
    m.insert(QStringLiteral("vignetting"), n.vignetting);
    m.insert(QStringLiteral("autoCrop"), n.autoCrop);
    m.insert(QStringLiteral("manual"), n.manual);
    m.insert(QStringLiteral("profileId"), QString::fromStdString(n.profileId));
    m.insert(QStringLiteral("defringePurpleAmount"), static_cast<double>(n.defringePurpleAmount));
    m.insert(QStringLiteral("defringePurpleHue"), static_cast<double>(n.defringePurpleHue));
    m.insert(QStringLiteral("defringeGreenAmount"), static_cast<double>(n.defringeGreenAmount));
    m.insert(QStringLiteral("defringeGreenHue"), static_cast<double>(n.defringeGreenHue));
    m.insert(QStringLiteral("isDefault"), n.isDefault());
    m.insert(QStringLiteral("hasProfileSettings"), n.hasProfileSettings());
    m.insert(QStringLiteral("hasDefringeSettings"), n.hasDefringeSettings());
    return m;
}

bool LensCorrectionState::operator==(const LensCorrectionState& other) const noexcept {
    const LensCorrectionState a = normalized(false);
    const LensCorrectionState b = other.normalized(false);
    return a.distortion == b.distortion &&
           a.tca == b.tca &&
           a.vignetting == b.vignetting &&
           a.autoCrop == b.autoCrop &&
           a.manual == b.manual &&
           a.profileId == b.profileId &&
           floatBitsEq(a.defringePurpleAmount, b.defringePurpleAmount) &&
           floatBitsEq(a.defringePurpleHue, b.defringePurpleHue) &&
           floatBitsEq(a.defringeGreenAmount, b.defringeGreenAmount) &&
           floatBitsEq(a.defringeGreenHue, b.defringeGreenHue);
}

LensCandidateInfo LensCandidateInfo::fromNative(const sony2fuji_lens_profile_v2& native) {
    LensCandidateInfo out;
    out.id = QString::fromUtf8(native.base.id);
    out.maker = QString::fromUtf8(native.base.maker).trimmed();
    out.model = QString::fromUtf8(native.base.model).trimmed();
    if (!out.maker.isEmpty() && !out.model.contains(out.maker, Qt::CaseInsensitive)) {
        out.title = QStringLiteral("%1 %2").arg(out.maker, out.model).trimmed();
    } else {
        out.title = out.model.isEmpty() ? out.maker : out.model;
    }
    out.hasDistortion = native.base.has_distortion != 0;
    out.hasTca = native.base.has_tca != 0;
    out.hasVignetting = native.has_vignetting != 0;
    out.isMatch = native.base.is_match != 0;
    return out;
}

QVariantMap LensCandidateInfo::toVariantMap() const {
    QVariantMap m;
    m.insert(QStringLiteral("id"), id);
    m.insert(QStringLiteral("maker"), maker);
    m.insert(QStringLiteral("model"), model);
    m.insert(QStringLiteral("title"), title);
    m.insert(QStringLiteral("hasDistortion"), hasDistortion);
    m.insert(QStringLiteral("hasTca"), hasTca);
    m.insert(QStringLiteral("hasVignetting"), hasVignetting);
    m.insert(QStringLiteral("isMatch"), isMatch);
    return m;
}

bool LensCandidateInfo::operator==(const LensCandidateInfo& other) const noexcept {
    return id == other.id && maker == other.maker && model == other.model &&
           hasDistortion == other.hasDistortion && hasTca == other.hasTca &&
           hasVignetting == other.hasVignetting && isMatch == other.isMatch;
}

LensReportInfo LensReportInfo::fromNative(
    const sony2fuji_lens_report_v2& native,
    std::vector<LensCandidateInfo> candidates
) {
    LensReportInfo out;
    out.valid = true;
    out.state = native.base.state;
    out.cameraMake = QString::fromUtf8(native.base.camera_make).trimmed();
    out.cameraModel = QString::fromUtf8(native.base.camera_model).trimmed();
    out.lensModel = QString::fromUtf8(native.base.lens_model).trimmed();
    out.focalLength = std::isfinite(native.base.focal_length) ? native.base.focal_length : 0.0f;
    sony2fuji_lens_profile_v2 pv2{};
    pv2.base = native.base.profile;
    pv2.has_vignetting = native.has_vignetting;
    out.activeProfile = LensCandidateInfo::fromNative(pv2);
    out.hasVignetting = native.has_vignetting != 0;
    out.appliedDistortion = native.base.applied_distortion != 0;
    out.appliedTca = native.base.applied_tca != 0;
    out.appliedVignetting = native.applied_vignetting != 0;
    out.cropScale = (std::isfinite(native.base.crop_scale) && native.base.crop_scale > 0.0f)
        ? native.base.crop_scale
        : 1.0f;
    out.candidates = std::move(candidates);
    std::sort(out.candidates.begin(), out.candidates.end(), [](const LensCandidateInfo& a, const LensCandidateInfo& b) {
        if (a.isMatch != b.isMatch) return a.isMatch > b.isMatch;
        return a.title.compare(b.title, Qt::CaseInsensitive) < 0;
    });
    return out;
}

const LensCandidateInfo* LensReportInfo::findCandidate(const QString& id) const {
    if (id.isEmpty()) return nullptr;
    for (const auto& c : candidates) {
        if (c.id == id) return &c;
    }
    return nullptr;
}

const LensCandidateInfo* LensReportInfo::uniqueMatchCandidate() const {
    const LensCandidateInfo* found = nullptr;
    for (const auto& c : candidates) {
        if (c.isMatch) {
            if (found != nullptr) return nullptr;
            found = &c;
        }
    }
    return found;
}

QVariantList LensReportInfo::candidatesToVariantList(const QString& query) const {
    const QString q = query.trimmed();
    QVariantList out;
    out.reserve(static_cast<qsizetype>(std::min<size_t>(candidates.size(), 120u)));
    for (const auto& c : candidates) {
        if (!q.isEmpty() && !c.title.contains(q, Qt::CaseInsensitive) && !c.id.contains(q, Qt::CaseInsensitive)) {
            continue;
        }
        out.append(c.toVariantMap());
        if (out.size() >= 120) break;
    }
    return out;
}

}  // namespace rawlab
