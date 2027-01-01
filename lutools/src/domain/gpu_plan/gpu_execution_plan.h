#pragma once

#include "domain/gpu_plan/gpu_execution_report.h"
#include "base/gpu_memory_budget.h"
#include "domain/gpu_plan/stage_footprint.h"

#include <cstdint>

namespace sony2fuji {

enum class GpuPlanLimit : uint8_t {
    None = 0,
    ResidentTotal = 1,
    BufferSize = 2,
    LegacyBuffer = 3,
    HostStaging = 4,
    DeviceOutOfMemory = 5,
};

struct GpuPlanSize {
    uint32_t sourceWidth = 0, sourceHeight = 0;
    uint32_t workWidth = 0, workHeight = 0;
    uint32_t geometryWidth = 0, geometryHeight = 0;
    uint32_t outputWidth = 0, outputHeight = 0;
    uint32_t analysisWidth = 0, analysisHeight = 0;
    uint32_t maskWeightLayers = 0;
    bool areaDownscale = false;

    static constexpr GpuPlanSize uniform(uint32_t width, uint32_t height) noexcept {
        return GpuPlanSize{width, height, width, height, width, height, width, height, 0, 0, 0, false};
    }
};

struct GpuExecutionPlan {
    GpuExecutionTier tier = GpuExecutionTier::Unsupported;
    GpuPlanLimit limit = GpuPlanLimit::None;
    uint64_t residentDeviceBytes = 0;
    uint64_t residentLargestBufferBytes = 0;
    uint64_t partialResidentDeviceBytes = 0;
    uint64_t partialResidentLargestBufferBytes = 0;
    uint64_t partialHostTransferBytes = 0;
    uint64_t bandedDeviceBytes = 0;
    uint64_t hostStagingBytes = 0;
    uint64_t plannedPeakBytes = 0;
    uint64_t residentGroups = 0;
    uint64_t partialResidentGroups = 0;
    uint32_t haloRows = 0;
    uint32_t bandRows = 0;
    uint32_t workWidth = 0, workHeight = 0;
    bool globalPrecompute = false;
    bool bandable = true;
    bool partialResidentSupported = true;
};

struct GpuGroupBytes {
    uint64_t totalBytes = 0;
    uint64_t largestBytes = 0;
};
GpuGroupBytes gpuBufferGroupBytes(GpuBufferGroup group, const GpuPlanSize& size) noexcept;

GpuExecutionPlan planGpuExecution(GpuStageSet stages, const GpuPlanSize& size,
    const GpuMemoryBudget& budget, GpuExecutionTier minTier = GpuExecutionTier::Resident) noexcept;

struct GpuFootprintTotals {
    uint64_t residentDeviceBytes = 0;
    uint64_t residentLargestBufferBytes = 0;
    uint64_t legacyResidentBytes = 0;
    uint64_t bandedDeviceBytes = 0;
    uint64_t bandedLargestBufferBytes = 0;
    bool bandable = true;
};

GpuExecutionPlan planGpuFootprint(const GpuFootprintTotals& footprint, const GpuMemoryBudget& budget) noexcept;

const char* gpuExecutionTierName(GpuExecutionTier tier) noexcept;


GpuExecutionTier nextGpuTierAfterDeviceOom(GpuExecutionTier failed) noexcept;

enum class GpuTierAttempt : uint8_t {
    Done = 0,
    DeviceOutOfMemory = 1,
    NoTier = 2,
    DoesNotFit = 3  // 一档都没降过，计划就放不下：没有别处让出显存时到此为止，原因照计划给的报。
};

struct GpuTierRetryResult {
    GpuExecutionPlan plan;
    GpuExecutionTier plannedTier = GpuExecutionTier::Unsupported;
    uint32_t retries = 0;
    bool exhausted = false;
};

// freeMemory 向别处（常驻的 AI 模型）要显存，返回有没有真的放掉。放掉了就先按原档再试，一帧至多一次。
template <class Attempt, class FreeMemory = bool (*)()>
GpuTierRetryResult runWithGpuTierStepDown(Attempt&& attempt, FreeMemory freeMemory = [] { return false; }) {
    GpuTierRetryResult result;
    GpuExecutionTier minTier = GpuExecutionTier::Resident;
    bool repeated = false;
    for (;;) {
        GpuExecutionPlan plan;
        const GpuTierAttempt outcome = attempt(minTier, plan);
        if (outcome != GpuTierAttempt::Done && freeMemory() && !repeated) {
            repeated = true;
            continue;
        }
        if (result.retries == 0) result.plannedTier = plan.tier;
        result.plan = plan;
        if (outcome == GpuTierAttempt::Done || outcome == GpuTierAttempt::DoesNotFit) return result;
        const GpuExecutionTier next = nextGpuTierAfterDeviceOom(plan.tier);
        if (outcome == GpuTierAttempt::NoTier || next == GpuExecutionTier::Unsupported ||
            result.retries >= kMaxGpuTierRetries) {
            result.exhausted = true;
            return result;
        }
        minTier = next;
        ++result.retries;
    }
}

GpuExecutionReport gpuExecutionReport(const GpuTierRetryResult& result, const GpuMemoryBudget& budget,
    bool gpuSucceeded) noexcept;

}
