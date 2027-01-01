#include "domain/gpu_plan/gpu_execution_plan.h"

#include "base/area_resample.h"
#include "domain/effects/photo_texture_v5.h"
#include "domain/gpu_plan/chroma_guided_strips.h"

#include <algorithm>

namespace sony2fuji {
namespace {

constexpr uint64_t kChromaPatchBytes = 4096u * 9u * sizeof(float);
constexpr uint64_t kChromaPatchSideMax = 12u;
constexpr uint64_t kChromaPatchExtrasBytes = 64u * 1024u;
constexpr uint64_t kDefaultBandBytes = 16u * kFootprintMiB;
constexpr uint32_t kBandBuffersBytesPerPixel = 12u;
constexpr uint64_t kMinPreLookBandOutRows = 32u;
constexpr uint64_t kBandPadRows = 2u;

uint64_t saturatingMul(uint64_t a, uint64_t b) noexcept {
    if (a == 0u || b == 0u) return 0u;
    if (a > UINT64_MAX / b) return UINT64_MAX;
    return a * b;
}

uint64_t saturatingAdd(uint64_t a, uint64_t b) noexcept {
    return (a > UINT64_MAX - b) ? UINT64_MAX : (a + b);
}

GpuGroupBytes textureV5GridBytes(uint32_t regionW, uint32_t regionH, uint32_t fullWorkW, uint32_t fullWorkH,
    uint32_t origW, uint32_t origH) noexcept {
    if (regionW == 0u || regionH == 0u) return {0u, 0u};
    const auto grid = resolveTextureV5GridParams(
        static_cast<int>(fullWorkW), static_cast<int>(fullWorkH),
        static_cast<int>(origW), static_cast<int>(origH));
    if (!grid.active) return {0u, 0u};
    const uint64_t su = static_cast<uint64_t>(std::max(1, grid.s));
    const uint64_t gw = (su == 1u) ? uint64_t(regionW) : ((uint64_t(regionW) + su - 1u) / su + 1u);
    const uint64_t gh = (su == 1u) ? uint64_t(regionH) : ((uint64_t(regionH) + su - 1u) / su + 1u);
    const uint64_t cells = saturatingMul(gw, gh);
    const uint64_t fieldFloats = (saturatingMul(cells, 5u) + 1u) & ~uint64_t(1u);
    const uint64_t fieldBytes = saturatingMul(fieldFloats, sizeof(float)); // 20 B/cell (+4 B even-float pad)
    const uint64_t scratchBytes = saturatingMul(cells, 40u); // clA/clB (2*16 B) + l2A/l2B (2*4 B)
    return {saturatingAdd(fieldBytes, scratchBytes), fieldBytes};
}

uint64_t pixels(uint32_t width, uint32_t height) noexcept {
    return uint64_t(width) * uint64_t(height);
}

uint64_t scaledPixels(uint32_t width, uint32_t height, uint32_t cap) noexcept {
    if (width == 0 || height == 0) return 0;
    const uint64_t longSide = std::max(width, height);
    if (longSide <= cap) return pixels(width, height);
    const uint64_t w = (uint64_t(width) * cap + longSide - 1u) / longSide;
    const uint64_t h = (uint64_t(height) * cap + longSide - 1u) / longSide;
    return std::max<uint64_t>(1u, w) * std::max<uint64_t>(1u, h);
}

struct ResolvedSize {
    uint32_t sourceW, sourceH, workW, workH, geometryW, geometryH, outputW, outputH, analysisW, analysisH;
};

ResolvedSize resolve(const GpuPlanSize& s) noexcept {
    ResolvedSize r{};
    r.sourceW = s.sourceWidth;
    r.sourceH = s.sourceHeight;
    r.workW = s.workWidth ? s.workWidth : r.sourceW;
    r.workH = s.workHeight ? s.workHeight : r.sourceH;
    r.geometryW = s.geometryWidth ? s.geometryWidth : r.workW;
    r.geometryH = s.geometryHeight ? s.geometryHeight : r.workH;
    r.outputW = s.outputWidth ? s.outputWidth : r.geometryW;
    r.outputH = s.outputHeight ? s.outputHeight : r.geometryH;
    r.analysisW = s.analysisWidth ? s.analysisWidth : std::max(r.sourceW, r.workW);
    r.analysisH = s.analysisHeight ? s.analysisHeight : std::max(r.sourceH, r.workH);
    return r;
}

uint32_t resolveStageHaloRows(GpuStage stage, uint32_t baseHalo, const GpuPlanSize& size, const ResolvedSize& resolved) noexcept {
    if (stage != GpuStage::Resize || !size.areaDownscale) return baseHalo;
    uint32_t h = baseHalo;
    const uint32_t rSrcH = size.geometryHeight ? size.geometryHeight : (resolved.workH ? resolved.workH : size.sourceHeight);
    const uint32_t rDstH = size.outputHeight ? size.outputHeight : resolved.workH;
    h = std::max(h, areaResizeBandHaloRows(rSrcH, rDstH));
    if (size.sourceHeight > resolved.workH && resolved.workH > 0u) {
        h = std::max(h, areaResizeBandHaloRows(size.sourceHeight, resolved.workH));
    }
    return h;
}

}

GpuGroupBytes gpuBufferGroupBytes(GpuBufferGroup group, const GpuPlanSize& planSize) noexcept {
    const auto& fp = gpuBufferFootprint(group);
    const ResolvedSize s = resolve(planSize);
    uint64_t count = 0;
    switch (fp.scale) {
    case GpuFootprintScale::Fixed: count = 0; break;
    case GpuFootprintScale::Source: count = pixels(s.sourceW, s.sourceH); break;
    case GpuFootprintScale::Work: count = pixels(s.workW, s.workH); break;
    case GpuFootprintScale::Geometry: count = pixels(s.geometryW, s.geometryH); break;
    case GpuFootprintScale::Output: count = pixels(s.outputW, s.outputH); break;
    case GpuFootprintScale::Analysis: count = scaledPixels(s.analysisW, s.analysisH, 1024u); break;
    case GpuFootprintScale::ToneField:
        count = std::min(scaledPixels(s.analysisW, s.analysisH, 768u), pixels(s.sourceW, s.sourceH));
        break;
    case GpuFootprintScale::FilmProxy: count = scaledPixels(s.workW, s.workH, 1024u); break;
    case GpuFootprintScale::ChromaGuided: {
        const uint64_t perBuffer = chroma_gpu::guidedScratchBytes(
            s.workW, s.workH, true, chroma_gpu::kGuidedTargetBytes);
        return {perBuffer * 2u, perBuffer};
    }
    case GpuFootprintScale::ChromaPatches: {
        const uint64_t cols = std::min<uint64_t>(kChromaPatchSideMax, std::max<uint64_t>(1u, s.workW / 64u));
        const uint64_t rows = std::min<uint64_t>(kChromaPatchSideMax, std::max<uint64_t>(1u, s.workH / 64u));
        const uint64_t patch = cols * rows * kChromaPatchBytes;
        return {patch + kChromaPatchExtrasBytes, patch};
    }
    case GpuFootprintScale::LocalMaskWeights: {
        const uint64_t layers = std::max<uint32_t>(1u, planSize.maskWeightLayers);
        const uint64_t bytes = saturatingMul(pixels(s.workW, s.workH) * fp.bytesPerPixel, layers);
        return {bytes, bytes};
    }
    case GpuFootprintScale::TextureV5Grid:
        return textureV5GridBytes(s.workW, s.workH, s.workW, s.workH, s.analysisW, s.analysisH);
    }
    return {count * fp.bytesPerPixel + fp.fixedBytes,
        std::max(count * fp.largestBytesPerPixel, fp.largestFixedBytes)};
}

GpuExecutionPlan planGpuExecution(GpuStageSet stages, const GpuPlanSize& size,
    const GpuMemoryBudget& budget, GpuExecutionTier minTier) noexcept {
    stages = stages.with(GpuStage::Core);
    GpuExecutionPlan plan;
    const ResolvedSize resolved = resolve(size);
    uint64_t residentGroups = 0, partialGroups = 0, bandedGroups = 0;
    uint32_t postLookHaloRows = 0;
    for (size_t i = 0; i < kGpuStageCount; ++i) {
        const auto stage = static_cast<GpuStage>(i);
        if (!stages.has(stage)) continue;
        const auto& fp = gpuStageFootprint(stage);
        residentGroups |= fp.residentGroups;
        partialGroups |= fp.partialResidentGroups;
        bandedGroups |= fp.bandedGroups;
        plan.bandable = plan.bandable && fp.bandable;
        plan.partialResidentSupported = plan.partialResidentSupported && fp.partialResidentSupported;
        const uint32_t stageHalo = resolveStageHaloRows(stage, fp.haloRows, size, resolved);
        plan.haloRows = std::max(plan.haloRows, stageHalo);
        const bool isPreLook = stage == GpuStage::SpotHeal || stage == GpuStage::LocalMasks ||
            stage == GpuStage::LocalMaskSpatial;
        if (fp.bandable && !isPreLook) postLookHaloRows = std::max(postLookHaloRows, stageHalo);
        plan.globalPrecompute = plan.globalPrecompute || fp.globalPrecompute;
    }
    plan.residentGroups = residentGroups;
    plan.partialResidentGroups = partialGroups;
    uint64_t legacyLargestBufferBytes = 0;
    uint64_t partialPreLookDeviceBytes = 0;
    uint64_t partialLargestBufferBytes = 0;
    uint64_t bandedFixedDeviceBytes = 0;
    uint64_t bandedLargestBufferBytes = 0;
    for (size_t i = 0; i < kGpuBufferGroupCount; ++i) {
        const auto group = static_cast<GpuBufferGroup>(i);
        const bool resident = (residentGroups & gpuGroupBit(group)) != 0;
        const bool partial = (partialGroups & gpuGroupBit(group)) != 0;
        const bool banded = (bandedGroups & gpuGroupBit(group)) != 0;
        if (!resident && !partial && !banded) continue;
        const auto bytes = gpuBufferGroupBytes(group, size);
        const auto& footprint = gpuBufferFootprint(group);
        const bool deviceLocal = footprint.deviceLocal;
        if (resident) {
            (deviceLocal ? plan.residentDeviceBytes : plan.hostStagingBytes) += bytes.totalBytes;
            plan.residentLargestBufferBytes = std::max(plan.residentLargestBufferBytes, bytes.largestBytes);
            if (footprint.includedInLegacyLargestBuffer)
                legacyLargestBufferBytes = std::max(legacyLargestBufferBytes, bytes.largestBytes);
        }
        if (partial && deviceLocal) {
            partialPreLookDeviceBytes += bytes.totalBytes;
            partialLargestBufferBytes = std::max(partialLargestBufferBytes, bytes.largestBytes);
        }
        if (banded && deviceLocal) {
            bandedFixedDeviceBytes += bytes.totalBytes;
            bandedLargestBufferBytes = std::max(bandedLargestBufferBytes, bytes.largestBytes);
        }
    }
    const uint64_t bandBytes = budget.bandBudgetBytes ? budget.bandBudgetBytes : kDefaultBandBytes;
    const uint64_t workRowBytes = uint64_t(resolved.workW) * kBandBuffersBytesPerPixel;
    const uint64_t workFrameBytes = saturatingMul(pixels(resolved.workW, resolved.workH), kBandBuffersBytesPerPixel);
    const bool hasPreLookBands = stages.has(GpuStage::LocalMaskSpatial) || stages.has(GpuStage::SpotHeal);
    uint64_t bandBufBytes = bandBytes;
    if (hasPreLookBands) {
        const uint64_t preLookHalo = std::max(
            stages.has(GpuStage::LocalMaskSpatial) ? uint64_t(gpuStageFootprint(GpuStage::LocalMaskSpatial).haloRows) : 0u,
            stages.has(GpuStage::SpotHeal) ? uint64_t(gpuStageFootprint(GpuStage::SpotHeal).haloRows) : 0u);
        const uint64_t minRows = std::min<uint64_t>(
            resolved.workH,
            2u * (preLookHalo + kBandPadRows) + std::min<uint64_t>(resolved.workH, kMinPreLookBandOutRows));
        const uint64_t minHaloBytes = std::min(workFrameBytes, saturatingMul(minRows, workRowBytes));
        bandBufBytes = std::max(bandBytes, minHaloBytes);
    } else {
        bandBufBytes = bandBytes + 2u * uint64_t(plan.haloRows) * workRowBytes;
    }
    const uint64_t bandBufferCount = stages.has(GpuStage::LocalMaskSpatial) ? 5u : 4u;
    const uint64_t bandWeightBytes = stages.has(GpuStage::LocalMaskWeights) ? ((bandBufBytes + 2u) / 3u) : 0u;
    const uint32_t bandRowsEst = workRowBytes == 0 ? 0u : static_cast<uint32_t>(std::clamp<uint64_t>(
        bandBytes / workRowBytes, 1u, std::max<uint64_t>(1u, resolved.workH)));
    const GpuGroupBytes texBandBytes = stages.has(GpuStage::TextureV5)
        ? textureV5GridBytes(resolved.workW,
            std::min<uint32_t>(resolved.workH, bandRowsEst + 2u * gpuStageFootprint(GpuStage::TextureV5).haloRows),
            resolved.workW, resolved.workH, resolved.analysisW, resolved.analysisH)
        : GpuGroupBytes{0u, 0u};
    plan.bandedDeviceBytes = saturatingAdd(
        bandedFixedDeviceBytes + saturatingMul(bandBufferCount, bandBufBytes) + bandWeightBytes, texBandBytes.totalBytes);
    const uint64_t bandedMaxSingleBuffer = std::max(
        {bandedLargestBufferBytes, hasPreLookBands ? bandBufBytes : bandBytes, texBandBytes.largestBytes});
    const uint64_t postLookBandedDeviceBytes = saturatingAdd(
        bandedFixedDeviceBytes + 4u * (bandBytes + 2u * uint64_t(postLookHaloRows) * workRowBytes), texBandBytes.totalBytes);
    plan.partialResidentDeviceBytes = std::max(partialPreLookDeviceBytes + 2u * bandBytes, postLookBandedDeviceBytes);
    plan.partialResidentLargestBufferBytes = std::max(
        {partialLargestBufferBytes, bandedLargestBufferBytes, bandBytes, texBandBytes.largestBytes});
    plan.partialHostTransferBytes = pixels(resolved.workW, resolved.workH) * kBandBuffersBytesPerPixel;
    plan.workWidth = resolved.workW; plan.workHeight = resolved.workH; plan.bandRows = bandRowsEst;

    const bool mobileBudget = isMobileBudgetSource(budget.source);
    const bool legacyResident = budget.legacyResidentBufferBytes > 0 &&
        legacyLargestBufferBytes <= budget.legacyResidentBufferBytes;
    const bool fitsTotal = budget.residentBudgetBytes > 0 && plan.residentDeviceBytes <= budget.residentBudgetBytes;
    const bool fitsBuffer = budget.maxBufferBytes > 0 && plan.residentLargestBufferBytes <= budget.maxBufferBytes;
    const bool allowResident = minTier <= GpuExecutionTier::Resident;
    const bool allowPartial = minTier <= GpuExecutionTier::PartialResident;
    const bool allowBanded = minTier <= GpuExecutionTier::Banded;
    const auto finish = [&](GpuExecutionTier tier, GpuPlanLimit limit, uint64_t peak) {
        plan.tier = tier;
        plan.limit = allowResident ? limit : GpuPlanLimit::DeviceOutOfMemory;
        plan.plannedPeakBytes = peak;
        return plan;
    };
    const bool fitsResidentRule = mobileBudget
        ? (fitsTotal && fitsBuffer && (!plan.bandable || legacyResident))
        : (legacyResident || (!plan.bandable && fitsTotal && fitsBuffer));
    if (allowResident && fitsResidentRule) {
        return finish(GpuExecutionTier::Resident, GpuPlanLimit::None, plan.residentDeviceBytes);
    }
    const bool bandedFitsTotal = mobileBudget
        ? (budget.residentBudgetBytes > 0 && plan.bandedDeviceBytes <= budget.residentBudgetBytes)
        : (budget.residentBudgetBytes == 0 || plan.bandedDeviceBytes <= budget.residentBudgetBytes);
    const bool bandedFitsBuffer = mobileBudget
        ? (budget.maxBufferBytes > 0 && bandedMaxSingleBuffer <= budget.maxBufferBytes)
        : (budget.maxBufferBytes == 0 || bandedMaxSingleBuffer <= budget.maxBufferBytes);
    const GpuPlanLimit bandedLimit = (!mobileBudget || fitsTotal)
        ? GpuPlanLimit::LegacyBuffer : GpuPlanLimit::ResidentTotal;
    if (plan.bandable && minTier != GpuExecutionTier::PartialResident) {
        if (allowBanded && bandedFitsTotal && bandedFitsBuffer) {
            return finish(GpuExecutionTier::Banded, bandedLimit, plan.bandedDeviceBytes);
        }
        return finish(GpuExecutionTier::Unsupported,
            bandedFitsTotal ? GpuPlanLimit::BufferSize : GpuPlanLimit::ResidentTotal, plan.bandedDeviceBytes);
    }
    const bool partialFitsTotal = budget.residentBudgetBytes > 0 &&
        plan.partialResidentDeviceBytes <= budget.residentBudgetBytes;
    const bool partialFitsBuffer = budget.maxBufferBytes > 0 &&
        plan.partialResidentLargestBufferBytes <= budget.maxBufferBytes;
    const bool partialFitsHost = budget.hostStagingBudgetBytes == 0 ||
        plan.partialHostTransferBytes <= budget.hostStagingBudgetBytes;
    if (allowPartial && plan.partialResidentSupported && partialFitsTotal && partialFitsBuffer && partialFitsHost) {
        return finish(GpuExecutionTier::PartialResident,
            fitsTotal ? GpuPlanLimit::BufferSize : GpuPlanLimit::ResidentTotal, plan.partialResidentDeviceBytes);
    }
    if (plan.bandable && allowBanded && bandedFitsTotal && bandedFitsBuffer) {
        return finish(GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer, plan.bandedDeviceBytes);
    }
    GpuPlanLimit limit;
    if (plan.partialResidentSupported && partialFitsTotal && partialFitsBuffer && !partialFitsHost) {
        limit = GpuPlanLimit::HostStaging;
    } else {
        limit = (fitsTotal || (plan.partialResidentSupported && partialFitsTotal))
            ? GpuPlanLimit::BufferSize : GpuPlanLimit::ResidentTotal;
    }
    return finish(GpuExecutionTier::Unsupported, limit, plan.residentDeviceBytes);
}

GpuExecutionTier nextGpuTierAfterDeviceOom(GpuExecutionTier failed) noexcept {
    switch (failed) {
    case GpuExecutionTier::Resident: return GpuExecutionTier::PartialResident;
    case GpuExecutionTier::PartialResident: return GpuExecutionTier::Banded;
    case GpuExecutionTier::Banded:
    case GpuExecutionTier::Unsupported:
        break;
    }
    return GpuExecutionTier::Unsupported;
}

GpuExecutionReport gpuExecutionReport(const GpuTierRetryResult& result, const GpuMemoryBudget& budget,
    bool gpuSucceeded) noexcept {
    GpuExecutionReport report;
    report.planned = true;
    report.plannedTier = result.plannedTier;
    report.retries = result.retries;
    report.workWidth = result.plan.workWidth;
    report.workHeight = result.plan.workHeight;
    report.plannedPeakBytes = result.plan.plannedPeakBytes;
    report.budgetBytes = budget.residentBudgetBytes;
    if (!gpuSucceeded) {
        report.tier = GpuExecutionTier::Unsupported;
        return report;
    }
    report.tier = result.plan.tier == GpuExecutionTier::Unsupported ? GpuExecutionTier::Banded : result.plan.tier;
    if (report.tier != GpuExecutionTier::Resident) {
        report.bandRows = result.plan.bandRows;
        report.haloRows = result.plan.haloRows;
    }
    return report;
}

GpuExecutionPlan planGpuFootprint(const GpuFootprintTotals& fp, const GpuMemoryBudget& budget) noexcept {
    GpuExecutionPlan plan;
    plan.bandable = fp.bandable;
    plan.partialResidentSupported = false;
    plan.residentDeviceBytes = fp.residentDeviceBytes;
    plan.residentLargestBufferBytes = fp.residentLargestBufferBytes;
    plan.bandedDeviceBytes = fp.bandedDeviceBytes;
    const bool budgetKnown = budget.source != GpuBudgetSource::Unknown;
    const auto fitsBudget = [&](uint64_t bytes) { return !budgetKnown || bytes <= budget.residentBudgetBytes; };
    const auto fitsBuffer = [&](uint64_t bytes) { return budget.maxBufferBytes > 0 && bytes <= budget.maxBufferBytes; };
    const bool legacyFits = budget.legacyResidentBufferBytes > 0 &&
        fp.legacyResidentBytes <= budget.legacyResidentBufferBytes;
    const bool residentFitsBuffer = fitsBuffer(fp.residentLargestBufferBytes);
    const bool residentFitsBudget = budgetKnown ? fp.residentDeviceBytes <= budget.residentBudgetBytes : legacyFits;
    if (!fp.bandable) {
        if (residentFitsBuffer && residentFitsBudget) {
            plan.tier = GpuExecutionTier::Resident;
            plan.plannedPeakBytes = plan.residentDeviceBytes;
            return plan;
        }
        plan.limit = residentFitsBuffer ? GpuPlanLimit::ResidentTotal : GpuPlanLimit::BufferSize;
        plan.tier = GpuExecutionTier::Unsupported;
        plan.plannedPeakBytes = plan.residentDeviceBytes;
        return plan;
    }
    if (legacyFits && residentFitsBuffer && residentFitsBudget) {
        plan.tier = GpuExecutionTier::Resident;
        plan.plannedPeakBytes = plan.residentDeviceBytes;
        return plan;
    }
    const bool bandedFitsBudget = fitsBudget(fp.bandedDeviceBytes);
    const bool bandedFitsBuffer = fitsBuffer(fp.bandedLargestBufferBytes);
    if (bandedFitsBudget && bandedFitsBuffer) {
        if (!residentFitsBuffer) plan.limit = GpuPlanLimit::BufferSize;
        else if (!legacyFits) plan.limit = GpuPlanLimit::LegacyBuffer;
        else plan.limit = GpuPlanLimit::ResidentTotal;
        plan.tier = GpuExecutionTier::Banded;
        plan.plannedPeakBytes = plan.bandedDeviceBytes;
        return plan;
    }
    plan.limit = bandedFitsBuffer ? GpuPlanLimit::ResidentTotal : GpuPlanLimit::BufferSize;
    plan.tier = GpuExecutionTier::Unsupported;
    plan.plannedPeakBytes = plan.bandedDeviceBytes;
    return plan;
}

const char* gpuExecutionTierName(GpuExecutionTier tier) noexcept {
    switch (tier) {
    case GpuExecutionTier::Resident: return "resident";
    case GpuExecutionTier::PartialResident: return "partial-resident";
    case GpuExecutionTier::Banded: return "banded";
    case GpuExecutionTier::Unsupported: return "unsupported";
    }
    return "unknown";
}

}
