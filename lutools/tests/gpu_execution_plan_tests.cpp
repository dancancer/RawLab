#include "test_harness.h"
#include "domain/recipe/edit_recipe_params.h"
#include "domain/gpu_plan/gpu_execution_plan.h"
#include "domain/tone/photo_basic_controls_v3.h"
#include "domain/geometry/photo_geometry.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "domain/effects/photo_local_masks.h"
#include "pipeline/sdr/photo_pipeline_stages.h"
#include "domain/effects/photo_spot_heal.h"
#include "pipeline/sdr/pipeline_field_caches.h"
#include "pipeline/sdr/pipeline_state.h"
#include "base/processing_cancellation.h"
#include "domain/recipe/render_params.h"
#include "base/gpu_memory_budget.h"
#include "domain/gpu_plan/stage_footprint.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
#include "backends/gpu/common/d3d11_allocator.h"
#include "backends/gpu/d3d11/d3d11_photo.h"
#include "base/simulated_vram.h"
#endif

using namespace sony2fuji;

namespace {

constexpr uint64_t kMiB = uint64_t(1) << 20;
constexpr uint64_t kGiB = uint64_t(1) << 30;

// 门禁样张的整幅尺寸（scripts/release/gate-windows-vram.ps1）。
constexpr GpuPlanSize kA7RM5 = GpuPlanSize::uniform(9504, 6336);    // 60.2 MP
constexpr GpuPlanSize kG9M2 = GpuPlanSize::uniform(11552, 8672);    // 100.2 MP
constexpr GpuPlanSize kK1 = GpuPlanSize::uniform(7392, 4950);       // 36.6 MP
constexpr GpuPlanSize kIQ4 = GpuPlanSize::uniform(14204, 10652);    // 151.3 MP

// otherUsage：本进程在本地段上不属于照片渲染器账本的占用（HDR/AI 设备、交换链、驱动开销）；
// ledger：账本上照片渲染器自己的缓冲。两者之和是 DXGI 报告的 CurrentUsage。
D3D11AdapterMemory adapter(uint64_t dedicated, uint64_t shared, uint64_t localBudget, uint64_t otherUsage = 0,
    uint64_t ledger = 0) {
    D3D11AdapterMemory a;
    a.dedicatedVideoMemory = dedicated;
    a.sharedSystemMemory = shared;
    a.hasVideoMemoryInfo = localBudget > 0;
    a.localBudget = localBudget;
    a.localCurrentUsage = otherUsage + ledger;
    a.ledgerLiveBytes = ledger;
    return a;
}

// 125 的 48 GB 卡：DXGI 本地段额度按 46 GiB 计。
const D3D11AdapterMemory k48G = adapter(48 * kGiB, 64 * kGiB, 46 * kGiB);
const GpuMemoryBudget kSim8 = d3d11MemoryBudget(k48G, 8 * kGiB, 16 * kMiB);
const GpuMemoryBudget kReal48 = d3d11MemoryBudget(k48G, 0, 16 * kMiB);
const GpuMemoryBudget kCard4 = d3d11MemoryBudget(adapter(4 * kGiB, 16 * kGiB, 3584 * kMiB), 0, 16 * kMiB);
const GpuMemoryBudget kIgpu = d3d11MemoryBudget(adapter(128 * kMiB, 16 * kGiB, 8 * kGiB), 0, 16 * kMiB);
// 8 GB 卡但被其他程序占去大半：DXGI 只给 2 GiB。
const GpuMemoryBudget kBusy8 = d3d11MemoryBudget(adapter(8 * kGiB, 16 * kGiB, 2 * kGiB), 0, 16 * kMiB);
// 8 GB 卡（DXGI 额度 7.5 GiB）建设备之后，同进程的 HDR、DirectML 等又占去 2.5 GiB：
// 可用 5 GiB，常驻上限 4 GiB。账本上照片渲染器自己的缓冲不算其他占用。
const GpuMemoryBudget kIdle8 = d3d11MemoryBudget(adapter(8 * kGiB, 16 * kGiB, 7680 * kMiB), 0, 16 * kMiB);
const GpuMemoryBudget kUsed8 = d3d11MemoryBudget(
    adapter(8 * kGiB, 16 * kGiB, 7680 * kMiB, 2560 * kMiB, 512 * kMiB), 0, 16 * kMiB);
const GpuMemoryBudget kOwnLive8 = d3d11MemoryBudget(
    adapter(8 * kGiB, 16 * kGiB, 7680 * kMiB, 0, 4200 * kMiB), 0, 16 * kMiB);
// 模拟开关先截断额度再扣占用：48 GB 卡模拟成 8 GiB，同进程其他占用 4 GiB，常驻上限 3.2 GiB。
const GpuMemoryBudget kSim8Used = d3d11MemoryBudget(adapter(48 * kGiB, 64 * kGiB, 46 * kGiB, 4 * kGiB), 8 * kGiB,
    16 * kMiB);
// 适配器报告显存为 0，也拿不到 QueryVideoMemoryInfo：只剩旧规则（单缓冲 <= 一个分带）。
const GpuMemoryBudget kUnknown = d3d11MemoryBudget(adapter(0, 0, 0), 0, 16 * kMiB);
const GpuMemoryBudget kDefault = defaultD3D11MemoryBudget(16 * kMiB);

using S = GpuStage;
const GpuStageSet kPhoto = GpuStageSet::core();
// 门禁 photo 重配方：色度降噪模式 1、去雾/清晰度、纹理、暗角/颗粒、经典锐化。
const GpuStageSet kHeavy = kPhoto.with(S::ChromaDenoise).with(S::Atmosphere).with(S::Texture)
    .with(S::Effects).with(S::Detail);
// 门禁 mask 配方：线性渐变 + 局部去雾（空间操作）。
const GpuStageSet kMask = kPhoto.with(S::LocalMasks).with(S::LocalMaskSpatial);
const GpuStageSet kHeal = kPhoto.with(S::SpotHeal);

RenderParams baseParams() {
    RenderParams params;
    params.inputType = RenderInputType::DisplayBuffer;
    params.outputTarget = RenderOutputTarget::Buffer;
    params.outputFormat = RenderOutputFormat::RGB8;
    params.sizeMode = RenderSizeMode::Native;
    params.intent = RenderIntent::Preview;
    params.displayInput = true;
    params.processingVersion = ProcessingVersion::C5V2;
    return params;
}

// 与 scripts/release/gate-windows-vram.ps1 的配方对应。
void applyHeavy(RenderParams& p) {
    p.chromaDenoise = 1;
    p.atmosphere.clarity = 0.3f;
    p.atmosphere.dehaze = 0.2f;
    p.atmosphere.texture = 0.2f;
    p.effects.vignetteAmount = -0.3f;
    p.effects.grainAmount = 20.0f;
    p.sharpening = 0.6f;
}

void applyMask(RenderParams& p) {
    LocalMaskLayer layer;
    layer.id = "gate-mask";
    MaskComponent linear;
    linear.id = "lin";
    linear.kind = MaskComponentKind::LinearGradient;
    linear.linear = {{0.1f, 0.1f}, {0.9f, 0.9f}, 80.0f};
    layer.components = {linear};
    layer.adjustments.exposureEv = -0.4f;
    layer.adjustments.dehaze = 0.2f;
    p.localMasks.layers = {layer};
}

void applyHeal(RenderParams& p) {
    SpotHealItem item;
    item.id = "gate-heal";
    item.mode = SpotHealMode::Heal;
    item.shape = SpotHealShape::Circle;
    item.sourceMode = SpotHealSourceMode::Manual;
    item.radius = 0.03f;
    item.feather = 45.0f;
    item.opacity = 100.0f;
    item.target = {0.50f, 0.50f};
    item.source = {0.20f, 0.30f};
    p.spotHeal.items = {item};
}

std::string gib(uint64_t bytes) {
    return std::to_string(double(bytes) / double(kGiB)).substr(0, 5) + " GiB";
}

void budgetAdapter() {
    RAWLAB_CHECK(kSim8.deviceBudgetBytes == 8 * kGiB && kSim8.source == GpuBudgetSource::DxgiBudget,
        "the 8 GiB switch caps the DXGI budget");
    RAWLAB_CHECK(kSim8.residentBudgetBytes == 8 * kGiB * 80 / 100, "resident budget is 80% of the capped DXGI budget");
    RAWLAB_CHECK(kSim8.maxBufferBytes == 2048 * kMiB, "8 GiB: single resource limit is 2 GiB (VRAM/4 capped)");
    RAWLAB_CHECK(kReal48.deviceBudgetBytes == 46 * kGiB && kReal48.residentBudgetBytes == 46 * kGiB * 80 / 100,
        "no switch: the real DXGI budget is used");
    RAWLAB_CHECK(kCard4.maxBufferBytes == 1024 * kMiB, "4 GB card: single resource limit is VRAM/4");
    RAWLAB_CHECK(kIgpu.maxBufferBytes == 128 * kMiB && kIgpu.residentBudgetBytes == 8 * kGiB * 80 / 100,
        "iGPU: 128 MiB resource floor, total from the shared-segment budget");
    RAWLAB_CHECK(d3d11MaxResourceBytes(0) == 128 * kMiB, "unknown adapter keeps the 128 MiB floor");
    RAWLAB_CHECK(kUsed8.otherUsageBytes == 2560 * kMiB && kUsed8.residentBudgetBytes == 4096 * kMiB,
        "other in-process usage is taken off the DXGI budget before the 80% rule");
    RAWLAB_CHECK(kOwnLive8.otherUsageBytes == 0 && kOwnLive8.residentBudgetBytes == kIdle8.residentBudgetBytes,
        "the renderer's own ledger bytes are not other usage");
    RAWLAB_CHECK(kSim8Used.deviceBudgetBytes == 8 * kGiB && kSim8Used.residentBudgetBytes == 4 * kGiB * 80 / 100,
        "the 8 GiB switch caps the budget before other usage is taken off");
    RAWLAB_CHECK(d3d11MemoryBudget(adapter(8 * kGiB, 0, 2 * kGiB, 3 * kGiB), 0, 16 * kMiB).residentBudgetBytes == 0,
        "usage above the budget leaves nothing for the total rule");
    RAWLAB_CHECK(kUnknown.source == GpuBudgetSource::Unknown && kUnknown.residentBudgetBytes == 0 &&
        kUnknown.legacyResidentBufferBytes == 16 * kMiB, "unknown adapter: no total budget, 16 MiB per buffer");

    const auto noInfo = d3d11MemoryBudget(adapter(6 * kGiB, 0, 0), 0, 16 * kMiB);
    RAWLAB_CHECK(noInfo.source == GpuBudgetSource::AdapterMemory && noInfo.deviceBudgetBytes == 6 * kGiB,
        "without QueryVideoMemoryInfo the adapter size is the budget");
    const auto noInfoSim = d3d11MemoryBudget(adapter(48 * kGiB, 0, 0), 8 * kGiB, 16 * kMiB);
    RAWLAB_CHECK(noInfoSim.deviceBudgetBytes == 8 * kGiB && noInfoSim.maxBufferBytes == 2048 * kMiB,
        "the switch also caps the adapter fallback");
    const auto smallCard = d3d11MemoryBudget(adapter(2 * kGiB, 0, 1800 * kMiB), 8 * kGiB, 16 * kMiB);
    RAWLAB_CHECK(smallCard.deviceBudgetBytes == 1800 * kMiB, "the switch never raises a smaller real budget");

    RAWLAB_CHECK(kDefault.residentBudgetBytes == 1 * kGiB && kDefault.maxBufferBytes == 16 * kMiB &&
        kDefault.legacyResidentBufferBytes == 16 * kMiB && kDefault.source == GpuBudgetSource::Fixed,
        "default budget keeps the 16 MiB per-buffer rule");
    // 旧常驻规则 clamp(显存 / 16, 16 MiB, 1 GiB)，模拟开关同样生效。
    RAWLAB_CHECK(kSim8.legacyResidentBufferBytes == 512 * kMiB, "8 GiB switch: legacy per-buffer rule is 512 MiB");
    RAWLAB_CHECK(kReal48.legacyResidentBufferBytes == 1 * kGiB, "48 GB: legacy per-buffer rule is capped at 1 GiB");
    RAWLAB_CHECK(kCard4.legacyResidentBufferBytes == 256 * kMiB, "4 GB card: legacy per-buffer rule is 256 MiB");
    RAWLAB_CHECK(kIgpu.legacyResidentBufferBytes == 16 * kMiB, "iGPU: legacy per-buffer rule keeps the 16 MiB floor");
}

struct Row {
    const char* name;
    GpuStageSet stages;
    GpuPlanSize size;
    const GpuMemoryBudget* budget;
    GpuExecutionTier tier;
    GpuPlanLimit limit;
};

void tierTable() {
    const Row rows[] = {
        // #933 G4：局部蒙版与污点修复支持 T2 分带。超过旧单缓冲上限时直接走 T2（峰值 << 1 GiB），
        // 避免在 8 GB 卡上常驻 4-6.7 GiB 或在 151 MP 上退 CPU。
        {"A7RM5 mask, 8 GiB", kMask, kA7RM5, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"A7RM5 heal, 8 GiB", kHeal, kA7RM5, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        // 能分带的配方保持改动前的选择：单个 RGB 缓冲 722 MB > 512 MiB，仍走分带（总量虽然放得下）。
        {"A7RM5 heavy photo, 8 GiB", kHeavy, kA7RM5, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"A7RM5 photo, 8 GiB", kPhoto, kA7RM5, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        // G9M2 的蒙版 / 蒙版+重配方 / 污点修复 / IQ4 蒙版在 8 GB（模拟及真实空闲）与 4 GB 下均走 T2 分带（<= 0.45 GiB）。
        {"G9M2 mask, 8 GiB", kMask, kG9M2, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"G9M2 mask + heavy, 8 GiB", kMask.with(kHeavy), kG9M2, &kSim8, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"G9M2 mask, idle 8 GB card", kMask, kG9M2, &kIdle8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"A7RM5 mask + heavy, 8 GiB", kMask.with(kHeavy), kA7RM5, &kSim8, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"G9M2 heal, 8 GiB", kHeal, kG9M2, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"G9M2 heal + heavy, 8 GiB", kHeal.with(kHeavy), kG9M2, &kSim8, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"IQ4 heal + heavy, 8 GiB", kHeal.with(kHeavy), kIQ4, &kSim8, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"IQ4 mask, 8 GiB", kMask, kIQ4, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"G9M2 heavy photo, 8 GiB", kHeavy, kG9M2, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"K-1 heavy photo, 8 GiB", kHeavy, kK1, &kSim8, GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"K-1 mask, 8 GiB", kMask, kK1, &kSim8, GpuExecutionTier::Resident, GpuPlanLimit::None},
        // 48 GB 卡不设开关：单缓冲超过 1 GiB 的大图（G9M2/IQ4）走 T2 分带。
        {"A7RM5 heavy photo, 48 GB", kHeavy, kA7RM5, &kReal48, GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"G9M2 heavy photo, 48 GB", kHeavy, kG9M2, &kReal48, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"IQ4 heavy photo, 48 GB", kHeavy, kIQ4, &kReal48, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"G9M2 mask, 48 GB", kMask, kG9M2, &kReal48, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        // 旧规则下本来就常驻的仍常驻（不比改动前更严）：DXGI 只给 2 GiB 时 K-1 蒙版总量 2.5 GiB 超出，
        // 但每个缓冲 416 MiB <= 512 MiB。
        {"K-1 mask, 8 GB card with 2 GiB DXGI budget", kMask, kK1, &kBusy8, GpuExecutionTier::Resident,
            GpuPlanLimit::None},
        // 卡已被同进程其他设备占去一部分：A7RM5 蒙版 4.05 GiB 在空闲 8 GB 卡上（上限 6 GiB）走 T2；
        // 账本上自己上一次留下的 4.1 GiB 缓冲不挡下一次渲染。
        {"A7RM5 mask, idle 8 GB card", kMask, kA7RM5, &kIdle8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"A7RM5 mask, 8 GB card partly used", kMask, kA7RM5, &kUsed8, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"A7RM5 mask, 8 GB card holding its own buffers", kMask, kA7RM5, &kOwnLive8, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"A7RM5 mask, 8 GiB switch partly used", kMask, kA7RM5, &kSim8Used, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"A7RM5 heal, 8 GiB switch partly used", kHeal, kA7RM5, &kSim8Used, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        // 4 GB 卡：A7RM5 蒙版和污点修复 + 重配方均走 T2 分带（< 0.35 GiB）。
        {"A7RM5 mask, 4 GB", kMask, kA7RM5, &kCard4, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"A7RM5 heal + heavy, 4 GB", kHeal.with(kHeavy), kA7RM5, &kCard4, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"A7RM5 photo, 4 GB", kPhoto, kA7RM5, &kCard4, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        // 共享纹理输出绝不进 T1/T2：8000x6000 + 重配方超过 4 GB 预算时保持 Unsupported。
        {"8000x6000 surface + heavy, 4 GB", kHeavy.with(S::SurfaceOutput), GpuPlanSize::uniform(8000, 6000), &kCard4,
            GpuExecutionTier::Unsupported, GpuPlanLimit::ResidentTotal},
        // 核显：单资源 128 MiB、旧常驻上限 16 MiB；12 MP / 6 MP 污点修复均走 T2 分带。
        // 超宽 65535x1000 空间蒙版单带 272 MiB > 128 MiB，仍被单资源上限拒绝。
        {"12 MP photo, iGPU", kPhoto, GpuPlanSize::uniform(4000, 3000), &kIgpu, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"12 MP heal, iGPU", kHeal, GpuPlanSize::uniform(4000, 3000), &kIgpu, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"6 MP heal, iGPU", kHeal, GpuPlanSize::uniform(3000, 2000), &kIgpu, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"65535x1000 mask, iGPU", kMask, GpuPlanSize::uniform(65535, 1000), &kIgpu, GpuExecutionTier::Unsupported,
            GpuPlanLimit::BufferSize},
        // 默认预算（设备未建 / WARP 测试构建）保持“单缓冲超过 16 MiB 就分带”。
        {"1024x768 heal, default", kHeal, GpuPlanSize::uniform(1024, 768), &kDefault, GpuExecutionTier::Resident,
            GpuPlanLimit::None},
        {"16384^2 heal, default", kHeal, GpuPlanSize::uniform(16384, 16384), &kDefault,
            GpuExecutionTier::Unsupported, GpuPlanLimit::BufferSize},
        {"1024x1367 photo, default", kPhoto, GpuPlanSize::uniform(1024, 1367), &kDefault, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"96x64 heavy, default", kHeavy, GpuPlanSize::uniform(96, 64), &kDefault, GpuExecutionTier::Resident,
            GpuPlanLimit::None},
        // 上游 #936 宽图色度降噪测试的尺寸：guided 条带 64 行 x 8192 宽 = 35.7 MB，超过 16 MiB，
        // 但旧规则从不比较它，其余缓冲都在 16 MiB 内，所以和改动前一样整幅常驻。
        {"8192x160 chroma, default", kPhoto.with(S::ChromaDenoise), GpuPlanSize::uniform(8192, 160), &kDefault,
            GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"8192x160 chroma, iGPU", kPhoto.with(S::ChromaDenoise), GpuPlanSize::uniform(8192, 160), &kIgpu,
            GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"8000x6000 surface, 8 GiB", kPhoto.with(S::SurfaceOutput), GpuPlanSize::uniform(8000, 6000), &kSim8,
            GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"8000x6000 surface, default", kPhoto.with(S::SurfaceOutput), GpuPlanSize::uniform(8000, 6000), &kDefault,
            GpuExecutionTier::Unsupported, GpuPlanLimit::ResidentTotal},
        {"2000x1500 surface, default", kPhoto.with(S::SurfaceOutput), GpuPlanSize::uniform(2000, 1500), &kDefault,
            GpuExecutionTier::Unsupported, GpuPlanLimit::BufferSize},
        // 预算未知：只按旧规则放行；T2 可分带配方保持分带，非分带且无总量预算则不支持。
        {"1024x768 heal, unknown budget", kHeal, GpuPlanSize::uniform(1024, 768), &kUnknown,
            GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"6 MP heal, unknown budget", kHeal, GpuPlanSize::uniform(3000, 2000), &kUnknown,
            GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"6 MP photo, unknown budget", kPhoto, GpuPlanSize::uniform(3000, 2000), &kUnknown,
            GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"6 MP surface, unknown budget", kPhoto.with(S::SurfaceOutput), GpuPlanSize::uniform(3000, 2000), &kUnknown,
            GpuExecutionTier::Unsupported, GpuPlanLimit::ResidentTotal},
    };
    for (const auto& row : rows) {
        const auto plan = planGpuExecution(row.stages, row.size, *row.budget);
        RAWLAB_CHECK(plan.tier == row.tier && plan.limit == row.limit,
            std::string(row.name) + ": got " + gpuExecutionTierName(plan.tier) + " limit " +
            std::to_string(int(plan.limit)) + ", resident " + gib(plan.residentDeviceBytes) + " of " +
            gib(row.budget->residentBudgetBytes));
    }

    // 记账核对用的数值：门禁在 125 上测得 A7RM5 蒙版 4.05 GiB、污点修复 2.03 GiB、重配方 5.96 GiB（不设开关）。
    const auto mask = planGpuExecution(kMask, kA7RM5, kSim8);
    const auto heal = planGpuExecution(kHeal, kA7RM5, kSim8);
    const auto heavy = planGpuExecution(kHeavy, kA7RM5, kReal48);
    RAWLAB_CHECK(mask.residentDeviceBytes > 4 * kGiB && mask.residentDeviceBytes < 4200 * kMiB,
        "A7RM5 mask plans 72 B/px + tables: " + gib(mask.residentDeviceBytes));
    RAWLAB_CHECK(heal.residentDeviceBytes > 2 * kGiB && heal.residentDeviceBytes < 2100 * kMiB,
        "A7RM5 heal plans 36 B/px + tables: " + gib(heal.residentDeviceBytes));
    RAWLAB_CHECK(heavy.residentDeviceBytes > 5900 * kMiB && heavy.residentDeviceBytes < 6200 * kMiB,
        "A7RM5 heavy plans 104 B/px + fixed: " + gib(heavy.residentDeviceBytes));
    RAWLAB_CHECK(heavy.hostStagingBytes == uint64_t(9504) * 6336 * 12, "readback staging is host memory");
    RAWLAB_CHECK(heavy.tier == GpuExecutionTier::Resident && heavy.plannedPeakBytes == heavy.residentDeviceBytes,
        "T0 peak is the resident total");

    const auto banded = planGpuExecution(kHeavy, kG9M2, kSim8);
    RAWLAB_CHECK(banded.plannedPeakBytes == banded.bandedDeviceBytes && banded.bandedDeviceBytes < 1 * kGiB,
        "banded plan peak is the band working set plus fixed fields");
    RAWLAB_CHECK(banded.haloRows == 32 && banded.globalPrecompute, "halo and global precompute follow the stages");

    // G3/G4 数值核对：T1 中转指标仍正确计算，T2 分带让 G9M2/IQ4 蒙版与污点修复远低于 1 GiB。
    const auto t1A7 = planGpuExecution(kMask.with(kHeavy), kA7RM5, kSim8);
    RAWLAB_CHECK(t1A7.tier == GpuExecutionTier::Banded &&
        t1A7.plannedPeakBytes == t1A7.bandedDeviceBytes &&
        t1A7.bandedDeviceBytes < 512 * kMiB &&
        t1A7.partialResidentDeviceBytes < 3600 * kMiB &&
        t1A7.partialResidentDeviceBytes * 2u < t1A7.residentDeviceBytes,
        "A7RM5 mask + heavy T2 < 512 MiB and T1 estimate still halves T0: " + gib(t1A7.bandedDeviceBytes));
    RAWLAB_CHECK(t1A7.partialHostTransferBytes == uint64_t(9504) * 6336 * 12,
        "T1 host transfer equals one work-resolution RGB float frame");

    const auto t2G9Mask = planGpuExecution(kMask, kG9M2, kSim8);
    const auto t2G9Heal = planGpuExecution(kHeal, kG9M2, kSim8);
    const auto t2Iq4Mask = planGpuExecution(kMask, kIQ4, kSim8);
    RAWLAB_CHECK(t2G9Mask.tier == GpuExecutionTier::Banded && t2G9Mask.plannedPeakBytes < 512 * kMiB &&
        t2G9Mask.haloRows == 155,
        "G9M2 100 MP mask runs T2 under 512 MiB: " + gib(t2G9Mask.plannedPeakBytes));
    RAWLAB_CHECK(t2G9Heal.tier == GpuExecutionTier::Banded && t2G9Heal.plannedPeakBytes < 256 * kMiB &&
        t2G9Heal.haloRows == 68,
        "G9M2 100 MP heal runs T2 under 256 MiB: " + gib(t2G9Heal.plannedPeakBytes));
    RAWLAB_CHECK(t2Iq4Mask.tier == GpuExecutionTier::Banded && t2Iq4Mask.plannedPeakBytes < 512 * kMiB,
        "IQ4 151 MP mask runs T2 under 512 MiB: " + gib(t2Iq4Mask.plannedPeakBytes));

    // 预算为 0 表示未知：T0 总量规则不放行，可分带（含蒙版/污点修复）保持分带，非分带共享表面不支持。
    const GpuMemoryBudget unknown{};
    RAWLAB_CHECK(planGpuExecution(kMask, kK1, unknown).tier == GpuExecutionTier::Banded,
        "an unknown budget bands mask recipes");
    RAWLAB_CHECK(planGpuExecution(kPhoto.with(S::SurfaceOutput), kK1, unknown).tier == GpuExecutionTier::Unsupported,
        "an unknown budget admits no non-bandable surface recipe");
    RAWLAB_CHECK(planGpuExecution(kPhoto, kK1, unknown).tier == GpuExecutionTier::Banded,
        "an unknown budget keeps bandable recipes banded");
    RAWLAB_CHECK(planGpuExecution(GpuStageSet{}, kK1, kSim8).residentDeviceBytes ==
        planGpuExecution(kPhoto, kK1, kSim8).residentDeviceBytes, "the core stage is always planned");
    // 紧缩预算低于分带本身所需时，明确拒绝而不是越界分带。
    GpuMemoryBudget tinyBandBudget = kSim8;
    tinyBandBudget.residentBudgetBytes = 64 * kMiB;
    tinyBandBudget.legacyResidentBufferBytes = 16 * kMiB;
    const auto tinyRejected = planGpuExecution(kMask, kG9M2, tinyBandBudget);
    RAWLAB_CHECK(tinyRejected.tier == GpuExecutionTier::Unsupported && tinyRejected.limit == GpuPlanLimit::ResidentTotal,
        "T2 rejects when banded peak exceeds residentBudgetBytes");
}

void groupBytes() {
    const auto chroma = gpuBufferGroupBytes(GpuBufferGroup::ChromaWork, GpuPlanSize::uniform(1000, 1000));
    RAWLAB_CHECK(chroma.totalBytes == 56u * 1000000u && chroma.largestBytes == 12u * 1000000u,
        "chroma work is 56 B/px with 12 B/px buffers");
    // 9504 宽的一行 646,272 B，16 MiB 只装 25 行，不够细尺度 4 x 8 + 32 = 64 行的最小条带。
    const auto guided = gpuBufferGroupBytes(GpuBufferGroup::ChromaGuided, kA7RM5);
    RAWLAB_CHECK(guided.largestBytes == 64u * 9504u * 68u && guided.totalBytes == 2 * guided.largestBytes,
        "wide guided strips keep 64 rows per buffer: " + std::to_string(guided.largestBytes));
    const auto narrowGuided = gpuBufferGroupBytes(GpuBufferGroup::ChromaGuided, GpuPlanSize::uniform(1000, 1000));
    RAWLAB_CHECK(narrowGuided.largestBytes == 246u * 1000u * 68u,
        "narrow guided strips stay within 16 MiB: " + std::to_string(narrowGuided.largestBytes));
    const auto patches = gpuBufferGroupBytes(GpuBufferGroup::ChromaPatches, kA7RM5);
    RAWLAB_CHECK(patches.largestBytes == 144u * 4096u * 9u * 4u, "large images use the 12 x 12 patch grid");
    const auto smallPatches = gpuBufferGroupBytes(GpuBufferGroup::ChromaPatches, GpuPlanSize::uniform(96, 64));
    RAWLAB_CHECK(smallPatches.largestBytes == 4096u * 9u * 4u, "small images use one patch");
    const auto analysis = gpuBufferGroupBytes(GpuBufferGroup::AtmosphereFields, kA7RM5);
    RAWLAB_CHECK(analysis.totalBytes == uint64_t(1024) * 683 * 88 + 64 * 1024,
        "atmosphere analysis is scaled to a 1024 long side: " + std::to_string(analysis.totalBytes));
    GpuPlanSize preview = GpuPlanSize::uniform(1600, 1067);
    preview.analysisWidth = 9504;
    preview.analysisHeight = 6336;
    RAWLAB_CHECK(gpuBufferGroupBytes(GpuBufferGroup::AtmosphereFields, preview).totalBytes == analysis.totalBytes,
        "preview analysis follows the full source size");
    // Analog A2 allocates full-size RGBA32F textures (16 B/px): admission must reject non-bandable
    // Analog recipes when 12 B/px fits maxBufferBytes but 16 B/px exceeds it.
    const auto analogFp = gpuBufferFootprint(GpuBufferGroup::AnalogEngine);
    RAWLAB_CHECK(analogFp.largestBytesPerPixel == 16u,
        "AnalogEngine single-texture footprint matches RGBA32F (16 B/px)");
    const auto analog3k = gpuBufferGroupBytes(GpuBufferGroup::AnalogEngine, GpuPlanSize::uniform(3000, 3000));
    RAWLAB_CHECK(analog3k.largestBytes == uint64_t(3000) * 3000 * 16u,
        "AnalogEngine largest single buffer scales at 16 B/px");
    const auto analogT0Reject = planGpuExecution(kHeal.with(S::Analog), GpuPlanSize::uniform(3000, 3000), kIgpu);
    RAWLAB_CHECK(analogT0Reject.tier == GpuExecutionTier::Unsupported &&
        analogT0Reject.limit == GpuPlanLimit::BufferSize &&
        analogT0Reject.residentLargestBufferBytes == uint64_t(3000) * 3000 * 16u,
        "non-bandable Analog A2 recipe is rejected by single-buffer limit before OOM (T0)");
    const auto analogSurfaceReject = planGpuExecution(
        kPhoto.with(S::SurfaceOutput).with(S::Analog), GpuPlanSize::uniform(3000, 3000), kIgpu);
    RAWLAB_CHECK(analogSurfaceReject.tier == GpuExecutionTier::Unsupported &&
        analogSurfaceReject.limit == GpuPlanLimit::BufferSize,
        "surface-output Analog A2 recipe is rejected by single-buffer limit before OOM");
    GpuMemoryBudget analogT1Budget = kIgpu;
    analogT1Budget.residentBudgetBytes = 1125 * kMiB;
    const auto analogT1Reject = planGpuExecution(
        kHeal.with(S::Analog), GpuPlanSize::uniform(3000, 3000), analogT1Budget);
    RAWLAB_CHECK(analogT1Reject.tier == GpuExecutionTier::Unsupported &&
        analogT1Reject.limit == GpuPlanLimit::BufferSize &&
        analogT1Reject.partialResidentLargestBufferBytes == uint64_t(3000) * 3000 * 16u,
        "non-bandable Analog A2 recipe is rejected by single-buffer limit before OOM (T1)");

    const auto staging = gpuBufferFootprint(GpuBufferGroup::ReadbackStaging);
    RAWLAB_CHECK(!staging.deviceLocal, "readback staging is not counted as dedicated memory");
}

void registryComplete() {
    // 每个阶段的组都在登记表里，每个组都有尺度和名字；能放进 64 位掩码。
    for (size_t i = 0; i < kGpuStageCount; ++i) {
        const auto& stage = kGpuStageFootprints[i];
        RAWLAB_CHECK(stage.name != nullptr, "stage " + std::to_string(i) + " has a name");
        RAWLAB_CHECK(((stage.residentGroups | stage.partialResidentGroups | stage.bandedGroups) >> kGpuBufferGroupCount) == 0,
            std::string(stage.name) + " references registered groups only");
    }
    for (size_t i = 0; i < kGpuBufferGroupCount; ++i) {
        const auto& group = kGpuBufferFootprints[i];
        RAWLAB_CHECK(group.name != nullptr, "group " + std::to_string(i) + " has a name");
        RAWLAB_CHECK(group.largestBytesPerPixel <= group.bytesPerPixel || group.bytesPerPixel == 0,
            std::string(group.name) + ": largest buffer is part of the group");
    }

    // G4：污点修复、非空间蒙版、空间蒙版均支持 T2 分带；共享纹理输出保持 T0 专属。
    RAWLAB_CHECK(gpuStageFootprint(S::SpotHeal).bandable && gpuStageFootprint(S::SpotHeal).haloRows == 68 &&
        gpuStageFootprint(S::LocalMasks).bandable && gpuStageFootprint(S::LocalMasks).haloRows == 0 &&
        gpuStageFootprint(S::LocalMaskSpatial).bandable && gpuStageFootprint(S::LocalMaskSpatial).haloRows == 155 &&
        !gpuStageFootprint(S::SurfaceOutput).bandable,
        "pre-look stages support T2 banded with exact halos while GPU surfaces stay T0-only");
    RAWLAB_CHECK(gpuStageFootprint(S::SpotHeal).partialResidentSupported &&
        gpuStageFootprint(S::LocalMasks).partialResidentSupported &&
        gpuStageFootprint(S::LocalMaskSpatial).partialResidentSupported &&
        !gpuStageFootprint(S::SurfaceOutput).partialResidentSupported,
        "pre-look stages retain T1 partial residency flag while GPU surfaces stay T0-only");
}

// 每个占显存的渲染参数各自带出它的阶段（photoGpuStages 是渲染器和查询共用的唯一推导）。
void photoStages() {
    struct Knob {
        const char* name;
        void (*apply)(RenderParams&);
        GpuStageSet expected;
    };
    const Knob knobs[] = {
        {"chroma mode 1", [](RenderParams& p) { p.chromaDenoise = 1; }, GpuStageSet{}.with(S::ChromaDenoise)},
        {"chroma mode 2", [](RenderParams& p) { p.chromaDenoise = 2; },
            GpuStageSet{}.with(S::ChromaDenoise).with(S::ChromaCandidate)},
        {"classic sharpening", [](RenderParams& p) { p.sharpening = 0.5f; }, GpuStageSet{}.with(S::Detail)},
        {"wavelet", [](RenderParams& p) { p.waveletActive = true; }, GpuStageSet{}.with(S::Wavelet)},
        {"sharpen v2", [](RenderParams& p) { p.sharpening = 0.5f; p.sharpenV2.luminanceV2 = true; },
            GpuStageSet{}.with(S::SharpenV2Luminance)},
        {"dehaze", [](RenderParams& p) { p.atmosphere.dehaze = 0.2f; }, GpuStageSet{}.with(S::Atmosphere)},
        {"texture", [](RenderParams& p) { p.atmosphere.texture = 0.2f; }, GpuStageSet{}.with(S::Texture)},
        {"effects", [](RenderParams& p) { p.effects.grainAmount = 20.0f; }, GpuStageSet{}.with(S::Effects)},
        {"basic tone", [](RenderParams& p) { p.basicV3 = true; p.basicTone = {0.3f, 0.0f}; },
            GpuStageSet{}.with(S::BasicTone)},
        {"geometry on GPU", [](RenderParams& p) { p.geometry.straighten_degrees = 2.0f; p.applyGeometryOnGpu = true; },
            GpuStageSet{}.with(S::Geometry)},
        {"heal", applyHeal, GpuStageSet{}.with(S::SpotHeal)},
        {"spatial mask", applyMask, GpuStageSet{}.with(S::LocalMasks).with(S::LocalMaskSpatial)},
    };
    for (const auto& knob : knobs) {
        RenderParams params = baseParams();
        knob.apply(params);
        const GpuStageSet stages = photoGpuStages(params, false);
        RAWLAB_CHECK(stages.bits == GpuStageSet::core().with(knob.expected).bits,
            std::string(knob.name) + " adds exactly its stages");
    }
    RenderParams plain = baseParams();
    RAWLAB_CHECK(photoGpuStages(plain, false).bits == GpuStageSet::core().bits, "no edits: core only");
    plain.geometry.straighten_degrees = 2.0f;
    RAWLAB_CHECK(!photoGpuStages(plain, false).has(S::Geometry), "geometry left to the CPU has no GPU buffers");
    RAWLAB_CHECK(photoGpuStages(plain, true).has(S::Resize), "resize adds the resize buffer");
}

// “能否走 GPU”查询与渲染器对同一组编辑得出同一计划。60 MP、模拟 8 GiB、蒙版 + 重配方：
// T0 需约 8.0 GiB > 6.4 GiB，G3 降为 T1（约 3.4 GiB <= 6.4 GiB），查询与渲染器同步放行；
// 151 MP 空间蒙版 + 重配方 T1 约 8.5 GiB > 6.4 GiB，两者同步拒绝。
void queryMatchesRender() {
    RenderParams render = baseParams();
    applyHeavy(render);
    applyMask(render);

    PipelineEditState session;
    session.processingVersion = render.processingVersion;
    session.hasCommittedEditState = true;
    session.committedEditState.sharpening = render.sharpening;
    session.chromaDenoise = render.chromaDenoise;
    session.atmosphere = render.atmosphere;
    session.photoEffects = render.effects;
    session.localMasks = render.localMasks;
    CanonicalEditState edit;
    edit.processingVersion = render.processingVersion;
    edit.sharpening = render.sharpening;
    edit.chromaDenoise = render.chromaDenoise;
    edit.atmosphere = render.atmosphere;
    edit.effects = render.effects;
    edit.localMasks = render.localMasks;

    const GpuStageSet renderStages = photoGpuStages(render, false);
    const GpuStageSet sessionStages = photoGpuStages(photoGpuQueryParams(session), false);
    const GpuStageSet editStages = photoGpuStages(photoGpuQueryParams(edit, GeometryOptions{}), false);
    RAWLAB_CHECK(sessionStages.bits == renderStages.bits, "session query derives the render stages");
    RAWLAB_CHECK(editStages.bits == renderStages.bits, "edit-state query derives the render stages");

    const auto renderPlan = planGpuExecution(renderStages, kA7RM5, kSim8);
    const auto queryPlan = planGpuExecution(sessionStages, kA7RM5, kSim8);
    RAWLAB_CHECK(renderPlan.tier == GpuExecutionTier::Banded &&
        renderPlan.limit == GpuPlanLimit::LegacyBuffer &&
        renderPlan.residentDeviceBytes > 7900 * kMiB &&
        renderPlan.bandedDeviceBytes < 512 * kMiB,
        "60 MP mask + heavy steps down from T0 " + gib(renderPlan.residentDeviceBytes) + " to T2 " +
        gib(renderPlan.bandedDeviceBytes));
    RAWLAB_CHECK(queryPlan.tier == renderPlan.tier &&
        queryPlan.bandedDeviceBytes == renderPlan.bandedDeviceBytes,
        "query plan " + gib(queryPlan.bandedDeviceBytes) + " equals the render plan");

    const auto iq4RenderPlan = planGpuExecution(renderStages, kIQ4, kSim8);
    const auto iq4QueryPlan = planGpuExecution(sessionStages, kIQ4, kSim8);
    RAWLAB_CHECK(iq4RenderPlan.tier == GpuExecutionTier::Banded &&
        iq4RenderPlan.bandedDeviceBytes < 600 * kMiB &&
        iq4QueryPlan.tier == iq4RenderPlan.tier,
        "151 MP spatial mask + heavy runs T2 banded in both render and query plans");

    // Wavelet filter pool (64 MiB) is counted identically in query and render plans across T0/T1/T2.
    RenderParams maskOnly = baseParams();
    applyMask(maskOnly);
    RenderParams maskWavelet = maskOnly;
    maskWavelet.waveletActive = true;
    PipelineEditState waveletSession;
    waveletSession.processingVersion = ProcessingVersion::C5V2;
    waveletSession.localMasks = maskOnly.localMasks;
    waveletSession.waveletDenoise = {true, 20.0f, 30.0f, 50.0f, ProcessingVersion::C5V2};
    CanonicalEditState waveletEdit;
    waveletEdit.processingVersion = ProcessingVersion::C5V2;
    waveletEdit.localMasks = maskOnly.localMasks;
    waveletEdit.wavelet = waveletSession.waveletDenoise;

    const GpuStageSet waveletRenderStages = photoGpuStages(maskWavelet, false);
    const GpuStageSet waveletSessionStages = photoGpuStages(photoGpuQueryParams(waveletSession), false);
    const GpuStageSet waveletEditStages = photoGpuStages(photoGpuQueryParams(waveletEdit, GeometryOptions{}), false);
    RAWLAB_CHECK(waveletRenderStages.has(S::Wavelet) &&
        waveletSessionStages.bits == waveletRenderStages.bits &&
        waveletEditStages.bits == waveletRenderStages.bits,
        "wavelet stage matches across render, session query, and edit-state query");

    const auto maskBasePlan = planGpuExecution(photoGpuStages(maskOnly, false), kA7RM5, kReal48);
    const auto maskWaveletPlan = planGpuExecution(waveletRenderStages, kA7RM5, kReal48);
    const auto maskWaveletQueryPlan = planGpuExecution(waveletSessionStages, kA7RM5, kReal48);
    RAWLAB_CHECK(maskWaveletPlan.residentDeviceBytes - maskBasePlan.residentDeviceBytes == 64 * kMiB &&
        maskWaveletPlan.partialResidentDeviceBytes - maskBasePlan.partialResidentDeviceBytes == 64 * kMiB &&
        maskWaveletPlan.bandedDeviceBytes - maskBasePlan.bandedDeviceBytes == 64 * kMiB &&
        maskWaveletQueryPlan.residentDeviceBytes == maskWaveletPlan.residentDeviceBytes &&
        maskWaveletQueryPlan.partialResidentDeviceBytes == maskWaveletPlan.partialResidentDeviceBytes &&
        maskWaveletQueryPlan.bandedDeviceBytes == maskWaveletPlan.bandedDeviceBytes,
        "wavelet adds the 64 MiB filter pool in both query and render plans across T0/T1/T2");

    GpuMemoryBudget tightForWavelet = kSim8;
    const auto surfaceBase = planGpuExecution(kPhoto.with(S::SurfaceOutput), kA7RM5, kSim8);
    tightForWavelet.residentBudgetBytes = surfaceBase.residentDeviceBytes + 32 * kMiB;
    const auto baseTight = planGpuExecution(kPhoto.with(S::SurfaceOutput), kA7RM5, tightForWavelet);
    const auto waveletTight = planGpuExecution(
        kPhoto.with(S::SurfaceOutput).with(S::Wavelet), kA7RM5, tightForWavelet);
    RAWLAB_CHECK(baseTight.tier == GpuExecutionTier::Resident &&
        waveletTight.tier == GpuExecutionTier::Unsupported &&
        waveletTight.limit == GpuPlanLimit::ResidentTotal,
        "wavelet filter pool rejects non-bandable T0 admission when the extra 64 MiB crosses the resident budget");
}

void roiBandHelpers() {
    const SubRectMap full = composeBandSubRectMap(SubRectMap{}, 1000, 800, 100, 200);
    RAWLAB_CHECK(full.active() && full.fullWidth == 1000 && full.fullHeight == 800 &&
        full.sourceX0 == 0.0 && full.sourceY0 == 100.0 && full.sourceSpanX == 1000.0 && full.sourceSpanY == 200.0,
        "composeBandSubRectMap maps full-frame band directly");
    const SubRectMap outer{2000, 1600, 400.0, 200.0, 1000.0, 800.0};
    const SubRectMap nested = composeBandSubRectMap(outer, 500, 400, 100, 100);
    RAWLAB_CHECK(nested.active() && nested.fullWidth == 2000 && nested.fullHeight == 1600 &&
        std::abs(nested.sourceX0 - 400.0) < 1e-9 && std::abs(nested.sourceY0 - 400.0) < 1e-9 &&
        std::abs(nested.sourceSpanX - 1000.0) < 1e-9 && std::abs(nested.sourceSpanY - 200.0) < 1e-9,
        "composeBandSubRectMap composes nested ROI band in outer canvas coordinates");

    SpotHealOptions sh;
    SpotHealItem item;
    item.id = "r";
    item.mode = SpotHealMode::Heal;
    item.shape = SpotHealShape::Circle;
    item.sourceMode = SpotHealSourceMode::Manual;
    item.radius = 0.03f;
    item.target = {0.5f, 0.8f};
    item.source = {0.5f, 0.2f};
    sh.items = {item};
    RAWLAB_CHECK(computeSpotHealRoiHalo(sh, 11552, 8672) == 68, "large spot heal halo caps at rBg(64)+4=68");
    const ResolvedSpotHealItem res{true, 0.0f, -0.6f};
    const RoiSubRect tRect = spotHealItemTargetRect(item, 1000, 1000, 4);
    const RoiSubRect sRect = spotHealItemSourceRect(item, res, 1000, 1000, 1.0);
    RAWLAB_CHECK(!tRect.empty() && !sRect.empty() && !spotHealRectsOverlap(tRect, sRect),
        "distant spot heal target and source rects are disjoint");
    RAWLAB_CHECK(spotHealRectContains(tRect, tRect), "rect contains itself");
}

void ledger() {
    GpuMemoryLedger book;
    book.allocated(100, true);
    book.allocated(50, false);
    book.allocated(30, true);
    book.released(100, true);
    RAWLAB_CHECK(book.liveDeviceBytes() == 30 && book.peakDeviceBytes() == 130, "device peak survives release");
    RAWLAB_CHECK(book.liveHostVisibleBytes() == 50 && book.peakHostVisibleBytes() == 50, "host is tracked apart");
    book.resetPeak();
    RAWLAB_CHECK(book.peakDeviceBytes() == 30, "resetPeak restarts from the live bytes");
    book.released(1000, true);
    RAWLAB_CHECK(book.liveDeviceBytes() == 0 && book.allocationCount() == 3, "release never underflows");
#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
    D3D11_TEXTURE3D_DESC lut3d{};
    lut3d.Width = 33; lut3d.Height = 33; lut3d.Depth = 33;
    lut3d.MipLevels = 1; lut3d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    RAWLAB_CHECK(d3d11ResourceBytes(lut3d) == uint64_t(33) * 33 * 33 * 8u,
        "3D LUT Texture3D accounting uses width * height * depth * formatBytes");
    D3D11_TEXTURE3D_DESC mip3d{};
    mip3d.Width = 4; mip3d.Height = 4; mip3d.Depth = 4;
    mip3d.MipLevels = 0; mip3d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    RAWLAB_CHECK(d3d11ResourceBytes(mip3d) == uint64_t(64 + 8 + 1) * 16u,
        "Texture3D accounting sums full mip chain when MipLevels == 0");
#endif
}

// ---- #933 G5：运行期设备显存不足的降级重试 ----

// 计划器的 minTier：T0 起点与 G2/G3/G4 完全一致（tierTable 已覆盖），抬高起点后只在更低的层级里选。
void stepDownPlanner() {
    const GpuPlanSize tinySize = GpuPlanSize::uniform(64, 48);
    const auto t0 = planGpuExecution(kPhoto, tinySize, kDefault);
    RAWLAB_CHECK(t0.tier == GpuExecutionTier::Resident && t0.limit == GpuPlanLimit::None,
        "64x48 photo plans T0 from the T0 floor");
    const auto t1 = planGpuExecution(kPhoto, tinySize, kDefault, GpuExecutionTier::PartialResident);
    RAWLAB_CHECK(t1.tier == GpuExecutionTier::PartialResident && t1.limit == GpuPlanLimit::DeviceOutOfMemory &&
            t1.plannedPeakBytes == t1.partialResidentDeviceBytes,
        "after a T0 device OOM a bandable photo steps down to T1 first (design order T0 -> T1 -> T2)");
    const auto t2 = planGpuExecution(kPhoto, tinySize, kDefault, GpuExecutionTier::Banded);
    RAWLAB_CHECK(t2.tier == GpuExecutionTier::Banded && t2.limit == GpuPlanLimit::DeviceOutOfMemory &&
            t2.plannedPeakBytes == t2.bandedDeviceBytes,
        "after a T1 device OOM the photo steps down to T2");
    const auto t3 = planGpuExecution(kPhoto, tinySize, kDefault, GpuExecutionTier::Unsupported);
    RAWLAB_CHECK(t3.tier == GpuExecutionTier::Unsupported && t3.limit == GpuPlanLimit::DeviceOutOfMemory,
        "a T3 floor never yields a GPU tier");

    // 能分带的大图从 T0 起本来就选 T2：抬高到 T1 时若 T1 放得下先用 T1，否则仍是 T2。
    const auto g9MaskT1 = planGpuExecution(kMask, kG9M2, kReal48, GpuExecutionTier::PartialResident);
    RAWLAB_CHECK(g9MaskT1.tier == GpuExecutionTier::PartialResident,
        "100 MP mask on a 48 GB budget takes T1 from the T1 floor");
    const auto iq4MaskT1 = planGpuExecution(kMask, kIQ4, kSim8, GpuExecutionTier::PartialResident);
    RAWLAB_CHECK(iq4MaskT1.tier == GpuExecutionTier::Banded,
        "151 MP mask under 8 GiB: T1 does not fit, the T1 floor falls through to T2 (" +
        gib(iq4MaskT1.partialResidentDeviceBytes) + ")");

    // 共享纹理输出只有 T0：T0 显存不足后没有可降的层级。
    const auto surface = kPhoto.with(S::SurfaceOutput);
    RAWLAB_CHECK(planGpuExecution(surface, GpuPlanSize::uniform(8000, 6000), kSim8).tier == GpuExecutionTier::Resident,
        "surface output plans T0 on 8 GiB");
    RAWLAB_CHECK(planGpuExecution(surface, GpuPlanSize::uniform(8000, 6000), kSim8,
            GpuExecutionTier::PartialResident).tier == GpuExecutionTier::Unsupported,
        "surface output has no tier below T0");

    // 诊断里的带高：分带预算 / 工作图每行字节（1024 宽 x 12 B），不超过图高。
    const auto banded = planGpuExecution(kPhoto, GpuPlanSize::uniform(1024, 1367), kDefault);
    RAWLAB_CHECK(banded.tier == GpuExecutionTier::Banded && banded.bandRows == (16u << 20) / (1024u * 12u) &&
            banded.workWidth == 1024u && banded.workHeight == 1367u,
        "1024x1367 photo plans 1365-row bands, got " + std::to_string(banded.bandRows));
    RAWLAB_CHECK(t0.bandRows == 48u, "band height is capped by the image height");

    RAWLAB_CHECK(nextGpuTierAfterDeviceOom(GpuExecutionTier::Resident) == GpuExecutionTier::PartialResident &&
            nextGpuTierAfterDeviceOom(GpuExecutionTier::PartialResident) == GpuExecutionTier::Banded &&
            nextGpuTierAfterDeviceOom(GpuExecutionTier::Banded) == GpuExecutionTier::Unsupported &&
            nextGpuTierAfterDeviceOom(GpuExecutionTier::Unsupported) == GpuExecutionTier::Unsupported,
        "device OOM steps down T0 -> T1 -> T2 -> T3");
    RAWLAB_CHECK(kMaxGpuTierRetries == 2u, "at most two step-down retries (#933 owner decision)");
}

// 降级重试驱动：用假的尝试函数覆盖 T0 -> T1 -> T2 -> T3、重试上限与 NoTier。
void stepDownDriver() {
    using T = GpuExecutionTier;
    // 真实计划器 + 在给定层级上报显存不足的尝试函数。
    auto run = [](uint32_t oomTiers, std::vector<T>* floors = nullptr) {
        return runWithGpuTierStepDown([&](T minTier, GpuExecutionPlan& plan) {
            if (floors) floors->push_back(minTier);
            plan = planGpuExecution(kPhoto, GpuPlanSize::uniform(64, 48), kDefault, minTier);
            if (plan.tier == T::Unsupported) return GpuTierAttempt::NoTier;
            return ((oomTiers >> static_cast<unsigned>(plan.tier)) & 1u) != 0u
                ? GpuTierAttempt::DeviceOutOfMemory : GpuTierAttempt::Done;
        });
    };
    const auto clean = run(0u);
    RAWLAB_CHECK(!clean.exhausted && clean.retries == 0 && clean.plan.tier == T::Resident &&
            clean.plannedTier == T::Resident, "no OOM: T0, no retries");
    std::vector<T> floors;
    const auto toT1 = run(0b001u, &floors);
    RAWLAB_CHECK(!toT1.exhausted && toT1.retries == 1 && toT1.plan.tier == T::PartialResident &&
            toT1.plannedTier == T::Resident && (floors == std::vector<T>{T::Resident, T::PartialResident}),
        "T0 OOM: one retry, finishes on T1");
    floors.clear();
    const auto toT2 = run(0b011u, &floors);
    RAWLAB_CHECK(!toT2.exhausted && toT2.retries == 2 && toT2.plan.tier == T::Banded &&
            toT2.plannedTier == T::Resident && (floors == std::vector<T>{T::Resident, T::PartialResident, T::Banded}),
        "T0 and T1 OOM: two retries, finishes on T2");
    floors.clear();
    const auto none = run(0b111u, &floors);
    RAWLAB_CHECK(none.exhausted && none.retries == 2 && none.plan.tier == T::Banded && floors.size() == 3u,
        "OOM on T0, T1 and T2: exhausted after two retries (Auto -> CPU, Force fails with VRAM budget)");

    // 计划器给出的层级不随起点降低（不应发生）时，次数上限仍然终止循环。
    int attempts = 0;
    const auto capped = runWithGpuTierStepDown([&](T, GpuExecutionPlan& plan) {
        ++attempts;
        plan.tier = T::Resident;
        return GpuTierAttempt::DeviceOutOfMemory;
    });
    RAWLAB_CHECK(capped.exhausted && capped.retries == kMaxGpuTierRetries && attempts == 3,
        "a planner stuck on T0 is cut off after two retries, attempts=" + std::to_string(attempts));

    // 降级后没有放得下的层级：不执行，直接用尽。
    attempts = 0;
    const auto noTier = runWithGpuTierStepDown([&](T minTier, GpuExecutionPlan& plan) {
        ++attempts;
        plan.tier = minTier == T::Resident ? T::Resident : T::Unsupported;
        return minTier == T::Resident ? GpuTierAttempt::DeviceOutOfMemory : GpuTierAttempt::NoTier;
    });
    RAWLAB_CHECK(noTier.exhausted && noTier.retries == 1 && attempts == 2 && noTier.plan.tier == T::Unsupported,
        "surface-like recipe: T0 OOM, nothing below fits, exhausted after one retry");

    // 一开始就在 T2（大图分带）上显存不足：没有更低的 GPU 层级，不重试。
    const auto bandedOom = runWithGpuTierStepDown([&](T, GpuExecutionPlan& plan) {
        plan.tier = T::Banded;
        return GpuTierAttempt::DeviceOutOfMemory;
    });
    RAWLAB_CHECK(bandedOom.exhausted && bandedOom.retries == 0 && bandedOom.plannedTier == T::Banded,
        "a T2 plan that runs out of memory has nowhere to step down to");
}

void executionReport() {
    using T = GpuExecutionTier;
    GpuTierRetryResult result;
    result.plan = planGpuExecution(kPhoto, GpuPlanSize::uniform(1024, 1367), kDefault, T::Banded);
    result.plannedTier = T::Resident;
    result.retries = 2;
    const auto banded = gpuExecutionReport(result, kSim8, true);
    RAWLAB_CHECK(banded.planned && banded.tier == T::Banded && banded.plannedTier == T::Resident &&
            banded.retries == 2 && banded.bandRows == result.plan.bandRows && banded.bandRows > 0 &&
            banded.haloRows == result.plan.haloRows && banded.workWidth == 1024u && banded.workHeight == 1367u &&
            banded.plannedPeakBytes == result.plan.bandedDeviceBytes &&
            banded.budgetBytes == kSim8.residentBudgetBytes,
        "T2 report carries tier, planned tier, retries, band height, halo, peak and budget");
    const auto failed = gpuExecutionReport(result, kSim8, false);
    RAWLAB_CHECK(failed.planned && failed.tier == T::Unsupported && failed.bandRows == 0 && failed.haloRows == 0 &&
            failed.retries == 2 && failed.plannedPeakBytes == result.plan.bandedDeviceBytes,
        "a render the GPU did not finish reports T3 with the last plan's numbers");
    GpuTierRetryResult resident;
    resident.plan = planGpuExecution(kHeavy, GpuPlanSize::uniform(96, 64), kDefault);
    resident.plannedTier = resident.plan.tier;
    const auto t0 = gpuExecutionReport(resident, kDefault, true);
    RAWLAB_CHECK(t0.tier == T::Resident && t0.bandRows == 0 && t0.haloRows == 0 && t0.retries == 0,
        "T0 has no bands");
    GpuTierRetryResult legacy;
    legacy.plan.tier = T::Unsupported;
    RAWLAB_CHECK(gpuExecutionReport(legacy, kDefault, true).tier == T::Banded,
        "a bandable recipe that ran banded on an Unsupported plan reports T2");
    RAWLAB_CHECK(!GpuExecutionReport{}.planned, "the default report is not planned");

    // 回退原因 15：VRAM budget 故障映射到对外的回退原因；小波等外部滤镜把 {OutOfMemory, VramBudget} 映成 Unsupported，
    // 这样 Auto 回退 CPU、Force 报 UnsupportedReason::ForceGpu + 原因 15，而真正的宿主机 OutOfMemory 仍保持 OutOfMemory。
    RAWLAB_CHECK(fallbackReasonFromFault(GpuBackendFault::VramBudget) == GpuFallbackReason::VramBudget &&
            static_cast<int>(GpuFallbackReason::VramBudget) == 15,
        "VRAM budget fault maps to fallback reason 15");
    RAWLAB_CHECK(errorCodeFromGpuFilterFailure(GpuFailureKind::OutOfMemory, GpuBackendFault::VramBudget) ==
            ErrorCode::Unsupported,
        "wavelet/filter device VRAM OOM maps to Unsupported so Auto falls back to CPU and Force reports reason 15");
    RAWLAB_CHECK(errorCodeFromGpuFilterFailure(GpuFailureKind::OutOfMemory, GpuBackendFault::DeviceError) ==
            ErrorCode::OutOfMemory,
        "host/non-VramBudget OutOfMemory stays OutOfMemory instead of silently falling back");
    RAWLAB_CHECK(errorCodeFromGpuFilterFailure(GpuFailureKind::Unsupported, GpuBackendFault::UnsupportedCapability) ==
            ErrorCode::Unsupported &&
            errorCodeFromGpuFilterFailure(GpuFailureKind::ProcessingError, GpuBackendFault::FilterError) ==
            ErrorCode::ProcessingError,
        "existing Unsupported and ProcessingError filter failure mappings stay intact");

    // Pipeline::didRenderBackend / didRenderCpu（HDR 路径调用）必须清空上一帧 SDR 留下的执行层级诊断。
    {
        Pipeline pipe;
        pipe.didRenderBackend(RenderBackend::D3d11);
        RAWLAB_CHECK(!pipe.gpuExecutionReport().planned, "didRenderBackend leaves execution report cleared");
        pipe.didRenderCpu();
        RAWLAB_CHECK(!pipe.gpuExecutionReport().planned, "didRenderCpu leaves execution report cleared");
    }
}

#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
// ---- 硬件记账（125）：实际分配峰值不超过计划 x 1.1，且账本确实看到了整幅缓冲。 ----

ImageData syntheticInput(int w, int h) {
    ImageData img(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float u = (x + 0.5f) / float(w);
            const float v = (y + 0.5f) / float(h);
            const float checker = (((x / 3) + (y / 3)) & 1) ? 0.04f : -0.04f;
            img.at(x, y) = RGB(std::clamp(0.12f + 0.45f * u + checker, 0.01f, 0.9f),
                std::clamp(0.14f + 0.35f * v - checker, 0.01f, 0.9f),
                std::clamp(0.10f + 0.40f * (1.0f - u), 0.01f, 0.9f));
        }
    }
    return img;
}

struct HwRecipe {
    const char* name;
    void (*apply)(RenderParams&);
};

// 只在这里决定跳过：没有硬件适配器（或 D3D11 被环境变量关闭）返回 77。之后每个配方都必须在硬件上
// 成功，设备丢失、被移除等失败一律算失败，不能被当成“没有适配器”跳过。
int probeHardwareAdapter() {
    D3D11PhotoRenderer renderer;
    const ImageData input = syntheticInput(64, 48);
    ImageData out;
    const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, baseParams(), 64, 48, 1, out);
    if (outcome.fault == GpuBackendFault::NoAdapter || outcome.fault == GpuBackendFault::GpuDisabled ||
        (outcome.succeeded() && !renderer.isHardwareAdapter())) {
        std::cout << "SKIP no hardware D3D11 adapter: " << outcome.message << std::endl;
        return 77;
    }
    RAWLAB_REQUIRE(outcome.succeeded(), "probe render on the hardware adapter: " + outcome.message);
    RAWLAB_REQUIRE(renderer.lastExecutionPlan().residentDeviceBytes > 0, "the probe render records its plan");
    // 计划之前就返回的渲染（这里是缺少共享纹理描述）不能留下上一次的计划。
    RenderParams early = baseParams();
    early.outputTarget = RenderOutputTarget::GpuSurface;
    const auto rejected = renderer.renderWithOutcome(input, ColorSpace::sRGB, early, 64, 48, 2, out);
    const auto stale = renderer.lastExecutionPlan();
    RAWLAB_REQUIRE(!rejected.succeeded() && stale.residentDeviceBytes == 0 &&
            stale.tier == GpuExecutionPlan{}.tier,
        "an early-returning render clears the previous plan");
    return 0;
}

void renderAndAccount(const HwRecipe& recipe, int w, int h, GpuExecutionTier expected) {
    D3D11PhotoRenderer renderer;
    RenderParams params = baseParams();
    if (recipe.apply) recipe.apply(params);
    const ImageData input = syntheticInput(w, h);
    ImageData out;
    const auto outcome = renderer.renderWithOutcome(input, ColorSpace::sRGB, params, uint32_t(w), uint32_t(h), 1, out);
    const auto plan = renderer.lastExecutionPlan();
    const auto budget = renderer.memoryBudget();
    const uint64_t peak = renderer.deviceMemoryPeakBytes();
    std::cout << recipe.name << " " << w << "x" << h << ": ok=" << outcome.succeeded()
              << " resident=" << renderer.lastRenderResident() << " plan=" << gpuExecutionTierName(plan.tier)
              << " planned=" << (plan.plannedPeakBytes >> 20) << " MiB ledgerPeak=" << (peak >> 20)
              << " MiB residentBudget=" << (budget.residentBudgetBytes >> 20) << " MiB maxBuffer="
              << (budget.maxBufferBytes >> 20) << " MiB message=" << outcome.message << std::endl;
    RAWLAB_REQUIRE(outcome.succeeded() && renderer.isHardwareAdapter(),
        std::string(recipe.name) + " renders on the hardware Direct3D 11 adapter: " + outcome.message);
    if (expected == GpuExecutionTier::Banded) {
        RAWLAB_REQUIRE(!renderer.lastRenderResident() && plan.tier == GpuExecutionTier::Banded,
            std::string(recipe.name) + " runs in T2 banded path");
        RAWLAB_REQUIRE(peak * 10u <= plan.plannedPeakBytes * 11u,
            std::string(recipe.name) + ": T2 ledger peak exceeds the plan by more than 10%");
        if (uint64_t(w) * uint64_t(h) >= 100000000ull) {
            RAWLAB_REQUIRE(peak <= 1 * kGiB,
                std::string(recipe.name) + ": >=100 MP T2 ledger peak above the 1.0 GiB gate target");
        }
        return;
    }
    if (expected == GpuExecutionTier::PartialResident) {
        RAWLAB_REQUIRE(!renderer.lastRenderResident() && plan.tier == GpuExecutionTier::PartialResident,
            std::string(recipe.name) + " runs in T1 partial residency");
        RAWLAB_REQUIRE(peak * 10u <= plan.plannedPeakBytes * 11u,
            std::string(recipe.name) + ": T1 ledger peak exceeds the plan by more than 10%");
        RAWLAB_REQUIRE(peak <= 7 * kGiB, std::string(recipe.name) + ": T1 ledger peak above the 7.0 GiB gate limit");
        RAWLAB_REQUIRE(peak * 2u >= plan.plannedPeakBytes,
            std::string(recipe.name) + ": T1 ledger saw less than half of the planned buffers");
        return;
    }
    RAWLAB_REQUIRE(renderer.lastRenderResident() && plan.tier == GpuExecutionTier::Resident,
        std::string(recipe.name) + " runs fully resident");
    RAWLAB_REQUIRE(peak * 10u <= plan.residentDeviceBytes * 11u,
        std::string(recipe.name) + ": ledger peak exceeds the plan by more than 10%");
    RAWLAB_REQUIRE(peak <= 7 * kGiB, std::string(recipe.name) + ": ledger peak above the 7.0 GiB gate limit");
    RAWLAB_REQUIRE(peak * 2u >= plan.residentDeviceBytes,
        std::string(recipe.name) + ": ledger saw less than half of the planned buffers (allocation bypassed it?)");
}

struct Rgb8DiffStats {
    int maxDn = 0;
    double meanDn = 0.0;
};

Rgb8DiffStats compareRgb8(const ImageData& a, const ImageData& b) {
    RAWLAB_REQUIRE(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size(),
        "image dimensions match for parity comparison");
    auto toU8 = [](float v) -> int {
        return static_cast<int>(std::clamp(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f), 0l, 255l));
    };
    Rgb8DiffStats stats;
    uint64_t sum = 0;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        const RGB& pa = a.pixels[i];
        const RGB& pb = b.pixels[i];
        RAWLAB_REQUIRE(std::isfinite(pa.r) && std::isfinite(pa.g) && std::isfinite(pa.b) &&
            std::isfinite(pb.r) && std::isfinite(pb.g) && std::isfinite(pb.b), "finite pixels");
        const int dr = std::abs(toU8(pa.r) - toU8(pb.r));
        const int dg = std::abs(toU8(pa.g) - toU8(pb.g));
        const int db = std::abs(toU8(pa.b) - toU8(pb.b));
        stats.maxDn = std::max({stats.maxDn, dr, dg, db});
        sum += static_cast<uint64_t>(dr + dg + db);
    }
    stats.meanDn = a.pixels.empty() ? 0.0 : double(sum) / double(a.pixels.size() * 3u);
    return stats;
}

class ScopedSimVramEnv {
public:
    explicit ScopedSimVramEnv(uint64_t bytes) {
        const char* prev = std::getenv(kSimulatedVramEnv);
        if (prev) {
            hadPrev_ = true;
            prev_ = prev;
        }
        const std::string val = bytes > 0 ? std::to_string(bytes) : std::string();
        _putenv_s(kSimulatedVramEnv, val.c_str());
    }
    ~ScopedSimVramEnv() {
        _putenv_s(kSimulatedVramEnv, hadPrev_ ? prev_.c_str() : "");
    }
private:
    bool hadPrev_ = false;
    std::string prev_;
};

// G4 硬件回归（--d3d11 0）：
// 1. T2（含 SpotHeal/LocalMasks 分带）与 T0 逐像素一致（max <= 2 DN, mean <= 0.35）且峰值显存下降 >70%；
// 2. SpotHeal + BasicToneV3 在 T0/T2/CPU 均于污点修复之后建基础色调场；
// 3. DisplayBuffer + Calibration + BasicToneV3 在 T2、T0 与 CPU 均于校准之后建场；
// 4. 中途取消不泄漏带缓冲（liveDeviceBytes 回到基线）且后续渲染正常。
void testT2ParityPeakAndUnifiedBasicToneOrder() {
    constexpr int w = 6000;
    constexpr int h = 4000;
    ImageData input = syntheticInput(w, h);
    // 在中心放置一块高亮红斑，用来验证 SpotHeal 之后才建 BasicToneV3Field（避免斑点残留暗圈）。
    for (int y = h / 2 - 60; y < h / 2 + 60; ++y) {
        for (int x = w / 2 - 60; x < w / 2 + 60; ++x) {
            input.at(x, y) = RGB(0.95f, 0.08f, 0.08f);
        }
    }

    auto makeFullPreAndPostParams = []() {
        RenderParams p = baseParams();
        p.inputType = RenderInputType::Buffer;
        p.displayInput = false;
        p.intent = RenderIntent::Final;
        p.processingVersion = ProcessingVersion::C5V2;
        p.basicV3 = true;
        p.basicTone = {-0.35f, 0.35f};
        p.computeBasicToneFieldOnGpu = true;
        p.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
        p.basicToneGpuScalarExposure = 1.0f;
        p.calibration.redHue = 14.0f;
        p.calibration.blueSaturation = 18.0f;
        p.defringe.purpleAmount = 6.0f;
        p.sharpenV2.luminanceV2 = true;
        applyHeavy(p);
        applyMask(p);
        applyHeal(p);
        return p;
    };

    const RenderParams fullParams = makeFullPreAndPostParams();
    ImageData outT0;
    uint64_t peakT0 = 0;
    uint64_t otherUsage = 0;
    {
        D3D11PhotoRenderer r0;
        const auto o0 = r0.renderWithOutcome(input, ColorSpace::sRGB, fullParams, uint32_t(w), uint32_t(h), 1, outT0);
        RAWLAB_REQUIRE(o0.succeeded() && r0.lastRenderResident() &&
            r0.lastExecutionPlan().tier == GpuExecutionTier::Resident,
            "T0 baseline render succeeded on 48 GB card: " + o0.message);
        peakT0 = r0.deviceMemoryPeakBytes();
        otherUsage = r0.memoryBudget().otherUsageBytes;
        std::cout << "G4 parity T0 " << w << "x" << h << ": planned=" << (r0.lastExecutionPlan().plannedPeakBytes >> 20)
                  << " MiB ledgerPeak=" << (peakT0 >> 20) << " MiB other=" << (otherUsage >> 20) << " MiB" << std::endl;
    }

    // simBytes 让 legacyResidentBufferBytes < 288 MiB，从而在 6000x4000 上强制走 T2 分带。
    const uint64_t simBytes = std::clamp<uint64_t>(2800u * kMiB + otherUsage, 2800u * kMiB, 4200u * kMiB);
    {
        ScopedSimVramEnv simGuard(simBytes);
        D3D11PhotoRenderer r2;
        ImageData outT2;
        const auto o2 = r2.renderWithOutcome(input, ColorSpace::sRGB, fullParams, uint32_t(w), uint32_t(h), 2, outT2);
        const auto plan2 = r2.lastExecutionPlan();
        const uint64_t peakT2 = r2.deviceMemoryPeakBytes();
        std::cout << "G4 parity T2 " << w << "x" << h << " (sim=" << (simBytes >> 20) << " MiB): ok=" << o2.succeeded()
                  << " tier=" << gpuExecutionTierName(plan2.tier) << " planned=" << (plan2.plannedPeakBytes >> 20)
                  << " MiB ledgerPeak=" << (peakT2 >> 20) << " MiB message=" << o2.message << std::endl;
        RAWLAB_REQUIRE(o2.succeeded() && !r2.lastRenderResident() && plan2.tier == GpuExecutionTier::Banded,
            "T2 banded render succeeded under simulated budget: " + o2.message);
        RAWLAB_REQUIRE(peakT2 * 10u <= plan2.plannedPeakBytes * 11u,
            "T2 parity render ledger peak within 1.1x of plan");
        RAWLAB_REQUIRE(peakT2 * 10u < peakT0 * 3u,
            "T2 peak VRAM drops by >70% vs T0 (" + std::to_string(peakT2 >> 20) + " vs " +
            std::to_string(peakT0 >> 20) + " MiB)");
        const auto diff = compareRgb8(outT0, outT2);
        std::cout << "G4 parity T2 vs T0 full-chain: maxDn=" << diff.maxDn << " meanDn=" << diff.meanDn << std::endl;
        RAWLAB_REQUIRE(diff.maxDn <= 2 && diff.meanDn <= 0.35,
            "T2 vs T0 full-chain parity within viewport ROI tolerance (max<=2, mean<=0.35)");
    }

    // 统一基础色调场建场顺序（DisplayBuffer + 强校准 + BasicToneV3）：
    RenderParams calParams = baseParams();
    calParams.inputType = RenderInputType::DisplayBuffer;
    calParams.displayInput = true;
    calParams.intent = RenderIntent::Final;
    calParams.processingVersion = ProcessingVersion::C5V2;
    calParams.basicV3 = true;
    calParams.basicTone = {-0.65f, 0.65f};
    calParams.computeBasicToneFieldOnGpu = true;
    calParams.basicToneGpuAfterCalibration = true;
    calParams.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
    calParams.basicToneGpuScalarExposure = 1.0f;
    calParams.calibration.redHue = 45.0f;
    calParams.calibration.redSaturation = 65.0f;
    calParams.calibration.greenSaturation = -55.0f;
    calParams.calibration.blueHue = -45.0f;

    ImageData cpuCalRef = input;
    {
        RenderParams cpuRp = calParams;
        cpuRp.computeBasicToneFieldOnGpu = false;
        CpuStagePass pass{};
        pass.basicV3 = true;
        pass.basicTone = calParams.basicTone;
        pass.displayInput = true;
        pass.analysisWidth = w;
        pass.analysisHeight = h;
        pass.lookConfig.mode = GpuMode::Off;
        RAWLAB_REQUIRE(runCpuStageChain(cpuCalRef, cpuRp, pass) == RenderStatus::Ok,
            "CPU DisplayBuffer+Calibration+BasicToneV3 reference succeeded");
    }
    ImageData t0CalOut;
    {
        D3D11PhotoRenderer r0;
        const auto o0 = r0.renderWithOutcome(input, ColorSpace::sRGB, calParams, uint32_t(w), uint32_t(h), 3, t0CalOut);
        RAWLAB_REQUIRE(o0.succeeded() && r0.lastExecutionPlan().tier == GpuExecutionTier::Resident,
            "D3D11 T0 DisplayBuffer+Calibration+BasicToneV3 succeeded: " + o0.message);
        const auto d0 = compareRgb8(t0CalOut, cpuCalRef);
        std::cout << "G4 BasicTone order T0 vs CPU: maxDn=" << d0.maxDn << " meanDn=" << d0.meanDn << std::endl;
        RAWLAB_REQUIRE(d0.maxDn <= 2 && d0.meanDn <= 0.35,
            "D3D11 T0 DisplayBuffer+Calibration+BasicToneV3 matches CPU post-calibration field order");
    }
    {
        ScopedSimVramEnv simGuard(simBytes);
        D3D11PhotoRenderer reused;
        ImageData t2CalOut;
        const auto o2 = reused.renderWithOutcome(input, ColorSpace::sRGB, calParams, uint32_t(w), uint32_t(h), 4, t2CalOut);
        RAWLAB_REQUIRE(o2.succeeded() && reused.lastExecutionPlan().tier == GpuExecutionTier::Banded,
            "D3D11 Banded DisplayBuffer+Calibration+BasicToneV3 succeeded: " + o2.message);
        const auto d2Cpu = compareRgb8(t2CalOut, cpuCalRef);
        const auto d2T0 = compareRgb8(t2CalOut, t0CalOut);
        std::cout << "G4 BasicTone order Banded vs CPU: maxDn=" << d2Cpu.maxDn << " meanDn=" << d2Cpu.meanDn
                  << " | Banded vs T0: maxDn=" << d2T0.maxDn << " meanDn=" << d2T0.meanDn << std::endl;
        RAWLAB_REQUIRE(d2Cpu.maxDn <= 2 && d2Cpu.meanDn <= 0.35 && d2T0.maxDn <= 2 && d2T0.meanDn <= 0.35,
            "D3D11 Banded DisplayBuffer+Calibration+BasicToneV3 matches CPU and T0 post-calibration field order");

        // 复用同一 D3D11PhotoRenderer：T2 -> T2 切换 SpotHeal+LocalMasks+BasicToneV3（检查缓冲/缓存键一致性）。
        RenderParams healToneParams = baseParams();
        healToneParams.inputType = RenderInputType::Buffer;
        healToneParams.displayInput = false;
        healToneParams.intent = RenderIntent::Final;
        healToneParams.processingVersion = ProcessingVersion::C5V2;
        healToneParams.exposureEV = 0.85f;
        healToneParams.basicV3 = true;
        healToneParams.basicTone = {-0.60f, 0.60f};
        healToneParams.computeBasicToneFieldOnGpu = true;
        healToneParams.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
        healToneParams.basicToneGpuScalarExposure = 1.0f;
        applyHeavy(healToneParams);
        applyHeal(healToneParams);
        applyMask(healToneParams);

        ImageData reusedT2Out;
        const auto oReused = reused.renderWithOutcome(
            input, ColorSpace::sRGB, healToneParams, uint32_t(w), uint32_t(h), 5, reusedT2Out);
        RAWLAB_REQUIRE(oReused.succeeded() && reused.lastExecutionPlan().tier == GpuExecutionTier::Banded,
            "Reused D3D11 renderer T2->T2 SpotHeal+Mask+BasicToneV3 succeeded: " + oReused.message);

        D3D11PhotoRenderer freshT2;
        ImageData freshT2Out;
        const auto oFresh = freshT2.renderWithOutcome(
            input, ColorSpace::sRGB, healToneParams, uint32_t(w), uint32_t(h), 6, freshT2Out);
        RAWLAB_REQUIRE(oFresh.succeeded() && freshT2.lastExecutionPlan().tier == GpuExecutionTier::Banded,
            "Fresh D3D11 renderer T2 SpotHeal+Mask+BasicToneV3 succeeded: " + oFresh.message);

        const auto dReused = compareRgb8(reusedT2Out, freshT2Out);
        std::cout << "G4 reuse T2->T2 SpotHeal+Mask+BasicTone check: maxDn=" << dReused.maxDn
                  << " meanDn=" << dReused.meanDn << std::endl;
        RAWLAB_REQUIRE(dReused.maxDn <= 2 && dReused.meanDn <= 0.35,
            "Reused D3D11 renderer T2->T2 SpotHeal+Mask+BasicToneV3 matches fresh T2 renderer");
    }

    // 与 CPU 参考链对比（SpotHeal -> BasicToneV3Field -> LocalMasks，验证 T2 与 CPU 前段顺序一致）及取消清理。
    {
        RenderParams spotToneOnly = baseParams();
        spotToneOnly.inputType = RenderInputType::Buffer;
        spotToneOnly.displayInput = false;
        spotToneOnly.intent = RenderIntent::Final;
        spotToneOnly.processingVersion = ProcessingVersion::C5V2;
        spotToneOnly.exposureEV = 0.85f;
        spotToneOnly.basicV3 = true;
        spotToneOnly.basicTone = {-0.60f, 0.60f};
        spotToneOnly.computeBasicToneFieldOnGpu = true;
        spotToneOnly.basicToneGpuUnitWB = {1.0f, 1.0f, 1.0f};
        spotToneOnly.basicToneGpuScalarExposure = 1.0f;
        applyHeal(spotToneOnly);
        applyMask(spotToneOnly);

        ImageData cpuSpotRef = input;
        {
            RenderParams cpuRp = spotToneOnly;
            cpuRp.computeBasicToneFieldOnGpu = false;
            CpuStagePass pass{};
            pass.basicV3 = true;
            pass.basicTone = spotToneOnly.basicTone;
            pass.exposureWB = RGB(std::exp2(spotToneOnly.exposureEV),
                std::exp2(spotToneOnly.exposureEV), std::exp2(spotToneOnly.exposureEV));
            pass.displayInput = false;
            pass.analysisWidth = w;
            pass.analysisHeight = h;
            pass.lookConfig.mode = GpuMode::Off;
            RAWLAB_REQUIRE(runCpuStageChain(cpuSpotRef, cpuRp, pass) == RenderStatus::Ok,
                "CPU SpotHeal+BasicToneV3+LocalMasks reference succeeded");
        }
        ScopedSimVramEnv spotSimGuard(simBytes);
        D3D11PhotoRenderer spotT2;
        ImageData spotT2Out;
        const auto oSpotT2 = spotT2.renderWithOutcome(
            input, ColorSpace::sRGB, spotToneOnly, uint32_t(w), uint32_t(h), 7, spotT2Out);
        RAWLAB_REQUIRE(oSpotT2.succeeded() && spotT2.lastExecutionPlan().tier == GpuExecutionTier::Banded,
            "D3D11 T2 SpotHeal+BasicToneV3+LocalMasks vs CPU succeeded: " + oSpotT2.message);
        const auto dSpotCpu = compareRgb8(spotT2Out, cpuSpotRef);
        std::cout << "G4 SpotHeal+BasicToneV3+LocalMasks T2 vs CPU: maxDn=" << dSpotCpu.maxDn
                  << " meanDn=" << dSpotCpu.meanDn << std::endl;
        RAWLAB_REQUIRE(dSpotCpu.maxDn <= 2 && dSpotCpu.meanDn <= 0.35,
            "D3D11 T2 SpotHeal+BasicToneV3+LocalMasks matches CPU post-SpotHeal field order");

        // 预计算 BasicToneV3Field（computeBasicToneFieldOnGpu = false）在 T2 必须保留 p.basicV3[1]，
        // 避免误清零导致高光/阴影静默失效。
        {
            RenderParams preParams = baseParams();
            preParams.intent = RenderIntent::Final;
            preParams.processingVersion = ProcessingVersion::C5V2;
            preParams.basicV3 = true;
            preParams.basicTone = {-0.60f, 0.60f};
            preParams.computeBasicToneFieldOnGpu = false;
            preParams.basicToneField = std::make_shared<BasicToneV3Field>(buildBasicToneV3Field(input, w, h));
            applyMask(preParams);

            ImageData preCpu = input;
            {
                CpuStagePass pass{};
                pass.basicV3 = true;
                pass.basicTone = preParams.basicTone;
                pass.displayInput = true;
                pass.analysisWidth = w;
                pass.analysisHeight = h;
                pass.lookConfig.mode = GpuMode::Off;
                RAWLAB_REQUIRE(runCpuStageChain(preCpu, preParams, pass) == RenderStatus::Ok,
                    "CPU precomputed BasicToneV3+LocalMasks reference succeeded");
            }
            ImageData preT0Out;
            {
                ScopedSimVramEnv realGuard(0u);
                D3D11PhotoRenderer preT0;
                const auto oPreT0 = preT0.renderWithOutcome(
                    input, ColorSpace::sRGB, preParams, uint32_t(w), uint32_t(h), 9, preT0Out);
                RAWLAB_REQUIRE(oPreT0.succeeded() && preT0.lastExecutionPlan().tier == GpuExecutionTier::Resident,
                    "D3D11 T0 precomputed BasicToneV3+LocalMasks succeeded: " + oPreT0.message);
            }
            ImageData preT2Out;
            const auto oPreT2 = spotT2.renderWithOutcome(
                input, ColorSpace::sRGB, preParams, uint32_t(w), uint32_t(h), 10, preT2Out);
            RAWLAB_REQUIRE(oPreT2.succeeded() && spotT2.lastExecutionPlan().tier == GpuExecutionTier::Banded,
                "D3D11 T2 precomputed BasicToneV3+LocalMasks succeeded: " + oPreT2.message);
            const auto dPreT0 = compareRgb8(preT2Out, preT0Out);
            const auto dPreCpu = compareRgb8(preT2Out, preCpu);
            std::cout << "G4 precomputed BasicToneV3 T2 vs T0: maxDn=" << dPreT0.maxDn << " meanDn=" << dPreT0.meanDn
                      << " | vs CPU: maxDn=" << dPreCpu.maxDn << " meanDn=" << dPreCpu.meanDn << std::endl;
            RAWLAB_REQUIRE(dPreT0.maxDn <= 2 && dPreT0.meanDn <= 0.35 &&
                dPreCpu.maxDn <= 2 && dPreCpu.meanDn <= 0.35,
                "D3D11 T2 preserves precomputed BasicToneV3Field matching T0 and CPU");
        }

        // 中途取消清理：取消回调在第 8 次轮询触发，验证 BandGuard 释放全部带缓冲且输出未发布。
        spotT2.releaseSourceCache();
        spotT2.releaseWorkspace();
        const uint64_t liveBefore = spotT2.deviceMemoryLiveBytes();
        int cancelCalls = 0;
        ImageData untouched;
        bool cancelled = false;
        try {
            ProcessingCancellationScope scope({
                [](void* ctx) -> int32_t {
                    int* n = static_cast<int*>(ctx);
                    return (++(*n) >= 8) ? 1 : 0;
                },
                &cancelCalls
            });
            (void)spotT2.renderWithOutcome(
                input, ColorSpace::sRGB, spotToneOnly, uint32_t(w), uint32_t(h), 8, untouched);
        } catch (const ProcessingCancelled&) {
            cancelled = true;
        }
        const uint64_t liveAfter = spotT2.deviceMemoryLiveBytes();
        std::cout << "G4 mid-band cancel: cancelled=" << cancelled << " calls=" << cancelCalls
                  << " liveBefore=" << (liveBefore >> 20) << " MiB liveAfter=" << (liveAfter >> 20) << " MiB" << std::endl;
        RAWLAB_REQUIRE(cancelled && untouched.pixels.empty() && liveAfter <= liveBefore + (4u * kMiB),
            "mid-band cancel leaves output empty and releases all T2 band buffers");
    }
}

// 建设备之后才出现的同进程占用也要算进预算：A 先建好设备，B（另一台设备，账本各自独立）随后把
// 60 MP 重配方整幅常驻占去约 6 GiB；A 再查询/渲染非分带共享表面配方时必须如实扣减 B 的占用。
void laterUsageShrinksTheBudget() {
    D3D11PhotoRenderer a;
    ImageData out;
    const ImageData tiny = syntheticInput(64, 48);
    RAWLAB_REQUIRE(a.renderWithOutcome(tiny, ColorSpace::sRGB, baseParams(), 64, 48, 1, out).succeeded() &&
        a.isHardwareAdapter(), "renderer A starts on the hardware adapter");
    RenderParams heavyParams = baseParams();
    applyHeavy(heavyParams);
    const ImageData input = syntheticInput(9504, 6336);
    D3D11PhotoRenderer b;
    {
        // 不设模拟开关时 B 在 48 GB 卡上把 60 MP 重配方整幅常驻（~6 GiB）。
        ScopedSimVramEnv realGuard(0u);
        const auto held = b.renderWithOutcome(input, ColorSpace::sRGB, heavyParams, 9504, 6336, 1, out);
        RAWLAB_REQUIRE(held.succeeded() && b.lastRenderResident(),
            "renderer B holds a resident 60 MP heavy frame: " + held.message);
    }
    const auto outcome = a.renderWithOutcome(input, ColorSpace::sRGB, heavyParams, 9504, 6336, 2, out);
    const auto budget = a.memoryBudget();
    std::cout << "A after B: ok=" << outcome.succeeded() << " other=" << (budget.otherUsageBytes >> 20)
              << " MiB B ledger=" << (b.deviceMemoryLiveBytes() >> 20) << " MiB residentBudget="
              << (budget.residentBudgetBytes >> 20) << " MiB" << std::endl;
    RAWLAB_REQUIRE(outcome.succeeded(), "A still renders 60 MP heavy via T2 under shrunken budget");
    RAWLAB_REQUIRE(budget.otherUsageBytes >= b.deviceMemoryLiveBytes(), "A counts B's buffers as other usage");
    const auto surfacePlan = planGpuExecution(kHeavy.with(S::SurfaceOutput), kA7RM5, budget);
    RAWLAB_REQUIRE(surfacePlan.tier == GpuExecutionTier::Unsupported,
        "A rejects non-bandable 60 MP surface+heavy once B holds ~6 GiB of the 8 GiB budget");
}

// G5 硬件回归（--d3d11 0）：真实硬件适配器上的运行期设备 OOM 降级（T0 -> T1 -> T2 -> T3），
// 核对重试次数上限、像素一致性、回退故障 VramBudget 与设备恢复。
void testDeviceOomStepDownHardware() {
    struct ScopedOomTiers {
        explicit ScopedOomTiers(const char* v) { _putenv_s(kSimulatedDeviceOomTiersEnv, v); }
        ~ScopedOomTiers() { _putenv_s(kSimulatedDeviceOomTiersEnv, ""); }
    };
    constexpr int w = 1024;
    constexpr int h = 768;
    const ImageData input = syntheticInput(w, h);
    RenderParams params = baseParams();
    applyMask(params);
    D3D11PhotoRenderer renderer;
    ImageData outT0, outT1, outT2, outExhausted, outRecovered;

    RAWLAB_REQUIRE(renderer.renderWithOutcome(input, ColorSpace::sRGB, params, w, h, 1, outT0).succeeded(),
        "G5 hardware: clean T0 mask render succeeds");
    auto rep = renderer.lastExecutionReport();
    RAWLAB_REQUIRE(rep.planned && rep.tier == GpuExecutionTier::Resident &&
            rep.plannedTier == GpuExecutionTier::Resident && rep.retries == 0 &&
            rep.plannedPeakBytes > 0 && rep.budgetBytes > 0,
        "G5 hardware: clean T0 report");
    {
        ScopedOomTiers oom("0");
        RAWLAB_REQUIRE(renderer.renderWithOutcome(input, ColorSpace::sRGB, params, w, h, 2, outT1).succeeded(),
            "G5 hardware: T0 OOM steps down to T1");
        rep = renderer.lastExecutionReport();
        RAWLAB_REQUIRE(rep.planned && rep.tier == GpuExecutionTier::PartialResident &&
                rep.plannedTier == GpuExecutionTier::Resident && rep.retries == 1 && rep.bandRows > 0,
            "G5 hardware: T0 OOM report records T1 and 1 retry");
    }
    {
        ScopedOomTiers oom("01");
        RAWLAB_REQUIRE(renderer.renderWithOutcome(input, ColorSpace::sRGB, params, w, h, 3, outT2).succeeded(),
            "G5 hardware: T0+T1 OOM steps down to T2");
        rep = renderer.lastExecutionReport();
        RAWLAB_REQUIRE(rep.planned && rep.tier == GpuExecutionTier::Banded &&
                rep.plannedTier == GpuExecutionTier::Resident && rep.retries == 2 && rep.bandRows > 0,
            "G5 hardware: T0+T1 OOM report records T2 and 2 retries");
    }
    const auto d1 = compareRgb8(outT1, outT0);
    const auto d2 = compareRgb8(outT2, outT0);
    std::cout << "G5 hardware OOM parity: T1 vs T0 max=" << d1.maxDn << " mean=" << d1.meanDn
              << "; T2 vs T0 max=" << d2.maxDn << " mean=" << d2.meanDn << std::endl;
    RAWLAB_REQUIRE(d1.maxDn <= 2 && d1.meanDn <= 0.35, "G5 hardware: T1 step-down matches T0 within tolerance");
    RAWLAB_REQUIRE(d2.maxDn <= 2 && d2.meanDn <= 0.35, "G5 hardware: T2 step-down matches T0 within tolerance");
    {
        ScopedOomTiers oom("012");
        const auto fail = renderer.renderWithOutcome(input, ColorSpace::sRGB, params, w, h, 4, outExhausted);
        RAWLAB_REQUIRE(fail.failure == GpuFailureKind::Unsupported &&
                fail.fault == GpuBackendFault::VramBudget && !fail.message.empty(),
            "G5 hardware: OOM at T0/T1/T2 fails with Unsupported / VramBudget");
        rep = renderer.lastExecutionReport();
        RAWLAB_REQUIRE(rep.planned && rep.tier == GpuExecutionTier::Unsupported &&
                rep.plannedTier == GpuExecutionTier::Resident && rep.retries == 2 && rep.bandRows == 0,
            "G5 hardware: exhausted OOM report records T3 and 2 retries");
    }
    RAWLAB_REQUIRE(renderer.renderWithOutcome(input, ColorSpace::sRGB, params, w, h, 5, outRecovered).succeeded(),
        "G5 hardware: healthy device recovers to T0 after OOM exhaustion");
    rep = renderer.lastExecutionReport();
    RAWLAB_REQUIRE(rep.tier == GpuExecutionTier::Resident && rep.retries == 0,
        "G5 hardware: recovered render reports T0 with 0 retries");
}

int testD3d11(uint64_t cap) {
    RAWLAB_REQUIRE(parseSimulatedVramBytes(std::getenv(kSimulatedVramEnv)) == cap,
        "ctest must set the switch to the value passed on the command line");
    if (probeHardwareAdapter() == 77) return 77;
    const HwRecipe recipes[] = {
        {"photo", nullptr}, {"heavy", applyHeavy}, {"mask", applyMask}, {"heal", applyHeal}};
    for (const auto& recipe : recipes) renderAndAccount(recipe, 6000, 4000, GpuExecutionTier::Resident);
    std::cout << "PASS ledger peak within 1.1x of the T0 plan at 6000x4000" << std::endl;
    if (cap == 0u) {
        testT2ParityPeakAndUnifiedBasicToneOrder();
        std::cout << "PASS T2 vs T0 parity (<=2 DN, mean<=0.35), peak VRAM reduction, cancel cleanup, and unified BasicTone order"
                  << std::endl;
        testDeviceOomStepDownHardware();
        std::cout << "PASS G5 hardware device-OOM step-down (T0->T1->T2->T3, max 2 retries, VramBudget, pixel parity)"
                  << std::endl;
    }
    if (cap == 8 * kGiB) {
        // G4：模拟 8 GiB 下 60 MP / 100 MP / 151 MP 的蒙版与污点修复全部走 T2 分带且 <= 1 GiB。
        auto applyMaskHeavy = [](RenderParams& p) { applyHeavy(p); applyMask(p); };
        auto applyHealHeavy = [](RenderParams& p) { applyHeavy(p); applyHeal(p); };
        renderAndAccount(HwRecipe{"mask", applyMask}, 9504, 6336, GpuExecutionTier::Banded);
        renderAndAccount(HwRecipe{"heal", applyHeal}, 9504, 6336, GpuExecutionTier::Banded);
        renderAndAccount(HwRecipe{"mask+heavy", applyMaskHeavy}, 9504, 6336, GpuExecutionTier::Banded);
        renderAndAccount(HwRecipe{"mask", applyMask}, 11552, 8672, GpuExecutionTier::Banded);
        renderAndAccount(HwRecipe{"mask+heavy", applyMaskHeavy}, 11552, 8672, GpuExecutionTier::Banded);
        renderAndAccount(HwRecipe{"heal", applyHeal}, 11552, 8672, GpuExecutionTier::Banded);
        renderAndAccount(HwRecipe{"heal+heavy", applyHealHeavy}, 11552, 8672, GpuExecutionTier::Banded);
        renderAndAccount(HwRecipe{"mask", applyMask}, 14204, 10652, GpuExecutionTier::Banded);
        renderAndAccount(HwRecipe{"heavy", applyHeavy}, 9504, 6336, GpuExecutionTier::Banded);
        std::cout << "PASS 60/100/151 MP mask & heal run in T2 <= 1 GiB under the 8 GiB switch" << std::endl;
        laterUsageShrinksTheBudget();
        std::cout << "PASS usage that appears after device creation shrinks the resident budget" << std::endl;
    }
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc >= 2 && std::string(argv[1]) == "--d3d11") {
#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
            return testD3d11(argc >= 3 ? std::stoull(argv[2]) : 0u);
#else
            std::cout << "SKIP --d3d11 needs a Windows D3D11 build" << std::endl;
            return 77;
#endif
        }
        budgetAdapter();
        tierTable();
        groupBytes();
        registryComplete();
        photoStages();
        queryMatchesRender();
        roiBandHelpers();
        ledger();
        stepDownPlanner();
        stepDownDriver();
        executionReport();
        return rawlab::test::exitCode();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
