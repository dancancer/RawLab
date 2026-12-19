#define SONY2FUJI_GLES_VM_IMPLEMENT
#include "test_harness.h"
#include "gles_spirv_vm.h"

#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/device_retry.h"
#include "domain/effects/denoise_tiling.h"
#include "backends/gpu/common/filter_buffer_pool.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

namespace {

thread_local struct {
    bool active = false;
    size_t minBytes = 0;
    size_t count = 0;
    size_t maxBytes = 0;
} gAllocProbe;

struct ScopedAllocProbe {
    explicit ScopedAllocProbe(size_t threshold) {
        gAllocProbe = {true, threshold, 0, 0};
    }
    ~ScopedAllocProbe() { gAllocProbe.active = false; }
    size_t count() const { return gAllocProbe.count; }
    size_t maxBytes() const { return gAllocProbe.maxBytes; }
};

} // namespace

void* operator new(std::size_t size) {
    if (gAllocProbe.active && size >= gAllocProbe.minBytes) {
        ++gAllocProbe.count;
        gAllocProbe.maxBytes = std::max(gAllocProbe.maxBytes, size);
    }
    void* ptr = std::malloc(size ? size : 1);
    if (!ptr) throw std::bad_alloc();
    return ptr;
}

void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* ptr) noexcept { std::free(ptr); }
void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete[](void* ptr) noexcept { std::free(ptr); }
void operator delete[](void* ptr, std::size_t) noexcept { std::free(ptr); }

namespace {

using rawlab::test::checkPass;
struct MockBuffer : sony2fuji::FilterBuffer {
    std::vector<float> data;
};

sony2fuji::FilterBufferPtr createMockBuffer(size_t n, const float* input) {
    auto b = std::make_unique<MockBuffer>();
    b->data.resize(n, 0.f);
    if (input) std::memcpy(b->data.data(), input, n * sizeof(float));
    return b;
}

void writeMockBuffer(sony2fuji::FilterBuffer& buf, size_t n, const float* input) {
    auto& mock = static_cast<MockBuffer&>(buf);
    if (input) std::memcpy(mock.data.data(), input, n * sizeof(float));
}

struct MockContext : sony2fuji::FilterContext {};

class MockFilterDevice : public sony2fuji::FilterDevice {
public:
    size_t allocateCalls = 0;
    size_t writeCalls = 0;
    size_t dispatchCalls = 0;
    size_t readCalls = 0;
    bool injectNaNOnSecondDirection = false;

    std::unique_ptr<sony2fuji::FilterContext> activate() {
        return std::make_unique<MockContext>();
    }

    sony2fuji::FilterBufferPtr allocate(size_t count, const float* input = nullptr) {
        const bool wasProbing = gAllocProbe.active;
        gAllocProbe.active = false;
        ++allocateCalls;
        auto buf = std::make_unique<MockBuffer>();
        buf->data.assign(count, 0.f);
        if (input && count > 0) std::memcpy(buf->data.data(), input, count * sizeof(float));
        gAllocProbe.active = wasProbing;
        return buf;
    }

    void write(sony2fuji::FilterBuffer& buffer, size_t count, const float* input) {
        ++writeCalls;
        auto& dst = static_cast<MockBuffer&>(buffer);
        assert(count <= dst.data.size());
        if (input && count > 0) std::memcpy(dst.data.data(), input, count * sizeof(float));
    }

    void dispatch(sony2fuji::FilterParams params, sony2fuji::FilterBuffer& source, sony2fuji::FilterBuffer*,
                  sony2fuji::FilterBuffer& output, sony2fuji::FilterBuffer*) {
        ++dispatchCalls;
        auto& src = static_cast<MockBuffer&>(source);
        auto& dst = static_cast<MockBuffer&>(output);
        const size_t srcOffset = size_t(params.outputRow - params.sourceRow) * params.width * 3;
        const size_t n = size_t(params.count) * 3;
        assert(srcOffset + n <= src.data.size());
        assert(n <= dst.data.size());
        const float bias = params.stage == static_cast<uint32_t>(sony2fuji::FilterStage::Detail)
            ? (params.direction == 0 ? 0.01f : 0.02f)
            : 0.005f;
        for (size_t i = 0; i < n; ++i) {
            dst.data[i] = src.data[srcOffset + i] + bias;
        }
        if (injectNaNOnSecondDirection && params.direction == 1 && n > 0) {
            dst.data[0] = std::numeric_limits<float>::quiet_NaN();
        }
    }

    void read(sony2fuji::FilterBuffer& buffer, size_t count, float* output) {
        ++readCalls;
        const auto& src = static_cast<MockBuffer&>(buffer);
        assert(count <= src.data.size());
        if (count > 0) std::memcpy(output, src.data.data(), count * sizeof(float));
    }
};

void testImageFilterBandAndScratchReuse() {
    // width=4096 -> maxRows = 8 MiB / (4096*12) = 170, band rows = 168 -> 510 rows yields 4 bands.
    sony2fuji::ImageData image(4096, 510);
    for (size_t i = 0; i < image.pixels.size(); ++i) {
        image.pixels[i] = {0.2f, 0.35f, 0.5f};
    }

    sony2fuji::PhotoEffectsOptions fx;
    fx.vignetteAmount = -25.f;

    MockFilterDevice dev;
    size_t largeAllocs = 0;
    bool ok = false;
    {
        // Each ImageData(4096,510) is 25.07 MB; each of the first 3 band readbacks is ~8.26 MB (>4 MB).
        ScopedAllocProbe probe(4 * 1024 * 1024);
        ok = sony2fuji::computePhotoEffects(dev, image, fx);
        largeAllocs = probe.count();
    }
    checkPass(ok, "computePhotoEffects multi-band succeeds");
    checkPass(dev.allocateCalls == 2,
          "imageFilter allocates input/output SSBO once outside band loop (got " +
          std::to_string(dev.allocateCalls) + ")");
    checkPass(dev.writeCalls == 4,
          "imageFilter reuploads each band into reused buffer via write() (got " +
          std::to_string(dev.writeCalls) + ")");
    checkPass(dev.dispatchCalls == 4 && dev.readCalls == 4, "imageFilter dispatches and reads all 4 bands");
    checkPass(largeAllocs <= 2,
          "imageFilter + finiteOutput reuse host scratch across multi-band readback (got " +
          std::to_string(largeAllocs) + " allocs >= 4 MiB)");
    checkPass(std::fabs(image.pixels.front().r - 0.205f) < 1e-6f &&
          std::fabs(image.pixels.back().b - 0.505f) < 1e-6f,
          "imageFilter preserves pixel exactness across reused bands");
}

void testDetailFilterCopiesAndAtomicity() {
    // 4096 x 200: image = 9,830,400 B (~9.38 MiB); max band = 168*4096*12 = 8,257,536 B (< 9 MB).
    constexpr size_t kFullImageThreshold = 9000000;
    sony2fuji::ImageData base(4096, 200);
    for (size_t i = 0; i < base.pixels.size(); ++i) {
        base.pixels[i] = {0.3f, 0.4f, 0.6f};
    }

    {
        sony2fuji::ImageData zero = base;
        MockFilterDevice dev;
        size_t fullCopies = 0;
        bool ok = false;
        {
            ScopedAllocProbe probe(kFullImageThreshold);
            ok = sony2fuji::computeDetailFilter(dev, zero, 0.f, 0.f);
            fullCopies = probe.count();
        }
        checkPass(ok && dev.allocateCalls == 0, "computeDetailFilter 0/0 performs no GPU work");
        checkPass(fullCopies == 0,
              "computeDetailFilter 0/0 performs zero full-image allocations (got " +
              std::to_string(fullCopies) + ")");
    }

    {
        sony2fuji::ImageData onePass = base;
        MockFilterDevice dev;
        size_t fullCopies = 0;
        bool ok = false;
        {
            ScopedAllocProbe probe(kFullImageThreshold);
            ok = sony2fuji::computeDetailFilter(dev, onePass, 0.5f, 0.f);
            fullCopies = probe.count();
        }
        checkPass(ok && dev.allocateCalls == 2 && dev.writeCalls == 2,
              "computeDetailFilter 1-pass reuses band SSBOs across halo bands");
        checkPass(fullCopies == 1,
              "computeDetailFilter 1-pass allocates only 1 full result buffer instead of 2 (got " +
              std::to_string(fullCopies) + ")");
        checkPass(std::fabs(onePass.pixels.front().r - 0.31f) < 1e-6f,
              "computeDetailFilter 1-pass output is accurate");
    }

    {
        sony2fuji::ImageData twoPassFail = base;
        MockFilterDevice dev;
        dev.injectNaNOnSecondDirection = true;
        const bool ok = sony2fuji::computeDetailFilter(dev, twoPassFail, 0.5f, 0.6f);
        checkPass(!ok, "computeDetailFilter 2-pass rejects non-finite pass 2 output");
        checkPass(twoPassFail.pixels[0].r == base.pixels[0].r &&
              twoPassFail.pixels.back().b == base.pixels.back().b,
              "computeDetailFilter 2-pass failure preserves caller image atomically");
    }
}

void testGlesDenoiseBufferPooling() {
#ifndef RAWLAB_GLSLANG_PATH
    std::cout << "SKIP gles_denoise pooling (glslangValidator unavailable)\n";
#else
    rawlabtest::resetGlesVmState();
    auto device = sony2fuji::createGlesFilterDevice();
    checkPass(device != nullptr, "createGlesFilterDevice returns non-null");
    if (!device) return;

    auto makePattern = [](int w, int h) {
        std::vector<float> guide(size_t(w) * h * 3);
        std::vector<float> src(size_t(w) * h * 2);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                guide[i * 3 + 0] = 50.f + 0.1f * float(x % 16);
                guide[i * 3 + 1] = 0.05f * std::sin(float(x) * 0.2f);
                guide[i * 3 + 2] = -0.05f * std::cos(float(y) * 0.2f);
                src[i * 2 + 0] = 2.f * std::sin(float(x + y) * 0.3f);
                src[i * 2 + 1] = -2.f * std::cos(float(x - y) * 0.3f);
            }
        }
        return std::make_pair(guide, src);
    };

    auto [guide64, src64] = makePattern(64, 64);
    std::vector<float> out1(64 * 64 * 2, 0.f);
    std::vector<float> out2(64 * 64 * 2, 0.f);
    std::vector<float> outEdge(64 * 48 * 2, 0.f);
    {
        auto scope = device->activate();
        checkPass(sony2fuji::computeGuidedFilter(*device, guide64.data(), src64.data(), 64, 64, 2, 0.01f, out1.data()),
              "computeGuidedFilter warmup 64x64 succeeds on GLES SPIR-V VM");
    }

    // Also warm up a 32x32 depth-4 wavelet tile (24 buffers per tile).
    sony2fuji::WaveletFilterSettings wav;
    wav.depth = 4;
    for (int s = 0; s < 4; ++s) wav.thresholdScale[s] = 1.f;
    for (int i = 0; i < 12; ++i) wav.sigma[i] = 0.02f;
    std::vector<float> wavIn(32 * 32, 0.3f);
    for (size_t i = 0; i < wavIn.size(); ++i) wavIn[i] += 0.02f * std::sin(float(i));
    std::vector<float> wavOut1(32 * 32, 0.f);
    std::vector<float> wavOut2(32 * 32, 0.f);
    {
        auto scope = device->activate();
        checkPass(sony2fuji::computeWaveletFilter(*device, wavIn.data(), 32, 32, wav, wavOut1.data()),
              "computeWaveletFilter warmup 32x32 succeeds on GLES SPIR-V VM");
    }

    // Reset GL counters after warmup; repeat identical & smaller edge-band calls must reuse pooled SSBOs.
    rawlabtest::glesVmStats().resetCounters();
    auto [guideEdge, srcEdge] = makePattern(64, 48);
    {
        auto scope = device->activate();
        checkPass(sony2fuji::computeGuidedFilter(*device, guide64.data(), src64.data(), 64, 64, 2, 0.01f, out2.data()),
              "computeGuidedFilter repeat 64x64 succeeds");
        checkPass(sony2fuji::computeGuidedFilter(*device, guideEdge.data(), srcEdge.data(), 64, 48, 2, 0.01f, outEdge.data()),
              "computeGuidedFilter trailing band 64x48 succeeds");
        checkPass(sony2fuji::computeWaveletFilter(*device, wavIn.data(), 32, 32, wav, wavOut2.data()),
              "computeWaveletFilter repeat tile 32x32 succeeds");
    }

    const auto stats = rawlabtest::glesVmStats();
    checkPass(stats.genBufferCalls == 0,
          "gles_denoise reuses pooled SSBOs without glGenBuffers (got " +
          std::to_string(stats.genBufferCalls) + ")");
    checkPass(stats.bufferDataCalls == 0,
          "gles_denoise reuses pooled SSBOs without glBufferData reallocation (got " +
          std::to_string(stats.bufferDataCalls) + ")");
    checkPass(stats.deleteBufferCalls == 0,
          "gles_denoise retains pooled SSBOs without glDeleteBuffers churn (got " +
          std::to_string(stats.deleteBufferCalls) + ")");
    checkPass(stats.ssboBufferSubDataCalls == 5,
          "gles_denoise uploads new data into pooled SSBOs via GL_SHADER_STORAGE_BUFFER glBufferSubData (got " +
          std::to_string(stats.ssboBufferSubDataCalls) + ")");
    checkPass(out1 == out2 && wavOut1 == wavOut2,
          "pooled SSBO execution is bit-identical to unpooled warmup results");

    auto refDevice = sony2fuji::createGlesFilterDevice();
    std::vector<float> outEdgeRef(64 * 48 * 2, 0.f);
    {
        auto scope = refDevice->activate();
        checkPass(sony2fuji::computeGuidedFilter(*refDevice, guideEdge.data(), srcEdge.data(), 64, 48, 2, 0.01f, outEdgeRef.data()),
              "unpooled fresh device computes 64x48 guided filter reference");
    }
    bool edgeFinite = std::all_of(outEdge.begin(), outEdge.end(), [](float v) { return std::isfinite(v); });
    checkPass(edgeFinite && outEdge == outEdgeRef,
          "trailing 64x48 band produces exact unpooled output when reusing 64x64 buffers");
#endif
}

void testFilterBufferPoolBudgetAndGlesContextTrim() {
    constexpr size_t kNineMiBFloats = 9 * 1024 * 1024 / sizeof(float); // 2,359,296 floats = 9 MiB
    constexpr size_t kBudgetFloats = 16 * 1024 * 1024;                  // 64 MiB
    {
        sony2fuji::FilterBufferPool pool(kBudgetFloats);
        size_t created = 0;
        std::vector<sony2fuji::FilterBufferPtr> peak;
        peak.reserve(24);
        for (int i = 0; i < 24; ++i) {
            peak.push_back(pool.acquire(kNineMiBFloats, nullptr,
                [&](size_t n, const float*) {
                    ++created;
                    auto b = std::make_unique<MockBuffer>();
                    b->data.resize(n, 0.f);
                    return b;
                },
                [](sony2fuji::FilterBuffer&, size_t, const float*) {}));
        }
        checkPass(created == 24 && pool.idleFloats() == 0,
              "FilterBufferPool holds 24x9 MiB active buffers during wavelet peak without premature eviction");
        peak.clear();
        checkPass(pool.idleFloats() == 24 * kNineMiBFloats,
              "dropping peak leases turns 216 MiB into idle pool entries before trim");
        {
            // Pool-hit branch for a subsequent small 512x512 request must trim excess idle buffers too.
            auto small = pool.acquire(512 * 512, nullptr,
                [&](size_t n, const float*) {
                    ++created;
                    auto b = std::make_unique<MockBuffer>();
                    b->data.resize(n, 0.f);
                    return b;
                },
                [](sony2fuji::FilterBuffer&, size_t, const float*) {});
            checkPass(created == 24 && pool.idleFloats() <= kBudgetFloats,
                  "FilterBufferPool acquire() hit trims idle pool entries to <= 64 MiB");
        }
        // 调用边界上的修剪按最近调用峰值（216 MiB）保留，不再压回固定上限；渲染结束的 releaseIdle() 才收回。
        const size_t idleBeforeTrim = pool.idleFloats();
        pool.trimIdleToBudget();
        checkPass(pool.idleFloats() == idleBeforeTrim && pool.idleFloats() <= 24 * kNineMiBFloats,
              "FilterBufferPool trimIdleToBudget() keeps idle within the recent 216 MiB call peak");
        pool.releaseIdle();
        checkPass(pool.idleFloats() <= kBudgetFloats && pool.entryCount() <= 7,
              "FilterBufferPool releaseIdle() caps idle memory at <= 64 MiB after peak");
    }

    {
        // Regression Case (a): mixed-size hit where bestIndex > 0 has > 64 MiB idle buffers ahead of it
        // and an active inUse buffer right behind it; vector erase during trim must not alias inUse.
        constexpr size_t kOneMiBFloats = 1024 * 1024 / sizeof(float);
        sony2fuji::FilterBufferPool pool(kBudgetFloats);

        std::vector<sony2fuji::FilterBufferPtr> prefixLarge;
        prefixLarge.reserve(8);
        for (int i = 0; i < 8; ++i) {
            prefixLarge.push_back(pool.acquire(kNineMiBFloats, nullptr, createMockBuffer, writeMockBuffer)); // 8 * 9 MiB = 72 MiB > 64 MiB
        }
        std::vector<float> midInit(kOneMiBFloats, 1.25f);
        auto midSmall = pool.acquire(kOneMiBFloats, midInit.data(), createMockBuffer, writeMockBuffer);
        const sony2fuji::FilterBuffer* midRaw = &midSmall->underlying();

        std::vector<float> tailInit(kNineMiBFloats, 7.5f);
        auto inFlight = pool.acquire(kNineMiBFloats, tailInit.data(), createMockBuffer, writeMockBuffer);
        const sony2fuji::FilterBuffer* inFlightRaw = &inFlight->underlying();

        prefixLarge.clear();
        midSmall.reset();

        std::vector<float> reusedWrite(kOneMiBFloats, 3.75f);
        auto reused = pool.acquire(kOneMiBFloats, reusedWrite.data(), createMockBuffer, writeMockBuffer);
        const bool distinctFromInFlight = (&reused->underlying() == midRaw) &&
                                          (&reused->underlying() != inFlightRaw);
        auto& reusedMock = static_cast<MockBuffer&>(reused->underlying());
        auto& inFlightMock = static_cast<MockBuffer&>(inFlight->underlying());
        const bool readsMatch = reusedMock.data.size() == kOneMiBFloats &&
                                reusedMock.data[0] == 3.75f &&
                                inFlightMock.data.size() == kNineMiBFloats &&
                                inFlightMock.data[0] == 7.5f;
        // Write through reused Lease after acquire() and ensure dropping reused leaves inFlight intact.
        reusedMock.data[123] = 9.25f;
        reused.reset();
        pool.trimIdleToBudget();
        const bool writeIsolated = inFlightMock.data[123] == 7.5f && reusedMock.data[123] == 9.25f;
        checkPass(distinctFromInFlight && readsMatch && writeIsolated,
              "FilterBufferPool mixed-size hit (bestIndex > 0 before inUse tail) avoids aliasing in-flight buffer");
    }

    {
        // Regression Case (b): mixed-size hit where bestIndex is at the tail after > 64 MiB idle buffers;
        // vector erase during trim shifts the tail slot left and must not leave Lease pointing past end.
        constexpr size_t kOneMiBFloats = 1024 * 1024 / sizeof(float);
        sony2fuji::FilterBufferPool pool(kBudgetFloats);

        std::vector<sony2fuji::FilterBufferPtr> prefixLarge;
        prefixLarge.reserve(8);
        for (int i = 0; i < 8; ++i) {
            prefixLarge.push_back(pool.acquire(kNineMiBFloats, nullptr, createMockBuffer, writeMockBuffer)); // 72 MiB > 64 MiB
        }
        auto tailSmall = pool.acquire(kOneMiBFloats, nullptr, createMockBuffer, writeMockBuffer);
        const sony2fuji::FilterBuffer* tailRaw = &tailSmall->underlying();
        prefixLarge.clear();
        tailSmall.reset();

        std::vector<float> tailData(kOneMiBFloats, 4.5f);
        auto hit = pool.acquire(kOneMiBFloats, tailData.data(), createMockBuffer, writeMockBuffer);
        auto& hitMock = static_cast<MockBuffer&>(hit->underlying());
        const bool hitValid = (&hit->underlying() == tailRaw) && hitMock.data.size() == kOneMiBFloats &&
                              hitMock.data[0] == 4.5f && hitMock.data[kOneMiBFloats - 1] == 4.5f;
        const size_t idleWhileHeld = pool.idleFloats();
        hit.reset();
        const bool leaseReleased = pool.idleFloats() == idleWhileHeld + kOneMiBFloats;
        checkPass(hitValid && leaseReleased,
              "FilterBufferPool mixed-size hit at tail slot preserves valid Lease across trim");
    }

#ifdef RAWLAB_GLSLANG_PATH
    rawlabtest::resetGlesVmState();
    auto device = sony2fuji::createGlesFilterDevice();
    checkPass(device != nullptr, "createGlesFilterDevice succeeds for budget trim probe");
    if (!device) return;
    {
        auto scope = device->activate();
        std::vector<sony2fuji::FilterBufferPtr> peak;
        peak.reserve(24);
        for (int i = 0; i < 24; ++i) {
            peak.push_back(device->allocate(kNineMiBFloats));
        }
        checkPass(rawlabtest::glesVmLiveBufferBytes() >= 216ULL * 1024 * 1024,
              "GLES VM tracks 24x9 MiB = 216 MiB peak SSBO allocations");
        peak.clear();
        {
            auto small = device->allocate(512 * 512);
            checkPass(rawlabtest::glesVmLiveBufferBytes() <= 72ULL * 1024 * 1024 + 4096,
                  "GLES pool-hit acquire(512x512) trims excess idle SSBOs while context is bound");
        }
        device->trimPool();
        checkPass(rawlabtest::glesVmLiveBufferBytes() <= 216ULL * 1024 * 1024 + 4096,
              "GLES device->trimPool() keeps idle SSBO memory within the recent 216 MiB call peak (got " +
              std::to_string(rawlabtest::glesVmLiveBufferBytes()) + " bytes)");
        device->releaseIdleBuffers();
        checkPass(rawlabtest::glesVmLiveBufferBytes() <= 64ULL * 1024 * 1024 + 4096,
              "GLES device->releaseIdleBuffers() caps idle SSBO memory at <= 64 MiB (got " +
              std::to_string(rawlabtest::glesVmLiveBufferBytes()) + " bytes)");
    }
    const size_t createdBeforeRepeat = rawlabtest::glesVmStats().genBufferCalls;
    {
        auto scope = device->activate();
        std::vector<sony2fuji::FilterBufferPtr> peak;
        peak.reserve(24);
        for (int i = 0; i < 24; ++i) {
            peak.push_back(device->allocate(kNineMiBFloats));
        }
        peak.clear();
    }
    {
        // 下一次同样大小的调用直接复用 Binding 退出时保留的工作集，不再新建 SSBO。
        auto scope = device->activate();
        std::vector<sony2fuji::FilterBufferPtr> peak;
        peak.reserve(24);
        const size_t createdBefore = rawlabtest::glesVmStats().genBufferCalls;
        for (int i = 0; i < 24; ++i) {
            peak.push_back(device->allocate(kNineMiBFloats));
        }
        checkPass(rawlabtest::glesVmStats().genBufferCalls == createdBefore,
              "GLES repeated 24x9 MiB call reuses the SSBOs retained by the previous call");
        peak.clear();
    }
    checkPass(rawlabtest::glesVmStats().genBufferCalls > createdBeforeRepeat &&
                  rawlabtest::glesVmLiveBufferBytes() <= 216ULL * 1024 * 1024 + 4096,
          "GLES FilterContext Binding destructor keeps idle SSBOs within the recent call peak on exit");
    {
        sony2fuji::FilterExecutionContext renderContext;
        renderContext.device = std::move(device);
        sony2fuji::releaseIdleFilterBuffers(renderContext);
        checkPass(rawlabtest::glesVmLiveBufferBytes() <= 64ULL * 1024 * 1024 + 4096,
              "releaseIdleFilterBuffers() trims idle SSBOs to <= 64 MiB at render end");
        device = std::move(renderContext.device);
    }
    checkPass(rawlabtest::glesVmStats().deleteBuffersWithoutContextCalls == 0,
          "GLES pool glDeleteBuffers only runs while EGL context is active");
    {
        // Mixed-size tail hit on real GLES FilterDevice within single activate() scope.
        constexpr size_t kOneMiBFloats = 1024 * 1024 / sizeof(float);
        auto mixedDevice = sony2fuji::createGlesFilterDevice();
        checkPass(mixedDevice != nullptr, "createGlesFilterDevice succeeds for mixed-size tail probe");
        if (mixedDevice) {
            auto scope = mixedDevice->activate();
            std::vector<sony2fuji::FilterBufferPtr> prefixLarge;
            prefixLarge.reserve(8);
            for (int i = 0; i < 8; ++i) {
                prefixLarge.push_back(mixedDevice->allocate(kNineMiBFloats));
            }
            auto tailSmall = mixedDevice->allocate(kOneMiBFloats);
            prefixLarge.clear();
            tailSmall.reset();
            std::vector<float> pattern(kOneMiBFloats, 6.25f);
            std::vector<float> readback(kOneMiBFloats, 0.f);
            auto hit = mixedDevice->allocate(kOneMiBFloats);
            mixedDevice->write(*hit, kOneMiBFloats, pattern.data());
            mixedDevice->read(*hit, kOneMiBFloats, readback.data());
            checkPass(readback == pattern,
                  "GLES mixed-size tail allocate/write/read succeeds after prefix trim");
        }
    }
#endif
}

// allocate() 与 D3D11/GLES/Metal 后端一样经 FilterBufferPool 复用缓冲；计算是空操作，只统计新建次数。
class PooledCountingDevice final : public sony2fuji::FilterDevice {
public:
    size_t created = 0;
    size_t createdFloats = 0;

    std::unique_ptr<sony2fuji::FilterContext> activate() override { return std::make_unique<MockContext>(); }
    sony2fuji::FilterBufferPtr allocate(size_t count, const float* input = nullptr) override {
        return pool_.acquire(count, input,
            [this](size_t n, const float*) -> sony2fuji::FilterBufferPtr {
                ++created;
                createdFloats += n;
                return std::make_unique<sony2fuji::FilterBuffer>();
            },
            [](sony2fuji::FilterBuffer&, size_t, const float*) {});
    }
    void write(sony2fuji::FilterBuffer&, size_t, const float*) override {}
    void dispatch(sony2fuji::FilterParams, sony2fuji::FilterBuffer&, sony2fuji::FilterBuffer*,
                  sony2fuji::FilterBuffer&, sony2fuji::FilterBuffer*) override {}
    void read(sony2fuji::FilterBuffer&, size_t, float*) override {}
    void trimPool() override { pool_.trimIdleToBudget(); }
    void releaseIdleBuffers() override { pool_.releaseIdle(); }
    size_t idleFloats() const { return pool_.idleFloats(); }
    std::string createdText() const {
        return std::to_string(created) + " buffers, " +
            std::to_string(createdFloats * sizeof(float) / (1024 * 1024)) + " MiB";
    }

private:
    sony2fuji::FilterBufferPool pool_;
};

// G9M2 原尺寸：#929 的 100 MP 样张。
constexpr int kG9Width = 11552, kG9Height = 8672;
constexpr size_t kFixedIdleFloats = 16 * 1024 * 1024; // 64 MiB

// 每次调用像 runWithDevice 一样 activate → 滤波 → trimPool。
template <class Call>
void pooledCall(PooledCountingDevice& device, Call&& call) {
    auto scope = device.activate();
    call();
    device.trimPool();
}

void testChromaGuidedTileSequenceReusesPooledBuffers() {
    // 回放 chroma_denoise.cpp 模式 1 的引导滤波调用序列：按行分带（首带较矮），带内按列分块。
    namespace tiling = sony2fuji::denoise_tiling;
    constexpr int rows = tiling::kChromaRowsPerBand, bandHalo = tiling::kChromaBandHalo;
    constexpr int tile = tiling::kChromaGuidedTile, tileHalo = tiling::kChromaGuidedHalo;
    const size_t maxPixels = size_t(tile + 2 * tileHalo) * (rows + 2 * bandHalo);
    std::vector<float> guide(maxPixels * 3, 0.5f), source(maxPixels * 2, 0.f), output(maxPixels * 2, 0.f);
    PooledCountingDevice device;
    size_t calls = 0;
    bool allOk = true;
    for (int y = 0; y < kG9Height; y += rows) {
        const int end = std::min(kG9Height, y + rows);
        const int bandRows = std::min(kG9Height, end + bandHalo) - std::max(0, y - bandHalo);
        for (int x = 0; x < kG9Width; x += tile) {
            const int left = std::max(0, x - tileHalo);
            const int cols = std::min(kG9Width, x + tile + tileHalo) - left;
            pooledCall(device, [&] {
                allOk = sony2fuji::computeGuidedFilter(device, guide.data(), source.data(), cols, bandRows, 8, 0.05f,
                                                       output.data()) && allOk;
            });
            ++calls;
        }
    }
    checkPass(allOk && calls == 1088, "G9M2 chroma guided replay runs 1088 tile calls (got " +
              std::to_string(calls) + ")");
    // 只按固定上限、从最新项开始淘汰时这里新建 1922 个缓冲、累计约 25.8 GiB（#929 的约 4 GiB 显存锯齿）。
    checkPass(device.created <= 16,
              "FilterBufferPool reuses guided filter buffers across chroma bands (created " + device.createdText() + ")");
}

struct SwtPlane {
    int width;
    int height;
    int depth;
    size_t count() const { return size_t(width) * size_t(height); }
};

// wavelet_denoise.cpp Legacy 粗尺度（默认 coarse>0）：中心块 1024，亮度 4 层 halo 96，两个色度通道 6 层 halo 256。
// 只有 Legacy 走这条 SWT 路径；C5 及以后的版本走 EAW。
std::vector<SwtPlane> legacyCoarseSwtPlanes(int width, int height) {
    namespace tiling = sony2fuji::denoise_tiling;
    std::vector<SwtPlane> planes;
    const int center = tiling::kSwtCoarseTile;
    for (int y = 0; y < height; y += center) {
        for (int x = 0; x < width; x += center) {
            const int w = std::min(center, width - x), h = std::min(center, height - y);
            for (int c = 0; c < 3; ++c) {
                const bool coarse = c != 0;
                const int halo = coarse ? tiling::kSwtCoarseHalo : tiling::kSwtHalo;
                const int depth = coarse ? tiling::kSwtCoarseLevels : tiling::kSwtLevels;
                planes.push_back({tiling::waveletTileExtent(w, halo, 1 << depth),
                                  tiling::waveletTileExtent(h, halo, 1 << depth), depth});
            }
        }
    }
    return planes;
}

void testLegacyWaveletComputeSequenceReusesPooledBuffers() {
    // D3D11/GLES：真实 computeWaveletFilter 一次同时借 5 + (1 + 3 * 层数) 个等大缓冲
    // （6 层时 24 个约 9 MiB，远超 64 MiB 固定上限），亮度 4 层与色度 6 层交替。
    const auto planes = legacyCoarseSwtPlanes(kG9Width, kG9Height);
    size_t maxCount = 0;
    for (const auto& plane : planes) maxCount = std::max(maxCount, plane.count());
    std::vector<float> input(maxCount, 0.25f), output(maxCount, 0.f);
    PooledCountingDevice device;
    bool allOk = true;
    for (const auto& plane : planes) {
        sony2fuji::WaveletFilterSettings settings;
        settings.depth = plane.depth;
        settings.processingVersion = sony2fuji::ProcessingVersion::Legacy;
        std::fill(std::begin(settings.sigma), std::end(settings.sigma), 1.f);
        std::fill(std::begin(settings.thresholdScale), std::end(settings.thresholdScale), 1.f);
        pooledCall(device, [&] {
            allOk = sony2fuji::computeWaveletFilter(device, input.data(), plane.width, plane.height, settings,
                                                    output.data()) && allOk;
        });
    }
    checkPass(allOk && planes.size() == 324, "G9M2 Legacy coarse wavelet replay runs 324 plane calls (got " +
              std::to_string(planes.size()) + ")");
    // 只按固定上限淘汰时新建 5673 个缓冲（先淘汰最小时 4874 个）、累计约 44 GiB。
    checkPass(device.created <= 48,
              "FilterBufferPool keeps the D3D11/GLES Legacy wavelet working set across tiles (created " +
              device.createdText() + ")");
    const size_t retained = device.idleFloats();
    {
        auto scope = device.activate();
        device.releaseIdleBuffers();
    }
    checkPass(retained > kFixedIdleFloats && device.idleFloats() <= kFixedIdleFloats,
              "releaseIdleBuffers() returns the retained wavelet working set (" +
              std::to_string(retained * sizeof(float) / (1024 * 1024)) + " MiB) to the 64 MiB idle budget");
}

void testLegacyWaveletMetalSequenceReusesPooledBuffers() {
    // Metal：metal_denoise.mm runWavelet 一次借 source/low/high/energy 四个平面和一个 (1 + 3 * 层数) 倍的
    // 子带缓冲（6 层时约 171 MiB）。该文件是 Objective-C++，这里按同样的借用顺序回放。
    PooledCountingDevice device;
    for (const auto& plane : legacyCoarseSwtPlanes(kG9Width, kG9Height)) {
        pooledCall(device, [&] {
            const size_t count = plane.count();
            auto source = device.allocate(count), low = device.allocate(count), high = device.allocate(count);
            auto energy = device.allocate(count), bands = device.allocate(count * size_t(1 + 3 * plane.depth));
        });
    }
    // 只按固定上限、从最新项开始淘汰时新建 332 个；先淘汰最小时 1599 个。
    checkPass(device.created <= 12,
              "FilterBufferPool keeps the Metal Legacy wavelet working set across tiles (created " +
              device.createdText() + ")");
}

void testFilterBufferPoolRetentionDecays() {
    // 一次 216 MiB 的调用之后，最近 kRecentCalls 次调用都很小时空闲量回到固定上限，不必等渲染结束。
    PooledCountingDevice device;
    constexpr size_t kNineMiBFloats = 9 * 1024 * 1024 / sizeof(float);
    pooledCall(device, [&] {
        std::vector<sony2fuji::FilterBufferPtr> held;
        for (int i = 0; i < 24; ++i) held.push_back(device.allocate(kNineMiBFloats));
    });
    const size_t afterPeak = device.idleFloats();
    for (size_t i = 0; i < sony2fuji::FilterBufferPool::kRecentCalls; ++i) {
        pooledCall(device, [&] { auto small = device.allocate(1024); });
    }
    checkPass(afterPeak == 24 * kNineMiBFloats && device.idleFloats() <= kFixedIdleFloats,
              "FilterBufferPool keeps a 216 MiB working set for the next call, then decays to <= 64 MiB idle after " +
              std::to_string(sony2fuji::FilterBufferPool::kRecentCalls) + " small calls");
}

void testFilterBufferPoolConcurrentAcquireReleaseAndTrim() {
    constexpr size_t kBudgetFloats = 8192;
    constexpr size_t kSizes[] = {256, 1024, 2048, 4096};
    sony2fuji::FilterBufferPool pool(kBudgetFloats);

    constexpr int kWorkers = 4;
    constexpr int kIterations = 120;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::atomic<bool> done{false};
    std::atomic<size_t> payloadMismatches{0};

    std::vector<std::thread> workers;
    workers.reserve(kWorkers);
    for (int w = 0; w < kWorkers; ++w) {
        workers.emplace_back([&, w] {
            ready.fetch_add(1, std::memory_order_acq_rel);
            while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
            for (int iter = 0; iter < kIterations; ++iter) {
                const bool earlyReturn = (iter % 5 == 0);
                std::vector<sony2fuji::FilterBufferPtr> held;
                std::vector<std::pair<size_t, float>> expected;
                const int count = earlyReturn ? 2 : 4;
                held.reserve(static_cast<size_t>(count));
                expected.reserve(static_cast<size_t>(count));
                for (int k = 0; k < count; ++k) {
                    const size_t n = kSizes[size_t(w + iter + k) % 4];
                    const float marker = static_cast<float>(w * 10000 + iter * 10 + k + 1);
                    std::vector<float> init(n, marker);
                    auto lease = pool.acquire(n, init.data(), createMockBuffer, writeMockBuffer);
                    if (!lease) {
                        payloadMismatches.fetch_add(1, std::memory_order_relaxed);
                        continue;
                    }
                    held.push_back(std::move(lease));
                    expected.push_back({n, marker});
                }
                std::this_thread::yield();
                for (size_t k = 0; k < held.size(); ++k) {
                    const auto& mock = static_cast<const MockBuffer&>(held[k]->underlying());
                    if (mock.data.size() < expected[k].first ||
                        mock.data[0] != expected[k].second ||
                        mock.data[expected[k].first - 1] != expected[k].second) {
                        payloadMismatches.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                held.clear();
                if (!earlyReturn) pool.trimIdleToBudget();
            }
        });
    }

    std::thread releaser([&] {
        while (!go.load(std::memory_order_acquire)) std::this_thread::yield();
        while (!done.load(std::memory_order_acquire)) {
            pool.releaseIdle();
            (void)pool.idleFloats();
            (void)pool.idleBudgetFloats();
            (void)pool.entryCount();
            std::this_thread::yield();
        }
    });

    while (ready.load(std::memory_order_acquire) < kWorkers) std::this_thread::yield();
    go.store(true, std::memory_order_release);
    for (auto& t : workers) t.join();
    done.store(true, std::memory_order_release);
    releaser.join();

    pool.releaseIdle();
    const bool idleBounded = pool.idleFloats() <= kBudgetFloats;

    // A Lease destroyed after its FilterBufferPool goes out of scope must not dangle.
    sony2fuji::FilterBufferPtr outlived;
    {
        sony2fuji::FilterBufferPool ephemeral(1024);
        std::vector<float> init(128, 3.5f);
        outlived = ephemeral.acquire(128, init.data(), createMockBuffer, writeMockBuffer);
    }
    const bool outlivedIntact = outlived &&
        static_cast<const MockBuffer&>(outlived->underlying()).data.size() == 128 &&
        static_cast<const MockBuffer&>(outlived->underlying()).data[0] == 3.5f;
    outlived.reset();

    // A null create() result must return nullptr without inserting a broken entry into the pool.
    sony2fuji::FilterBufferPool failingPool(1024);
    auto failedLease = failingPool.acquire(
        64, nullptr,
        [](size_t, const float*) -> sony2fuji::FilterBufferPtr { return nullptr; },
        writeMockBuffer);
    const bool nullCreateClean = !failedLease && failingPool.entryCount() == 0 && failingPool.idleFloats() == 0;

    checkPass(payloadMismatches.load() == 0 && idleBounded && outlivedIntact && nullCreateClean,
              "FilterBufferPool concurrent acquire/release/trim/releaseIdle is race-free and isolated (mismatches=" +
              std::to_string(payloadMismatches.load()) + ")");
}

void testFilterRenderRegistryAcrossThreads() {
    // 阶段结束只在没有别的渲染进行时收回进程级设备：本线程自己的渲染不算别的，
    // 另一个线程上的渲染算；两个渲染里只有最后结束的那个让登记清零。
    sony2fuji::beginFilterRender();
    const bool ownOnly = !sony2fuji::otherFilterRendersActive();
    std::promise<bool> otherSawMain;
    std::promise<void> otherStarted, mainChecked;
    std::promise<bool> otherEndedLast;
    std::thread other([&] {
        otherSawMain.set_value(sony2fuji::otherFilterRendersActive());
        sony2fuji::beginFilterRender();
        otherStarted.set_value();
        mainChecked.get_future().wait();
        otherEndedLast.set_value(sony2fuji::endFilterRender());
    });
    otherStarted.get_future().wait();
    const bool mainSawOther = sony2fuji::otherFilterRendersActive();
    mainChecked.set_value();
    const bool otherLast = otherEndedLast.get_future().get();
    other.join();
    const bool aloneAgain = !sony2fuji::otherFilterRendersActive();
    const bool mainLast = sony2fuji::endFilterRender();
    checkPass(ownOnly && otherSawMain.get_future().get() && mainSawOther && !otherLast && aloneAgain && mainLast,
              "Filter render registry: own render is not 'other', a concurrent render is, and only the last end clears it");
}

} // namespace

int main() {
    {
        sony2fuji::DeviceRetry retry;
        sony2fuji::DeviceRetry::Clock::time_point now{};
        checkPass(retry.ready(now), "A new device may initialize immediately");
        for (int delay : {100, 200, 400, 800, 1600, 3200, 6400, 6400}) {
            retry.failed(now);
            now += std::chrono::milliseconds(delay - 1);
            checkPass(!retry.ready(now), "Failed device stays in exponential cooldown");
            now += std::chrono::milliseconds(1);
            checkPass(retry.ready(now), "Failed device retries at its deadline");
        }
        retry.succeeded();
        retry.failed(now);
        checkPass(retry.ready(now + std::chrono::milliseconds(100)), "Successful work resets the failure streak");
    }
    testFilterBufferPoolConcurrentAcquireReleaseAndTrim();
    testImageFilterBandAndScratchReuse();
    testDetailFilterCopiesAndAtomicity();
    testGlesDenoiseBufferPooling();
    testFilterBufferPoolBudgetAndGlesContextTrim();
    testChromaGuidedTileSequenceReusesPooledBuffers();
    testLegacyWaveletComputeSequenceReusesPooledBuffers();
    testLegacyWaveletMetalSequenceReusesPooledBuffers();
    testFilterBufferPoolRetentionDecays();
    testFilterRenderRegistryAcrossThreads();
    if (rawlab::test::failureCount() != 0) {
        std::cerr << rawlab::test::failureCount() << " checkPass(s) failed\n";
        return 1;
    }
    return 0;
}
