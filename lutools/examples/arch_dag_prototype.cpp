// Standalone C++17 prototype proving the decoupled 8-layer lutools DAG
// (`base -> platform -> codecs -> domain -> backends -> pipeline -> ffi`)
// plus the independent `analog` plugin boundary (`base` + `backends::gpu::common`).

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

// ============================================================================
// Layer 1: base (STL / OS thread primitives only; zero GPU/codec SDK headers)
// ============================================================================
namespace rawlab::base {

struct RgbPixel {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

struct PixelView {
    const RgbPixel* data = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;

    size_t pixelCount() const noexcept {
        return static_cast<size_t>(width) * static_cast<size_t>(height);
    }
};

struct SimulatedVramConfig {
    uint64_t overrideBytes = 0;  // 0 disables simulated cap
};

struct GpuMemoryBudget {
    uint64_t deviceBudgetBytes = 0;
    uint64_t residentBudgetBytes = 0;
    uint64_t bandBudgetBytes = 0;
    uint64_t maxBufferBytes = 0;
};

inline GpuMemoryBudget computeResidentBudget(
    uint64_t hardwareBudgetBytes,
    SimulatedVramConfig sim,
    uint64_t bandBytes
) noexcept {
    const uint64_t effective = sim.overrideBytes > 0
        ? std::min(hardwareBudgetBytes, sim.overrideBytes)
        : hardwareBudgetBytes;
    GpuMemoryBudget out{};
    out.deviceBudgetBytes = effective;
    out.residentBudgetBytes = (effective / 100u) * 80u;
    out.bandBudgetBytes = bandBytes;
    out.maxBufferBytes = std::min<uint64_t>(
        std::max<uint64_t>(128ull << 20, effective / 4u),
        2048ull << 20);
    return out;
}

struct ImageStats {
    std::array<uint32_t, 256> lumaHistogram{};
    uint64_t clippedShadows = 0;
    uint64_t clippedHighlights = 0;
    std::vector<uint8_t> clippingMask;
};

inline ImageStats computeImageStatsCPU(const PixelView& view, bool includeClipping) {
    ImageStats stats{};
    if (!view.data || view.pixelCount() == 0) {
        return stats;
    }
    const size_t n = view.pixelCount();
    if (includeClipping) {
        stats.clippingMask.resize(n, 0u);
    }
    for (size_t i = 0; i < n; ++i) {
        const RgbPixel& p = view.data[i];
        const float luma = std::clamp(0.2126f * p.r + 0.7152f * p.g + 0.0722f * p.b, 0.0f, 1.0f);
        const size_t bin = static_cast<size_t>(luma * 255.0f);
        stats.lumaHistogram[std::min<size_t>(bin, 255u)] += 1u;

        const bool shadowClip = (p.r <= 0.0f && p.g <= 0.0f && p.b <= 0.0f);
        const bool highlightClip = (p.r >= 1.0f || p.g >= 1.0f || p.b >= 1.0f);
        if (shadowClip) ++stats.clippedShadows;
        if (highlightClip) ++stats.clippedHighlights;
        if (includeClipping) {
            uint8_t mask = 0;
            if (shadowClip) mask |= 0x01u;
            if (highlightClip) mask |= 0x02u;
            stats.clippingMask[i] = mask;
        }
    }
    return stats;
}

}  // namespace rawlab::base

// ============================================================================
// Layer 2: platform (depends only on Layer 1: base)
// ============================================================================
namespace rawlab::platform {

struct HostBudgetDecision {
    bool admitted = false;
    uint64_t requestedBytes = 0;
    uint64_t availableBytes = 0;
};

inline HostBudgetDecision admitHostMemory(uint64_t requestedBytes, uint64_t physicalBytes) noexcept {
    const uint64_t cap = (physicalBytes / 2u / 100u) * 65u;
    return HostBudgetDecision{requestedBytes <= cap, requestedBytes, cap};
}

}  // namespace rawlab::platform

// ============================================================================
// Layer 3: codecs (depends only on base + platform)
// ============================================================================
namespace rawlab::codecs {

struct DecodedFrame {
    std::vector<base::RgbPixel> pixels;
    uint32_t width = 0;
    uint32_t height = 0;

    bool allocate(uint32_t w, uint32_t h, uint64_t physicalBytes) {
        const uint64_t needed = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * sizeof(base::RgbPixel);
        if (!platform::admitHostMemory(needed, physicalBytes).admitted) {
            return false;
        }
        width = w;
        height = h;
        pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
        return true;
    }

    base::PixelView view() const noexcept {
        return base::PixelView{pixels.data(), width, height};
    }
};

}  // namespace rawlab::codecs

// ============================================================================
// Layer 4: domain::gpu_plan (depends on base/platform/codecs; zero GPU SDK)
// ============================================================================
namespace rawlab::domain::gpu_plan {

enum class GpuExecutionTier : uint8_t {
    Resident = 0,         // T0
    PartialResident = 1,  // T1
    Banded = 2,           // T2
    Unsupported = 3       // T3
};

struct StageFootprint {
    uint64_t workingBytes = 0;
    uint64_t transientBytes = 0;
    bool supportsBanding = true;
};

struct GpuExecutionReport {
    bool planned = false;
    GpuExecutionTier plannedTier = GpuExecutionTier::Unsupported;
    GpuExecutionTier actualTier = GpuExecutionTier::Unsupported;
    uint32_t retries = 0;
    uint64_t peakPlannedBytes = 0;
};

inline GpuExecutionReport planGpuExecution(
    const base::GpuMemoryBudget& budget,
    const std::vector<StageFootprint>& stages
) noexcept {
    uint64_t residentTotal = 0;
    uint64_t maxSingleBuffer = 0;
    bool allBandable = true;
    for (const auto& s : stages) {
        residentTotal += s.workingBytes;
        maxSingleBuffer = std::max(maxSingleBuffer, std::max(s.workingBytes, s.transientBytes));
        allBandable = allBandable && s.supportsBanding;
    }

    GpuExecutionReport report{};
    report.planned = true;
    report.peakPlannedBytes = residentTotal;
    if (residentTotal <= budget.residentBudgetBytes && maxSingleBuffer <= budget.maxBufferBytes) {
        report.plannedTier = GpuExecutionTier::Resident;
    } else if (allBandable && budget.bandBudgetBytes > 0) {
        report.plannedTier = GpuExecutionTier::Banded;
    } else {
        report.plannedTier = GpuExecutionTier::Unsupported;
    }
    report.actualTier = report.plannedTier;
    return report;
}

}  // namespace rawlab::domain::gpu_plan

// ============================================================================
// Layer 5: backends::gpu::common (depends on base + domain; no codecs/pipeline)
// ============================================================================
namespace rawlab::backends::gpu::common {

inline constexpr uint32_t maxMetalTex2DDim(bool isAppleSilicon) noexcept {
    return isAppleSilicon ? 16384u : 8192u;
}

class GpuBufferAllocator {
public:
    explicit GpuBufferAllocator(const base::GpuMemoryBudget& budget) noexcept
        : budget_(budget) {}

    bool allocate(uint64_t bytes) noexcept {
        if (bytes > budget_.maxBufferBytes || liveBytes_ + bytes > budget_.residentBudgetBytes) {
            return false;
        }
        liveBytes_ += bytes;
        return true;
    }

    void release(uint64_t bytes) noexcept {
        liveBytes_ = (bytes >= liveBytes_) ? 0u : (liveBytes_ - bytes);
    }

    uint64_t liveBytes() const noexcept { return liveBytes_; }

private:
    base::GpuMemoryBudget budget_{};
    uint64_t liveBytes_ = 0;
};

}  // namespace rawlab::backends::gpu::common

// ============================================================================
// Independent Plugin: analog (ONLY include/ + base + backends::gpu::common)
// ============================================================================
namespace rawlab::analog {

struct AnalogRenderContext {
    base::GpuMemoryBudget budget;
    backends::gpu::common::GpuBufferAllocator& allocator;
    bool appleSilicon = true;
};

class AnalogEngineEntry {
public:
    bool prepareWorkingBuffer(AnalogRenderContext& ctx, uint32_t width, uint32_t height) noexcept {
        const uint32_t maxDim = backends::gpu::common::maxMetalTex2DDim(ctx.appleSilicon);
        if (width == 0 || height == 0 || width > maxDim || height > maxDim) {
            return false;
        }
        const uint64_t bytes = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 16ull;
        return ctx.allocator.allocate(bytes);
    }
};

}  // namespace rawlab::analog

// ============================================================================
// Layer 6: pipeline (aggregates domain + backends + analog::AnalogEngineEntry)
// ============================================================================
namespace rawlab::pipeline {

struct GpuCapabilities {
    bool gpuCompiled = true;
    uint32_t maxTex2DDim = 0;
};

class PipelineSession {
public:
    domain::gpu_plan::GpuExecutionReport render(
        const codecs::DecodedFrame& frame,
        const base::GpuMemoryBudget& budget,
        bool enableAnalog
    ) noexcept {
        const uint64_t frameBytes =
            static_cast<uint64_t>(frame.width) * static_cast<uint64_t>(frame.height) * 16ull;
        std::vector<domain::gpu_plan::StageFootprint> stages = {
            domain::gpu_plan::StageFootprint{frameBytes, frameBytes / 2u, true},
            domain::gpu_plan::StageFootprint{frameBytes, frameBytes / 4u, true},
        };
        auto report = domain::gpu_plan::planGpuExecution(budget, stages);
        if (enableAnalog && report.actualTier == domain::gpu_plan::GpuExecutionTier::Resident) {
            backends::gpu::common::GpuBufferAllocator allocator(budget);
            analog::AnalogRenderContext ctx{budget, allocator, true};
            analog::AnalogEngineEntry analogEntry;
            if (!analogEntry.prepareWorkingBuffer(ctx, frame.width, frame.height)) {
                report.actualTier = domain::gpu_plan::GpuExecutionTier::Banded;
            }
        }
        return report;
    }

    static GpuCapabilities queryCapabilities(bool appleSilicon) noexcept {
        return GpuCapabilities{true, backends::gpu::common::maxMetalTex2DDim(appleSilicon)};
    }
};

}  // namespace rawlab::pipeline

// ============================================================================
// Layer 7: ffi (depends on base + pipeline; ZERO direct backends::gpu includes)
// ============================================================================
namespace rawlab::ffi {

inline base::ImageStats analyzeBufferStats(const base::PixelView& view, bool includeClipping) {
    return base::computeImageStatsCPU(view, includeClipping);
}

inline domain::gpu_plan::GpuExecutionReport renderSession(
    const codecs::DecodedFrame& frame,
    uint64_t hwVramBytes,
    uint64_t simulatedVramBytes,
    bool enableAnalog
) noexcept {
    const auto budget = base::computeResidentBudget(
        hwVramBytes,
        base::SimulatedVramConfig{simulatedVramBytes},
        16ull << 20);
    pipeline::PipelineSession session;
    return session.render(frame, budget, enableAnalog);
}

inline pipeline::GpuCapabilities queryGpuCapabilities(bool appleSilicon) noexcept {
    return pipeline::PipelineSession::queryCapabilities(appleSilicon);
}

}  // namespace rawlab::ffi

int main() {
    using namespace rawlab;

    // 1. Codec allocation through platform memory budget
    codecs::DecodedFrame frame;
    const bool decoded = frame.allocate(512u, 512u, 16ull << 30);
    assert(decoded);
    for (size_t i = 0; i < frame.pixels.size(); ++i) {
        frame.pixels[i] = (i == 0)
            ? base::RgbPixel{0.0f, 0.0f, 0.0f}
            : (i == 1 ? base::RgbPixel{1.0f, 1.0f, 1.0f} : base::RgbPixel{0.18f, 0.18f, 0.18f});
    }

    // 2. Sink 1: CPU image stats via base without clipping allocation
    const auto noClipStats = ffi::analyzeBufferStats(frame.view(), false);
    assert(noClipStats.clippingMask.empty());
    assert(noClipStats.clippingMask.capacity() == 0);
    assert(noClipStats.clippedShadows == 1);
    assert(noClipStats.clippedHighlights == 1);

    const auto withClipStats = ffi::analyzeBufferStats(frame.view(), true);
    assert(withClipStats.clippingMask.size() == frame.pixels.size());
    assert(withClipStats.lumaHistogram == noClipStats.lumaHistogram);

    // 3. T0 Resident execution under normal VRAM budget (with Analog plugin boundary)
    const auto t0Report = ffi::renderSession(frame, 8ull << 30, 0u, true);
    assert(t0Report.planned);
    assert(t0Report.actualTier == domain::gpu_plan::GpuExecutionTier::Resident);

    // 4. Simulated VRAM cap forces deterministic T2 Banded step-down
    const auto t2Report = ffi::renderSession(frame, 8ull << 30, 4ull << 20, true);
    assert(t2Report.planned);
    assert(t2Report.actualTier == domain::gpu_plan::GpuExecutionTier::Banded);

    // 5. FFI capability query routes via pipeline facade, never backends directly
    const auto caps = ffi::queryGpuCapabilities(true);
    assert(caps.gpuCompiled && caps.maxTex2DDim == 16384u);

    std::cout << "arch_dag_prototype: PASS (T0="
              << static_cast<int>(t0Report.actualTier)
              << ", T2=" << static_cast<int>(t2Report.actualTier)
              << ", noClipCap=" << noClipStats.clippingMask.capacity() << ")\n";
    return 0;
}
