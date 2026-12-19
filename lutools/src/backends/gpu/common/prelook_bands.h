#pragma once

// #933 G4（GLES / Metal）：前段线性阶段（污点修复、局部蒙版）的 T2 主机分带编排。
// 带规划、带内 ROI 合成与跨带污点源切片与 D3D11 T2（PR #990）逐项一致，后端只负责
// “上传一带 → 跑既有着色器 → 读回输出行”。全部数学仍走 core/ 与既有描述符打包函数。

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

// 后端分带上限：baseBandBytes 为常规单带字节，maxBufferBytes 为单资源上限（0 = 不限），
// dispatchLimit 为单次调度可覆盖的像素数上限。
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

// 单带缓冲上限：至少装下上下 halo（含 PhotoBands 额外 2 行）+ 32 输出行，与 gpu_execution_plan 一致。
inline size_t preLookBandLimit(uint32_t width, uint32_t height, uint32_t halo, size_t baseBytes) noexcept {
    const size_t rowBytes = static_cast<size_t>(width) * sizeof(RGB);
    const size_t minRows = std::min<size_t>(
        height, static_cast<size_t>(2u) * (static_cast<size_t>(halo) + 2u) + std::min<size_t>(height, 32u));
    const size_t haloBytes = (rowBytes == 0u || minRows <= std::numeric_limits<size_t>::max() / rowBytes)
        ? minRows * rowBytes : std::numeric_limits<size_t>::max();
    return std::max(baseBytes, haloBytes);
}

// PhotoBands 只按输出行约束调度；整带（含上下 halo）一次调度，因此先扣除 halo 行。
inline size_t preLookDispatchLimit(uint32_t width, uint32_t halo, size_t dispatchLimit) noexcept {
    const size_t padPixels = static_cast<size_t>(2u * halo + 4u) * width;
    return dispatchLimit > padPixels + width ? dispatchLimit - padPixels : static_cast<size_t>(width);
}

inline void checkBandLimit(size_t bandLimit, const BandLimits& limits, const char* what) {
    if (limits.maxBufferBytes > 0u && bandLimit > limits.maxBufferBytes) {
        throw GpuCapabilityLimitError(std::string(what) + " band exceeds " + limits.backendName + " buffer limit");
    }
}

// 自动源选择需要的低分辨率引导图与 T0 路径同一构造（矩阵 + 曝光/白平衡，无校准）。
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
            px = RGB(q.r * exposureWb.r, q.g * exposureWb.g, q.b * exposureWb.b);
        }
    }
    resolveSpotHealSources(linearGuide, params.spotHeal, params.roiMap, localResolved);
    return &localResolved;
}

// 一带局部蒙版：后端把 source（bandRows 行整宽）上传，按 pack 执行 [layerBegin, layerEnd) 层，
// 再把带内第 outRowOffset 行起的 outRows 行读回 out。capacityPixels 为本组最大带像素数。
struct LocalMaskBandJob {
    const RGB* source = nullptr;
    uint32_t width = 0u;
    uint32_t bandRows = 0u;
    const LocalMaskGpuPackResult* pack = nullptr;
    uint32_t layerBegin = 0u;
    uint32_t layerEnd = 0u;
    bool spatial = false;
    uint32_t outRowOffset = 0u;
    uint32_t outRows = 0u;
    RGB* out = nullptr;
    size_t capacityPixels = 0u;
};

// 连续非空间层合并为一趟（halo = 0），空间层逐层按精确半径和分带；每组只处理蒙版纵向包围盒内的行。
template <typename RunBand>
void runLocalMasksBanded(ImageData& host, const RenderParams& params, const BandLimits& limits, RunBand&& runBand) {
    const uint32_t pw = static_cast<uint32_t>(host.width);
    const uint32_t ph = static_cast<uint32_t>(host.height);
    if (pw == 0u || ph == 0u) return;
    const bool unbounded = usesSceneGamutCompression(params.processingVersion);
    float outerRoiRect[4]{0.0f, 0.0f, 1.0f, 1.0f};
    fillRoiNormalizedRect(params.roiMap, outerRoiRect);
    LocalMaskGpuPackResult fullPack;
    if (!packLocalMasksGpuDescriptor(params.localMasks, params.precomputedLocalMaskAnchors,
            static_cast<int>(pw), static_cast<int>(ph), outerRoiRect, fullPack, unbounded)) {
        throw GpuCapabilityLimitError(std::string("Local masks descriptor packing failed for ") + limits.backendName);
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
        const uint32_t tightValid = fullPack.words[base + 285u];
        if (!tightValid) {
            outY0 = 0u;
            outY1 = ph;
            return;
        }
        float by0 = 0.0f, by1 = 0.0f;
        std::memcpy(&by0, &fullPack.words[base + 289u], sizeof(float));
        std::memcpy(&by1, &fullPack.words[base + 291u], sizeof(float));
        if (by1 < by0) {
            outY0 = 0u;
            outY1 = 0u;
            return;
        }
        const double py0 = (static_cast<double>(by0) - outerOffY) / outerScaleY * static_cast<double>(ph);
        const double py1 = (static_cast<double>(by1) - outerOffY) / outerScaleY * static_cast<double>(ph);
        outY0 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::floor(py0)) - 2, 0, ph));
        outY1 = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(std::ceil(py1)) + 2, 0, ph));
    };

    const uint32_t layerCount = static_cast<uint32_t>(fullPack.layers.size());
    for (uint32_t li = 0u; li < layerCount;) {
        const bool isSpatial = fullPack.layers[li].hasSpatialOps;
        uint32_t groupEnd = li + 1u;
        uint32_t yStart = 0u, yEnd = 0u;
        layerRowRange(li, yStart, yEnd);
        if (!isSpatial) {
            while (groupEnd < layerCount && !fullPack.layers[groupEnd].hasSpatialOps) {
                uint32_t ly0 = 0u, ly1 = 0u;
                layerRowRange(groupEnd, ly0, ly1);
                if (ly0 < ly1) {
                    if (yStart >= yEnd) { yStart = ly0; yEnd = ly1; }
                    else { yStart = std::min(yStart, ly0); yEnd = std::max(yEnd, ly1); }
                }
                ++groupEnd;
            }
        }
        if (yStart >= yEnd) {
            li = groupEnd;
            continue;
        }
        const uint32_t groupHalo = isSpatial ? localMaskLayerBandHalo(fullPack.layers[li]) : 0u;
        const size_t bandLimit = preLookBandLimit(pw, ph, groupHalo, limits.baseBandBytes);
        checkBandLimit(bandLimit, limits, "Local mask");
        const PhotoBands plan(pw, ph, pw, ph, bandLimit, preLookDispatchLimit(pw, groupHalo, limits.dispatchLimit));
        size_t capacity = 0u;
        for (uint32_t row = yStart; row < yEnd;) {
            const auto band = plan.at(row, groupHalo);
            capacity = std::max(capacity, static_cast<size_t>(band.last - band.first + 1u) * pw);
            row += std::min(band.rows, yEnd - row);
        }
        ImageData passOut(static_cast<int>(pw), static_cast<int>(yEnd - yStart));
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
                    static_cast<int>(bandRows), bandRoiRect, bandPack, unbounded)) {
                throw GpuCapabilityLimitError(
                    std::string("Local masks band descriptor packing failed for ") + limits.backendName);
            }
            LocalMaskBandJob job;
            job.source = host.pixels.data() + static_cast<size_t>(band.first) * pw;
            job.width = pw;
            job.bandRows = bandRows;
            job.pack = &bandPack;
            job.layerBegin = li;
            job.layerEnd = groupEnd;
            job.spatial = isSpatial;
            job.outRowOffset = row - band.first;
            job.outRows = outRows;
            job.out = passOut.pixels.data() + static_cast<size_t>(row - yStart) * pw;
            job.capacityPixels = capacity;
            runBand(job);
            row += outRows;
        }
        std::memcpy(host.pixels.data() + static_cast<size_t>(yStart) * pw,
                    passOut.pixels.data(), passOut.pixels.size() * sizeof(RGB));
        li = groupEnd;
    }
}

// 一带污点修复：后端上传 source（bandRows 行整宽）、packed 描述符与辅助块，按 item 的带内包围盒
// 跑单点修复（passKind 3），再把带内第 outRowOffset 行起的 outRows 行（整宽）读回 out。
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

// 逐个修复点按目标包围盒分带；远端源区域从已含前序修复点的主机图切片成 SpotHealAuxPatch。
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
        // 依据源采样宽度约束单带输出行数，保证超大半径下辅助切片同样有界。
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

} // namespace sony2fuji::prelook_bands
