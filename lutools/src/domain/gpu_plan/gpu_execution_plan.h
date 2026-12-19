#pragma once

#include "domain/gpu_plan/gpu_execution_report.h"
#include "base/gpu_memory_budget.h"
#include "domain/gpu_plan/stage_footprint.h"

#include <cstdint>

namespace sony2fuji {

enum class GpuPlanLimit : uint8_t {
    None = 0,
    ResidentTotal = 1,    // 整幅常驻总量超过常驻预算
    BufferSize = 2,       // 某个缓冲超过单资源上限
    LegacyBuffer = 3,     // 能分带的配方：某个缓冲超过旧常驻规则的单缓冲上限，按改动前的选择走分带
    HostStaging = 4,      // T1 主机中转线性图超过主机中转预算（hostStagingBudgetBytes > 0 时检查）
    DeviceOutOfMemory = 5,  // 运行期设备显存不足后从更低的层级起选（minTier > T0，#933 G5）
};

// 各尺度的像素尺寸；0 表示与源图相同（Analysis 为 0 时按源图）。
struct GpuPlanSize {
    uint32_t sourceWidth = 0, sourceHeight = 0;
    uint32_t workWidth = 0, workHeight = 0;
    uint32_t geometryWidth = 0, geometryHeight = 0;
    uint32_t outputWidth = 0, outputHeight = 0;
    uint32_t analysisWidth = 0, analysisHeight = 0;  // 去雾分析与色调场的参照尺寸（atmosphereSourceWidth/Height）

    static constexpr GpuPlanSize uniform(uint32_t width, uint32_t height) noexcept {
        return GpuPlanSize{width, height, width, height, width, height, width, height, 0, 0};
    }
};

struct GpuExecutionPlan {
    GpuExecutionTier tier = GpuExecutionTier::Unsupported;
    GpuPlanLimit limit = GpuPlanLimit::None;
    uint64_t residentDeviceBytes = 0;                // 整幅常驻（T0）时本地显存缓冲之和
    uint64_t residentLargestBufferBytes = 0;
    uint64_t partialResidentDeviceBytes = 0;         // 部分常驻（T1）本地显存峰值：max(前段常驻, 后段分带)
    uint64_t partialResidentLargestBufferBytes = 0;  // T1 最大单缓冲字节数
    uint64_t partialHostTransferBytes = 0;           // T1 前后段主机中转整幅线性图的字节数（workW * workH * 12）
    uint64_t bandedDeviceBytes = 0;                  // 现有分带路径的估计（不作准入依据，G4 前未经实测核对）
    uint64_t hostStagingBytes = 0;                   // 读回中转（主机内存）
    uint64_t plannedPeakBytes = 0;                   // 所选层级的本地显存峰值；Unsupported 时为整幅常驻量
    uint64_t residentGroups = 0;                     // T0 整幅常驻用到的缓冲组（gpuGroupBit 掩码）
    uint64_t partialResidentGroups = 0;              // T1 前段常驻用到的缓冲组（gpuGroupBit 掩码）
    uint32_t haloRows = 0;
    uint32_t bandRows = 0;                           // 分带时每带输出行数的规划值：分带预算 / 工作图每行字节
    uint32_t workWidth = 0, workHeight = 0;          // 处理尺寸（GpuPlanSize 的 work，0 时按源图）
    bool globalPrecompute = false;
    bool bandable = true;
    bool partialResidentSupported = true;
};

// 单个缓冲组在给定尺寸下的字节数与最大单缓冲字节数。
struct GpuGroupBytes {
    uint64_t totalBytes = 0;
    uint64_t largestBytes = 0;
};
GpuGroupBytes gpuBufferGroupBytes(GpuBufferGroup group, const GpuPlanSize& size) noexcept;

// 纯函数：只看阶段、尺寸和预算。预算字段为 0 表示未知，该项规则不放行。选择规则（#933 G2/G3）：
// - 旧规则下本来就常驻（除色度降噪 guided 条带外，每个缓冲 <= legacyResidentBufferBytes）：T0；
// - 否则含不能分带的阶段（局部蒙版、污点修复、共享纹理输出），且 T0 总量 <= 常驻预算、
//   每个缓冲 <= 单资源上限：T0；
// - 否则能分带的配方走现有分带（T2；125 实测 60 MP 重配方常驻并不比分带快，却多占约 6 GiB 显存）；
// - 否则支持部分常驻（不含共享纹理输出），且 T1 峰值 <= 常驻预算、最大单缓冲 <= 单资源上限、
//   主机中转量 <= 主机中转预算（非 0 时检查）：T1（前段线性阶段常驻，后段分带）；
// - 否则不支持（T3：Auto 退 CPU，Force 失败）。
// minTier 是运行期设备显存不足后的降级起点（#933 G5）：只在 >= minTier 的层级里选。从 T1 起选时
// 能分带的配方也先试 T1 再试 T2（设计顺序 T0 -> T1 -> T2）；minTier 为 T0 时选择规则与上面完全一致。
GpuExecutionPlan planGpuExecution(GpuStageSet stages, const GpuPlanSize& size,
    const GpuMemoryBudget& budget, GpuExecutionTier minTier = GpuExecutionTier::Resident) noexcept;

// #933 G6：没有阶段登记表的渲染路径（HDR）先按自己的分配算好占用，再走同一个预算选择 T0/T2/T3。
struct GpuFootprintTotals {
    uint64_t residentDeviceBytes = 0;         // 整幅常驻时本地显存缓冲之和（含固定小表）
    uint64_t residentLargestBufferBytes = 0;
    uint64_t legacyResidentBytes = 0;         // 改动前的常驻规则比较的总量（与 legacyResidentBufferBytes 比）
    uint64_t bandedDeviceBytes = 0;           // 分带峰值（含固定小表）
    uint64_t bandedLargestBufferBytes = 0;
    bool bandable = true;
};

// 纯函数。预算 source 为 Unknown 时 residentBudgetBytes 不参与判断（保持改动前的行为）；
// 其余来源下 residentBudgetBytes（可用额度的 80%，可能为 0）就是上限。选择规则：
// - 能分带：legacyResidentBytes <= legacyResidentBufferBytes、最大单缓冲 <= 单资源上限、
//   且整幅常驻总量 <= 常驻预算：T0；否则分带峰值 <= 常驻预算且分带单缓冲 <= 单资源上限：T2；否则 T3；
// - 不能分带（共享纹理输出）：最大单缓冲 <= 单资源上限，且总量 <= 常驻预算（来源未知时按旧规则比较）：T0；
//   否则 T3（Auto 退 CPU，Force 失败）。
GpuExecutionPlan planGpuFootprint(const GpuFootprintTotals& footprint, const GpuMemoryBudget& budget) noexcept;

const char* gpuExecutionTierName(GpuExecutionTier tier) noexcept;

// ---- 运行期设备显存不足的降级重试（#933 G5） ----

// 在 failed 层级上设备显存不足后，下一次从哪一级起选：T0 -> T1 -> T2 -> T3（T3 即没有更低的 GPU 层级）。
GpuExecutionTier nextGpuTierAfterDeviceOom(GpuExecutionTier failed) noexcept;

enum class GpuTierAttempt : uint8_t {
    Done = 0,               // 成功，或因显存以外的原因结束（交给调用方的 outcome）
    DeviceOutOfMemory = 1,  // 设备显存不足（设备仍健康），可以降一级重试
    NoTier = 2              // 降级后 >= minTier 的层级都放不下，没有执行
};

struct GpuTierRetryResult {
    GpuExecutionPlan plan;                                          // 最后一次尝试的计划
    GpuExecutionTier plannedTier = GpuExecutionTier::Unsupported;   // 第一次尝试的计划层级
    uint32_t retries = 0;                                           // 降级重试次数（<= kMaxGpuTierRetries）
    bool exhausted = false;  // 设备显存不足且没有更低的 GPU 层级（或已达重试上限）：Auto 退 CPU，Force 失败
};

// 降级重试的驱动：attempt(minTier, plan) 按 minTier 计划并执行一次，把用到的计划写进 plan。
// 设备显存不足时从下一级起重试，最多 kMaxGpuTierRetries 次；计划器给出的层级低于起点（不应发生）
// 也受次数上限约束，不会无限重试。异常（取消、主机内存不足）原样抛给调用方。
template <class Attempt>
GpuTierRetryResult runWithGpuTierStepDown(Attempt&& attempt) {
    GpuTierRetryResult result;
    GpuExecutionTier minTier = GpuExecutionTier::Resident;
    for (;;) {
        GpuExecutionPlan plan;
        const GpuTierAttempt outcome = attempt(minTier, plan);
        if (result.retries == 0) result.plannedTier = plan.tier;
        result.plan = plan;
        if (outcome == GpuTierAttempt::Done) return result;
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

// 由降级重试结果整理诊断。gpuSucceeded 为 false（Auto 退 CPU、Force 失败）时层级记为 T3；
// 计划为 Unsupported 却成功的渲染只可能是能分带配方照旧走了分带，记为 T2。
GpuExecutionReport gpuExecutionReport(const GpuTierRetryResult& result, const GpuMemoryBudget& budget,
    bool gpuSucceeded) noexcept;

} // namespace sony2fuji
