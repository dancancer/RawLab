#include "core/gpu_execution_plan.h"

#include "gpu/chroma_guided_strips.h"

#include <algorithm>

namespace sony2fuji {
namespace {

constexpr uint64_t kChromaPatchBytes = 4096u * 9u * sizeof(float);
constexpr uint64_t kChromaPatchSideMax = 12u;
constexpr uint64_t kChromaPatchExtrasBytes = 64u * 1024u;          // chromaTileNoise + chromaProfile
constexpr uint64_t kDefaultBandBytes = 16u * kFootprintMiB;        // kPhotoTileBytes
constexpr uint32_t kBandBuffersBytesPerPixel = 12u;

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
    const GpuMemoryBudget& budget) noexcept {
    stages = stages.with(GpuStage::Core);
    GpuExecutionPlan plan;
    uint64_t residentGroups = 0;
    uint64_t bandedGroups = 0;
    for (size_t i = 0; i < kGpuStageCount; ++i) {
        const auto stage = static_cast<GpuStage>(i);
        if (!stages.has(stage)) continue;
        const auto& fp = gpuStageFootprint(stage);
        residentGroups |= fp.residentGroups;
        bandedGroups |= fp.bandedGroups;
        plan.bandable = plan.bandable && fp.bandable;
        plan.haloRows = std::max(plan.haloRows, fp.haloRows);
        plan.globalPrecompute = plan.globalPrecompute || fp.globalPrecompute;
    }
    plan.residentGroups = residentGroups;
    // 旧规则只比较的那些缓冲里最大的一个（见下方 legacyResident）。
    uint64_t legacyLargestBufferBytes = 0;
    for (size_t i = 0; i < kGpuBufferGroupCount; ++i) {
        const auto group = static_cast<GpuBufferGroup>(i);
        const bool resident = (residentGroups & gpuGroupBit(group)) != 0;
        const bool banded = (bandedGroups & gpuGroupBit(group)) != 0;
        if (!resident && !banded) continue;
        const auto bytes = gpuBufferGroupBytes(group, size);
        const bool deviceLocal = gpuBufferFootprint(group).deviceLocal;
        if (resident) {
            (deviceLocal ? plan.residentDeviceBytes : plan.hostStagingBytes) += bytes.totalBytes;
            plan.residentLargestBufferBytes = std::max(plan.residentLargestBufferBytes, bytes.largestBytes);
            if (group != GpuBufferGroup::ChromaGuided)
                legacyLargestBufferBytes = std::max(legacyLargestBufferBytes, bytes.largestBytes);
        }
        if (banded && deviceLocal) plan.bandedDeviceBytes += bytes.totalBytes;
    }
    // 现有分带路径：tileSource、processing[0]、spAux1、spAux2 各不超过一带（含上下 halo 行）。
    const uint64_t bandBytes = budget.bandBudgetBytes ? budget.bandBudgetBytes : kDefaultBandBytes;
    const uint32_t workWidth = size.workWidth ? size.workWidth : size.sourceWidth;
    plan.bandedDeviceBytes += 4u * (bandBytes + 2u * uint64_t(plan.haloRows) * workWidth * kBandBuffersBytesPerPixel);

    // 旧规则（749ff5301 的 fullResident）逐项比较源图、处理、几何、输出、8 位直出和色度噪声估计块，
    // 各 <= clamp(显存 / 16, 一个分带, 1 GiB)。登记表里其余缓冲都不超过 16 MiB（一个分带），
    // 所以按最大缓冲比较与原逐项比较等价。例外是 guided 条带：宽图至少保留 64 行，可超过 16 MiB，
    // 而旧规则从不比较它，所以这里把它排除在外，能分带的配方才与改动前选得一样。总量和单资源上限仍计入它。
    // 预算为 0 表示未知（例如 DXGI 报告显存为 0 且 QueryVideoMemoryInfo 不可用），未知的一项不据此放行。
    const bool legacyResident = budget.legacyResidentBufferBytes > 0 &&
        legacyLargestBufferBytes <= budget.legacyResidentBufferBytes;
    const bool fitsTotal = budget.residentBudgetBytes > 0 && plan.residentDeviceBytes <= budget.residentBudgetBytes;
    const bool fitsBuffer = budget.maxBufferBytes > 0 && plan.residentLargestBufferBytes <= budget.maxBufferBytes;
    if (legacyResident || (!plan.bandable && fitsTotal && fitsBuffer)) {
        plan.tier = GpuExecutionTier::Resident;
        plan.plannedPeakBytes = plan.residentDeviceBytes;
        return plan;
    }
    if (plan.bandable) {
        plan.limit = GpuPlanLimit::LegacyBuffer;
        plan.tier = GpuExecutionTier::Banded;
        plan.plannedPeakBytes = plan.bandedDeviceBytes;
    } else {
        plan.limit = fitsTotal ? GpuPlanLimit::BufferSize : GpuPlanLimit::ResidentTotal;
        plan.tier = GpuExecutionTier::Unsupported;
        plan.plannedPeakBytes = plan.residentDeviceBytes;
    }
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
