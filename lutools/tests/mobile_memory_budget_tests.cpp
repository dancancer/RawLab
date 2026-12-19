#include "test_harness.h"
#include "domain/gpu_plan/gpu_execution_plan.h"
#include "domain/gpu_plan/photo_gpu_stages.h"
#include "domain/recipe/render_params.h"
#include "platform/sdr_memory_admission.h"
#include "base/gpu_memory_budget.h"
#include "domain/gpu_plan/stage_footprint.h"
#include "codecs/hdr/hdr_image.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && TARGET_OS_IPHONE && defined(SONY2FUJI_ENABLE_METAL) // gpu-portability: metal-only iOS os_proc_available_memory Metal exhaustion test
#include "backends/gpu/common/photo_gpu.h"
#endif

#if defined(__ANDROID__) && defined(SONY2FUJI_ENABLE_GLES)
#include "backends/gpu/gles/gles_photo.h"
#endif

#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>

using namespace sony2fuji;

namespace {

constexpr uint64_t kKiB = uint64_t(1) << 10;
constexpr uint64_t kMiB = uint64_t(1) << 20;
constexpr uint64_t kGiB = uint64_t(1) << 30;

struct AndroidHintCleanupGuard {
    ~AndroidHintCleanupGuard() { clearAndroidMemoryHint(); }
};

void testIosAvailableMemoryAndOverride() {
    // Direct os_proc_available_memory() positive values pass through on both real device and simulator.
    RAWLAB_CHECK(iosAvailableMemoryBytes(768 * kMiB, 6 * kGiB, false) == 768 * kMiB,
        "real iOS must use os_proc_available_memory() directly when > 0");
    RAWLAB_CHECK(iosAvailableMemoryBytes(512 * kMiB, 16 * kGiB, true) == 512 * kMiB,
        "iOS simulator must use os_proc_available_memory() directly when > 0");

    // os_proc_available_memory() == 0: real device stays 0 (jetsam), simulator falls back to min(phys/4, 2 GiB).
    RAWLAB_CHECK(iosAvailableMemoryBytes(0, 8 * kGiB, false) == 0,
        "real iOS with os_proc_available_memory()==0 must return 0 rather than desktop RAM ratios");
    RAWLAB_CHECK(iosAvailableMemoryBytes(0, 4 * kGiB, true) == 1 * kGiB,
        "iOS simulator fallback uses phys/4 when <= 2 GiB");
    RAWLAB_CHECK(iosAvailableMemoryBytes(0, 32 * kGiB, true) == 2 * kGiB,
        "iOS simulator fallback caps at 2 GiB");
    RAWLAB_CHECK(iosAvailableMemoryBytes(0, 0, true) == 0,
        "iOS simulator fallback with 0 physicalMemory returns 0");

    // Nested deterministic RAII override seam.
    {
        IosAvailableMemoryOverrideScope outer(256 * kMiB);
        RAWLAB_CHECK(iosProcessAvailableMemoryBytes() == 256 * kMiB,
            "outer IosAvailableMemoryOverrideScope must override process available memory");
        {
            IosAvailableMemoryOverrideScope inner(0);
            RAWLAB_CHECK(iosProcessAvailableMemoryBytes() == 0,
                "inner IosAvailableMemoryOverrideScope must support injecting 0");
        }
        RAWLAB_CHECK(iosProcessAvailableMemoryBytes() == 256 * kMiB,
            "outer override must restore after inner scope exits");
    }
}

void testIosMetalBudgetAndPlannerDegradation() {
    using S = GpuStage;
    const GpuStageSet kPhoto = GpuStageSet::core();
    const GpuStageSet kHeavy = kPhoto.with(S::ChromaDenoise).with(S::Atmosphere).with(S::Texture)
        .with(S::Effects).with(S::Detail);
    const GpuStageSet kSurfaceHeavy = kHeavy.with(S::SurfaceOutput);
    const GpuStageSet kMaskSpatial = kPhoto.with(S::LocalMasks).with(S::LocalMaskSpatial);
    const GpuPlanSize k12Mp = GpuPlanSize::uniform(4000, 3000);
    const GpuPlanSize k2Mp = GpuPlanSize::uniform(1600, 1200);
    const GpuPlanSize k24Mp = GpuPlanSize::uniform(6000, 4000);

    // 1. Healthy iOS (2 GiB available): residentBudget=1 GiB, legacyPerBuf=48 MiB, band=16 MiB.
    IosMetalMemoryInput healthy;
    healthy.procAvailableBytes = 2 * kGiB;
    healthy.physicalMemoryBytes = 8 * kGiB;
    healthy.maxBufferLength = 1 * kGiB;
    const GpuMemoryBudget bHealthy = iosMetalMemoryBudget(healthy);
    RAWLAB_CHECK(bHealthy.source == GpuBudgetSource::IosProcAvailableMemory,
        "iOS Metal budget source must be IosProcAvailableMemory");
    RAWLAB_CHECK(bHealthy.residentBudgetBytes == 1 * kGiB,
        "iOS healthy GPU total budget is 50% of os_proc_available_memory");
    RAWLAB_CHECK(bHealthy.hostStagingBudgetBytes == (2 * kGiB) * 35 / 100,
        "iOS healthy host staging budget is 35% of os_proc_available_memory");
    RAWLAB_CHECK(bHealthy.legacyResidentBufferBytes == 48 * kMiB,
        "iOS healthy per-buffer resident cap stays 48 MiB");
    RAWLAB_CHECK(bHealthy.bandBudgetBytes == 16 * kMiB,
        "iOS healthy band budget stays 16 MiB");

    const GpuExecutionPlan p2MpHealthy = planGpuExecution(kPhoto, k2Mp, bHealthy);
    RAWLAB_CHECK(p2MpHealthy.tier == GpuExecutionTier::Resident,
        "2 MP photo fits T0 Resident on healthy iOS");
    const GpuExecutionPlan p24MpHealthy = planGpuExecution(kHeavy, k24Mp, bHealthy);
    RAWLAB_CHECK(p24MpHealthy.tier == GpuExecutionTier::Banded,
        "24 MP heavy photo degrades to T2 Banded on healthy iOS");

    // 2. Moderate iOS pressure (160 MiB available -> residentBudget=80 MiB, legacyPerBuf=10 MiB, band=13.3 MiB).
    IosMetalMemoryInput pressure = healthy;
    pressure.procAvailableBytes = 160 * kMiB;
    const GpuMemoryBudget bPressure = iosMetalMemoryBudget(pressure);
    RAWLAB_CHECK(bPressure.residentBudgetBytes == 80 * kMiB,
        "160 MiB iOS headroom yields 80 MiB GPU resident budget");
    RAWLAB_CHECK(bPressure.legacyResidentBufferBytes == 10 * kMiB,
        "160 MiB iOS headroom lowers per-buffer cap to 10 MiB");
    // 2 MP photo (23 MiB per buffer) must degrade from T0 Resident -> T2 Banded under pressure.
    const GpuExecutionPlan p2MpPressure = planGpuExecution(kPhoto, k2Mp, bPressure);
    RAWLAB_CHECK(p2MpPressure.tier == GpuExecutionTier::Banded,
        "2 MP photo must degrade from T0 Resident to T2 Banded under 160 MiB iOS pressure");
    // Non-bandable surface output with heavy stages exceeds 80 MiB -> T3 Unsupported (never leaks to T2).
    const GpuExecutionPlan pSurfacePressure = planGpuExecution(kSurfaceHeavy, k12Mp, bPressure);
    RAWLAB_CHECK(pSurfacePressure.tier == GpuExecutionTier::Unsupported,
        "12 MP surface output must degrade to T3 Unsupported under 160 MiB iOS pressure");

    // 3. Even if a tiny single buffer would satisfy legacyPerBuf, mobile MUST NOT bypass residentBudgetBytes.
    IosMetalMemoryInput tightTotal = healthy;
    tightTotal.procAvailableBytes = 60 * kMiB; // residentBudget = 30 MiB
    const GpuMemoryBudget bTightTotal = iosMetalMemoryBudget(tightTotal);
    const GpuExecutionPlan pMaskTight = planGpuExecution(kMaskSpatial, k2Mp, bTightTotal);
    RAWLAB_CHECK(pMaskTight.tier != GpuExecutionTier::Resident,
        "mobile planner must not allow T0 Resident when residentDeviceBytes exceeds residentBudgetBytes");

    // 4. Exhausted real iOS (os_proc_available_memory() == 0, isSimulator == false): 0 budget -> T3 Unsupported.
    IosMetalMemoryInput jetsam = healthy;
    jetsam.procAvailableBytes = 0;
    jetsam.isSimulator = false;
    const GpuMemoryBudget bJetsam = iosMetalMemoryBudget(jetsam);
    RAWLAB_CHECK(bJetsam.residentBudgetBytes == 0 && bJetsam.bandBudgetBytes == 0 &&
        bJetsam.legacyResidentBufferBytes == 0 && bJetsam.maxBufferBytes == 0,
        "real iOS at 0 available memory must zero all Metal budgets");
    const GpuExecutionPlan pJetsam = planGpuExecution(kPhoto, k2Mp, bJetsam);
    RAWLAB_CHECK(pJetsam.tier == GpuExecutionTier::Unsupported,
        "real iOS at 0 available memory must return T3 Unsupported instead of allocating Metal buffers");

    // 5. Simulator fallback when os_proc_available_memory() == 0 uses min(phys/4, 2 GiB).
    IosMetalMemoryInput sim = jetsam;
    sim.isSimulator = true;
    const GpuMemoryBudget bSim = iosMetalMemoryBudget(sim);
    RAWLAB_CHECK(bSim.deviceBudgetBytes == 2 * kGiB && bSim.residentBudgetBytes == 1 * kGiB,
        "iOS simulator fallback restores bounded headroom when os_proc_available_memory()==0");

    // 6. recommendedMaxWorkingSetSize and simulatedVramBytes monotonically cap headroom.
    IosMetalMemoryInput capped = healthy;
    capped.recommendedMaxWorkingSetBytes = 512 * kMiB;
    const GpuMemoryBudget bRecCap = iosMetalMemoryBudget(capped);
    RAWLAB_CHECK(bRecCap.deviceBudgetBytes == 512 * kMiB && bRecCap.residentBudgetBytes == 256 * kMiB,
        "recommendedMaxWorkingSetSize caps iOS headroom when smaller");
    capped.simulatedVramBytes = 256 * kMiB;
    const GpuMemoryBudget bSimCap = iosMetalMemoryBudget(capped);
    RAWLAB_CHECK(bSimCap.deviceBudgetBytes == 256 * kMiB && bSimCap.residentBudgetBytes == 128 * kMiB,
        "SONY2FUJI_SIMULATED_VRAM_BYTES caps iOS headroom monotonically");

    // 7. Tiny non-zero headroom (2..15 bytes) zeroes legacyResidentBufferBytes / bandBudgetBytes so HDR guard trips.
    for (uint64_t tiny : {uint64_t(1), uint64_t(2), uint64_t(12), uint64_t(15)}) {
        IosMetalMemoryInput tinyIn = healthy;
        tinyIn.procAvailableBytes = tiny;
        const GpuMemoryBudget bTiny = iosMetalMemoryBudget(tinyIn);
        RAWLAB_CHECK(bTiny.legacyResidentBufferBytes == 0u || bTiny.bandBudgetBytes == 0u,
            "tiny iOS headroom must trip zero legacy/band budget so HDR never falls back to 16 MiB");
    }
}

void testProcMemInfoParsing() {
    const char* kFull =
        "MemTotal:        8192000 kB\n"
        "MemFree:         1024000 kB\n"
        "MemAvailable:    4096000 kB\n"
        "Buffers:           12345 kB\n"
        "Cached:          2048000 kB\n";
    const ProcMemInfo full = parseProcMemInfo(kFull, std::strlen(kFull));
    RAWLAB_CHECK(full.valid && full.hasMemAvailable && full.hasMemFree, "valid /proc/meminfo parsed");
    RAWLAB_CHECK(full.memTotalBytes == 8192000ull * kKiB, "MemTotal parsed in bytes");
    RAWLAB_CHECK(full.memAvailableBytes == 4096000ull * kKiB, "MemAvailable parsed in bytes");
    // 8192000 kB / 16 = 512000 kB > 256 MiB -> LMK reserve capped at 256 MiB.
    RAWLAB_CHECK(procMemInfoAvailableHeadroomBytes(full) == 4096000ull * kKiB - 256u * kMiB,
        "MemAvailable headroom reserves capped 256 MiB LMK floor");

    // Missing MemAvailable falls back to MemFree + Cached/2, with smaller phone reserve (2 GiB / 16 = 128 MiB).
    const char* kLegacy =
        "MemTotal:        2097152 kB\n"
        "MemFree:          524288 kB\n"
        "Cached:           524288 kB\n";
    const ProcMemInfo legacy = parseProcMemInfo(kLegacy, std::strlen(kLegacy));
    RAWLAB_CHECK(legacy.valid && !legacy.hasMemAvailable && legacy.hasMemFree,
        "legacy /proc/meminfo without MemAvailable parsed via MemFree+Cached");
    const uint64_t expectedLegacy = (524288ull * kKiB + (524288ull * kKiB) / 2u) - 128u * kMiB;
    RAWLAB_CHECK(procMemInfoAvailableHeadroomBytes(legacy) == expectedLegacy,
        "legacy MemFree+Cached/2 headroom subtracts MemTotal/16 LMK reserve");

    // Explicit MemAvailable: 0 kB must stay valid and yield 0 headroom (not fall back to MemFree).
    const char* kZeroAvail =
        "MemTotal:        4194304 kB\n"
        "MemFree:          524288 kB\n"
        "MemAvailable:          0 kB\n";
    const ProcMemInfo zeroAvail = parseProcMemInfo(kZeroAvail, std::strlen(kZeroAvail));
    RAWLAB_CHECK(zeroAvail.valid && zeroAvail.hasMemAvailable &&
        procMemInfoAvailableHeadroomBytes(zeroAvail) == 0,
        "MemAvailable: 0 kB must yield 0 headroom without falling back to MemFree");

    // Malformed / empty text returns invalid.
    RAWLAB_CHECK(!parseProcMemInfo("", 0).valid, "empty /proc/meminfo is invalid");
    const char* kGarbage = "MemAvailable: notanumber\nFoo: 123 kB\n";
    RAWLAB_CHECK(!parseProcMemInfo(kGarbage, std::strlen(kGarbage)).valid,
        "malformed /proc/meminfo is invalid");
}

void testAndroidHintStateAndHeadroomMath() {
    AndroidHintCleanupGuard cleanup;
    clearAndroidMemoryHint();
    RAWLAB_CHECK(!currentAndroidMemoryHint().valid, "cleared Android hint is invalid");

    AndroidMemoryHint h;
    h.valid = true;
    h.availMemBytes = 4 * kGiB;
    h.thresholdBytes = 256 * kMiB;
    h.totalMemBytes = 8 * kGiB;
    h.lowMemory = false;
    h.trimLevel = 0;
    setAndroidMemoryHint(h);
    const AndroidMemoryHint readBack = currentAndroidMemoryHint();
    RAWLAB_CHECK(readBack.valid && readBack.availMemBytes == 4 * kGiB &&
        readBack.thresholdBytes == 256 * kMiB && !readBack.lowMemory && readBack.trimLevel == 0,
        "setAndroidMemoryHint stores fields accurately");
    const uint64_t baseHeadroom = 4 * kGiB - 256 * kMiB;
    RAWLAB_CHECK(androidAvailableHeadroomBytes(readBack) == baseHeadroom,
        "healthy Android headroom is availMem - threshold");

    // Trim level pressure progression.
    setAndroidMemoryTrimLevel(5); // TRIM_MEMORY_RUNNING_MODERATE -> 75%
    RAWLAB_CHECK(androidAvailableHeadroomBytes(currentAndroidMemoryHint()) == baseHeadroom * 3 / 4,
        "TRIM_MEMORY_RUNNING_MODERATE scales headroom to 75%");
    setAndroidMemoryTrimLevel(10); // TRIM_MEMORY_RUNNING_LOW -> 50%
    RAWLAB_CHECK(androidAvailableHeadroomBytes(currentAndroidMemoryHint()) == baseHeadroom / 2,
        "TRIM_MEMORY_RUNNING_LOW scales headroom to 50%");
    setAndroidMemoryTrimLevel(15); // TRIM_MEMORY_RUNNING_CRITICAL -> 25%
    RAWLAB_CHECK(androidAvailableHeadroomBytes(currentAndroidMemoryHint()) == baseHeadroom / 4,
        "TRIM_MEMORY_RUNNING_CRITICAL scales headroom to 25%");
    setAndroidMemoryTrimLevel(80); // TRIM_MEMORY_COMPLETE -> 0
    RAWLAB_CHECK(androidAvailableHeadroomBytes(currentAndroidMemoryHint()) == 0,
        "TRIM_MEMORY_COMPLETE drops headroom to 0");

    // Refreshing with a fresh healthy hint resets trim pressure.
    setAndroidMemoryHint(h);
    RAWLAB_CHECK(androidAvailableHeadroomBytes(currentAndroidMemoryHint()) == baseHeadroom,
        "fresh healthy hint restores full headroom");

    // lowMemory=true overrides even large availMem to 0.
    AndroidMemoryHint low = h;
    low.lowMemory = true;
    RAWLAB_CHECK(androidAvailableHeadroomBytes(low) == 0,
        "ActivityManager lowMemory=true must yield 0 headroom");

    // availMem <= threshold clamps to 0.
    AndroidMemoryHint belowThreshold = h;
    belowThreshold.availMemBytes = 200 * kMiB;
    belowThreshold.thresholdBytes = 256 * kMiB;
    RAWLAB_CHECK(androidAvailableHeadroomBytes(belowThreshold) == 0,
        "availMem <= threshold must clamp headroom to 0");

    // Resolution precedence: explicit hint overrides /proc/meminfo; absent hint uses /proc/meminfo.
    ProcMemInfo proc;
    proc.valid = true;
    proc.hasMemAvailable = true;
    proc.memTotalBytes = 8 * kGiB;
    proc.memAvailableBytes = 3 * kGiB;
    const ResolvedMobileHeadroom fromHint = resolveAndroidMemoryHeadroom(low, proc);
    RAWLAB_CHECK(fromHint.source == GpuBudgetSource::AndroidMemoryHint && fromHint.headroomBytes == 0,
        "explicit Android hint takes precedence over /proc/meminfo");
    const ResolvedMobileHeadroom fromProc = resolveAndroidMemoryHeadroom(AndroidMemoryHint{}, proc);
    RAWLAB_CHECK(fromProc.source == GpuBudgetSource::ProcMemInfo &&
        fromProc.headroomBytes == 3 * kGiB - 256 * kMiB,
        "missing Android hint falls back to /proc/meminfo");

    clearAndroidMemoryHint();
    RAWLAB_CHECK(!currentAndroidMemoryHint().valid, "clearAndroidMemoryHint resets state");
}

void testAndroidGlesBudgetAndHostAdmission() {
    using S = GpuStage;
    const GpuStageSet kPhoto = GpuStageSet::core();
    const GpuStageSet kHeavy = kPhoto.with(S::ChromaDenoise).with(S::Atmosphere).with(S::Texture)
        .with(S::Effects).with(S::Detail);
    const GpuStageSet kMaskSpatial = kPhoto.with(S::LocalMasks).with(S::LocalMaskSpatial);
    const GpuPlanSize k4Mp = GpuPlanSize::uniform(2000, 2000);
    const GpuPlanSize k24Mp = GpuPlanSize::uniform(6000, 4000);

    // 1. Unknown source preserves legacy 64 MiB resident / 16 MiB band defaults.
    AndroidGlesMemoryInput unknown;
    unknown.maxSsboBytes = 512 * kMiB;
    unknown.source = GpuBudgetSource::Unknown;
    const GpuMemoryBudget bUnknown = androidGlesMemoryBudget(unknown);
    RAWLAB_CHECK(bUnknown.source == GpuBudgetSource::Unknown &&
        bUnknown.legacyResidentBufferBytes == 64 * kMiB && bUnknown.bandBudgetBytes == 16 * kMiB,
        "unknown Android source preserves legacy 64 MiB / 16 MiB GLES defaults");

    // 2. Healthy Android tablet (4 GiB headroom): 4 MP photo -> T0 Resident, 24 MP -> T2 Banded.
    AndroidGlesMemoryInput healthy;
    healthy.maxSsboBytes = 1 * kGiB;
    healthy.headroomBytes = 4 * kGiB;
    healthy.source = GpuBudgetSource::AndroidMemoryHint;
    const GpuMemoryBudget bHealthy = androidGlesMemoryBudget(healthy);
    RAWLAB_CHECK(bHealthy.legacyResidentBufferBytes == 64 * kMiB && bHealthy.bandBudgetBytes == 16 * kMiB,
        "healthy Android keeps 64 MiB resident / 16 MiB band caps");
    RAWLAB_CHECK(planGpuExecution(kPhoto, k4Mp, bHealthy).tier == GpuExecutionTier::Resident,
        "4 MP photo fits T0 Resident on healthy Android");
    RAWLAB_CHECK(planGpuExecution(kHeavy, k24Mp, bHealthy).tier == GpuExecutionTier::Banded,
        "24 MP heavy photo uses T2 Banded on healthy Android");

    // 3. Moderate pressure (160 MiB headroom -> residentBudget=80 MiB, legacyPerBuf=10 MiB):
    // 4 MP photo (48 MiB/buffer) degrades from T0 Resident -> T2 Banded!
    AndroidGlesMemoryInput pressure = healthy;
    pressure.headroomBytes = 160 * kMiB;
    const GpuMemoryBudget bPressure = androidGlesMemoryBudget(pressure);
    RAWLAB_CHECK(bPressure.residentBudgetBytes == 80 * kMiB &&
        bPressure.legacyResidentBufferBytes == 10 * kMiB,
        "160 MiB Android headroom tightens GLES resident budget to 80 MiB / 10 MiB per buffer");
    RAWLAB_CHECK(planGpuExecution(kPhoto, k4Mp, bPressure).tier == GpuExecutionTier::Banded,
        "4 MP photo degrades T0 -> T2 Banded under 160 MiB Android pressure");

    // 4. Severe pressure (24 MiB headroom -> residentBudget=12 MiB, band=2 MiB):
    // Heavy spatial local-mask recipe exceeds 12 MiB even banded -> T3 Unsupported!
    AndroidGlesMemoryInput severe = healthy;
    severe.headroomBytes = 24 * kMiB;
    const GpuMemoryBudget bSevere = androidGlesMemoryBudget(severe);
    RAWLAB_CHECK(planGpuExecution(kMaskSpatial.with(kHeavy), k24Mp, bSevere).tier == GpuExecutionTier::Unsupported,
        "24 MP heavy mask degrades to T3 Unsupported under severe 24 MiB Android pressure");

    // 5. Exhausted / lowMemory=true (headroom=0): T3 Unsupported!
    AndroidGlesMemoryInput exhausted = healthy;
    exhausted.headroomBytes = 0;
    const GpuMemoryBudget bExhausted = androidGlesMemoryBudget(exhausted);
    RAWLAB_CHECK(bExhausted.residentBudgetBytes == 0 && bExhausted.bandBudgetBytes == 0,
        "exhausted Android headroom zeroes GLES budgets");
    RAWLAB_CHECK(planGpuExecution(kPhoto, k4Mp, bExhausted).tier == GpuExecutionTier::Unsupported,
        "exhausted Android headroom returns T3 Unsupported");

    // 6. Host memory admission pure formula (explicit hint + pendingTrimLevel without hint).
    AndroidMemoryHint hint;
    hint.valid = true;
    hint.availMemBytes = 300 * kMiB;
    hint.thresholdBytes = 200 * kMiB;
    hint.totalMemBytes = 6 * kGiB;
    hint.trimLevel = 10; // RUNNING_LOW -> 50% of 100 MiB = 50 MiB
    const uint64_t hostAvail = androidHostAvailableMemoryBytes(hint, ProcMemInfo{}, 6 * kGiB, 2 * kGiB, 512 * kMiB);
    RAWLAB_CHECK(hostAvail == 50 * kMiB,
        "host admission honors Android hint headroom + trim level");
    hint.lowMemory = true;
    RAWLAB_CHECK(androidHostAvailableMemoryBytes(hint, ProcMemInfo{}, 6 * kGiB, 2 * kGiB, 512 * kMiB) == 0,
        "host admission returns 0 when Android lowMemory=true");

    // Pending trim level before any full hint must scale /proc/meminfo & OS fallback headroom.
    ProcMemInfo procSample;
    procSample.valid = true;
    procSample.hasMemAvailable = true;
    procSample.memTotalBytes = 4 * kGiB;
    procSample.memAvailableBytes = 656 * kMiB; // - 256 MiB LMK = 400 MiB
    RAWLAB_CHECK(androidHostAvailableMemoryBytes(AndroidMemoryHint{}, procSample, 4 * kGiB, 656 * kMiB, 100 * kMiB, 15) ==
        100 * kMiB, "pending TRIM_MEMORY_RUNNING_CRITICAL (15) must scale /proc/meminfo host headroom to 25%");
    RAWLAB_CHECK(androidHostAvailableMemoryBytes(AndroidMemoryHint{}, procSample, 4 * kGiB, 656 * kMiB, 100 * kMiB, 80) == 0,
        "pending TRIM_MEMORY_COMPLETE (80) must zero /proc/meminfo host headroom");

    // Tiny non-zero Android headroom (2..15 bytes) zeroes legacyResidentBufferBytes / bandBudgetBytes.
    for (uint64_t tiny : {uint64_t(1), uint64_t(2), uint64_t(12), uint64_t(15)}) {
        AndroidGlesMemoryInput tinyIn = healthy;
        tinyIn.headroomBytes = tiny;
        const GpuMemoryBudget bTiny = androidGlesMemoryBudget(tinyIn);
        RAWLAB_CHECK(bTiny.legacyResidentBufferBytes == 0u || bTiny.bandBudgetBytes == 0u,
            "tiny Android headroom must trip zero legacy/band budget so HDR never falls back to 16 MiB");
    }
}

#if defined(__APPLE__) && TARGET_OS_IPHONE && defined(SONY2FUJI_ENABLE_METAL) // gpu-portability: metal-only iOS Metal early exhaustion check
void testIosMetalPhotoExhaustionFailsUnsupportedNotDeviceError() {
    // On iOS Simulator, override=1 byte yields residentBudgetBytes=0 without triggering simulator 0-fallback;
    // on real iOS, override=0 also yields residentBudgetBytes=0. Must fail fast with Unsupported (not DeviceError).
    ImageData input(64, 64);
    for (auto& px : input.pixels) px = RGB{0.25f, 0.5f, 0.75f};
    RenderParams params;
    params.intent = RenderIntent::Final;
    params.processingVersion = ProcessingVersion::C5V2;
    MetalPhotoRenderer renderer;
    ImageData output;
    {
        IosAvailableMemoryOverrideScope exhausted(1u);
        const GpuRenderOutcome outcome = renderer.renderWithOutcome(
            input, ColorSpace::sRGB, params, 64u, 64u, 1u, output);
        RAWLAB_CHECK(!outcome.succeeded(), "exhausted iOS Metal render must not succeed");
        RAWLAB_CHECK(outcome.failure == GpuFailureKind::Unsupported &&
            outcome.fault == GpuBackendFault::UnsupportedCapability,
            "exhausted iOS Metal render must fail fast with Unsupported/UnsupportedCapability, not DeviceError");
    }
}
#endif

#if defined(__APPLE__) && !TARGET_OS_IPHONE
void testMacOsAdmissionRuleUnchanged() {
    // Owner Decision #7: macOS admission rule (physicalMemory / 2 * 0.65) MUST NOT be altered by
    // iOS os_proc_available_memory override or Android memory hints.
    AndroidHintCleanupGuard cleanup;
    AndroidMemoryHint lowAndroid;
    lowAndroid.valid = true;
    lowAndroid.lowMemory = true;
    setAndroidMemoryHint(lowAndroid);
    IosAvailableMemoryOverrideScope zeroIos(0);

    bool smallAdmitted = true;
    try {
        admitSdrMemory(1 * kMiB);
    } catch (const hdr::Error&) {
        smallAdmitted = false;
    }
    RAWLAB_CHECK(smallAdmitted,
        "macOS host admission must remain unaffected by iOS=0 override and Android lowMemory hint");

    bool hugeRejected = false;
    try {
        admitSdrMemory(std::numeric_limits<uint64_t>::max());
    } catch (const hdr::Error& err) {
        hugeRejected = (err.status == RenderStatus::OutOfMemory && err.hasMemoryBudget && err.availableBytes > 0);
    }
    RAWLAB_CHECK(hugeRejected,
        "macOS host admission must still reject unbounded allocations with positive macOS budget");
}
#endif

#if defined(__ANDROID__)
void testRealAndroidDeviceProcMemInfoAndGles() {
    AndroidHintCleanupGuard cleanup;
    clearAndroidMemoryHint();

    // 1. Real /proc/meminfo fallback on Android device.
    const ProcMemInfo realProc = readProcMemInfo();
    RAWLAB_CHECK(realProc.valid && realProc.memTotalBytes > 0 && realProc.memAvailableBytes > 0,
        "Android device must read non-zero /proc/meminfo");
    const ResolvedMobileHeadroom fallbackHeadroom = currentAndroidMemoryHeadroom();
    RAWLAB_CHECK(fallbackHeadroom.source == GpuBudgetSource::ProcMemInfo && fallbackHeadroom.headroomBytes > 0,
        "Android without explicit hint must resolve positive headroom from /proc/meminfo");
    std::cout << "[Android real /proc/meminfo] MemTotal=" << (realProc.memTotalBytes / kMiB)
              << " MiB, MemAvailable=" << (realProc.memAvailableBytes / kMiB)
              << " MiB, headroom=" << (fallbackHeadroom.headroomBytes / kMiB) << " MiB\n";

    // 2. Real host admission reacts to AndroidMemoryHint lowMemory=true and recovers on clear.
    AndroidMemoryHint low;
    low.valid = true;
    low.availMemBytes = 512 * kMiB;
    low.thresholdBytes = 256 * kMiB;
    low.totalMemBytes = realProc.memTotalBytes;
    low.lowMemory = true;
    setAndroidMemoryHint(low);
    bool rejectedUnderLow = false;
    try {
        hdr::admitMemory(1 * kMiB);
    } catch (const hdr::Error& err) {
        rejectedUnderLow = (err.status == RenderStatus::OutOfMemory && err.availableBytes == 0);
    }
    RAWLAB_CHECK(rejectedUnderLow,
        "Android hdr::admitMemory must reject immediately when lowMemory=true");
    clearAndroidMemoryHint();
    hdr::admitMemory(1 * kMiB);

#if defined(SONY2FUJI_ENABLE_GLES)
    // 3. Real GLES photo render on Android hardware: resident -> banded (pixel-identical) -> T3 -> recover!
    // 1024x1024 RGB = 12 MiB per buffer:
    // - Healthy (/proc/meminfo): legacyResidentBuffer=64 MiB, residentBudget>>64 MiB -> T0 Resident.
    // - Tight hint (120 MiB headroom -> residentBudget=60 MiB, legacyResidentBuffer=7.5 MiB < 12 MiB,
    //   bandBudget=10 MiB, bandedDeviceBytes=56 MiB <= 60 MiB) -> T2 Banded with zero pixel delta.
    // - Exhausted hint (lowMemory=true -> headroom=0) -> T3 Unsupported.
    // - Cleared hint -> recovers back to T0 Resident.
    constexpr int kW = 1024;
    constexpr int kH = 1024;
    ImageData input(kW, kH);
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            input.at(x, y) = RGB{
                0.08f + 0.72f * static_cast<float>(x) / static_cast<float>(kW - 1),
                0.06f + 0.68f * static_cast<float>(y) / static_cast<float>(kH - 1),
                0.15f + 0.40f * static_cast<float>((x + y) % 256) / 255.0f
            };
        }
    }
    RenderParams params;
    params.intent = RenderIntent::Final;
    params.exposureEV = 0.25f;
    params.contrast = 1.12f;
    params.saturation = 1.08f;
    params.effects.vignetteAmount = -0.25f;
    params.processingVersion = ProcessingVersion::C5V2;

    GlesPhotoRenderer renderer;
    ImageData residentOut;
    GpuRenderOutcome healthyOut = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, params, kW, kH, 1u, residentOut);
    RAWLAB_CHECK(healthyOut.succeeded() && renderer.lastRenderResident(),
        "real Android GLES must render 1024x1024 resident under healthy /proc/meminfo");

    AndroidMemoryHint tight;
    tight.valid = true;
    tight.availMemBytes = 376 * kMiB;
    tight.thresholdBytes = 256 * kMiB; // headroom = 120 MiB -> residentBudget = 60 MiB, legacyPerBuf = 7.5 MiB
    tight.totalMemBytes = realProc.memTotalBytes;
    tight.lowMemory = false;
    setAndroidMemoryHint(tight);
    ImageData bandedOut;
    GpuRenderOutcome tightOut = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, params, kW, kH, 2u, bandedOut);
    RAWLAB_CHECK(tightOut.succeeded() && !renderer.lastRenderResident(),
        "real Android GLES must degrade 1024x1024 from T0 Resident to T2 Banded under 120 MiB headroom");
    RAWLAB_CHECK(bandedOut.pixels.size() == residentOut.pixels.size(),
        "banded output size must match resident output size");
    float maxDiff = 0.0f;
    if (bandedOut.pixels.size() == residentOut.pixels.size()) {
        for (size_t i = 0; i < residentOut.pixels.size(); ++i) {
            const RGB& a = residentOut.pixels[i];
            const RGB& b = bandedOut.pixels[i];
            maxDiff = std::max(maxDiff, std::abs(a.r - b.r));
            maxDiff = std::max(maxDiff, std::abs(a.g - b.g));
            maxDiff = std::max(maxDiff, std::abs(a.b - b.b));
        }
    }
    RAWLAB_CHECK(maxDiff == 0.0f,
        "Android GLES T2 banded pixels must match T0 resident pixels identically (pixel change: NO)");

    // Exhausted hint (lowMemory=true): degrades cleanly to T3 Unsupported (Auto -> CPU).
    setAndroidMemoryHint(low);
    ImageData exhaustedOut;
    GpuRenderOutcome lowOut = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, params, kW, kH, 3u, exhaustedOut);
    RAWLAB_CHECK(!lowOut.succeeded() && lowOut.failure == GpuFailureKind::Unsupported,
        "real Android GLES must return Unsupported (T3) when lowMemory=true");

    // Clear hint -> recovers cleanly back to T0 Resident!
    clearAndroidMemoryHint();
    ImageData recoveredOut;
    GpuRenderOutcome recoverOutcome = renderer.renderWithOutcome(
        input, ColorSpace::sRGB, params, kW, kH, 4u, recoveredOut);
    RAWLAB_CHECK(recoverOutcome.succeeded() && renderer.lastRenderResident(),
        "real Android GLES must recover back to T0 Resident after memory pressure clears");
    std::cout << "[Android real GLES] T0->T2(maxDiff=" << maxDiff << ")->T3->T0 recovery PASSED\n";
#endif
}
#endif

} // namespace

int main() {
    testIosAvailableMemoryAndOverride();
    testIosMetalBudgetAndPlannerDegradation();
    testProcMemInfoParsing();
    testAndroidHintStateAndHeadroomMath();
    testAndroidGlesBudgetAndHostAdmission();
#if defined(__APPLE__) && !TARGET_OS_IPHONE
    testMacOsAdmissionRuleUnchanged();
#endif
#if defined(__APPLE__) && TARGET_OS_IPHONE && defined(SONY2FUJI_ENABLE_METAL) // gpu-portability: metal-only iOS Metal early exhaustion check
    testIosMetalPhotoExhaustionFailsUnsupportedNotDeviceError();
#endif
#if defined(__ANDROID__)
    testRealAndroidDeviceProcMemInfoAndGles();
#endif
    std::cout << "mobile_memory_budget_tests PASSED\n";
    return 0;
}
