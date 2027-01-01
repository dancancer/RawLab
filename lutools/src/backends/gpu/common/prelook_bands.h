#pragma once

#include "domain/geometry/photo_geometry.h"
#include "domain/effects/photo_local_masks.h"
#include "domain/effects/photo_spot_heal.h"
#include "base/processing_cancellation.h"
#include "domain/recipe/render_params.h"
#include "backends/gpu/common/photo_bands.h"
#include "backends/gpu/common/photo_gpu.h"
#include "backends/gpu/common/photo_local_masks_shader.h"
#include "backends/gpu/common/photo_spot_heal_shader.h"
#include "sony2fuji/color_converter.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace sony2fuji::prelook_bands {

struct BandLimits {
    size_t baseBandBytes = kPhotoTileBytes;
    size_t maxBufferBytes = 0;
    size_t dispatchLimit = UINT32_MAX;
    const char* backendName = "GPU";
};

inline uint32_t localMaskLayerBandHalo(const LocalMaskGpuLayerDispatchMeta& meta) noexcept {
    uint32_t h = 0u;
    if (meta.hasDehaze) h += meta.dehazeRadius;
    if (meta.hasDenoise) h += 2u;
    if (meta.hasClarity) h += meta.clarityRadius;
    if (meta.hasTexture) h += meta.textureRadius;
    if (meta.hasSharpening) h += meta.sharpenRadius;
    return h;
}

inline size_t preLookBandLimit(uint32_t width, uint32_t height, uint32_t halo, size_t baseBytes) noexcept {
    const size_t rowBytes = static_cast<size_t>(width) * sizeof(RGB);
    const size_t minRows = std::min<size_t>(
        height, static_cast<size_t>(2u) * (static_cast<size_t>(halo) + 2u) + std::min<size_t>(height, 32u));
    const size_t haloBytes = (rowBytes == 0u || minRows <= std::numeric_limits<size_t>::max() / rowBytes)
        ? minRows * rowBytes : std::numeric_limits<size_t>::max();
    return std::max(baseBytes, haloBytes);
}

inline size_t preLookDispatchLimit(uint32_t width, uint32_t halo, size_t dispatchLimit) noexcept {
    const size_t padPixels = static_cast<size_t>(2u * halo + 4u) * width;
    return dispatchLimit > padPixels + width ? dispatchLimit - padPixels : static_cast<size_t>(width);
}

inline void checkBandLimit(size_t bandLimit, const BandLimits& limits, const char* what) {
    if (limits.maxBufferBytes > 0u && bandLimit > limits.maxBufferBytes) {
        throw GpuCapabilityLimitError(std::string(what) + " band exceeds " + limits.backendName + " buffer limit");
    }
}

inline const std::vector<ResolvedSpotHealItem>* resolveSpotHealItems(
    const GpuSourceSpan& input,
    const ColorConverter::Matrix3x3& toSrgb,
    const RGB& exposureWb,
    const RenderParams& params,
    std::vector<ResolvedSpotHealItem>& localResolved
) {
    if (params.resolvedSpotHeal && params.resolvedSpotHeal->size() == params.spotHeal.items.size()) {
        return params.resolvedSpotHeal.get();
    }
    bool needGuide = false;
    for (const auto& item : params.spotHeal.items) {
        if (item.active() && item.sourceMode == SpotHealSourceMode::Auto) {
            needGuide = true;
            break;
        }
    }
    ImageData linearGuide;
    if (needGuide && input.pixels != nullptr && input.width > 0 && input.height > 0) {
        const int longest = std::max(input.width, input.height);
        const float gs = (longest > 512) ? (512.0f / static_cast<float>(longest)) : 1.0f;
        const uint32_t gw = std::max(1u, static_cast<uint32_t>(std::lround(input.width * gs)));
        const uint32_t gh = std::max(1u, static_cast<uint32_t>(std::lround(input.height * gs)));
        linearGuide = downsampleSpotHealGuide(input.pixels, input.width, input.height, gw, gh);
        for (auto& px : linearGuide.pixels) {
            const RGB q = ColorConverter::applyMatrix(px, toSrgb);
            px = params.displayV5ExpWb.active
                ? applyDisplayV5ExposureWb(q, params.displayV5ExpWb)
                : RGB(q.r * exposureWb.r, q.g * exposureWb.g, q.b * exposureWb.b);
        }
    }
    resolveSpotHealSources(linearGuide, params.spotHeal, params.roiMap, localResolved);
    return &localResolved;
}

struct LocalMaskBandJob {
    const RGB* source = nullptr;
    const uint16_t* savedWeightIn = nullptr; // when reading saved weights in Stage 8 (bandRows * width)
    uint16_t* savedWeightOut = nullptr;      // when saving Stage 6 weights (outRows * width)
    uint32_t width = 0u;
    uint32_t bandRows = 0u;
    const LocalMaskGpuPackResult* pack = nullptr;
    uint32_t layerBegin = 0u;
    uint32_t layerEnd = 0u;
    bool spatial = false;
    bool modifiesImage = true;
    bool displayV5ExpWbPass = false;
    bool saveWeightOnly = false;
    uint32_t outRowOffset = 0u;
    uint32_t outRows = 0u;
    RGB* out = nullptr;
    size_t capacityPixels = 0u;
};

template <typename RunBand>
void runLocalMaskBandGroup(
    ImageData& host, const RenderParams& params, const BandLimits& limits, RunBand&& runBand,
    const LocalMaskPreparedAnchors* anchorsPtr, bool unbounded, bool basicV5,
    const LocalMaskBasicV5GpuContext* basicV5Ctx, const LocalMaskDehazeV5GpuContext* effectiveDzCtx,
    LocalMaskSavedWeights* savedWeightsOut, const LocalMaskSavedWeights* savedWeightsIn,
    uint32_t yStart, uint32_t yEnd, uint32_t groupHalo, uint32_t li, uint32_t groupEnd,
    bool isSpatial, bool groupModifiesImage, int wSlot,
    bool isDisplayV5ExpWbPass, bool isSaveWeightOnly, bool readPreSavedStage6Weight = false
) {
    if (yStart >= yEnd) return;
    const uint32_t pw = static_cast<uint32_t>(host.width);
    const uint32_t ph = static_cast<uint32_t>(host.height);
    const size_t bandLimit = preLookBandLimit(pw, ph, groupHalo, limits.baseBandBytes);
    checkBandLimit(bandLimit, limits, "Local mask");
    const PhotoBands plan(pw, ph, pw, ph, bandLimit, preLookDispatchLimit(pw, groupHalo, limits.dispatchLimit));
    size_t capacity = 0u;
    for (uint32_t row = yStart; row < yEnd;) {
        const auto band = plan.at(row, groupHalo);
        capacity = std::max(capacity, static_cast<size_t>(band.last - band.first + 1u) * pw);
        row += std::min(band.rows, yEnd - row);
    }
    ImageData passOut;
    if (groupModifiesImage) passOut = ImageData(static_cast<int>(pw), static_cast<int>(yEnd - yStart));
    LocalMaskGpuPackResult bandPack;
    for (uint32_t row = yStart; row < yEnd;) {
        checkProcessingCancellation();
        const auto band = plan.at(row, groupHalo);
        const uint32_t outRows = std::min(band.rows, yEnd - row);
        const uint32_t bandRows = band.last - band.first + 1u;
        const SubRectMap bandRoi = composeBandSubRectMap(params.roiMap, pw, ph, band.first, bandRows);
        float bandRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
        fillRoiNormalizedRect(bandRoi, bandRoiRect);
        if (!packLocalMasksGpuDescriptor(params.localMasks, anchorsPtr, static_cast<int>(pw),
                static_cast<int>(bandRows), bandRoiRect, bandPack, unbounded, nullptr,
                basicV5, basicV5Ctx, effectiveDzCtx, params.displayInput, readPreSavedStage6Weight)) {
            throw GpuCapabilityLimitError(
                std::string("Local masks band descriptor packing failed for ") + limits.backendName);
        }
        LocalMaskBandJob job;
        job.source = host.pixels.data() + static_cast<size_t>(band.first) * pw;
        if (effectiveDzCtx != nullptr && wSlot >= 0 && savedWeightsIn && !savedWeightsIn->empty() &&
            wSlot < savedWeightsIn->layerCount) {
            job.savedWeightIn = savedWeightsIn->plane(wSlot) + static_cast<size_t>(band.first) * pw;
        } else if (effectiveDzCtx == nullptr && readPreSavedStage6Weight && wSlot >= 0 &&
            savedWeightsOut && !savedWeightsOut->empty() && wSlot < savedWeightsOut->layerCount) {
            job.savedWeightIn = savedWeightsOut->plane(wSlot) + static_cast<size_t>(band.first) * pw;
        } else if (effectiveDzCtx == nullptr && !readPreSavedStage6Weight && wSlot >= 0 &&
            savedWeightsOut && !savedWeightsOut->empty() && wSlot < savedWeightsOut->layerCount) {
            job.savedWeightOut = savedWeightsOut->plane(wSlot) + static_cast<size_t>(row) * pw;
        }
        job.width = pw; job.bandRows = bandRows; job.pack = &bandPack;
        job.layerBegin = li; job.layerEnd = groupEnd;
        job.spatial = isSpatial; job.modifiesImage = groupModifiesImage;
        job.displayV5ExpWbPass = isDisplayV5ExpWbPass;
        job.saveWeightOnly = isSaveWeightOnly;
        job.outRowOffset = row - band.first; job.outRows = outRows;
        job.out = groupModifiesImage ? (passOut.pixels.data() + static_cast<size_t>(row - yStart) * pw) : nullptr;
        job.capacityPixels = capacity;
        runBand(job);
        row += outRows;
    }
    if (groupModifiesImage) {
        std::memcpy(host.pixels.data() + static_cast<size_t>(yStart) * pw,
                    passOut.pixels.data(), passOut.pixels.size() * sizeof(RGB));
    }
}

template <typename RunBand>
void runLocalMasksBanded(ImageData& host, const RenderParams& params, const BandLimits& limits, RunBand&& runBand,
                         const LocalMaskBasicV5GpuContext* basicV5Ctx = nullptr,
                         const LocalMaskDehazeV5GpuContext* dehazeV5Ctx = nullptr,
                         LocalMaskSavedWeights* savedWeightsOut = nullptr,
                         const LocalMaskSavedWeights* savedWeightsIn = nullptr) {
    const uint32_t pw = static_cast<uint32_t>(host.width);
    const uint32_t ph = static_cast<uint32_t>(host.height);
    if (pw == 0u || ph == 0u) return;
    const bool unbounded = usesSceneGamutCompression(params.processingVersion);
    const bool basicV5 = usesBasicV5Controls(params.processingVersion);
    if (dehazeV5Ctx == nullptr && !localMasksHavePreLookWork(params.processingVersion, params.localMasks)) return;
    LocalMaskDehazeV5GpuContext bandDzCtx{};
    const LocalMaskDehazeV5GpuContext* effectiveDzCtx = dehazeV5Ctx;
    if (dehazeV5Ctx != nullptr) {
        bandDzCtx = *dehazeV5Ctx;
        bandDzCtx.useSavedWeights = (savedWeightsIn != nullptr && !savedWeightsIn->empty());
        bandDzCtx.bandedWeightSlot0 = true;
        effectiveDzCtx = &bandDzCtx;
    }
    float outerRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(params.roiMap, outerRoiRect);
    LocalMaskGpuPackResult fullPack;
    if (!packLocalMasksGpuDescriptor(params.localMasks, params.precomputedLocalMaskAnchors,
            static_cast<int>(pw), static_cast<int>(ph), outerRoiRect, fullPack, unbounded, nullptr,
            basicV5, basicV5Ctx, effectiveDzCtx, params.displayInput)) {
        throw GpuCapabilityLimitError(std::string("Local masks descriptor packing failed for ") + limits.backendName);
    }
    LocalMaskSavedWeights localStage6Weights;
    LocalMaskSavedWeights* activeWeightsOut = savedWeightsOut
        ? savedWeightsOut : ((dehazeV5Ctx == nullptr && fullPack.hasDisplayV5ExpWb && fullPack.savedWeightLayerCount > 0u) ? &localStage6Weights : nullptr);
    if (activeWeightsOut && dehazeV5Ctx == nullptr) {
        *activeWeightsOut = LocalMaskSavedWeights{};
        if (fullPack.savedWeightLayerCount > 0u) {
            activeWeightsOut->allocate(static_cast<int>(pw), static_cast<int>(ph), static_cast<int>(fullPack.savedWeightLayerCount));
        }
    }
    LocalMaskPreparedAnchors localAnchors;
    const LocalMaskPreparedAnchors* anchorsPtr = params.precomputedLocalMaskAnchors;
    if (fullPack.anyAutoMask && anchorsPtr == nullptr) {
        localAnchors = prepareLocalMaskAnchors(host, params.localMasks, params.roiMap.active() ? &params.roiMap : nullptr);
        anchorsPtr = &localAnchors;
    }

    const double outerOffY = params.roiMap.active()
        ? (params.roiMap.sourceY0 / static_cast<double>(params.roiMap.fullHeight)) : 0.0;
    const double outerScaleY = params.roiMap.active()
        ? std::max(1e-6, params.roiMap.sourceSpanY / static_cast<double>(params.roiMap.fullHeight)) : 1.0;
    const uint32_t layersWordOffset = fullPack.words[9u];
    auto layerRowRange = [&](uint32_t li, uint32_t& outY0, uint32_t& outY1) {
        const uint32_t base = layersWordOffset + li * kLocalMaskGpuLayerWords;
        if (!fullPack.words[base + 285u]) { outY0 = 0u; outY1 = ph; return; }
        float by0 = 0.0f, by1 = 0.0f;
        std::memcpy(&by0, &fullPack.words[base + 289u], sizeof(float));
        std::memcpy(&by1, &fullPack.words[base + 291u], sizeof(float));
        if (by1 < by0) { outY0 = 0u; outY1 = 0u; return; }
        const double py0 = (static_cast<double>(by0) - outerOffY) / outerScaleY * static_cast<double>(ph);
        const double py1 = (static_cast<double>(by1) - outerOffY) / outerScaleY * static_cast<double>(ph);
        outY0 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::floor(py0)) - 2, 0, ph));
        outY1 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::ceil(py1)) + 2, 0, ph));
    };

    const uint32_t layerCount = static_cast<uint32_t>(fullPack.layers.size());
    auto runGroup = [&](uint32_t yStart, uint32_t yEnd, uint32_t groupHalo, uint32_t li, uint32_t groupEnd,
                        bool isSpatial, bool groupModifiesImage, int wSlot,
                        bool isDisplayV5ExpWbPass, bool isSaveWeightOnly, bool readPreSavedStage6 = false) {
        runLocalMaskBandGroup(host, params, limits, runBand, anchorsPtr, unbounded, basicV5,
            basicV5Ctx, effectiveDzCtx, activeWeightsOut, savedWeightsIn,
            yStart, yEnd, groupHalo, li, groupEnd, isSpatial, groupModifiesImage, wSlot,
            isDisplayV5ExpWbPass, isSaveWeightOnly, readPreSavedStage6);
    };

    std::vector<uint8_t> weightSaved(layerCount, 0u);
    if (effectiveDzCtx == nullptr && fullPack.hasDisplayV5ExpWb) {
        uint32_t uY0 = ph, uY1 = 0u;
        for (uint32_t li = 0u; li < layerCount; ++li) {
            uint32_t ly0 = 0u, ly1 = 0u;
            layerRowRange(li, ly0, ly1);
            if (ly0 >= ly1) continue;
            if (fullPack.layers[li].hasDisplayV5ExpWb) {
                uY0 = std::min(uY0, ly0);
                uY1 = std::max(uY1, ly1);
            }
            const int wSlot = fullPack.layers[li].savedWeightSlot;
            if (wSlot >= 0 && activeWeightsOut && !activeWeightsOut->empty()) {
                runGroup(ly0, ly1, 0u, li, li + 1u, false, false, wSlot, false, true, false);
                weightSaved[li] = 1u;
            }
        }
        if (uY0 < uY1) {
            runGroup(uY0, uY1, 0u, 0u, layerCount, false, true, -1, true, false, false);
        }
    }

    for (uint32_t li = 0u; li < layerCount;) {
        const bool isSpatial = fullPack.layers[li].hasSpatialOps;
        const bool readPreSaved = (effectiveDzCtx == nullptr && weightSaved[li] != 0u);
        const int wSlot = fullPack.layers[li].savedWeightSlot;
        if (effectiveDzCtx == nullptr && !fullPack.layers[li].hasStage6Work && (readPreSaved || wSlot < 0)) {
            ++li;
            continue;
        }
        const bool isolateLayer = isSpatial || (wSlot >= 0);
        uint32_t groupEnd = li + 1u;
        uint32_t yStart = 0u, yEnd = 0u;
        layerRowRange(li, yStart, yEnd);
        if (!isolateLayer) {
            while (groupEnd < layerCount && !fullPack.layers[groupEnd].hasSpatialOps &&
                   fullPack.layers[groupEnd].savedWeightSlot < 0) {
                if (effectiveDzCtx != nullptr || fullPack.layers[groupEnd].hasStage6Work) {
                    uint32_t ly0 = 0u, ly1 = 0u;
                    layerRowRange(groupEnd, ly0, ly1);
                    if (ly0 < ly1) {
                        if (yStart >= yEnd) { yStart = ly0; yEnd = ly1; }
                        else { yStart = std::min(yStart, ly0); yEnd = std::max(yEnd, ly1); }
                    }
                }
                ++groupEnd;
            }
        }
        if (yStart >= yEnd) {
            li = groupEnd;
            continue;
        }
        bool groupModifiesImage = (effectiveDzCtx != nullptr);
        if (!groupModifiesImage) {
            for (uint32_t gi = li; gi < groupEnd; ++gi) {
                if (fullPack.layers[gi].hasStage6Work) { groupModifiesImage = true; break; }
            }
        }
        const uint32_t groupHalo = isSpatial ? localMaskLayerBandHalo(fullPack.layers[li]) : 0u;
        runGroup(yStart, yEnd, groupHalo, li, groupEnd, isSpatial, groupModifiesImage, wSlot, false, false, readPreSaved);
        li = groupEnd;
    }
}

struct SpotHealBandJob {
    const RGB* source = nullptr;
    uint32_t width = 0u;
    uint32_t bandRows = 0u;
    const PackedSpotHealGpuDescriptor* packed = nullptr;
    const SpotHealGpuItem* item = nullptr;
    uint32_t outRowOffset = 0u;
    uint32_t outRows = 0u;
    RGB* out = nullptr;
    size_t capacityPixels = 0u;
};

template <typename RunBand>
void runSpotHealBanded(
    ImageData& host,
    const std::vector<ResolvedSpotHealItem>& resolved,
    const RenderParams& params,
    const BandLimits& limits,
    RunBand&& runBand
) {
    const uint32_t pw = static_cast<uint32_t>(host.width);
    const uint32_t ph = static_cast<uint32_t>(host.height);
    if (pw == 0u || ph == 0u || !params.spotHeal.active()) return;
    if (resolved.size() != params.spotHeal.items.size()) return;
    const bool unbounded = usesSceneGamutCompression(params.processingVersion);
    const bool outerRoiActive = params.roiMap.active();
    const double outerOffX = outerRoiActive ? (params.roiMap.sourceX0 / static_cast<double>(params.roiMap.fullWidth)) : 0.0;
    const double outerOffY = outerRoiActive ? (params.roiMap.sourceY0 / static_cast<double>(params.roiMap.fullHeight)) : 0.0;
    const double outerScaleX = outerRoiActive
        ? std::max(1e-6, params.roiMap.sourceSpanX / static_cast<double>(params.roiMap.fullWidth)) : 1.0;
    const double outerScaleY = outerRoiActive
        ? std::max(1e-6, params.roiMap.sourceSpanY / static_cast<double>(params.roiMap.fullHeight)) : 1.0;
    const double fullWorkW = static_cast<double>(pw) / outerScaleX;
    const double fullWorkH = static_cast<double>(ph) / outerScaleY;
    const double invFullW = 1.0 / std::max(1.0, fullWorkW);
    const double invFullH = 1.0 / std::max(1.0, fullWorkH);
    const int fullWorkWInt = std::max(1, static_cast<int>(std::lround(fullWorkW)));
    const int fullWorkHInt = std::max(1, static_cast<int>(std::lround(fullWorkH)));

    std::vector<RGB> bandRowsOut;
    for (size_t i = 0; i < params.spotHeal.items.size(); ++i) {
        const SpotHealItem& item = params.spotHeal.items[i];
        const ResolvedSpotHealItem& res = resolved[i];
        if (!item.active() || !res.active) continue;
        SpotHealOptions singleOpts;
        singleOpts.items.push_back(item);
        const std::vector<ResolvedSpotHealItem> singleResolved{res};
        const auto itemPacked = packSpotHealGpuDescriptor(pw, ph, params.roiMap, singleOpts, singleResolved, nullptr, unbounded);
        if (!itemPacked.valid || itemPacked.items.empty()) continue;
        const auto& gi = itemPacked.items[0];
        if (gi.bboxX0 >= gi.bboxX1 || gi.bboxY0 >= gi.bboxY1) continue;

        const uint32_t halo = static_cast<uint32_t>(spotHealItemHaloPx(item, fullWorkWInt, fullWorkHInt));
        const size_t bandLimit = preLookBandLimit(pw, ph, halo, limits.baseBandBytes);
        checkBandLimit(bandLimit, limits, "Spot heal");
        const double uMin = outerOffX + ((static_cast<double>(gi.bboxX0) + 0.5) / pw) * outerScaleX;
        const double uMax = outerOffX + ((static_cast<double>(gi.bboxX1) - 0.5) / pw) * outerScaleX;
        const double srcUMin = std::clamp(uMin + res.du - gi.rBgU - 2.0 * invFullW, 0.0, 1.0);
        const double srcUMax = std::clamp(uMax + res.du + gi.rBgU + 2.0 * invFullW, 0.0, 1.0);
        const int sX0 = std::clamp(static_cast<int>(std::floor((srcUMin - outerOffX) / outerScaleX * pw)) - 2, 0, static_cast<int>(pw));
        const int sX1 = std::clamp(static_cast<int>(std::ceil((srcUMax - outerOffX) / outerScaleX * pw)) + 2, 0, static_cast<int>(pw));
        const uint32_t auxWidth = sX1 > sX0 ? static_cast<uint32_t>(sX1 - sX0) : 0u;
        uint32_t maxAuxOutRows = gi.bboxY1 - gi.bboxY0;
        if (auxWidth > 0u) {
            const size_t auxRowBytes = static_cast<size_t>(auxWidth) * sizeof(RGB);
            const size_t auxBudgetBytes = limits.baseBandBytes > 0u
                ? std::min(kPhotoTileBytes, limits.baseBandBytes) : kPhotoTileBytes;
            const size_t maxAuxHeight = std::max<size_t>(1u, auxBudgetBytes / std::max<size_t>(1u, auxRowBytes));
            const size_t padH = static_cast<size_t>(2u * halo + 4u);
            maxAuxOutRows = static_cast<uint32_t>(std::max<size_t>(1u, maxAuxHeight > padH ? maxAuxHeight - padH : 1u));
        }

        const PhotoBands plan(pw, ph, pw, ph, bandLimit, preLookDispatchLimit(pw, halo, limits.dispatchLimit));
        size_t capacity = 0u;
        for (uint32_t row = gi.bboxY0; row < gi.bboxY1;) {
            const auto band = plan.at(row, halo);
            capacity = std::max(capacity, static_cast<size_t>(band.last - band.first + 1u) * pw);
            row += std::min({band.rows, gi.bboxY1 - row, maxAuxOutRows});
        }
        const uint32_t bw = gi.bboxX1 - gi.bboxX0;
        const uint32_t bh = gi.bboxY1 - gi.bboxY0;
        ImageData itemOut(static_cast<int>(bw), static_cast<int>(bh));
        for (uint32_t row = gi.bboxY0; row < gi.bboxY1;) {
            checkProcessingCancellation();
            const auto band = plan.at(row, halo);
            const uint32_t outRows = std::min({band.rows, gi.bboxY1 - row, maxAuxOutRows});
            const uint32_t bandRows = band.last - band.first + 1u;
            const SubRectMap bandRoi = composeBandSubRectMap(params.roiMap, pw, ph, band.first, bandRows);
            SpotHealAuxPatchSet bandAux;
            const double vMin = outerOffY + ((static_cast<double>(row) + 0.5) / ph) * outerScaleY;
            const double vMax = outerOffY + ((static_cast<double>(row + outRows) - 0.5) / ph) * outerScaleY;
            const double srcVMin = std::clamp(vMin + res.dv - gi.rBgV - 2.0 * invFullH, 0.0, 1.0);
            const double srcVMax = std::clamp(vMax + res.dv + gi.rBgV + 2.0 * invFullH, 0.0, 1.0);
            const int sY0 = std::clamp(static_cast<int>(std::floor((srcVMin - outerOffY) / outerScaleY * ph)) - 2, 0, static_cast<int>(ph));
            const int sY1 = std::clamp(static_cast<int>(std::ceil((srcVMax - outerOffY) / outerScaleY * ph)) + 2, 0, static_cast<int>(ph));
            if (sX0 < sX1 && sY0 < sY1 && (sY0 < static_cast<int>(band.first) || sY1 > static_cast<int>(band.last) + 1)) {
                SpotHealAuxPatch slice;
                slice.normX0 = static_cast<float>(outerOffX + (static_cast<double>(sX0) / pw) * outerScaleX);
                slice.normY0 = static_cast<float>(outerOffY + (static_cast<double>(sY0) / ph) * outerScaleY);
                slice.normX1 = static_cast<float>(outerOffX + (static_cast<double>(sX1) / pw) * outerScaleX);
                slice.normY1 = static_cast<float>(outerOffY + (static_cast<double>(sY1) / ph) * outerScaleY);
                slice.width = sX1 - sX0;
                slice.height = sY1 - sY0;
                slice.pixels.resize(static_cast<size_t>(slice.width) * slice.height);
                for (int dy = 0; dy < slice.height; ++dy) {
                    std::memcpy(slice.pixels.data() + static_cast<size_t>(dy) * slice.width,
                                host.pixels.data() + static_cast<size_t>(sY0 + dy) * pw + sX0,
                                static_cast<size_t>(slice.width) * sizeof(RGB));
                }
                bandAux.patches.push_back(std::move(slice));
            }
            if (outerRoiActive && params.spotHealAuxPatches && !params.spotHealAuxPatches->empty()) {
                for (const auto& pAux : params.spotHealAuxPatches->patches) bandAux.patches.push_back(pAux);
            }
            const auto bandPacked = packSpotHealGpuDescriptor(pw, bandRows, bandRoi, singleOpts, singleResolved,
                bandAux.empty() ? nullptr : &bandAux, unbounded);
            if (!bandPacked.valid || bandPacked.items.empty()) {
                for (uint32_t dy = 0u; dy < outRows; ++dy) {
                    std::memcpy(itemOut.pixels.data() + static_cast<size_t>(row - gi.bboxY0 + dy) * bw,
                                host.pixels.data() + static_cast<size_t>(row + dy) * pw + gi.bboxX0,
                                static_cast<size_t>(bw) * sizeof(RGB));
                }
                row += outRows;
                continue;
            }
            bandRowsOut.resize(static_cast<size_t>(outRows) * pw);
            SpotHealBandJob job;
            job.source = host.pixels.data() + static_cast<size_t>(band.first) * pw;
            job.width = pw;
            job.bandRows = bandRows;
            job.packed = &bandPacked;
            job.item = &bandPacked.items[0];
            job.outRowOffset = row - band.first;
            job.outRows = outRows;
            job.out = bandRowsOut.data();
            job.capacityPixels = capacity;
            runBand(job);
            for (uint32_t dy = 0u; dy < outRows; ++dy) {
                std::memcpy(itemOut.pixels.data() + static_cast<size_t>(row - gi.bboxY0 + dy) * bw,
                            bandRowsOut.data() + static_cast<size_t>(dy) * pw + gi.bboxX0,
                            static_cast<size_t>(bw) * sizeof(RGB));
            }
            row += outRows;
        }
        for (uint32_t dy = 0u; dy < bh; ++dy) {
            std::memcpy(host.pixels.data() + static_cast<size_t>(gi.bboxY0 + dy) * pw + gi.bboxX0,
                        itemOut.pixels.data() + static_cast<size_t>(dy) * bw,
                        static_cast<size_t>(bw) * sizeof(RGB));
        }
    }
}

}
