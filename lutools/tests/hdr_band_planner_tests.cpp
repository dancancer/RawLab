#include "core/hdr_detail.h"
#include "core/hdr_rendering.h"
#include "core/processing_cancellation.h"
#include "gpu/hdr_gpu.h"
#include "gpu/hdr_gpu_bands.h"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace sony2fuji;
using namespace sony2fuji::hdr;
using namespace sony2fuji::hdr::detail;

constexpr size_t kMiB = size_t(1u) << 20;
constexpr size_t kGiB = size_t(1u) << 30;

void require(bool cond, const std::string& msg) {
    if (!cond) throw std::runtime_error(msg);
}

void verifyContiguousCoverage(
    const char* label, const HdrBandPlan& plan, uint32_t width, uint32_t height, uint32_t halo,
    bool checkSrcPixelOffset = true) {
    require(plan.valid, std::string(label) + ": plan invalid (" + (plan.error ? plan.error : "unknown") + ")");
    require(!plan.slices.empty(), std::string(label) + ": empty slices");
    uint32_t expectedY = 0u;
    for (const HdrBandSlice& s : plan.slices) {
        require(s.dstY0 == expectedY, std::string(label) + ": gap or overlap at y=" + std::to_string(s.dstY0));
        require(s.dstRows > 0u, std::string(label) + ": zero dstRows");
        const uint32_t wantSrcFirst = s.dstY0 > halo ? (s.dstY0 - halo) : 0u;
        const uint32_t wantSrcLast = std::min(height - 1u, s.dstY0 + s.dstRows - 1u + halo);
        require(s.srcY0 == wantSrcFirst, std::string(label) + ": srcY0 mismatch");
        require(s.srcRows == (wantSrcLast - wantSrcFirst + 1u), std::string(label) + ": srcRows mismatch");
        if (checkSrcPixelOffset) {
            require(s.srcPixelOffset == static_cast<uint32_t>(static_cast<uint64_t>(wantSrcFirst) * width),
                std::string(label) + ": srcPixelOffset mismatch at y=" + std::to_string(s.dstY0) +
                " (got " + std::to_string(s.srcPixelOffset) + ", want " +
                std::to_string(static_cast<uint64_t>(wantSrcFirst) * width) + ")");
        }
        expectedY += s.dstRows;
    }
    require(expectedY == height, std::string(label) + ": did not cover full height");
}

bool plansIdentical(const HdrBandPlan& a, const HdrBandPlan& b) {
    if (a.valid != b.valid || a.slices.size() != b.slices.size() ||
        a.maxSrcRows != b.maxSrcRows || a.maxDstRows != b.maxDstRows ||
        a.peakSrcBufferBytes != b.peakSrcBufferBytes || a.peakDstBufferBytes != b.peakDstBufferBytes) {
        return false;
    }
    for (size_t i = 0; i < a.slices.size(); ++i) {
        const auto& sa = a.slices[i];
        const auto& sb = b.slices[i];
        if (sa.dstY0 != sb.dstY0 || sa.dstRows != sb.dstRows ||
            sa.srcY0 != sb.srcY0 || sa.srcRows != sb.srcRows ||
            sa.srcPixelOffset != sb.srcPixelOffset) {
            return false;
        }
    }
    return true;
}

void test102MpClarityAndHaloOps() {
    // 102 MP GFX 100 II frame (11648 x 8735): clarity halo = (11648 + 100) / 200 = 58 rows.
    constexpr uint32_t kW = 11648u;
    constexpr uint32_t kH = 8735u;
    const uint64_t rowBytes = static_cast<uint64_t>(kW) * sizeof(RGB); // 139,776 B

    HDRDetailOptions clarityOpts;
    clarityOpts.clarity = 0.45f;
    const uint32_t clarityHalo = hdrDetailHaloRows(clarityOpts, static_cast<int>(kW), static_cast<int>(kH));
    require(clarityHalo == 58u, "102 MP clarity halo must be 58, got " + std::to_string(clarityHalo));

    // Realistic hardware budgets across D3D11 (8 GB, 48 GB, WARP), Metal (Mac, iOS), and GLES (Android).
    const HdrBandBudget budgets[] = {
        makeHdrBandBudget(512u * kMiB, 2048u * kMiB), // D3D11 8 GB simulated VRAM
        makeHdrBandBudget(1u * kGiB, 2048u * kMiB),   // D3D11 48 GB discrete GPU
        makeHdrBandBudget(kHdrBandBytes, 128u * kMiB), // D3D11 WARP testing
        makeHdrBandBudget(256u * kMiB, 1u * kGiB),    // Metal macOS
        makeHdrBandBudget(48u * kMiB, 256u * kMiB),   // Metal iOS
        makeHdrBandBudget(64u * kMiB, 128u * kMiB),   // GLES Android
    };

    const HdrBandPlan reference = planHdrHaloBands(kW, kH, clarityHalo, budgets[0]);
    verifyContiguousCoverage("102mp_clarity", reference, kW, kH, clarityHalo);

    // Must not collapse to ~3 rows (~2912 bands / ~5824 dispatches); minimum rows = 2 * halo = 116 -> 76 bands.
    require(reference.slices.size() == 76u,
        "102 MP clarity expected 76 bands (152 dispatches), got " + std::to_string(reference.slices.size()));
    require(reference.slices.size() * 2u <= 200u, "102 MP clarity dispatch count must stay bounded");
    for (size_t i = 0; i + 1 < reference.slices.size(); ++i) {
        require(reference.slices[i].dstRows == 2u * clarityHalo,
            "102 MP clarity interior band rows must be 2*halo (116), got " +
            std::to_string(reference.slices[i].dstRows));
    }
    require(reference.peakDstBufferBytes <= kHdrBandBytes, "102 MP clarity dst band must fit 16 MiB");
    require(reference.peakSrcBufferBytes == static_cast<uint64_t>(4u * clarityHalo) * rowBytes,
        "102 MP clarity peak src band must equal 4*halo rows");

    for (size_t i = 1; i < sizeof(budgets) / sizeof(budgets[0]); ++i) {
        const HdrBandPlan other = planHdrHaloBands(kW, kH, clarityHalo, budgets[i]);
        require(plansIdentical(reference, other),
            "All backend budgets with 16 MiB band target must produce identical 102 MP clarity plan");
        require(other.peakSrcBufferBytes <= budgets[i].maxBufferBytes,
            "102 MP clarity peak src buffer must respect backend maxBufferBytes");
    }

    // 102 MP OutputSharpen (halo = 1) and sharpen/denoise Detail (halo = 1):
    // Fits strictly inside 16 MiB without halving waste (rows = 120 - 2 = 118 -> 75 bands, src <= 16 MiB).
    HDRDetailOptions sharpenOpts;
    sharpenOpts.sharpening = 1.0f;
    require(hdrDetailHaloRows(sharpenOpts, static_cast<int>(kW), static_cast<int>(kH)) == 1u, "sharpen halo == 1");
    const HdrBandPlan sharpPlan = planHdrHaloBands(kW, kH, 1u, budgets[0]);
    verifyContiguousCoverage("102mp_halo1", sharpPlan, kW, kH, 1u);
    require(sharpPlan.slices.size() == 75u,
        "102 MP halo=1 expected 75 bands, got " + std::to_string(sharpPlan.slices.size()));
    require(sharpPlan.peakSrcBufferBytes <= kHdrBandBytes,
        "102 MP halo=1 src band must stay within 16 MiB budget (catches non-shrinking D3D11 regression)");

    // 102 MP Dehaze-only Detail (halo = 0) & linear stages (Edit/Effects/Analyze):
    // planHdrHaloBands(..., halo=0) must STILL compute per-band srcPixelOffset = srcY0 * width
    // so detailApply's HDR_LOAD_RGB(y * width + x - srcPixelOffset) stays in-bounds on bands after band 0.
    HDRDetailOptions dehazeOpts;
    dehazeOpts.dehaze = 0.35f;
    require(hdrDetailHaloRows(dehazeOpts, static_cast<int>(kW), static_cast<int>(kH)) == 0u, "dehaze halo == 0");
    const HdrBandPlan dehazePlan = planHdrHaloBands(kW, kH, 0u, budgets[0]);
    verifyContiguousCoverage("102mp_halo0_dehaze", dehazePlan, kW, kH, 0u, true);
    require(dehazePlan.slices.size() == 73u,
        "102 MP halo=0 dehaze expected 73 bands, got " + std::to_string(dehazePlan.slices.size()));
    require(dehazePlan.peakSrcBufferBytes <= kHdrBandBytes, "102 MP halo=0 dehaze src band must fit 16 MiB");

    const HdrBandPlan linearPlan = planHdrLinearBands(kW, kW, kH, budgets[0]);
    verifyContiguousCoverage("102mp_linear", linearPlan, kW, kH, 0u, false);
    require(linearPlan.slices.size() == 73u,
        "102 MP linear expected 73 bands, got " + std::to_string(linearPlan.slices.size()));
    require(linearPlan.peakSrcBufferBytes <= kHdrBandBytes, "102 MP linear src band must fit 16 MiB");

    // 24 MP (6000 x 4000) Clarity (halo = 30): 16 MiB holds 233 rows; 233 - 60 = 173 rows -> 24 bands <= 16 MiB.
    const uint32_t halo24 = hdrDetailHaloRows(clarityOpts, 6000, 4000);
    require(halo24 == 30u, "24 MP clarity halo must be 30");
    const HdrBandPlan plan24 = planHdrHaloBands(6000u, 4000u, halo24, budgets[0]);
    verifyContiguousCoverage("24mp_clarity", plan24, 6000u, 4000u, halo24);
    require(plan24.slices.size() == 24u,
        "24 MP clarity expected 24 bands, got " + std::to_string(plan24.slices.size()));
    require(plan24.peakSrcBufferBytes <= kHdrBandBytes,
        "24 MP clarity src band must fit strictly within 16 MiB (catches non-shrinking D3D11 regression)");

    // 102 MP Non-integer Geometry (straighten 1.0 deg & 3.5 deg): must not collapse to 8735 single-row bands.
    for (float deg : {1.0f, 3.5f}) {
        GeometryOptions geom;
        geom.straighten_degrees = deg;
        const auto outSize = geometryOutputSize(static_cast<int>(kW), static_cast<int>(kH), geom);
        const HdrGeomGpuParams gp = buildHdrGeomGpuParams(
            static_cast<int>(kW), static_cast<int>(kH), geom, outSize.first, outSize.second);
        const HdrBandPlan geomPlan = planHdrGeomBands(gp, budgets[3]); // Metal Mac 256 MiB / 1 GiB maxBuf
        require(geomPlan.valid, "102 MP straighten geometry plan valid");
        require(geomPlan.slices.size() <= 100u,
            "102 MP straighten " + std::to_string(deg) + " deg must not explode bands, got " +
            std::to_string(geomPlan.slices.size()));
        require(geomPlan.peakDstBufferBytes <= kHdrBandBytes, "102 MP geom dst band must fit 16 MiB");
        require(geomPlan.peakSrcBufferBytes <= budgets[3].maxBufferBytes, "102 MP geom src fits maxBufferBytes");
        uint32_t covered = 0u;
        for (const auto& s : geomPlan.slices) {
            require(s.dstY0 == covered && s.dstRows > 0u, "102 MP geom contiguous dst rows");
            covered += s.dstRows;
        }
        require(covered == static_cast<uint32_t>(outSize.second), "102 MP geom covers full output height");
    }

    // 102 MP ResampleV (after ResampleH down to 2048 wide, 8735 -> 1536):
    const HdrBandPlan rvPlan = planHdrResampleVBands(2048u, kH, 1536u, budgets[0]);
    require(rvPlan.valid, "102 MP resampleV plan valid");
    require(rvPlan.slices.size() <= 20u,
        "102 MP resampleV expected <= 20 bands, got " + std::to_string(rvPlan.slices.size()));
    require(rvPlan.peakSrcBufferBytes <= kHdrBandBytes && rvPlan.peakDstBufferBytes <= kHdrBandBytes,
        "102 MP resampleV bands must fit 16 MiB");

    std::cout << "  PASS 102 MP clarity (76 bands / 152 dispatches), halo=1 (75 bands), linear (73 bands), "
              << "24 MP clarity (24 bands), 102 MP geom & resampleV\n";
}

void testUnifiedAdmissionRule() {
    // 24 MP (6000 x 4000) with Detail on an 8 GB GPU (512 MiB resident budget):
    // src (288 MB) + 2*work (576 MB) + stops (96 MB) = 960 MB > 512 MiB -> MUST band.
    // (Old D3D11 checked only single-buffer 288 MB <= 512 MiB and wrongly went resident.)
    HDRRenderOptions opts;
    opts.processingVersion = kHdrProcessingDetailVersion;
    opts.detail.clarity = 0.4f;
    const HdrGpuRenderPlan plan24 = buildHdrGpuRenderPlan(6000, 4000, opts, true);
    const HdrBandBudget budget8Gb = makeHdrBandBudget(512u * kMiB, 2048u * kMiB);
    require(hdrShouldBandPlanePipeline(plan24, 256u, budget8Gb),
        "24 MP + Detail must band under 512 MiB resident budget (960 MB total footprint)");
    require(hdrShouldBandDetail(6000u, 4000u, budget8Gb),
        "24 MP direct Detail must band under 512 MiB resident budget (672 MB total footprint)");
    require(hdrShouldBandOutputSharpen(6000u, 4000u, budget8Gb),
        "24 MP OutputSharpen must band under 512 MiB resident budget (576 MB total footprint)");
    require(hdrShouldBandDisplay(6000u, 4000u, 6000u * 8u, 6000u * 8u, budget8Gb),
        "24 MP Display must band under 512 MiB resident budget (768 MB total footprint)");
    require(hdrShouldBandDisplaySurface(6000u, 4000u, budget8Gb),
        "24 MP DisplaySurface must band under 512 MiB resident budget (576 MB total footprint)");
    require(!hdrShouldBandAnalyze(6000u, 4000u, 256u, budget8Gb),
        "24 MP Analyze single RGB buffer (288 MB) fits 512 MiB resident budget");

    // Same 24 MP + Detail on 1 GiB resident budget fits (960 MB <= 1024 MiB) unless maxBufferBytes caps it.
    const HdrBandBudget budget1Gb = makeHdrBandBudget(1u * kGiB, 2048u * kMiB);
    require(!hdrShouldBandPlanePipeline(plan24, 256u, budget1Gb),
        "24 MP + Detail fits 1 GiB resident budget");
    const HdrBandBudget budgetSmallMaxBuf = makeHdrBandBudget(1u * kGiB, 128u * kMiB);
    require(hdrShouldBandPlanePipeline(plan24, 256u, budgetSmallMaxBuf),
        "Single-buffer maxBufferBytes limit must force banding even when residentBudgetBytes is large");

    // Small 96 x 80 stays resident under 16 MiB, bands under forced 8192 B budget.
    const HdrGpuRenderPlan planSmall = buildHdrGpuRenderPlan(96, 80, opts, true);
    require(!hdrShouldBandPlanePipeline(planSmall, 256u, makeHdrBandBudget(kHdrBandBytes, 128u * kMiB)),
        "96x80 stays resident under 16 MiB");
    require(hdrShouldBandPlanePipeline(planSmall, 256u, makeHdrBandBudget(8192u, 128u * kMiB)),
        "96x80 bands under forced 8192 B budget");

    std::cout << "  PASS unified admission rule across all stages\n";
}

void testHardLimitsAndOverflowGuards() {
    // 1. Tight GLES SSBO (72 x 56, maxSsbo = 12288, halo = 2): 12288 / 864 = 14 rows -> rows = 10, srcRows = 14.
    const HdrBandBudget tight12k = makeHdrBandBudget(12288u, 12288u);
    const HdrBandPlan tightPlan = planHdrHaloBands(72u, 56u, 2u, tight12k);
    verifyContiguousCoverage("tight_12k", tightPlan, 72u, 56u, 2u);
    require(tightPlan.slices.size() == 6u, "72x56 tight 12k expected 6 bands, got " + std::to_string(tightPlan.slices.size()));
    require(tightPlan.peakSrcBufferBytes <= 12288u, "tight 12k must never exceed maxBufferBytes");

    // 2. Ultra-tight maxBufferBytes (6000 B -> 6 rows max) with halo = 2: clamps rows below 2*halo to 2 rows so it still succeeds.
    const HdrBandBudget tight6k = makeHdrBandBudget(6000u, 6000u);
    const HdrBandPlan clampedPlan = planHdrHaloBands(72u, 56u, 2u, tight6k);
    verifyContiguousCoverage("tight_6k", clampedPlan, 72u, 56u, 2u);
    require(clampedPlan.peakSrcBufferBytes <= 6000u, "ultra-tight 6k must clamp to maxBufferBytes");

    // 3. Impossible maxBufferBytes (512 B < 864 B row; 3456 B = 4 rows <= 2*halo = 4 for interior band): cleanly invalid.
    const HdrBandBudget tiny512 = makeHdrBandBudget(512u, 512u);
    require(!planHdrLinearBands(72u, 72u, 56u, tiny512).valid, "single-row overflow must mark linear plan invalid");
    require(!planHdrHaloBands(72u, 56u, 2u, tiny512).valid, "single-row overflow must mark halo plan invalid");
    require(!planHdrDisplayBands(72u, 56u, 72u * 8u, 72u * 8u, tiny512).valid,
        "single-row overflow must mark display plan invalid");
    const HdrBandBudget tooSmallForHalo = makeHdrBandBudget(3456u, 3456u); // 4 rows max, halo=2 needs >= 5 rows interior
    require(!planHdrHaloBands(72u, 56u, 2u, tooSmallForHalo).valid,
        "maxBufferBytes smaller than 1 + 2*halo rows must fail cleanly");

    // 4. 32-bit srcPixelOffset overflow guard (100000 * 50000 = 5e9 > UINT32_MAX) for both halo > 0 and halo == 0:
    const HdrBandBudget hugeBuf = makeHdrBandBudget(kHdrBandBytes, 1u * kGiB);
    const HdrBandPlan overflowPlan = planHdrHaloBands(100000u, 50000u, 1u, hugeBuf);
    require(!overflowPlan.valid, "srcPixelOffset > UINT32_MAX (halo=1) must mark plan invalid");
    const HdrBandPlan overflowHalo0 = planHdrHaloBands(100000u, 50000u, 0u, hugeBuf);
    require(!overflowHalo0.valid, "srcPixelOffset > UINT32_MAX (halo=0) must mark plan invalid");

    std::cout << "  PASS hard maxBufferBytes clamps and overflow guards\n";
}

void testSharedDriverCancellation() {
    struct CancelProbe {
        std::atomic<int> polls{0};
        static int32_t poll(void* opaque) {
            auto* self = static_cast<CancelProbe*>(opaque);
            return self->polls.fetch_add(1, std::memory_order_relaxed) + 1 >= 2 ? 1 : 0;
        }
    };

    const HdrBandBudget tiny = makeHdrBandBudget(8192u, 128u * kMiB);
    const HdrBandPlan plan = planHdrHaloBands(96u, 80u, 2u, tiny);
    require(plan.slices.size() >= 2u, "driver cancellation test needs >= 2 bands");
    std::vector<RGB> in(96u * 80u);
    std::vector<RGB> out(96u * 80u);

    CancelProbe probe;
    size_t dispatched = 0u;
    bool cancelled = false;
    try {
        const ProcessingCancellationScope scope(ProcessingCancellation{&CancelProbe::poll, &probe});
        runHdrBandedSpatial(
            plan, in.data(), 96u, out.data(), 96u,
            [](const char* msg) { throw std::runtime_error(msg); },
            [&](const HdrBandSlice&, const RGB*, size_t, RGB*, size_t) {
                ++dispatched;
                return true;
            });
    } catch (const ProcessingCancelled&) {
        cancelled = true;
    }
    require(cancelled && dispatched == 1u && probe.polls.load() == 2,
        "shared spatial driver must cancel cleanly between bands");
    std::cout << "  PASS shared stage driver cancellation\n";
}

} // namespace

int main() {
    try {
        std::cout << "Running HDR band planner tests...\n";
        test102MpClarityAndHaloOps();
        testUnifiedAdmissionRule();
        testHardLimitsAndOverflowGuards();
        testSharedDriverCancellation();
        std::cout << "PASS hdr_band_planner\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL hdr_band_planner: " << e.what() << "\n";
        return 1;
    }
}
