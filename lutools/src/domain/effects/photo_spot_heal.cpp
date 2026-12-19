#include "domain/effects/photo_spot_heal.h"
#include "base/parallel_pixels.h"
#include "domain/effects/photo_local_masks.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace sony2fuji {
namespace {

constexpr float kSpotHealPi = 3.14159265358979323846f;

bool inRange(float v, float lo, float hi) noexcept {
    return std::isfinite(v) && v >= lo && v <= hi;
}

inline uint32_t canonicalFloatBits(float v) noexcept {
    if (v == 0.0f) return 0u;
    uint32_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    return bits;
}

inline void fnv64MixBytes(uint64_t& h, const void* data, size_t n) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
}

template <typename T>
inline void fnv64MixPod(uint64_t& h, const T& value) noexcept {
    fnv64MixBytes(h, &value, sizeof(T));
}

inline void fnv32MixBytes(uint32_t& h, const void* data, size_t n) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= static_cast<uint32_t>(p[i]);
        h *= 16777619u;
    }
}

template <typename T>
inline void fnv32MixPod(uint32_t& h, const T& value) noexcept {
    fnv32MixBytes(h, &value, sizeof(T));
}

inline float deterministicAutoTheta0(const SpotHealItem& item) noexcept {
    uint32_t h = 2166136261u;
    const uint32_t idLen = static_cast<uint32_t>(item.id.size());
    fnv32MixPod(h, idLen);
    if (!item.id.empty()) {
        fnv32MixBytes(h, item.id.data(), item.id.size());
    }
    const uint32_t tx = canonicalFloatBits(item.target.x);
    const uint32_t ty = canonicalFloatBits(item.target.y);
    fnv32MixPod(h, tx);
    fnv32MixPod(h, ty);
    const uint32_t ptCount = static_cast<uint32_t>(item.points.size());
    fnv32MixPod(h, ptCount);
    for (const auto& pt : item.points) {
        const uint32_t px = canonicalFloatBits(pt.x);
        const uint32_t py = canonicalFloatBits(pt.y);
        fnv32MixPod(h, px);
        fnv32MixPod(h, py);
    }
    return (static_cast<float>(h & 0xFFFFu) / 65536.0f) * (2.0f * kSpotHealPi);
}

inline float evalSpotHealDistanceNorm(
    const SpotHealItem& item,
    float uFull,
    float vFull,
    float sxScale,
    float syScale
) noexcept {
    const float invRadius = 1.0f / std::max(item.radius, 1e-6f);
    if (item.shape == SpotHealShape::Circle || item.points.size() < 2u) {
        const float dx = (uFull - item.target.x) * sxScale;
        const float dy = (vFull - item.target.y) * syScale;
        return std::sqrt(dx * dx + dy * dy) * invRadius;
    }

    float minDist2 = 1e30f;
    for (size_t i = 0; i + 1 < item.points.size(); ++i) {
        const SpotHealPoint& a = item.points[i];
        const SpotHealPoint& b = item.points[i + 1];
        const float abx = (b.x - a.x) * sxScale;
        const float aby = (b.y - a.y) * syScale;
        const float apx = (uFull - a.x) * sxScale;
        const float apy = (vFull - a.y) * syScale;
        const float abLen2 = std::max(abx * abx + aby * aby, 1e-12f);
        const float t = std::clamp((apx * abx + apy * aby) / abLen2, 0.0f, 1.0f);
        const float dx = apx - t * abx;
        const float dy = apy - t * aby;
        minDist2 = std::min(minDist2, dx * dx + dy * dy);
    }
    return std::sqrt(minDist2) * invRadius;
}

inline float evalSpotHealAlpha(
    const SpotHealItem& item,
    float uFull,
    float vFull,
    float sxScale,
    float syScale,
    float opacityNorm,
    float inner
) noexcept {
    const float dNorm = evalSpotHealDistanceNorm(item, uFull, vFull, sxScale, syScale);
    if (dNorm >= 1.0f) return 0.0f;
    if (dNorm <= inner) return opacityNorm;
    const float t = (dNorm - inner) / std::max(1.0f - inner, 1e-5f);
    const float w = 0.5f * (1.0f + std::cos(kSpotHealPi * t));
    return opacityNorm * w;
}

inline RGB bilinearSampleBuffer(
    const RGB* pixels,
    int width,
    int height,
    float normX,
    float normY
) noexcept {
    const float x = std::clamp(normX * static_cast<float>(width) - 0.5f, 0.0f, static_cast<float>(width - 1));
    const float y = std::clamp(normY * static_cast<float>(height) - 0.5f, 0.0f, static_cast<float>(height - 1));
    const int x0 = static_cast<int>(std::floor(x));
    const int y0 = static_cast<int>(std::floor(y));
    const int x1 = std::min(x0 + 1, width - 1);
    const int y1 = std::min(y0 + 1, height - 1);
    const float fx = x - static_cast<float>(x0);
    const float fy = y - static_cast<float>(y0);

    const auto load = [&](int px, int py) -> RGB {
        return pixels[static_cast<size_t>(py) * static_cast<size_t>(width) + static_cast<size_t>(px)];
    };
    const RGB c00 = load(x0, y0);
    const RGB c10 = load(x1, y0);
    const RGB c01 = load(x0, y1);
    const RGB c11 = load(x1, y1);
    const RGB top{c00.r + fx * (c10.r - c00.r), c00.g + fx * (c10.g - c00.g), c00.b + fx * (c10.b - c00.b)};
    const RGB bot{c01.r + fx * (c11.r - c01.r), c01.g + fx * (c11.g - c01.g), c01.b + fx * (c11.b - c01.b)};
    return {
        top.r + fy * (bot.r - top.r),
        top.g + fy * (bot.g - top.g),
        top.b + fy * (bot.b - top.b)
    };
}

inline RGB sampleWorkingNormalized(
    const RGB* pixels,
    int width,
    int height,
    float roiOffsetX,
    float roiOffsetY,
    float roiScaleX,
    float roiScaleY,
    bool roiActive,
    const SpotHealAuxPatchSet* auxPatches,
    float uFull,
    float vFull
) noexcept {
    const float uc = std::clamp(uFull, 0.0f, 1.0f);
    const float vc = std::clamp(vFull, 0.0f, 1.0f);
    const bool insideMain = !roiActive ||
        (uc >= roiOffsetX && uc <= roiOffsetX + roiScaleX &&
         vc >= roiOffsetY && vc <= roiOffsetY + roiScaleY);
    if (!insideMain && auxPatches != nullptr && !auxPatches->empty()) {
        const SpotHealAuxPatch* bestPatch = nullptr;
        float bestMargin = -1e9f;
        for (const auto& patch : auxPatches->patches) {
            if (patch.width <= 0 || patch.height <= 0 ||
                patch.pixels.size() < static_cast<size_t>(patch.width) * static_cast<size_t>(patch.height)) {
                continue;
            }
            if (uc >= patch.normX0 && uc <= patch.normX1 &&
                vc >= patch.normY0 && vc <= patch.normY1) {
                const float margin = std::min(
                    std::min(uc - patch.normX0, patch.normX1 - uc),
                    std::min(vc - patch.normY0, patch.normY1 - vc)
                );
                if (bestPatch == nullptr || margin > bestMargin) {
                    bestPatch = &patch;
                    bestMargin = margin;
                }
            }
        }
        if (bestPatch != nullptr) {
            const float px = (uc - bestPatch->normX0) / std::max(bestPatch->normX1 - bestPatch->normX0, 1e-6f);
            const float py = (vc - bestPatch->normY0) / std::max(bestPatch->normY1 - bestPatch->normY0, 1e-6f);
            return bilinearSampleBuffer(bestPatch->pixels.data(), bestPatch->width, bestPatch->height, px, py);
        }
    }

    const float bx = roiActive ? (uc - roiOffsetX) / std::max(roiScaleX, 1e-6f) : uc;
    const float by = roiActive ? (vc - roiOffsetY) / std::max(roiScaleY, 1e-6f) : vc;
    return bilinearSampleBuffer(pixels, width, height, bx, by);
}

ImageData downsampleGuideMax512(const ImageData& src) {
    const int maxDim = std::max(src.width, src.height);
    if (maxDim <= 512) return {};
    const float scale = 512.0f / static_cast<float>(maxDim);
    const int gw = std::max(1, static_cast<int>(std::lround(static_cast<float>(src.width) * scale)));
    const int gh = std::max(1, static_cast<int>(std::lround(static_cast<float>(src.height) * scale)));
    ImageData out(gw, gh);
    for (int y = 0; y < gh; ++y) {
        const float ny = (static_cast<float>(y) + 0.5f) / static_cast<float>(gh);
        for (int x = 0; x < gw; ++x) {
            const float nx = (static_cast<float>(x) + 0.5f) / static_cast<float>(gw);
            const RGB rgb = bilinearSampleBuffer(src.pixels.data(), src.width, src.height, nx, ny);
            out.pixels[static_cast<size_t>(y) * static_cast<size_t>(gw) + static_cast<size_t>(x)] = rgb;
        }
    }
    return out;
}

SpotHealPoint computeAutoTargetCenter(const SpotHealItem& item) noexcept {
    if (item.shape == SpotHealShape::Stroke && !item.points.empty()) {
        float minX = item.points[0].x;
        float maxX = item.points[0].x;
        float minY = item.points[0].y;
        float maxY = item.points[0].y;
        for (const auto& pt : item.points) {
            minX = std::min(minX, pt.x);
            maxX = std::max(maxX, pt.x);
            minY = std::min(minY, pt.y);
            maxY = std::max(maxY, pt.y);
        }
        return {0.5f * (minX + maxX), 0.5f * (minY + maxY)};
    }
    return item.target;
}

inline float rgbLuma709(const RGB& c) noexcept {
    return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
}

} // namespace

uint64_t fnvHashSpotHeal(const SpotHealOptions& options) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const uint64_t count = static_cast<uint64_t>(options.items.size());
    fnv64MixPod(h, count);
    for (const auto& item : options.items) {
        const uint64_t idLen = static_cast<uint64_t>(item.id.size());
        fnv64MixPod(h, idLen);
        if (!item.id.empty()) {
            fnv64MixBytes(h, item.id.data(), item.id.size());
        }
        const uint32_t mode = static_cast<uint32_t>(item.mode);
        const uint32_t shape = static_cast<uint32_t>(item.shape);
        const uint32_t sourceMode = static_cast<uint32_t>(item.sourceMode);
        const uint32_t enabled = item.enabled ? 1u : 0u;
        const uint32_t radius = canonicalFloatBits(item.radius);
        const uint32_t feather = canonicalFloatBits(item.feather);
        const uint32_t opacity = canonicalFloatBits(item.opacity);
        const uint32_t tx = canonicalFloatBits(item.target.x);
        const uint32_t ty = canonicalFloatBits(item.target.y);
        const uint32_t sx = canonicalFloatBits(item.source.x);
        const uint32_t sy = canonicalFloatBits(item.source.y);
        const uint32_t ptCount = static_cast<uint32_t>(item.points.size());
        fnv64MixPod(h, mode);
        fnv64MixPod(h, shape);
        fnv64MixPod(h, sourceMode);
        fnv64MixPod(h, enabled);
        fnv64MixPod(h, radius);
        fnv64MixPod(h, feather);
        fnv64MixPod(h, opacity);
        fnv64MixPod(h, tx);
        fnv64MixPod(h, ty);
        fnv64MixPod(h, sx);
        fnv64MixPod(h, sy);
        fnv64MixPod(h, ptCount);
        for (const auto& pt : item.points) {
            const uint32_t px = canonicalFloatBits(pt.x);
            const uint32_t py = canonicalFloatBits(pt.y);
            fnv64MixPod(h, px);
            fnv64MixPod(h, py);
        }
    }
    return h;
}

void resolveSpotHealSources(
    const ImageData& linearGuide,
    const SpotHealOptions& options,
    const SubRectMap& guideRoi,
    std::vector<ResolvedSpotHealItem>& outResolved
) {
    outResolved.assign(options.items.size(), ResolvedSpotHealItem{});
    if (!options.valid() || !options.active()) {
        return;
    }

    bool anyAuto = false;
    for (size_t i = 0; i < options.items.size(); ++i) {
        const SpotHealItem& item = options.items[i];
        if (!item.active()) continue;
        if (item.sourceMode == SpotHealSourceMode::Manual) {
            outResolved[i].active = true;
            outResolved[i].du = item.source.x - item.target.x;
            outResolved[i].dv = item.source.y - item.target.y;
        } else {
            anyAuto = true;
        }
    }
    if (!anyAuto) return;

    const bool guideValid =
        linearGuide.width > 0 &&
        linearGuide.height > 0 &&
        linearGuide.pixels.size() >= static_cast<size_t>(linearGuide.width) * static_cast<size_t>(linearGuide.height);
    if (!guideValid) {
        for (size_t i = 0; i < options.items.size(); ++i) {
            const SpotHealItem& item = options.items[i];
            if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
                outResolved[i].active = true;
                outResolved[i].du = 0.0f;
                outResolved[i].dv = 0.0f;
            }
        }
        return;
    }

    const ImageData downsampled = downsampleGuideMax512(linearGuide);
    const ImageData& guide = (downsampled.width > 0) ? downsampled : linearGuide;

    const bool roiActive = guideRoi.active();
    const float roiOffsetX = roiActive ? static_cast<float>(guideRoi.sourceX0 / static_cast<double>(guideRoi.fullWidth)) : 0.0f;
    const float roiOffsetY = roiActive ? static_cast<float>(guideRoi.sourceY0 / static_cast<double>(guideRoi.fullHeight)) : 0.0f;
    const float roiScaleX = roiActive ? std::max(1e-6f, static_cast<float>(guideRoi.sourceSpanX / static_cast<double>(guideRoi.fullWidth))) : 1.0f;
    const float roiScaleY = roiActive ? std::max(1e-6f, static_cast<float>(guideRoi.sourceSpanY / static_cast<double>(guideRoi.fullHeight))) : 1.0f;
    const float fullWorkW = static_cast<float>(guide.width) / roiScaleX;
    const float fullWorkH = static_cast<float>(guide.height) / roiScaleY;
    const float refDim = std::max(1.0f, std::max(fullWorkW, fullWorkH));
    const float sxScale = fullWorkW / refDim;
    const float syScale = fullWorkH / refDim;

    for (size_t idx = 0; idx < options.items.size(); ++idx) {
        const SpotHealItem& item = options.items[idx];
        if (!item.active() || item.sourceMode != SpotHealSourceMode::Auto) continue;

        const SpotHealPoint center = computeAutoTargetCenter(item);
        const float featherNorm = std::clamp(item.feather * 0.01f, 0.0f, 1.0f);
        const float opacityNorm = std::clamp(item.opacity * 0.01f, 0.0f, 1.0f);
        const float inner = 1.0f - featherNorm;
        const float margin = std::clamp(item.radius, 0.0f, 0.45f);
        const float theta0 = deterministicAutoTheta0(item);

        std::array<float, 16> tapOffU{};
        std::array<float, 16> tapOffV{};
        std::array<float, 16> cLum{};
        float cMeanL = 0.0f;
        RGB cMeanRgb{0.0f, 0.0f, 0.0f};
        for (int t = 0; t < 16; ++t) {
            const float tapR = ((t % 2) == 0 ? 0.85f : 1.35f) * item.radius;
            const float ang = static_cast<float>(t) * (2.0f * kSpotHealPi / 16.0f);
            tapOffU[t] = (tapR * std::cos(ang)) / sxScale;
            tapOffV[t] = (tapR * std::sin(ang)) / syScale;
            const RGB rgb = sampleWorkingNormalized(
                guide.pixels.data(), guide.width, guide.height,
                roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, roiActive,
                nullptr, center.x + tapOffU[t], center.y + tapOffV[t]);
            const float lum = rgbLuma709(rgb);
            cLum[t] = lum;
            cMeanL += lum;
            cMeanRgb.r += rgb.r;
            cMeanRgb.g += rgb.g;
            cMeanRgb.b += rgb.b;
        }
        cMeanL /= 16.0f;
        cMeanRgb.r /= 16.0f;
        cMeanRgb.g /= 16.0f;
        cMeanRgb.b /= 16.0f;
        float cVar = 0.0f;
        for (int t = 0; t < 16; ++t) {
            const float dl = cLum[t] - cMeanL;
            cVar += dl * dl;
        }
        cVar /= 16.0f;

        bool hasBest = false;
        float bestScore = 1e30f;
        SpotHealPoint bestSource = center;

        auto searchRings = [&](int minRing, int maxRing, bool requireOutsideMask) {
            for (int ring = minRing; ring <= maxRing; ++ring) {
                const float ringDist = static_cast<float>(ring) * (2.2f * item.radius + 0.01f);
                for (int m = 0; m < 16; ++m) {
                    const float theta = theta0 + static_cast<float>(m) * (2.0f * kSpotHealPi / 16.0f);
                    const float sx = center.x + (ringDist * std::cos(theta)) / sxScale;
                    const float sy = center.y + (ringDist * std::sin(theta)) / syScale;
                    if (sx < margin || sx > 1.0f - margin || sy < margin || sy > 1.0f - margin) {
                        continue;
                    }
                    if (requireOutsideMask &&
                        evalSpotHealAlpha(item, sx, sy, sxScale, syScale, opacityNorm, inner) >= 0.01f) {
                        continue;
                    }

                    std::array<float, 16> sLum{};
                    float sMeanL = 0.0f;
                    RGB sMeanRgb{0.0f, 0.0f, 0.0f};
                    float sumAbsLum = 0.0f;
                    for (int t = 0; t < 16; ++t) {
                        const RGB rgb = sampleWorkingNormalized(
                            guide.pixels.data(), guide.width, guide.height,
                            roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, roiActive,
                            nullptr, sx + tapOffU[t], sy + tapOffV[t]);
                        const float lum = rgbLuma709(rgb);
                        sLum[t] = lum;
                        sMeanL += lum;
                        sMeanRgb.r += rgb.r;
                        sMeanRgb.g += rgb.g;
                        sMeanRgb.b += rgb.b;
                        sumAbsLum += std::abs(lum - cLum[t]);
                    }
                    sMeanL /= 16.0f;
                    sMeanRgb.r /= 16.0f;
                    sMeanRgb.g /= 16.0f;
                    sMeanRgb.b /= 16.0f;
                    float sVar = 0.0f;
                    for (int t = 0; t < 16; ++t) {
                        const float dl = sLum[t] - sMeanL;
                        sVar += dl * dl;
                    }
                    sVar /= 16.0f;
                    const float dr = sMeanRgb.r - cMeanRgb.r;
                    const float dg = sMeanRgb.g - cMeanRgb.g;
                    const float db = sMeanRgb.b - cMeanRgb.b;
                    const float meanRgbDiff = std::sqrt(dr * dr + dg * dg + db * db);
                    const float score = sumAbsLum + 0.5f * std::abs(sVar - cVar) +
                        0.25f * meanRgbDiff + 0.05f * static_cast<float>(ring - 1);
                    if (!hasBest || score < bestScore) {
                        hasBest = true;
                        bestScore = score;
                        bestSource = {sx, sy};
                    }
                }
            }
        };

        searchRings(1, 3, true);
        if (!hasBest) {
            searchRings(4, 5, true);
        }
        if (!hasBest) {
            const float ring1 = 2.2f * item.radius + 0.01f;
            const float dirX = (center.x < 0.5f) ? 1.0f : -1.0f;
            const float dirY = (center.y < 0.5f) ? 1.0f : -1.0f;
            bestSource.x = std::clamp(center.x + dirX * (ring1 / sxScale), margin, 1.0f - margin);
            bestSource.y = std::clamp(center.y + dirY * (ring1 / syScale), margin, 1.0f - margin);
        }

        outResolved[idx].active = true;
        outResolved[idx].du = bestSource.x - center.x;
        outResolved[idx].dv = bestSource.y - center.y;
    }
}

bool SpotHealPoint::valid() const {
    return inRange(x, 0.0f, 1.0f) && inRange(y, 0.0f, 1.0f);
}

bool SpotHealItem::valid() const {
    if (!validLocalEditUtf8(id, kSpotHealMaxIdBytes)) return false;
    if (mode != SpotHealMode::Heal && mode != SpotHealMode::Clone) return false;
    if (shape != SpotHealShape::Circle && shape != SpotHealShape::Stroke) return false;
    if (sourceMode != SpotHealSourceMode::Auto && sourceMode != SpotHealSourceMode::Manual) return false;
    if (!inRange(radius, kSpotHealMinRadius, kSpotHealMaxRadius)) return false;
    if (!inRange(feather, 0.0f, 100.0f)) return false;
    if (!inRange(opacity, 0.0f, 100.0f)) return false;
    if (!target.valid()) return false;
    if (!source.valid()) return false;
    if (shape == SpotHealShape::Circle) {
        if (!points.empty()) return false;
    } else {
        if (points.size() < 2u || points.size() > kSpotHealMaxPointsPerStroke) return false;
        for (const auto& pt : points) {
            if (!pt.valid()) return false;
        }
    }
    return true;
}

bool SpotHealItem::operator==(const SpotHealItem& other) const noexcept {
    return id == other.id &&
           mode == other.mode &&
           shape == other.shape &&
           sourceMode == other.sourceMode &&
           enabled == other.enabled &&
           radius == other.radius &&
           feather == other.feather &&
           opacity == other.opacity &&
           target == other.target &&
           source == other.source &&
           points == other.points;
}

size_t SpotHealOptions::totalStrokePoints() const noexcept {
    size_t total = 0;
    for (const auto& item : items) {
        total += item.points.size();
    }
    return total;
}

bool SpotHealOptions::valid() const {
    if (items.size() > kSpotHealMaxItems) return false;
    size_t totalPoints = 0;
    for (const auto& item : items) {
        if (!item.valid()) return false;
        if (item.points.size() > kSpotHealMaxTotalPoints - totalPoints) return false;
        totalPoints += item.points.size();
    }
    return true;
}

bool SpotHealOptions::active() const noexcept {
    for (const auto& item : items) {
        if (item.active()) return true;
    }
    return false;
}

bool projectSpotHealPointOutputToSource(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const SpotHealPoint& outputNorm,
    SpotHealPoint& outSourceNorm
) {
    if (!std::isfinite(outputNorm.x) || !std::isfinite(outputNorm.y)) return false;
    double sx = 0.0;
    double sy = 0.0;
    if (!geometryOutputNormToSourceNorm(
            sourceWidth, sourceHeight, geometry,
            static_cast<double>(outputNorm.x), static_cast<double>(outputNorm.y), sx, sy)) {
        return false;
    }
    SpotHealPoint mapped{static_cast<float>(sx), static_cast<float>(sy)};
    if (!mapped.valid()) return false;
    outSourceNorm = mapped;
    return true;
}

bool projectSpotHealPointSourceToOutput(
    int sourceWidth,
    int sourceHeight,
    const GeometryOptions& geometry,
    const SpotHealPoint& sourceNorm,
    SpotHealPoint& outOutputNorm
) {
    if (!sourceNorm.valid()) return false;
    double ox = 0.0;
    double oy = 0.0;
    if (!geometrySourceNormToOutputNorm(
            sourceWidth, sourceHeight, geometry,
            static_cast<double>(sourceNorm.x), static_cast<double>(sourceNorm.y), ox, oy)) {
        return false;
    }
    if (!std::isfinite(ox) || !std::isfinite(oy)) return false;
    outOutputNorm = SpotHealPoint{static_cast<float>(ox), static_cast<float>(oy)};
    return true;
}

void applySpotHeal(ImageData& image, const SpotHealOptions& options, bool unbounded) {
    applySpotHeal(image, options, SubRectMap{}, nullptr, nullptr, unbounded);
}

void applySpotHeal(
    ImageData& image,
    const SpotHealOptions& options,
    const SubRectMap& roiMap,
    const std::vector<ResolvedSpotHealItem>* resolvedItems,
    const SpotHealAuxPatchSet* auxPatches,
    bool unbounded
) {
    if (!options.valid() || !options.active()) return;
    if (image.width <= 0 || image.height <= 0 ||
        image.pixels.size() < static_cast<size_t>(image.width) * static_cast<size_t>(image.height)) {
        return;
    }

    std::vector<ResolvedSpotHealItem> localResolved;
    if (resolvedItems == nullptr || resolvedItems->size() != options.items.size()) {
        resolveSpotHealSources(image, options, roiMap, localResolved);
        resolvedItems = &localResolved;
    }

    std::vector<size_t> activeIndices;
    activeIndices.reserve(options.items.size());
    for (size_t i = 0; i < options.items.size(); ++i) {
        if (options.items[i].active() && (*resolvedItems)[i].active) {
            activeIndices.push_back(i);
        }
    }
    if (activeIndices.empty()) return;

    const int width = image.width;
    const int height = image.height;
    const bool roiActive = roiMap.active();
    const float roiOffsetX = roiActive ? static_cast<float>(roiMap.sourceX0 / static_cast<double>(roiMap.fullWidth)) : 0.0f;
    const float roiOffsetY = roiActive ? static_cast<float>(roiMap.sourceY0 / static_cast<double>(roiMap.fullHeight)) : 0.0f;
    const float roiScaleX = roiActive ? std::max(1e-6f, static_cast<float>(roiMap.sourceSpanX / static_cast<double>(roiMap.fullWidth))) : 1.0f;
    const float roiScaleY = roiActive ? std::max(1e-6f, static_cast<float>(roiMap.sourceSpanY / static_cast<double>(roiMap.fullHeight))) : 1.0f;
    const float fullWorkW = static_cast<float>(width) / roiScaleX;
    const float fullWorkH = static_cast<float>(height) / roiScaleY;
    const float refDim = std::max(1.0f, std::max(fullWorkW, fullWorkH));
    const float sxScale = fullWorkW / refDim;
    const float syScale = fullWorkH / refDim;

    auto computeItemBbox = [&](const SpotHealItem& item, int& outX0, int& outY0, int& outX1, int& outY1) -> bool {
        float minU = item.target.x;
        float maxU = item.target.x;
        float minV = item.target.y;
        float maxV = item.target.y;
        if (item.shape == SpotHealShape::Stroke && !item.points.empty()) {
            minU = maxU = item.points[0].x;
            minV = maxV = item.points[0].y;
            for (const auto& pt : item.points) {
                minU = std::min(minU, pt.x);
                maxU = std::max(maxU, pt.x);
                minV = std::min(minV, pt.y);
                maxV = std::max(maxV, pt.y);
            }
        }
        const float rPx = std::max(1.0f, item.radius * refDim);
        const float marginU = (rPx + 2.0f) / fullWorkW;
        const float marginV = (rPx + 2.0f) / fullWorkH;
        const float bx0 = ((minU - marginU) - roiOffsetX) / roiScaleX * static_cast<float>(width);
        const float bx1 = ((maxU + marginU) - roiOffsetX) / roiScaleX * static_cast<float>(width);
        const float by0 = ((minV - marginV) - roiOffsetY) / roiScaleY * static_cast<float>(height);
        const float by1 = ((maxV + marginV) - roiOffsetY) / roiScaleY * static_cast<float>(height);
        outX0 = std::max(0, static_cast<int>(std::floor(bx0)));
        outX1 = std::min(width, static_cast<int>(std::ceil(bx1)));
        outY0 = std::max(0, static_cast<int>(std::floor(by0)));
        outY1 = std::min(height, static_cast<int>(std::ceil(by1)));
        return outX0 < outX1 && outY0 < outY1;
    };

    auto runItemPass = [&](const SpotHealItem& item,
                           const ResolvedSpotHealItem& resolved,
                           const RGB* srcPixels,
                           RGB* dstPixels,
                           int x0, int y0, int x1, int y1) {
        const float featherNorm = std::clamp(item.feather * 0.01f, 0.0f, 1.0f);
        const float opacityNorm = std::clamp(item.opacity * 0.01f, 0.0f, 1.0f);
        const float inner = 1.0f - featherNorm;
        const float rPx = std::max(1.0f, item.radius * refDim);
        const float rBg = std::clamp(1.5f * rPx, 6.0f, 64.0f);
        const float rBgU = rBg / fullWorkW;
        const float rBgV = rBg / fullWorkH;
        const float du = resolved.du;
        const float dv = resolved.dv;

        std::array<float, 8> cos8{};
        std::array<float, 8> sin8{};
        for (int k = 0; k < 8; ++k) {
            const float ang = static_cast<float>(k) * (2.0f * kSpotHealPi / 8.0f);
            cos8[k] = std::cos(ang);
            sin8[k] = std::sin(ang);
        }

        const int rowCount = y1 - y0;
        const int colCount = x1 - x0;
        parallelRowRanges(rowCount, colCount, [&](int rowBegin, int rowEnd) {
            for (int py = y0 + rowBegin; py < y0 + rowEnd; ++py) {
                const float vFull = roiOffsetY + ((static_cast<float>(py) + 0.5f) / static_cast<float>(height)) * roiScaleY;
                for (int px = x0; px < x1; ++px) {
                    const float uFull = roiOffsetX + ((static_cast<float>(px) + 0.5f) / static_cast<float>(width)) * roiScaleX;
                    const float alpha = evalSpotHealAlpha(item, uFull, vFull, sxScale, syScale, opacityNorm, inner);
                    if (alpha <= 0.0f) continue;

                    const size_t pixIdx = static_cast<size_t>(py) * static_cast<size_t>(width) + static_cast<size_t>(px);
                    const RGB dstPix = srcPixels[pixIdx];
                    const RGB srcSample = sampleWorkingNormalized(
                        srcPixels, width, height,
                        roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, roiActive,
                        auxPatches, uFull + du, vFull + dv);

                    RGB blended = srcSample;
                    if (item.mode == SpotHealMode::Heal) {
                        RGB dstBg{0.0f, 0.0f, 0.0f};
                        RGB srcBg{0.0f, 0.0f, 0.0f};
                        float wSum = 0.0f;
                        const float invOpacity = 1.0f / std::max(opacityNorm, 1e-4f);
                        for (int k = 0; k < 8; ++k) {
                            const float pkU = uFull + rBgU * cos8[k];
                            const float pkV = vFull + rBgV * sin8[k];
                            const float alphaTap = evalSpotHealAlpha(
                                item, pkU, pkV, sxScale, syScale, opacityNorm, inner);
                            const float wk = std::max(0.05f, 1.0f - alphaTap * invOpacity);
                            const RGB dTap = sampleWorkingNormalized(
                                srcPixels, width, height,
                                roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, roiActive,
                                auxPatches, pkU, pkV);
                            const RGB sTap = sampleWorkingNormalized(
                                srcPixels, width, height,
                                roiOffsetX, roiOffsetY, roiScaleX, roiScaleY, roiActive,
                                auxPatches, pkU + du, pkV + dv);
                            dstBg.r += wk * dTap.r;
                            dstBg.g += wk * dTap.g;
                            dstBg.b += wk * dTap.b;
                            srcBg.r += wk * sTap.r;
                            srcBg.g += wk * sTap.g;
                            srcBg.b += wk * sTap.b;
                            wSum += wk;
                        }
                        const float invWSum = 1.0f / std::max(wSum, 1e-6f);
                        dstBg.r *= invWSum;
                        dstBg.g *= invWSum;
                        dstBg.b *= invWSum;
                        srcBg.r *= invWSum;
                        srcBg.g *= invWSum;
                        srcBg.b *= invWSum;

                        const float hrR = dstBg.r + (srcSample.r - srcBg.r);
                        const float hrG = dstBg.g + (srcSample.g - srcBg.g);
                        const float hrB = dstBg.b + (srcSample.b - srcBg.b);
                        blended.r = unbounded ? hrR : std::max(0.0f, hrR);
                        blended.g = unbounded ? hrG : std::max(0.0f, hrG);
                        blended.b = unbounded ? hrB : std::max(0.0f, hrB);
                    }

                    dstPixels[pixIdx].r = dstPix.r + alpha * (blended.r - dstPix.r);
                    dstPixels[pixIdx].g = dstPix.g + alpha * (blended.g - dstPix.g);
                    dstPixels[pixIdx].b = dstPix.b + alpha * (blended.b - dstPix.b);
                }
            }
        });
    };

    if (activeIndices.size() == 1u) {
        const size_t idx = activeIndices[0];
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!computeItemBbox(options.items[idx], x0, y0, x1, y1)) {
            return;
        }
        std::vector<RGB> srcCopy = image.pixels;
        runItemPass(options.items[idx], (*resolvedItems)[idx], srcCopy.data(), image.pixels.data(), x0, y0, x1, y1);
        return;
    }

    std::vector<RGB> bufA = std::move(image.pixels);
    std::vector<RGB> bufB = bufA;
    std::vector<RGB>* cur = &bufA;
    std::vector<RGB>* next = &bufB;

    for (size_t step = 0; step < activeIndices.size(); ++step) {
        const size_t idx = activeIndices[step];
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        if (!computeItemBbox(options.items[idx], x0, y0, x1, y1)) {
            continue;
        }
        runItemPass(options.items[idx], (*resolvedItems)[idx], cur->data(), next->data(), x0, y0, x1, y1);
        std::swap(cur, next);
        if (step + 1u < activeIndices.size()) {
            const size_t rowPixCount = static_cast<size_t>(x1 - x0);
            for (int py = y0; py < y1; ++py) {
                const size_t rowOffset = static_cast<size_t>(py) * static_cast<size_t>(width) + static_cast<size_t>(x0);
                std::memcpy(next->data() + rowOffset, cur->data() + rowOffset, rowPixCount * sizeof(RGB));
            }
        }
    }

    image.pixels = std::move(*cur);
}

namespace {

void spotHealItemNormBounds(const SpotHealItem& item, float& minU, float& maxU, float& minV, float& maxV) noexcept {
    minU = maxU = item.target.x;
    minV = maxV = item.target.y;
    if (item.shape == SpotHealShape::Stroke && !item.points.empty()) {
        minU = maxU = item.points[0].x;
        minV = maxV = item.points[0].y;
        for (const auto& pt : item.points) {
            minU = std::min(minU, pt.x);
            maxU = std::max(maxU, pt.x);
            minV = std::min(minV, pt.y);
            maxV = std::max(maxV, pt.y);
        }
    }
}

} // namespace

int spotHealItemHaloPx(const SpotHealItem& item, int canvasW, int canvasH) noexcept {
    const float refDimCanvas = static_cast<float>(std::max(1, std::max(canvasW, canvasH)));
    const float rPx = std::max(1.0f, item.radius * refDimCanvas);
    const int rBg = static_cast<int>(std::ceil(std::clamp(1.5f * rPx, 6.0f, 64.0f)));
    return rBg + 4;
}

int computeSpotHealRoiHalo(const SpotHealOptions& options, int canvasW, int canvasH) noexcept {
    int spotHalo = 0;
    for (const auto& item : options.items) {
        if (!item.active()) continue;
        spotHalo = std::max(spotHalo, spotHealItemHaloPx(item, canvasW, canvasH));
    }
    return spotHalo;
}

RoiSubRect spotHealItemTargetRect(const SpotHealItem& item, int canvasW, int canvasH, int extraPad) noexcept {
    if (canvasW <= 0 || canvasH <= 0) return {};
    float minU = 0.0f, maxU = 0.0f, minV = 0.0f, maxV = 0.0f;
    spotHealItemNormBounds(item, minU, maxU, minV, maxV);
    const float refDimCanvas = static_cast<float>(std::max(1, std::max(canvasW, canvasH)));
    const int pad = static_cast<int>(std::ceil(std::max(1.0f, item.radius * refDimCanvas))) + extraPad;
    RoiSubRect r;
    r.x0 = std::max(0, static_cast<int>(std::floor(minU * static_cast<float>(canvasW))) - pad);
    r.y0 = std::max(0, static_cast<int>(std::floor(minV * static_cast<float>(canvasH))) - pad);
    r.x1 = std::min(canvasW, static_cast<int>(std::ceil(maxU * static_cast<float>(canvasW))) + pad);
    r.y1 = std::min(canvasH, static_cast<int>(std::ceil(maxV * static_cast<float>(canvasH))) + pad);
    return r;
}

RoiSubRect spotHealItemSourceRect(
    const SpotHealItem& item,
    const ResolvedSpotHealItem& resolved,
    int canvasW,
    int canvasH,
    double workScale
) noexcept {
    if (canvasW <= 0 || canvasH <= 0) return {};
    float minU = 0.0f, maxU = 0.0f, minV = 0.0f, maxV = 0.0f;
    spotHealItemNormBounds(item, minU, maxU, minV, maxV);
    const float workW = std::max(1.0f, static_cast<float>(std::lround(static_cast<double>(canvasW) * workScale)));
    const float workH = std::max(1.0f, static_cast<float>(std::lround(static_cast<double>(canvasH) * workScale)));
    const float refDimWork = std::max(workW, workH);
    const float rPxWork = std::max(1.0f, item.radius * refDimWork);
    const float rBgWork = std::clamp(1.5f * rPxWork, 6.0f, 64.0f);
    const int padWork = static_cast<int>(std::ceil(rPxWork + rBgWork)) + 4;
    const int padNative = static_cast<int>(std::ceil(static_cast<double>(padWork) / std::max(workScale, 1e-6)));
    const float sMinU = std::clamp(minU + resolved.du, 0.0f, 1.0f);
    const float sMaxU = std::clamp(maxU + resolved.du, 0.0f, 1.0f);
    const float sMinV = std::clamp(minV + resolved.dv, 0.0f, 1.0f);
    const float sMaxV = std::clamp(maxV + resolved.dv, 0.0f, 1.0f);
    RoiSubRect r;
    r.x0 = std::max(0, static_cast<int>(std::floor(sMinU * static_cast<float>(canvasW))) - padNative);
    r.y0 = std::max(0, static_cast<int>(std::floor(sMinV * static_cast<float>(canvasH))) - padNative);
    r.x1 = std::min(canvasW, static_cast<int>(std::ceil(sMaxU * static_cast<float>(canvasW))) + padNative);
    r.y1 = std::min(canvasH, static_cast<int>(std::ceil(sMaxV * static_cast<float>(canvasH))) + padNative);
    return r;
}

ImageData downsampleSpotHealGuide(
    const RGB* pixels,
    int srcWidth,
    int srcHeight,
    uint32_t dstWidth,
    uint32_t dstHeight
) {
    if (!pixels || srcWidth <= 0 || srcHeight <= 0 || dstWidth == 0 || dstHeight == 0) {
        return {};
    }
    ImageData out(static_cast<int>(dstWidth), static_cast<int>(dstHeight));
    if (static_cast<uint32_t>(srcWidth) == dstWidth && static_cast<uint32_t>(srcHeight) == dstHeight) {
        std::memcpy(out.pixels.data(), pixels, out.pixels.size() * sizeof(RGB));
        return out;
    }
    for (uint32_t dy = 0; dy < dstHeight; ++dy) {
        const float fy = ((static_cast<float>(dy) + 0.5f) / static_cast<float>(dstHeight)) *
            static_cast<float>(srcHeight) - 0.5f;
        const float clampedY = std::clamp(fy, 0.0f, static_cast<float>(srcHeight - 1));
        const int y0 = static_cast<int>(std::floor(clampedY));
        const int y1 = std::min(y0 + 1, srcHeight - 1);
        const float wy = clampedY - static_cast<float>(y0);
        for (uint32_t dx = 0; dx < dstWidth; ++dx) {
            const float fx = ((static_cast<float>(dx) + 0.5f) / static_cast<float>(dstWidth)) *
                static_cast<float>(srcWidth) - 0.5f;
            const float clampedX = std::clamp(fx, 0.0f, static_cast<float>(srcWidth - 1));
            const int x0 = static_cast<int>(std::floor(clampedX));
            const int x1 = std::min(x0 + 1, srcWidth - 1);
            const float wx = clampedX - static_cast<float>(x0);
            const RGB& p00 = pixels[static_cast<size_t>(y0) * static_cast<size_t>(srcWidth) + static_cast<size_t>(x0)];
            const RGB& p10 = pixels[static_cast<size_t>(y0) * static_cast<size_t>(srcWidth) + static_cast<size_t>(x1)];
            const RGB& p01 = pixels[static_cast<size_t>(y1) * static_cast<size_t>(srcWidth) + static_cast<size_t>(x0)];
            const RGB& p11 = pixels[static_cast<size_t>(y1) * static_cast<size_t>(srcWidth) + static_cast<size_t>(x1)];
            const float w00 = (1.0f - wx) * (1.0f - wy);
            const float w10 = wx * (1.0f - wy);
            const float w01 = (1.0f - wx) * wy;
            const float w11 = wx * wy;
            out.pixels[static_cast<size_t>(dy) * dstWidth + dx] = RGB{
                p00.r * w00 + p10.r * w10 + p01.r * w01 + p11.r * w11,
                p00.g * w00 + p10.g * w10 + p01.g * w01 + p11.g * w11,
                p00.b * w00 + p10.b * w10 + p01.b * w01 + p11.b * w11
            };
        }
    }
    return out;
}

} // namespace sony2fuji
