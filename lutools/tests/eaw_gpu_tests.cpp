#include "domain/effects/wavelet_denoise.h"
#include "backends/gpu/common/compute_denoise.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/eaw_gpu.h"
#include "native_gpu_test_support.h"
#include "sony2fuji/ffi/sony2fuji_c.h"

#ifdef SONY2FUJI_ENABLE_METAL  // gpu-portability: metal-only .metallibarchive cache check
#include <TargetConditionals.h>
#include <mach/mach.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using sony2fuji::ImageData;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

ImageData makeNoisyFixture(int w, int h, uint32_t seed) {
    ImageData image(w, h);
    std::mt19937 rng(seed);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float base = x < w / 3 ? 0.08f : (x < (2 * w) / 3 ? 0.18f : 0.65f);
            const float sigma = std::sqrt(0.002f * base + 0.00002f);
            image.at(x, y) = {
                base + sigma * noise(rng),
                base + sigma * noise(rng),
                base + sigma * noise(rng)
            };
        }
    }
    return image;
}

float maxAbsDiff(const ImageData& a, const ImageData& b) {
    require(a.width == b.width && a.height == b.height && a.pixels.size() == b.pixels.size(),
            "image dimensions mismatch");
    float maxDiff = 0.0f;
    for (size_t i = 0; i < a.pixels.size(); ++i) {
        maxDiff = std::max(maxDiff, std::abs(a.pixels[i].r - b.pixels[i].r));
        maxDiff = std::max(maxDiff, std::abs(a.pixels[i].g - b.pixels[i].g));
        maxDiff = std::max(maxDiff, std::abs(a.pixels[i].b - b.pixels[i].b));
    }
    return maxDiff;
}

void testMultiTileSeamParityAndCacheReuse() {
    const ImageData src = makeNoisyFixture(1089, 577, 20261204);
    const sony2fuji::WaveletDenoiseOptions opts1{true, 35.0f, 65.0f, 80.0f, sony2fuji::ProcessingVersion::C5V2};
    const sony2fuji::WaveletDenoiseOptions opts2{true, 70.0f, 25.0f, 40.0f, sony2fuji::ProcessingVersion::C5V2};

    ImageData cpu1 = src, cpu2 = src;
    sony2fuji::WaveletDenoiseDiagnostics diag{};
    require(sony2fuji::applyWaveletDenoise(cpu1, opts1, &diag, sony2fuji::GpuMode::Off) ==
            sony2fuji::ErrorCode::Success && diag.applied && !diag.gpuUsed,
            "CPU C5 multi-tile baseline 1");
    require(sony2fuji::applyWaveletDenoise(cpu2, opts2, &diag, sony2fuji::GpuMode::Off) ==
            sony2fuji::ErrorCode::Success && diag.applied && !diag.gpuUsed,
            "CPU C5 multi-tile baseline 2");

    ImageData gpu1 = src, gpu2 = src;
    sony2fuji::WaveletDenoiseAnalysisCache cache;
    sony2fuji::WaveletDenoiseDiagnostics d1{}, d2{};
    require(sony2fuji::applyWaveletDenoise(gpu1, opts1, &d1, sony2fuji::GpuMode::Force, &cache, "multi-tile-c5") ==
            sony2fuji::ErrorCode::Success && d1.applied && d1.gpuUsed && !d1.analysisReused,
            "GPU C5 Force multi-tile cold run");
    require(sony2fuji::applyWaveletDenoise(gpu2, opts2, &d2, sony2fuji::GpuMode::Force, &cache, "multi-tile-c5") ==
            sony2fuji::ErrorCode::Success && d2.applied && d2.gpuUsed && d2.analysisReused && d2.coarseAnalysisReused,
            "GPU C5 Force multi-tile warm cache reuse");

    const float diff1 = maxAbsDiff(cpu1, gpu1);
    const float diff2 = maxAbsDiff(cpu2, gpu2);
    std::cout << "C5 GPU multi-tile parity: cold=" << diff1 << ", warm=" << diff2 << "\n";
    require(diff1 < 2e-6f, "GPU C5 multi-tile cold parity < 2e-6 NORM_INF");
    require(diff2 < 2e-6f, "GPU C5 multi-tile warm parity < 2e-6 NORM_INF");

    ImageData offAfterGpu = src;
    sony2fuji::WaveletDenoiseDiagnostics dOff{};
    require(sony2fuji::applyWaveletDenoise(offAfterGpu, opts2, &dOff, sony2fuji::GpuMode::Off, &cache, "multi-tile-c5") ==
            sony2fuji::ErrorCode::Success && dOff.applied && !dOff.gpuUsed && dOff.analysisReused && dOff.coarseAnalysisReused,
            "CPU Off reuses GPU-populated C5 analysis cache");
    require(maxAbsDiff(cpu2, offAfterGpu) < 2e-6f, "CPU Off reusing GPU analysis matches fresh CPU");
}

// 超过 64 MiB 的图像在 GLES 和 D3D11 上逐块写同一个缓冲。显卡还在读时被覆盖的话，每次结果都不同，也和处理器对不上。
void testTiledUploadIsStableOnLargeImages() {
    const ImageData src = makeNoisyFixture(2600, 2200, 20261230);
    const sony2fuji::WaveletDenoiseOptions options{true, 30.0f, 10.0f, 0.0f, sony2fuji::ProcessingVersion::C5V2};
    ImageData cpu = src;
    require(sony2fuji::applyWaveletDenoise(cpu, options, nullptr, sony2fuji::GpuMode::Off) ==
            sony2fuji::ErrorCode::Success, "CPU reference for the large image");
    float worst = 0.0f;
    for (int i = 0; i < 4; ++i) {
        sony2fuji::FilterExecutionContext context;
        sony2fuji::ScopedFilterContext scope(&context);
        ImageData gpu = src;
        sony2fuji::WaveletDenoiseDiagnostics diag{};
        require(sony2fuji::applyWaveletDenoise(gpu, options, &diag, sony2fuji::GpuMode::Force) ==
                sony2fuji::ErrorCode::Success && diag.applied && diag.gpuUsed, "GPU C5 Force on the large image");
        worst = std::max(worst, maxAbsDiff(cpu, gpu));
    }
    std::cout << "C5 GPU large image parity: worst of 4 runs=" << worst << "\n";
    require(worst < 1e-5f, "every GPU run on the large image matches the CPU");
}

void testConcurrentScopedFilterContexts() {
    const ImageData src = makeNoisyFixture(320, 240, 7711);
    const sony2fuji::WaveletDenoiseOptions opts{true, 45.0f, 60.0f, 50.0f, sony2fuji::ProcessingVersion::C5V2};
    ImageData cpuRef = src;
    require(sony2fuji::applyWaveletDenoise(cpuRef, opts, nullptr, sony2fuji::GpuMode::Off) ==
            sony2fuji::ErrorCode::Success, "CPU reference for concurrency check");

    ImageData outA = src, outB = src;
    bool okA = false, okB = false;
    std::thread tA([&]() {
        sony2fuji::FilterExecutionContext ctx;
        sony2fuji::ScopedFilterContext scope(&ctx);
        sony2fuji::WaveletDenoiseDiagnostics d{};
        okA = (sony2fuji::applyWaveletDenoise(outA, opts, &d, sony2fuji::GpuMode::Force) ==
               sony2fuji::ErrorCode::Success) && d.applied && d.gpuUsed;
    });
    std::thread tB([&]() {
        sony2fuji::FilterExecutionContext ctx;
        sony2fuji::ScopedFilterContext scope(&ctx);
        sony2fuji::WaveletDenoiseDiagnostics d{};
        okB = (sony2fuji::applyWaveletDenoise(outB, opts, &d, sony2fuji::GpuMode::Force) ==
               sony2fuji::ErrorCode::Success) && d.applied && d.gpuUsed;
    });
    tA.join();
    tB.join();
    require(okA && okB, "Concurrent ScopedFilterContext C5 GPU runs succeeded");
    require(maxAbsDiff(outA, outB) == 0.0f, "Concurrent C5 GPU outputs are deterministic");
    require(maxAbsDiff(cpuRef, outA) < 2e-6f, "Concurrent C5 GPU parity < 2e-6 NORM_INF");
}

void testLowNoiseBypassAndPipelineParity() {
    ImageData clean(256, 256);
    for (auto& p : clean.pixels) p = {0.18f, 0.18f, 0.18f};
    const sony2fuji::WaveletDenoiseOptions opts{true, 50.0f, 50.0f, 50.0f, sony2fuji::ProcessingVersion::C5V2};
    sony2fuji::WaveletDenoiseDiagnostics dLow{};
    require(sony2fuji::applyWaveletDenoise(clean, opts, &dLow, sony2fuji::GpuMode::Force) ==
            sony2fuji::ErrorCode::Success && !dLow.applied && !dLow.gpuUsed &&
            dLow.outcome == sony2fuji::WaveletDenoiseOutcome::LowNoise,
            "LowNoise bypasses cleanly even under Force without claiming GPU work");

    constexpr uint32_t w = 259, h = 257;
    std::mt19937 rng(918273);
    std::normal_distribution<float> noise(46.0f, 5.0f);
    std::vector<uint8_t> rgb8(size_t(w) * h * 3u);
    for (auto& b : rgb8) b = static_cast<uint8_t>(std::clamp(std::lround(noise(rng)), 0l, 255l));

    auto runSession = [&](sony2fuji_gpu_mode mode, sony2fuji_output_format fmt, sony2fuji_render_backend expectedBackend) {
        sony2fuji_session* s = nullptr;
        require(sony2fuji_session_create(&s) == SONY2FUJI_STATUS_OK, "create session");
        require(sony2fuji_session_set_processing_version(s, SONY2FUJI_PROCESSING_BASIC_V3) == SONY2FUJI_STATUS_OK,
                "set BasicV3");
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(gpu), mode};
        require(sony2fuji_session_set_gpu_config(s, &gpu) == SONY2FUJI_STATUS_OK, "set gpu mode");
        sony2fuji_wavelet_denoise_config wcfg{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION, sizeof(wcfg), 1, 40.0f, 60.0f, 75.0f};
        require(sony2fuji_session_set_wavelet_denoise(s, &wcfg) == SONY2FUJI_STATUS_OK, "set C5 wavelet");

        sony2fuji_request req{};
        req.version = SONY2FUJI_REQUEST_VERSION;
        req.struct_size = sizeof(req);
        req.input_type = SONY2FUJI_INPUT_BUFFER;
        req.input_pixels = rgb8.data();
        req.input_width = w;
        req.input_height = h;
        req.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
        req.input_color_space = SONY2FUJI_COLOR_SRGB;
        req.input_is_linear = 1;
        req.wb_mode = SONY2FUJI_WB_CAMERA;
        req.temperature = 6500.0f;
        req.brightness = 1.0f;
        req.contrast = 1.0f;
        req.saturation = 1.0f;
        req.intent = SONY2FUJI_INTENT_FINAL;
        req.size_mode = SONY2FUJI_SIZE_NATIVE;
        req.output_target = SONY2FUJI_TARGET_BUFFER;
        req.output_format = fmt;

        sony2fuji_buffer out{};
        require(sony2fuji_process(s, &req, &out) == SONY2FUJI_STATUS_OK, "process C5 pipeline");
        require(sony2fuji_session_get_last_backend(s) == expectedBackend, "expected backend recorded");
        require(sony2fuji_session_get_gpu_fallback_reason(s) == SONY2FUJI_GPU_FALLBACK_NONE,
                "no fallback reason on success");
        const auto* ptr = static_cast<const uint8_t*>(out.data);
        std::vector<uint8_t> bytes(ptr, ptr + out.size_bytes);
        sony2fuji_release_buffer(&out);
        sony2fuji_session_destroy(s);
        return bytes;
    };

    for (auto fmt : {SONY2FUJI_OUTPUT_RGB8, SONY2FUJI_OUTPUT_RGBA8}) {
        const auto cpu = runSession(SONY2FUJI_GPU_OFF, fmt, SONY2FUJI_BACKEND_CPU);
        const auto gpuForce = runSession(SONY2FUJI_GPU_FORCE, fmt, rawlabtest::nativeBackend);
        const auto gpuAuto = runSession(SONY2FUJI_GPU_AUTO, fmt, rawlabtest::nativeBackend);
        require(cpu.size() == gpuForce.size() && cpu.size() == gpuAuto.size(), "C ABI output size matches");
        int maxDnForce = 0, maxDnAuto = 0;
        for (size_t i = 0; i < cpu.size(); ++i) {
            maxDnForce = std::max(maxDnForce, std::abs(int(cpu[i]) - int(gpuForce[i])));
            maxDnAuto = std::max(maxDnAuto, std::abs(int(cpu[i]) - int(gpuAuto[i])));
        }
        std::cout << "Pipeline C5 RGB/RGBA8 maxDN Force=" << maxDnForce << ", Auto=" << maxDnAuto << "\n";
        require(maxDnForce <= 2 && maxDnAuto <= 2, "Pipeline C5 GPU vs CPU within 2 DN");
    }
}

#ifdef SONY2FUJI_ENABLE_METAL  // gpu-portability: metal-only .metallibarchive cache check
void testMetalArchiveCache() {
    const std::filesystem::path archiveDir = std::filesystem::current_path() / "eaw_metal_archive_tmp";
    std::error_code ec;
    std::filesystem::remove_all(archiveDir, ec);
    std::filesystem::create_directories(archiveDir, ec);
    const char* prev = std::getenv("RAWLAB_METAL_ARCHIVE_DIR");
    const std::string prevCopy = prev ? prev : "";
    const bool hadPrev = prev != nullptr;
    setenv("RAWLAB_METAL_ARCHIVE_DIR", archiveDir.string().c_str(), 1);
    {
        auto dev1 = sony2fuji::createMetalEawDevice();
        require(dev1 && dev1->maxBufferFloats() > 0, "Metal EAW device 1 initialized");
        auto dev2 = sony2fuji::createMetalEawDevice();
        require(dev2 && dev2->maxBufferFloats() > 0, "Metal EAW device 2 initialized");
    }
    if (hadPrev) setenv("RAWLAB_METAL_ARCHIVE_DIR", prevCopy.c_str(), 1);
    else unsetenv("RAWLAB_METAL_ARCHIVE_DIR");
    std::filesystem::remove_all(archiveDir, ec);
}

size_t memoryFootprint() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    require(task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS,
            "read memory footprint");
    return static_cast<size_t>(info.phys_footprint);
}

// 命令行批量导出没有外层自动回收池；每张照片用完后，整图大小的显卡缓冲必须真正释放。
void testFullImageBuffersAreReleasedWithoutOuterPool() {
    const ImageData src = makeNoisyFixture(3000, 2000, 20261229);
    const size_t imageBytes = src.pixels.size() * sizeof(src.pixels[0]);
    const sony2fuji::WaveletDenoiseOptions options{true, 0.0f, 10.0f, 0.0f, sony2fuji::ProcessingVersion::BasicV5};
    const auto renderOnePhoto = [&] {
        sony2fuji::FilterExecutionContext context;
        sony2fuji::ScopedFilterContext scope(&context);
        ImageData image = src;
        sony2fuji::WaveletDenoiseDiagnostics diag{};
        require(sony2fuji::applyWaveletDenoise(image, options, &diag, sony2fuji::GpuMode::Force) ==
                sony2fuji::ErrorCode::Success && diag.applied && diag.gpuUsed, "GPU denoise of one photo");
    };
    for (int i = 0; i < 2; ++i) renderOnePhoto();
    const size_t before = memoryFootprint();
    for (int i = 0; i < 8; ++i) renderOnePhoto();
    const size_t after = memoryFootprint();
    const size_t growth = after > before ? after - before : 0;
    std::cout << "Eight photos footprint growth MB=" << growth / 1048576 << ", one image MB=" << imageBytes / 1048576 << "\n";
    require(growth < imageBytes * 3, "full-image GPU buffers are released after each photo");
}
#endif

}

int main() {
    try {
        if (!sony2fuji::eawGpuAvailable() || !rawlabtest::nativeGpuAvailable()) {
            std::cout << "SKIP eaw_gpu_tests: native GPU unavailable\n";
            return 77;
        }
        testMultiTileSeamParityAndCacheReuse();
        testTiledUploadIsStableOnLargeImages();
        testConcurrentScopedFilterContexts();
        testLowNoiseBypassAndPipelineParity();
#ifdef SONY2FUJI_ENABLE_METAL  // gpu-portability: metal-only .metallibarchive cache check
        testMetalArchiveCache();
        testFullImageBuffersAreReleasedWithoutOuterPool();
#endif
        std::cout << "PASS: eaw_gpu_tests\n";
        return 0;
    } catch (const std::exception& err) {
        std::cerr << "FAIL: " << err.what() << "\n";
        return 1;
    }
}
