#include "test_harness.h"
#include "core/edit_recipe_params.h"
#include "core/gpu_execution_plan.h"
#include "core/photo_gpu_stages.h"
#include "core/photo_pipeline_stages.h"
#include "core/pipeline_state.h"
#include "core/render_params.h"
#include "gpu/gpu_memory_budget.h"
#include "gpu/stage_footprint.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>

#if defined(_WIN32) && defined(SONY2FUJI_ENABLE_D3D11)
#include "gpu/d3d11_allocator.h"
#include "gpu/d3d11_photo.h"
#include "gpu/simulated_vram.h"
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
        // 模拟 8 GiB：G2 的目标——A7RM5 的蒙版和污点修复（不能分带）按总量放得下，改为整幅常驻。
        {"A7RM5 mask, 8 GiB", kMask, kA7RM5, &kSim8, GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"A7RM5 heal, 8 GiB", kHeal, kA7RM5, &kSim8, GpuExecutionTier::Resident, GpuPlanLimit::None},
        // 能分带的配方保持改动前的选择：单个 RGB 缓冲 722 MB > 512 MiB，仍走分带（总量虽然放得下）。
        {"A7RM5 heavy photo, 8 GiB", kHeavy, kA7RM5, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"A7RM5 photo, 8 GiB", kPhoto, kA7RM5, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        // G9M2 的蒙版 72 B/px x 100 MP = 6.73 GiB 超过 6.4 GiB，G3 降为 T1（前段不含整幅 source，
        // 仅 60 B/px = 5.63 GiB <= 6.4 GiB，后段分带）。
        {"G9M2 mask, 8 GiB", kMask, kG9M2, &kSim8, GpuExecutionTier::PartialResident, GpuPlanLimit::ResidentTotal},
        // G9M2 的蒙版 + 重配方：T0 需约 13.2 GiB，G3 在 T1 下仍只需前段 5.63 GiB <= 6.4 GiB。
        {"G9M2 mask + heavy, 8 GiB", kMask.with(kHeavy), kG9M2, &kSim8, GpuExecutionTier::PartialResident,
            GpuPlanLimit::ResidentTotal},
        // G9M2 的蒙版在真实空闲 8 GB 卡（DXGI 7.5 GiB -> 常驻预算 6.0 GiB）同样由 T1 承接。
        {"G9M2 mask, idle 8 GB card", kMask, kG9M2, &kIdle8, GpuExecutionTier::PartialResident,
            GpuPlanLimit::ResidentTotal},
        // A7RM5 蒙版 + 重配方：T0 约 8.0 GiB > 6.4 GiB，G3 降为 T1（约 3.40 GiB <= 6.4 GiB）。
        {"A7RM5 mask + heavy, 8 GiB", kMask.with(kHeavy), kA7RM5, &kSim8, GpuExecutionTier::PartialResident,
            GpuPlanLimit::ResidentTotal},
        // G9M2 的污点修复只要 36 B/px = 3.4 GiB，按总量判断放得下；叠加重配方后 T0 约 9.9 GiB 超限，降为 T1（2.27 GiB）。
        {"G9M2 heal, 8 GiB", kHeal, kG9M2, &kSim8, GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"G9M2 heal + heavy, 8 GiB", kHeal.with(kHeavy), kG9M2, &kSim8, GpuExecutionTier::PartialResident,
            GpuPlanLimit::ResidentTotal},
        // IQ4（151 MP）：污点修复 + 重配方在 T1 仅需 24 B/px = 3.41 GiB <= 6.4 GiB；空间蒙版 T1 需 8.49 GiB，仍等 G4。
        {"IQ4 heal + heavy, 8 GiB", kHeal.with(kHeavy), kIQ4, &kSim8, GpuExecutionTier::PartialResident,
            GpuPlanLimit::ResidentTotal},
        {"IQ4 mask, 8 GiB", kMask, kIQ4, &kSim8, GpuExecutionTier::Unsupported, GpuPlanLimit::ResidentTotal},
        {"G9M2 heavy photo, 8 GiB", kHeavy, kG9M2, &kSim8, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"K-1 heavy photo, 8 GiB", kHeavy, kK1, &kSim8, GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"K-1 mask, 8 GiB", kMask, kK1, &kSim8, GpuExecutionTier::Resident, GpuPlanLimit::None},
        // 48 GB 卡不设开关：能分带的大图仍按旧规则（单缓冲 <= 1 GiB），100 MP 以上照旧分带。
        {"A7RM5 heavy photo, 48 GB", kHeavy, kA7RM5, &kReal48, GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"G9M2 heavy photo, 48 GB", kHeavy, kG9M2, &kReal48, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        {"IQ4 heavy photo, 48 GB", kHeavy, kIQ4, &kReal48, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        // 不能分带的蒙版按总量判断：6.7 GiB 在 37 GiB 内，单个 RGB 缓冲 1.2 GB 在 2 GiB 资源上限内。
        {"G9M2 mask, 48 GB", kMask, kG9M2, &kReal48, GpuExecutionTier::Resident, GpuPlanLimit::None},
        // 旧规则下本来就常驻的仍常驻（不比改动前更严）：DXGI 只给 2 GiB 时 K-1 蒙版总量 2.5 GiB 超出，
        // 但每个缓冲 416 MiB <= 512 MiB。
        {"K-1 mask, 8 GB card with 2 GiB DXGI budget", kMask, kK1, &kBusy8, GpuExecutionTier::Resident,
            GpuPlanLimit::None},
        // 卡已被同进程其他设备占去一部分：A7RM5 蒙版 4.05 GiB 在空闲 8 GB 卡上（上限 6 GiB）走 T0，
        // 占去 2.5 GiB 后（上限 4 GiB）T0 超出但 T1（3.40 GiB）放得下；占去 4 GiB 后（上限 3.2 GiB）T1 也超出。
        // 账本上自己上一次留下的 4.1 GiB 缓冲不挡下一次渲染。
        {"A7RM5 mask, idle 8 GB card", kMask, kA7RM5, &kIdle8, GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"A7RM5 mask, 8 GB card partly used", kMask, kA7RM5, &kUsed8, GpuExecutionTier::PartialResident,
            GpuPlanLimit::ResidentTotal},
        {"A7RM5 mask, 8 GB card holding its own buffers", kMask, kA7RM5, &kOwnLive8, GpuExecutionTier::Resident,
            GpuPlanLimit::None},
        {"A7RM5 mask, 8 GiB switch partly used", kMask, kA7RM5, &kSim8Used, GpuExecutionTier::Unsupported,
            GpuPlanLimit::ResidentTotal},
        {"A7RM5 heal, 8 GiB switch partly used", kHeal, kA7RM5, &kSim8Used, GpuExecutionTier::Resident,
            GpuPlanLimit::None},
        // 4 GB 卡：A7RM5 蒙版 T1 3.40 GiB 仍超过 2.8 GiB；污点修复 + 重配方 T0 6.0 GiB 超限，降为 T1（1.38 GiB）。
        {"A7RM5 mask, 4 GB", kMask, kA7RM5, &kCard4, GpuExecutionTier::Unsupported, GpuPlanLimit::ResidentTotal},
        {"A7RM5 heal + heavy, 4 GB", kHeal.with(kHeavy), kA7RM5, &kCard4, GpuExecutionTier::PartialResident,
            GpuPlanLimit::ResidentTotal},
        {"A7RM5 photo, 4 GB", kPhoto, kA7RM5, &kCard4, GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
        // 共享纹理输出绝不进 T1：8000x6000 + 重配方超过 8 GiB 预算时保持 Unsupported。
        {"8000x6000 surface + heavy, 4 GB", kHeavy.with(S::SurfaceOutput), GpuPlanSize::uniform(8000, 6000), &kCard4,
            GpuExecutionTier::Unsupported, GpuPlanLimit::ResidentTotal},
        // 核显：单资源 128 MiB，12 MP 的 RGB 缓冲 144 MB 放不下；能分带的照片按旧规则（16 MiB）分带。
        {"12 MP photo, iGPU", kPhoto, GpuPlanSize::uniform(4000, 3000), &kIgpu, GpuExecutionTier::Banded,
            GpuPlanLimit::LegacyBuffer},
        {"12 MP heal, iGPU", kHeal, GpuPlanSize::uniform(4000, 3000), &kIgpu, GpuExecutionTier::Unsupported,
            GpuPlanLimit::BufferSize},
        {"6 MP heal, iGPU", kHeal, GpuPlanSize::uniform(3000, 2000), &kIgpu, GpuExecutionTier::Resident,
            GpuPlanLimit::None},
        // 默认预算（设备未建 / WARP 测试构建）保持“单缓冲超过 16 MiB 就分带”。
        {"1024x768 heal, default", kHeal, GpuPlanSize::uniform(1024, 768), &kDefault, GpuExecutionTier::Resident,
            GpuPlanLimit::None},
        {"16384^2 heal, default", kHeal, GpuPlanSize::uniform(16384, 16384), &kDefault,
            GpuExecutionTier::Unsupported, GpuPlanLimit::ResidentTotal},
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
        // 预算未知：只按旧规则放行。6 MP 污点修复每个缓冲 72 MB，在 128 MiB 资源下限内，但总量规则不放行。
        {"1024x768 heal, unknown budget", kHeal, GpuPlanSize::uniform(1024, 768), &kUnknown,
            GpuExecutionTier::Resident, GpuPlanLimit::None},
        {"6 MP heal, unknown budget", kHeal, GpuPlanSize::uniform(3000, 2000), &kUnknown,
            GpuExecutionTier::Unsupported, GpuPlanLimit::ResidentTotal},
        {"6 MP photo, unknown budget", kPhoto, GpuPlanSize::uniform(3000, 2000), &kUnknown,
            GpuExecutionTier::Banded, GpuPlanLimit::LegacyBuffer},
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

    // G3 T1 部分常驻数值与主机中转门控核对。
    const auto t1A7 = planGpuExecution(kMask.with(kHeavy), kA7RM5, kSim8);
    RAWLAB_CHECK(t1A7.tier == GpuExecutionTier::PartialResident &&
        t1A7.plannedPeakBytes == t1A7.partialResidentDeviceBytes &&
        t1A7.partialResidentDeviceBytes < 3600 * kMiB &&
        t1A7.partialResidentDeviceBytes * 2u < t1A7.residentDeviceBytes,
        "A7RM5 mask + heavy T1 halves peak VRAM vs T0: " + gib(t1A7.partialResidentDeviceBytes) + " vs " +
        gib(t1A7.residentDeviceBytes));
    RAWLAB_CHECK(t1A7.partialHostTransferBytes == uint64_t(9504) * 6336 * 12,
        "T1 host transfer equals one work-resolution RGB float frame");

    const auto t1G9 = planGpuExecution(kMask, kG9M2, kSim8);
    RAWLAB_CHECK(t1G9.tier == GpuExecutionTier::PartialResident &&
        t1G9.partialResidentDeviceBytes > 5600 * kMiB && t1G9.partialResidentDeviceBytes < 5900 * kMiB,
        "G9M2 100 MP mask fits 8 GiB in T1 at ~5.63 GiB: " + gib(t1G9.partialResidentDeviceBytes));
    GpuMemoryBudget tightHost = kSim8;
    tightHost.hostStagingBudgetBytes = 512 * kMiB;
    const auto hostRejected = planGpuExecution(kMask, kG9M2, tightHost);
    RAWLAB_CHECK(hostRejected.tier == GpuExecutionTier::Unsupported && hostRejected.limit == GpuPlanLimit::HostStaging,
        "T1 rejects when partial host transfer exceeds hostStagingBudgetBytes");

    // 预算为 0 表示未知：任何一条常驻规则都不放行，能分带的分带，不能分带的不支持。
    const GpuMemoryBudget unknown{};
    RAWLAB_CHECK(planGpuExecution(kMask, kK1, unknown).tier == GpuExecutionTier::Unsupported,
        "an unknown budget admits no pre-look recipe");
    RAWLAB_CHECK(planGpuExecution(kPhoto, kK1, unknown).tier == GpuExecutionTier::Banded,
        "an unknown budget keeps bandable recipes banded");
    RAWLAB_CHECK(planGpuExecution(GpuStageSet{}, kK1, kSim8).residentDeviceBytes ==
        planGpuExecution(kPhoto, kK1, kSim8).residentDeviceBytes, "the core stage is always planned");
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

    // 不能分带的阶段与 D3D11 原有的拒绝条件一致；共享纹理输出不支持 T1，污点修复与局部蒙版支持 T1。
    RAWLAB_CHECK(!gpuStageFootprint(S::SpotHeal).bandable && !gpuStageFootprint(S::LocalMasks).bandable &&
        !gpuStageFootprint(S::SurfaceOutput).bandable, "pre-look stages and GPU surfaces cannot run T2 banded yet");
    RAWLAB_CHECK(gpuStageFootprint(S::SpotHeal).partialResidentSupported &&
        gpuStageFootprint(S::LocalMasks).partialResidentSupported &&
        gpuStageFootprint(S::LocalMaskSpatial).partialResidentSupported &&
        !gpuStageFootprint(S::SurfaceOutput).partialResidentSupported,
        "pre-look stages support T1 partial residency while GPU surfaces stay T0-only");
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
    RAWLAB_CHECK(renderPlan.tier == GpuExecutionTier::PartialResident &&
        renderPlan.limit == GpuPlanLimit::ResidentTotal &&
        renderPlan.residentDeviceBytes > 7900 * kMiB &&
        renderPlan.partialResidentDeviceBytes < 3600 * kMiB,
        "60 MP mask + heavy steps down from T0 " + gib(renderPlan.residentDeviceBytes) + " to T1 " +
        gib(renderPlan.partialResidentDeviceBytes));
    RAWLAB_CHECK(queryPlan.tier == renderPlan.tier &&
        queryPlan.partialResidentDeviceBytes == renderPlan.partialResidentDeviceBytes,
        "query plan " + gib(queryPlan.partialResidentDeviceBytes) + " equals the render plan");

    const auto iq4RenderPlan = planGpuExecution(renderStages, kIQ4, kSim8);
    const auto iq4QueryPlan = planGpuExecution(sessionStages, kIQ4, kSim8);
    RAWLAB_CHECK(iq4RenderPlan.tier == GpuExecutionTier::Unsupported &&
        iq4RenderPlan.limit == GpuPlanLimit::ResidentTotal &&
        iq4QueryPlan.tier == iq4RenderPlan.tier,
        "151 MP spatial mask + heavy stays Unsupported in both render and query plans");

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
        maskWaveletQueryPlan.residentDeviceBytes == maskWaveletPlan.residentDeviceBytes &&
        maskWaveletQueryPlan.partialResidentDeviceBytes == maskWaveletPlan.partialResidentDeviceBytes,
        "wavelet adds the 64 MiB filter pool in both query and render plans");

    GpuMemoryBudget tightForWavelet = kSim8;
    tightForWavelet.residentBudgetBytes = maskBasePlan.residentDeviceBytes + 32 * kMiB;
    const auto baseTight = planGpuExecution(photoGpuStages(maskOnly, false), kA7RM5, tightForWavelet);
    const auto waveletTight = planGpuExecution(waveletRenderStages, kA7RM5, tightForWavelet);
    RAWLAB_CHECK(baseTight.tier == GpuExecutionTier::Resident &&
        waveletTight.tier == GpuExecutionTier::PartialResident,
        "wavelet filter pool shifts T0 admission to T1 when the extra 64 MiB crosses the resident budget");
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
        // 分带峰值未经核对（G4），这里只确认走的是分带。
        RAWLAB_REQUIRE(!renderer.lastRenderResident() && plan.tier == GpuExecutionTier::Banded,
            std::string(recipe.name) + " keeps the banded path");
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

// G3 硬件回归（--d3d11 0）：
// 1. T1 与 T0 逐像素一致（max <= 2 DN, mean <= 0.35）且峰值显存显著下降；
// 2. SpotHeal + BasicToneV3 在 T0/T1/CPU 均于污点修复之后建基础色调场；
// 3. DisplayBuffer + Calibration + BasicToneV3 在分带（T2）、T0 与 CPU 均于校准之后建场（统一顺序）。
void testT1ParityPeakAndUnifiedBasicToneOrder() {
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
        std::cout << "G3 parity T0 " << w << "x" << h << ": planned=" << (r0.lastExecutionPlan().plannedPeakBytes >> 20)
                  << " MiB ledgerPeak=" << (peakT0 >> 20) << " MiB other=" << (otherUsage >> 20) << " MiB" << std::endl;
    }

    // 选择落在 T1（~1.42 GiB）与 T0（~3.67 GiB）正中的模拟显存，保证 legacy < 275 MiB 且 budget 约 2.2 GiB。
    const uint64_t simBytes = std::clamp<uint64_t>(2800u * kMiB + otherUsage, 2800u * kMiB, 4200u * kMiB);
    {
        ScopedSimVramEnv simGuard(simBytes);
        D3D11PhotoRenderer r1;
        ImageData outT1;
        const auto o1 = r1.renderWithOutcome(input, ColorSpace::sRGB, fullParams, uint32_t(w), uint32_t(h), 2, outT1);
        const auto plan1 = r1.lastExecutionPlan();
        const uint64_t peakT1 = r1.deviceMemoryPeakBytes();
        std::cout << "G3 parity T1 " << w << "x" << h << " (sim=" << (simBytes >> 20) << " MiB): ok=" << o1.succeeded()
                  << " tier=" << gpuExecutionTierName(plan1.tier) << " planned=" << (plan1.plannedPeakBytes >> 20)
                  << " MiB ledgerPeak=" << (peakT1 >> 20) << " MiB message=" << o1.message << std::endl;
        RAWLAB_REQUIRE(o1.succeeded() && !r1.lastRenderResident() && plan1.tier == GpuExecutionTier::PartialResident,
            "T1 partial residency render succeeded under simulated budget: " + o1.message);
        RAWLAB_REQUIRE(peakT1 * 10u <= plan1.plannedPeakBytes * 11u,
            "T1 parity render ledger peak within 1.1x of plan");
        RAWLAB_REQUIRE(peakT1 * 10u < peakT0 * 6u,
            "T1 peak VRAM drops by >40% vs T0 (" + std::to_string(peakT1 >> 20) + " vs " +
            std::to_string(peakT0 >> 20) + " MiB)");
        const auto diff = compareRgb8(outT0, outT1);
        std::cout << "G3 parity T1 vs T0 full-chain: maxDn=" << diff.maxDn << " meanDn=" << diff.meanDn << std::endl;
        RAWLAB_REQUIRE(diff.maxDn <= 2 && diff.meanDn <= 0.35,
            "T1 vs T0 full-chain parity within viewport ROI tolerance (max<=2, mean<=0.35)");
    }

    // 统一基础色调场建场顺序（DisplayBuffer + 强校准 + BasicToneV3）：
    // D3D11 分带（T2）、D3D11 常驻（T0）与 CPU 参考链均应在校准之后建场，三者一致 <= 2 DN, mean <= 0.35。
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
        std::cout << "G3 BasicTone order T0 vs CPU: maxDn=" << d0.maxDn << " meanDn=" << d0.meanDn << std::endl;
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
        std::cout << "G3 BasicTone order Banded vs CPU: maxDn=" << d2Cpu.maxDn << " meanDn=" << d2Cpu.meanDn
                  << " | Banded vs T0: maxDn=" << d2T0.maxDn << " meanDn=" << d2T0.meanDn << std::endl;
        RAWLAB_REQUIRE(d2Cpu.maxDn <= 2 && d2Cpu.meanDn <= 0.35 && d2T0.maxDn <= 2 && d2T0.meanDn <= 0.35,
            "D3D11 Banded DisplayBuffer+Calibration+BasicToneV3 matches CPU and T0 post-calibration field order");

        // 复用同一 D3D11PhotoRenderer：上一帧 T2 CPU 建场以 writable=false 分配 basicField（无 UAV），
        // 下一帧切换到 T1 GPU 建场（SpotHeal + BasicToneV3 + 不同曝光）必须重建可写 UAV 缓冲而非沿用旧场，
        // 且输出同时匹配全新 T1 渲染器与 CPU 参考链（验证 SpotHeal 之后建场 + allocateTyped UAV 回归）。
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

        ImageData reusedT1Out;
        const auto oReused = reused.renderWithOutcome(
            input, ColorSpace::sRGB, healToneParams, uint32_t(w), uint32_t(h), 5, reusedT1Out);
        RAWLAB_REQUIRE(oReused.succeeded() && reused.lastExecutionPlan().tier == GpuExecutionTier::PartialResident,
            "Reused D3D11 renderer T2->T1 SpotHeal+BasicToneV3 succeeded: " + oReused.message);

        D3D11PhotoRenderer freshT1;
        ImageData freshT1Out;
        const auto oFresh = freshT1.renderWithOutcome(
            input, ColorSpace::sRGB, healToneParams, uint32_t(w), uint32_t(h), 6, freshT1Out);
        RAWLAB_REQUIRE(oFresh.succeeded() && freshT1.lastExecutionPlan().tier == GpuExecutionTier::PartialResident,
            "Fresh D3D11 renderer T1 SpotHeal+BasicToneV3 succeeded: " + oFresh.message);

        const auto dReused = compareRgb8(reusedT1Out, freshT1Out);
        std::cout << "G3 reuse T2->T1 BasicTone UAV check: maxDn=" << dReused.maxDn
                  << " meanDn=" << dReused.meanDn << std::endl;
        RAWLAB_REQUIRE(dReused.maxDn <= 2 && dReused.meanDn <= 0.35,
            "Reused D3D11 renderer T2->T1 BasicToneV3 matches fresh T1 renderer (allocateTyped UAV check)");
    }

    // 同样与 CPU 参考链对比（SpotHeal -> BasicToneV3Field -> LocalMasks，验证 T1 与 CPU 前段顺序一致）。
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
        // T0 需 ~1682 MiB，T1 需 ~1439 MiB；sim=1950 MiB -> residentBudget~1560 MiB、maxBuffer=487 MiB > 275 MiB。
        const uint64_t spotSimBytes = std::clamp<uint64_t>(1950u * kMiB + otherUsage, 1950u * kMiB, 2350u * kMiB);
        ScopedSimVramEnv spotSimGuard(spotSimBytes);
        D3D11PhotoRenderer spotT1;
        ImageData spotT1Out;
        const auto oSpotT1 = spotT1.renderWithOutcome(
            input, ColorSpace::sRGB, spotToneOnly, uint32_t(w), uint32_t(h), 7, spotT1Out);
        RAWLAB_REQUIRE(oSpotT1.succeeded() && spotT1.lastExecutionPlan().tier == GpuExecutionTier::PartialResident,
            "D3D11 T1 SpotHeal+BasicToneV3+LocalMasks vs CPU succeeded: " + oSpotT1.message);
        const auto dSpotCpu = compareRgb8(spotT1Out, cpuSpotRef);
        std::cout << "G3 SpotHeal+BasicToneV3+LocalMasks T1 vs CPU: maxDn=" << dSpotCpu.maxDn
                  << " meanDn=" << dSpotCpu.meanDn << std::endl;
        RAWLAB_REQUIRE(dSpotCpu.maxDn <= 2 && dSpotCpu.meanDn <= 0.35,
            "D3D11 T1 SpotHeal+BasicToneV3+LocalMasks matches CPU post-SpotHeal field order");
    }
}

// 建设备之后才出现的同进程占用也要算进预算：A 先建好设备，B（另一台设备，账本各自独立）随后把
// 60 MP 蒙版整幅常驻占去约 4 GiB；A 再渲染同一张图必须拒绝（原因 14），不能按建设备时的额度放行。
void laterUsageShrinksTheBudget() {
    D3D11PhotoRenderer a;
    ImageData out;
    const ImageData small = syntheticInput(64, 48);
    RAWLAB_REQUIRE(a.renderWithOutcome(small, ColorSpace::sRGB, baseParams(), 64, 48, 1, out).succeeded() &&
        a.isHardwareAdapter(), "renderer A starts on the hardware adapter");
    RenderParams params = baseParams();
    applyMask(params);
    const ImageData input = syntheticInput(9504, 6336);
    D3D11PhotoRenderer b;
    const auto held = b.renderWithOutcome(input, ColorSpace::sRGB, params, 9504, 6336, 1, out);
    RAWLAB_REQUIRE(held.succeeded() && b.lastRenderResident(),
        "renderer B holds a resident 60 MP mask: " + held.message);
    const auto outcome = a.renderWithOutcome(input, ColorSpace::sRGB, params, 9504, 6336, 2, out);
    const auto budget = a.memoryBudget();
    const auto plan = a.lastExecutionPlan();
    std::cout << "A after B: ok=" << outcome.succeeded() << " plan=" << gpuExecutionTierName(plan.tier)
              << " planned=" << (plan.residentDeviceBytes >> 20) << " MiB other=" << (budget.otherUsageBytes >> 20)
              << " MiB B ledger=" << (b.deviceMemoryLiveBytes() >> 20) << " MiB residentBudget="
              << (budget.residentBudgetBytes >> 20) << " MiB message=" << outcome.message << std::endl;
    RAWLAB_REQUIRE(budget.otherUsageBytes >= b.deviceMemoryLiveBytes(), "A counts B's buffers as other usage");
    RAWLAB_REQUIRE(!outcome.succeeded() && plan.tier == GpuExecutionTier::Unsupported,
        "A rejects the 60 MP mask once B holds its buffers");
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
        testT1ParityPeakAndUnifiedBasicToneOrder();
        std::cout << "PASS T1 vs T0 parity (<=2 DN, mean<=0.35), peak VRAM reduction, and unified BasicTone order"
                  << std::endl;
    }
    if (cap == 8 * kGiB) {
        // G2：模拟 8 GiB 下 A7RM5 尺寸（60 MP）的蒙版（含空间操作）和污点修复按总量放得下，改为整幅常驻；
        // 旧的“每个缓冲 <= 显存 / 16 = 512 MiB”规则会以回退原因 14 拒绝。
        for (const auto& recipe : {HwRecipe{"mask", applyMask}, HwRecipe{"heal", applyHeal}}) {
            renderAndAccount(recipe, 9504, 6336, GpuExecutionTier::Resident);
        }
        std::cout << "PASS 60 MP mask and heal stay resident under the 8 GiB switch" << std::endl;
        // G3：60 MP 蒙版 + 重配方、100 MP 蒙版、100 MP 污点修复 + 重配方在 8 GiB 模拟预算下走 T1 部分常驻。
        auto applyMaskHeavy = [](RenderParams& p) { applyHeavy(p); applyMask(p); };
        auto applyHealHeavy = [](RenderParams& p) { applyHeavy(p); applyHeal(p); };
        renderAndAccount(HwRecipe{"mask+heavy", applyMaskHeavy}, 9504, 6336, GpuExecutionTier::PartialResident);
        renderAndAccount(HwRecipe{"mask", applyMask}, 11552, 8672, GpuExecutionTier::PartialResident);
        renderAndAccount(HwRecipe{"heal+heavy", applyHealHeavy}, 11552, 8672, GpuExecutionTier::PartialResident);
        std::cout << "PASS 60 MP mask+heavy, 100 MP mask, and 100 MP heal+heavy run in T1 under the 8 GiB switch"
                  << std::endl;
        // 能分带的重配方保持改动前的分带选择。
        renderAndAccount(HwRecipe{"heavy", applyHeavy}, 9504, 6336, GpuExecutionTier::Banded);
        std::cout << "PASS 60 MP heavy photo keeps the banded path under the 8 GiB switch" << std::endl;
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
        ledger();
        return rawlab::test::exitCode();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
