#include "domain/gpu_plan/gpu_execution_plan.h"

#include "domain/gpu_plan/chroma_guided_strips.h"

#include <algorithm>

namespace sony2fuji {
namespace {

constexpr uint64_t kChromaPatchBytes = 4096u * 9u * sizeof(float);
constexpr uint64_t kChromaPatchSideMax = 12u;
constexpr uint64_t kChromaPatchExtrasBytes = 64u * 1024u;          // chromaTileNoise + chromaProfile
constexpr uint64_t kDefaultBandBytes = 16u * kFootprintMiB;        // kPhotoTileBytes
constexpr uint32_t kBandBuffersBytesPerPixel = 12u;
constexpr uint64_t kMinPreLookBandOutRows = 32u;
constexpr uint64_t kBandPadRows = 2u;

uint64_t saturatingMul(uint64_t a, uint64_t b) noexcept {
    if (a == 0u || b == 0u) return 0u;
    if (a > UINT64_MAX / b) return UINT64_MAX;
    return a * b;
}

uint64_t pixels(uint32_t width, uint32_t height) noexcept {
    return uint64_t(width) * uint64_t(height);
}

// 长边缩到 cap 以内后的像素数；整数向上取整，作为上界。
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

} // namespace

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
        // 与 runChromaDenoiseGpu 分配 chromaGuidedA/B 用同一个函数。那里的目标是 min(预算, 16 MiB)，
        // 这里取 16 MiB 并计入粗尺度遍历，得到上界；宽图至少装下 4 x 半径 + 32 行，可超过 16 MiB。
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
    }
    return {count * fp.bytesPerPixel + fp.fixedBytes,
        std::max(count * fp.largestBytesPerPixel, fp.largestFixedBytes)};
}

GpuExecutionPlan planGpuExecution(GpuStageSet stages, const GpuPlanSize& size,
    const GpuMemoryBudget& budget, GpuExecutionTier minTier) noexcept {
    stages = stages.with(GpuStage::Core);
    GpuExecutionPlan plan;
    uint64_t residentGroups = 0;
    uint64_t partialGroups = 0;
    uint64_t bandedGroups = 0;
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
        plan.haloRows = std::max(plan.haloRows, fp.haloRows);
        const bool isPreLook = stage == GpuStage::SpotHeal || stage == GpuStage::LocalMasks ||
            stage == GpuStage::LocalMaskSpatial;
        if (fp.bandable && !isPreLook) postLookHaloRows = std::max(postLookHaloRows, fp.haloRows);
        plan.globalPrecompute = plan.globalPrecompute || fp.globalPrecompute;
    }
    plan.residentGroups = residentGroups;
    plan.partialResidentGroups = partialGroups;
    // 旧规则只比较的那些缓冲里最大的一个（见下方 legacyResident）。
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
        const bool deviceLocal = gpuBufferFootprint(group).deviceLocal;
        if (resident) {
            (deviceLocal ? plan.residentDeviceBytes : plan.hostStagingBytes) += bytes.totalBytes;
            plan.residentLargestBufferBytes = std::max(plan.residentLargestBufferBytes, bytes.largestBytes);
            if (group != GpuBufferGroup::ChromaGuided)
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
    // 现有分带路径：普通分带最多 4 块（tileSource、processing[0]、spAux1、spAux2）；
    // 空间局部蒙版分带最多 5 块（processing[0/1]、localMaskWork0/1、localMaskAux）。
    // 污点修复与空间蒙版分带允许单带扩到至少装下上下 halo（含 PhotoBands 额外 2 行）+ 32 输出行。
    const uint64_t bandBytes = budget.bandBudgetBytes ? budget.bandBudgetBytes : kDefaultBandBytes;
    const ResolvedSize resolved = resolve(size);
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
    plan.bandedDeviceBytes = bandedFixedDeviceBytes + saturatingMul(bandBufferCount, bandBufBytes);
    const uint64_t bandedMaxSingleBuffer = std::max(
        bandedLargestBufferBytes, hasPreLookBands ? bandBufBytes : bandBytes);
    // T1 前段常驻峰值 = 前段线性缓冲组 + 流式上传阶段的两个分带（tileSource + bandOut）；
    // 读回主机线性图并释放前段整幅缓冲后进入后段分带，两者取 max。
    const uint64_t postLookBandedDeviceBytes = bandedFixedDeviceBytes +
        4u * (bandBytes + 2u * uint64_t(postLookHaloRows) * workRowBytes);
    plan.partialResidentDeviceBytes = std::max(partialPreLookDeviceBytes + 2u * bandBytes, postLookBandedDeviceBytes);
    plan.partialResidentLargestBufferBytes = std::max({partialLargestBufferBytes, bandedLargestBufferBytes, bandBytes});
    plan.partialHostTransferBytes = pixels(resolved.workW, resolved.workH) * kBandBuffersBytesPerPixel;
    plan.workWidth = resolved.workW;
    plan.workHeight = resolved.workH;
    plan.bandRows = workRowBytes == 0 ? 0u : static_cast<uint32_t>(std::clamp<uint64_t>(
        bandBytes / workRowBytes, 1u, std::max<uint64_t>(1u, resolved.workH)));

    // 旧规则（749ff5301 的 fullResident）逐项比较源图、处理、几何、输出、8 位直出和色度噪声估计块，
    // 各 <= clamp(显存 / 16, 一个分带, 1 GiB)。登记表里其余缓冲都不超过 16 MiB（一个分带），
    // 所以按最大缓冲比较与原逐项比较等价。例外是 guided 条带：宽图至少保留 64 行，可超过 16 MiB，
    // 而旧规则从不比较它，所以这里把它排除在外，能分带的配方才与改动前选得一样。总量和单资源上限仍计入它。
    // 预算为 0 表示未知（例如 DXGI 报告显存为 0 且 QueryVideoMemoryInfo 不可用），未知的一项不据此放行。
    const bool mobileBudget = isMobileBudgetSource(budget.source);
    const bool legacyResident = budget.legacyResidentBufferBytes > 0 &&
        legacyLargestBufferBytes <= budget.legacyResidentBufferBytes;
    const bool fitsTotal = budget.residentBudgetBytes > 0 && plan.residentDeviceBytes <= budget.residentBudgetBytes;
    const bool fitsBuffer = budget.maxBufferBytes > 0 && plan.residentLargestBufferBytes <= budget.maxBufferBytes;
    // #933 G5：运行期设备显存不足后只在 >= minTier 的层级里选；minTier 为 T0 时下面的规则与 G2/G3/G4/G7 一致。
    const bool allowResident = minTier <= GpuExecutionTier::Resident;
    const bool allowPartial = minTier <= GpuExecutionTier::PartialResident;
    const bool allowBanded = minTier <= GpuExecutionTier::Banded;
    const auto finish = [&](GpuExecutionTier tier, GpuPlanLimit limit, uint64_t peak) {
        plan.tier = tier;
        plan.limit = allowResident ? limit : GpuPlanLimit::DeviceOutOfMemory;
        plan.plannedPeakBytes = peak;
        return plan;
    };
    // 移动端统一内存（iOS jetsam / Android LMK）：常驻总量绝不可绕过 residentBudgetBytes；
    // 桌面 D3D11 维持原有规则，旧单缓冲常驻判定保持不变。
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
    // 从 T1 起选（T0 运行期显存不足）时能分带的配方也先试 T1，否则能分带的配方只在 T0 与 T2 之间选。
    if (plan.bandable && minTier != GpuExecutionTier::PartialResident) {
        if (allowBanded && bandedFitsTotal && bandedFitsBuffer) {
            return finish(GpuExecutionTier::Banded, bandedLimit, plan.bandedDeviceBytes);
        }
        return finish(GpuExecutionTier::Unsupported,
            bandedFitsTotal ? GpuPlanLimit::BufferSize : GpuPlanLimit::ResidentTotal, plan.bandedDeviceBytes);
    }
    // #933 G3：T0 放不下且不含共享纹理输出时，尝试 T1（前段线性阶段常驻、后段分带）。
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
    // 只有从 T1 起选的能分带配方会走到这里：T1 放不下时再试 T2。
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
    // 来源未知（DXGI 报告显存为 0 且 QueryVideoMemoryInfo 不可用）时没有可信的总额度，只用旧规则；
    // 其余来源下额度为 0 也是真实结论（本进程其他占用已超过 DXGI 额度），不放行。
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

} // namespace sony2fuji
