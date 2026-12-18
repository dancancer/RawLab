#include "analog_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace rawlab::analog {
namespace {

int64_t mipBlurReachPx(float sigmaPx) noexcept {
    if (!(sigmaPx > 0.0f)) return 0;
    int level = 0;
    while (level < 6 && sigmaPx / static_cast<float>(1 << level) > 4.0f) ++level;
    const float levelSigma = std::max(0.4f, sigmaPx / static_cast<float>(1 << level));
    const int64_t radius = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(3.0f * levelSigma)), 1, 64);
    return (radius + 5) << level;
}

int64_t canvasMipBlurReachPx(float sigmaPx, int canvasDiv) noexcept {
    if (!(sigmaPx > 0.0f)) return 0;
    const int div = std::max(1, canvasDiv);
    int level = 0;
    while (level < 5 && (sigmaPx / static_cast<float>(div << level)) > 4.0f) ++level;
    const int64_t totalDiv = static_cast<int64_t>(div << level);
    const float levelSigma = std::max(0.4f, sigmaPx / static_cast<float>(totalDiv));
    const int64_t radius = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(3.0f * levelSigma)), 1, 64);
    return (radius + 5) * totalDiv + (div > 1 ? 2 * static_cast<int64_t>(div) : 0);
}

int64_t directBlurReachPx(float sigmaPx) noexcept {
    return std::clamp<int64_t>(static_cast<int64_t>(std::ceil(3.0f * sigmaPx)), 1, 64);
}

int32_t diffusionReachPx(const rawlab_analog_halo_query_v1& q, int64_t& out) {
    out = 0;
    rawlab_analog_diffusion_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = q.purpose;
    exec.params_json = q.diffusion_json;
    exec.exif_focal_35mm = q.exif_focal_35mm;
    ParsedDiffusionParams p{};
    if (!parseDiffusionParams(exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled || p.intensity <= 1e-5f) return RAWLAB_ANALOG_OK;

    const AssetStore* store = loadAssetStore();
    if (!store) return RAWLAB_ANALOG_UNAVAILABLE;
    const DiffusionRecord* rec = store->findDiffusion(p.family, p.preset);
    if (!rec) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    const float sigmaFactor =
        diffusionSigmaFactor(static_cast<float>(std::max(q.full_width, q.full_height)), p.focalMm);
    int64_t psf = 0;
    for (uint32_t k = 0; k < rec->scaleCount && k < 4u; ++k) {
        const float sigmaPx = rec->sigma[k] * sigmaFactor;
        const float wMax = std::max({rec->weight[k][0], rec->weight[k][1], rec->weight[k][2]});
        if (sigmaPx <= 0.05f || wMax <= 1e-6f) continue;
        psf = std::max(psf, mipBlurReachPx(sigmaPx));
    }
    if (psf == 0) return RAWLAB_ANALOG_OK;
    const int64_t ring = p.recoveryEnabled
        ? std::clamp<int64_t>(static_cast<int64_t>(std::lround(p.recoveryRadius)), 2, 24)
        : 0;
    out = psf + ring;
    return RAWLAB_ANALOG_OK;
}

int32_t filmReachPx(const rawlab_analog_halo_query_v1& q, int64_t& out) {
    out = 0;
    rawlab_analog_film_exec_v1 exec{};
    exec.struct_size = sizeof(exec);
    exec.purpose = q.purpose;
    exec.params_json = q.film_json;
    exec.strength_override = -1.0f;
    ParsedFilmParams p{};
    if (!parseFilmParams(exec, p)) return RAWLAB_ANALOG_INVALID_ARGUMENT;
    if (!p.enabled || p.strength <= 1e-5f) return RAWLAB_ANALOG_OK;

    int64_t reach = 0;
    const AssetStore* store = loadAssetStore();
    const StockEntry* stock = store ? store->findStock(p.stockName) : nullptr;
    const StockExtData* ext = (store && stock) ? store->findStockExt(*stock) : nullptr;
    const float shortPx = static_cast<float>(std::min(q.full_width, q.full_height));
    const float maxPx = static_cast<float>(std::max(q.full_width, q.full_height));
    const float gateMm = gateShortEdgeMm(p.format);
    const float pxPerMm = shortPx / std::max(gateMm, 3.0f);

    if (ext && ext->valid && ext->mtfStrength > 1e-4f) {
        const float maxMtfMm = std::max({ext->mtfSigmaMm[0], ext->mtfSigmaMm[1], ext->mtfSigmaMm[2]});
        const float mtfSigmaPx = std::clamp(maxMtfMm * pxPerMm, 0.0f, 6.0f);
        if (mtfSigmaPx > 0.15f) {
            reach += std::clamp<int64_t>(static_cast<int64_t>(std::ceil(3.5f * mtfSigmaPx)), 1, 24);
        }
    }
    if (p.halEnabled && p.halAmount > 1e-4f) {
        const int canvasDiv = halationCanvasDivisor(maxPx, q.full_width, q.full_height);
        const bool hasExtHal = (ext != nullptr && ext->valid &&
            std::max({ext->halSigmaMm[0], ext->halSigmaMm[1], ext->halSigmaMm[2]}) > 1e-4f);
        if (hasExtHal) {
            const float maxHalMm = std::max({ext->halSigmaMm[0], ext->halSigmaMm[1], ext->halSigmaMm[2]});
            const float maxHalPx = maxHalMm * pxPerMm * std::clamp(p.halRadiusScale, 0.25f, 4.0f) *
                std::max(1.0f, ext->halSigmaGMul);
            reach += canvasMipBlurReachPx(maxHalPx, canvasDiv);
        } else {
            const float resScale = halationResScale(shortPx, gateMm, p.halRadiusScale);
            reach += canvasMipBlurReachPx(kHalationRedSigmas[2] * kHalationGreenSigmaMul * resScale, canvasDiv);
        }
    }
    if (ext && ext->valid && ext->dirStrength > 1e-4f) {
        const float dirHalfSigma = std::clamp(ext->dirRadiusMm * pxPerMm * 0.5f, 0.5f, 10.0f);
        const int64_t halfRad = std::clamp<int64_t>(static_cast<int64_t>(std::ceil(3.0f * dirHalfSigma)), 1, 32);
        reach += 2 * (halfRad * 2 + 2);
    }
    if (p.acutanceEnabled && p.acutanceAmount > 1e-4f) {
        reach += directBlurReachPx(std::max(0.4f, p.acutanceRadius));
        if (p.acutanceRinging > 1e-4f) {
            const int64_t ringHalfRad = directBlurReachPx(std::max(0.4f, p.acutanceRadius));
            reach += ringHalfRad * 2 + 4;
        }
    }
    out = reach;
    return RAWLAB_ANALOG_OK;
}

} // namespace

int32_t queryRoiHaloPx(const rawlab_analog_halo_query_v1* query, int32_t* outHaloPx) {
    if (!query || !outHaloPx || query->struct_size != sizeof(rawlab_analog_halo_query_v1)) {
        return RAWLAB_ANALOG_INVALID_ARGUMENT;
    }
    *outHaloPx = 0;
    if (!query->diffusion_json && !query->film_json) return RAWLAB_ANALOG_OK;
    if (query->full_width <= 0 || query->full_height <= 0) return RAWLAB_ANALOG_INVALID_ARGUMENT;

    int64_t diffusion = 0;
    int64_t film = 0;
    if (query->diffusion_json) {
        const int32_t rc = diffusionReachPx(*query, diffusion);
        if (rc != RAWLAB_ANALOG_OK) return rc;
    }
    if (query->film_json) {
        const int32_t rc = filmReachPx(*query, film);
        if (rc != RAWLAB_ANALOG_OK) return rc;
    }
    *outHaloPx = static_cast<int32_t>(std::min<int64_t>(diffusion + film, std::numeric_limits<int32_t>::max()));
    return RAWLAB_ANALOG_OK;
}

} // namespace rawlab::analog
