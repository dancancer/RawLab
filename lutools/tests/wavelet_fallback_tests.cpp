#include "domain/effects/wavelet_cache.h"
#include "backends/gpu/common/denoise.h"
#include "backends/gpu/common/eaw_gpu.h"
#include "backends/gpu/common/filter_render_scope.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

static std::atomic<int> failures{0};
static std::atomic<int> standaloneFilterReleases{0};
static std::atomic<int> standaloneEawReleases{0};

namespace sony2fuji {
bool gpuWaveletFilter(const float*, int, int, const WaveletFilterSettings&, float*) {
    ++failures;
    return false;
}
bool gpuGuidedFilter(const float*, const float*, int, int, int, float, float*) { return false; }
bool gpuPhotoEffects(ImageData&, const PhotoEffectsOptions&, const SubRectMap&, bool) { return false; }
bool gpuDetailFilter(ImageData&, float, float, bool) { return false; }
bool gpuFilmOptics(ImageData&, const FilmOpticsOptions&, const FilmOpticsField*, const SubRectMap&, bool) { return false; }
bool gpuCaptureSharpening(const CaptureSharpeningGpuRequest&, CaptureSharpeningGpuResult*, void*) { return false; }
bool eawGpuAvailable() { return false; }
bool gpuEawAnalyze(const float*, int, int, const EawGpuModel&, const EawGpuPatch*, int,
                   const float[3], EawPatchSigmaFn, EawGpuAnalysis&, int) {
    ++failures;
    return false;
}
bool gpuEawFilter(const float*, int, int, const EawGpuModel&, const float[3],
                  const float[6][3], float*) {
    ++failures;
    return false;
}
void releaseIdleStandaloneFilterBuffers() noexcept { ++standaloneFilterReleases; }
void releaseIdleStandaloneEawBuffers() noexcept { ++standaloneEawReleases; }
void releaseIdleFilterBuffersAfterStage() noexcept {}
void releaseIdleEawBuffersAfterStage() noexcept {}
}

static int releaseWiring() {
    std::vector<uint8_t> rgb8(64 * 48 * 3);
    for (size_t i = 0; i < rgb8.size(); ++i) rgb8[i] = static_cast<uint8_t>((i * 37) & 0xff);
    sony2fuji_request request{};
    request.version=SONY2FUJI_REQUEST_VERSION; request.struct_size=sizeof(request);
    request.input_type=SONY2FUJI_INPUT_BUFFER; request.input_pixels=rgb8.data();
    request.input_width=64; request.input_height=48;
    request.input_pixel_format=SONY2FUJI_PIXEL_RGB8; request.input_color_space=SONY2FUJI_COLOR_SRGB;
    request.temperature=6500; request.brightness=request.contrast=request.saturation=1;
    request.wb_mode=SONY2FUJI_WB_CAMERA; request.intent=SONY2FUJI_INTENT_FINAL;
    request.size_mode=SONY2FUJI_SIZE_NATIVE;
    request.output_target=SONY2FUJI_TARGET_BUFFER; request.output_format=SONY2FUJI_OUTPUT_RGB8;
    sony2fuji_session* session=nullptr;
    assert(sony2fuji_session_create(&session)==SONY2FUJI_STATUS_OK);
    sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION,sizeof(gpu),SONY2FUJI_GPU_OFF};
    assert(sony2fuji_session_set_gpu_config(session,&gpu)==SONY2FUJI_STATUS_OK);
    auto render=[&]() {
        sony2fuji_buffer buffer{};
        assert(sony2fuji_process(session,&request,&buffer)==SONY2FUJI_STATUS_OK);
        assert(buffer.data && buffer.size_bytes>0);
        sony2fuji_release_buffer(&buffer);
    };
    auto expectReleases=[](int expected, const char* step) {
        if (standaloneFilterReleases!=expected || standaloneEawReleases!=expected) {
            std::cerr << "FAIL render_filter_release " << step << ": filter=" << standaloneFilterReleases
                      << " eaw=" << standaloneEawReleases << " expected=" << expected << '\n';
            std::exit(1);
        }
    };
    render();
    expectReleases(1, "single render");
    render();
    expectReleases(2, "second render");

    std::mutex mutex;
    std::condition_variable changed;
    bool started=false, finish=false;
    std::thread background([&] {
        sony2fuji::FilterRenderScope scope(nullptr);
        std::unique_lock<std::mutex> lock(mutex);
        started=true;
        changed.notify_all();
        changed.wait(lock, [&] { return finish; });
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return started; });
    }
    render();
    expectReleases(2, "render overlapping a background render");
    {
        std::lock_guard<std::mutex> lock(mutex);
        finish=true;
    }
    changed.notify_all();
    background.join();
    expectReleases(3, "background render ended last");
    render();
    expectReleases(4, "render after overlap");
    sony2fuji_session_destroy(session);
    std::cout << "PASS: render end releases process-level filter devices once, only after the last render\n";

    // Auto ROI GPU failure falling back to CPU must cache the CPU wavelet tile under Auto
    // so subsequent post-denoise drags hit the ROI cache instead of retrying GPU + CPU every drag.
    {
        const int roiW = 320, roiH = 240;
        std::vector<uint8_t> roiRgb(size_t(roiW) * size_t(roiH) * 3u);
        for (int y = 0; y < roiH; ++y) {
            for (int x = 0; x < roiW; ++x) {
                const uint32_t base = static_cast<uint32_t>(40 + ((x / 64) * 35 + (y / 64) * 28));
                uint32_t h = (uint32_t(x) * 2654435761u) ^ (uint32_t(y) * 2246822519u) ^ 19u;
                h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15;
                for (int c = 0; c < 3; ++c) {
                    const int n = static_cast<int>(((h >> (c * 8)) & 31u)) - 15;
                    const int v = static_cast<int>(base) + n;
                    roiRgb[(size_t(y) * roiW + x) * 3u + c] = static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
                }
            }
        }
        auto makeRoiReq = [&](float exposureEv) {
            sony2fuji_request r{};
            r.version = SONY2FUJI_REQUEST_VERSION; r.struct_size = sizeof(r);
            r.input_type = SONY2FUJI_INPUT_BUFFER; r.input_pixels = roiRgb.data();
            r.input_width = roiW; r.input_height = roiH;
            r.input_pixel_format = SONY2FUJI_PIXEL_RGB8; r.input_color_space = SONY2FUJI_COLOR_SRGB;
            r.temperature = 6500; r.brightness = 1; r.contrast = 1; r.saturation = 1;
            r.exposure_ev = exposureEv;
            r.wb_mode = SONY2FUJI_WB_CAMERA; r.intent = SONY2FUJI_INTENT_PREVIEW;
            r.size_mode = SONY2FUJI_SIZE_NATIVE; r.preview_long_edge = 1600;
            r.output_target = SONY2FUJI_TARGET_BUFFER; r.output_format = SONY2FUJI_OUTPUT_RGB8;
            return r;
        };
        auto createRoiSession = [](sony2fuji_gpu_mode mode) {
            sony2fuji_session* s = nullptr;
            assert(sony2fuji_session_create(&s) == SONY2FUJI_STATUS_OK);
            sony2fuji_gpu_config g{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(g), mode};
            assert(sony2fuji_session_set_gpu_config(s, &g) == SONY2FUJI_STATUS_OK);
            assert(sony2fuji_session_set_processing_version(s, SONY2FUJI_PROCESSING_BASIC_V5) == SONY2FUJI_STATUS_OK);
            sony2fuji_wavelet_denoise_config w{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION, sizeof(w), 1, 0, 10, 0};
            assert(sony2fuji_session_set_wavelet_denoise(s, &w) == SONY2FUJI_STATUS_OK);
            sony2fuji_viewport_roi roi{sizeof(roi), 1, 0.1, 0.1, 0.7, 0.7, 512};
            assert(sony2fuji_session_set_viewport_roi(s, &roi) == SONY2FUJI_STATUS_OK);
            return s;
        };
        auto renderRoi = [](sony2fuji_session* s, const sony2fuji_request& r) {
            sony2fuji_buffer b{};
            assert(sony2fuji_process(s, &r, &b) == SONY2FUJI_STATUS_OK);
            const auto* p = static_cast<const uint8_t*>(b.data);
            std::vector<uint8_t> out(p, p + b.size_bytes);
            sony2fuji_release_buffer(&b);
            return out;
        };
        auto* autoSess = createRoiSession(SONY2FUJI_GPU_AUTO);
        auto* cpuRef = createRoiSession(SONY2FUJI_GPU_OFF);
        const int failBefore = failures.load();
        const auto req0 = makeRoiReq(0.0f);
        assert(renderRoi(autoSess, req0) == renderRoi(cpuRef, req0));
        assert(failures.load() > failBefore);
        const auto diag0 = sony2fuji::waveletCacheDiagnostics(autoSess);
        assert(diag0.filterRuns == 2 && diag0.appliedRuns == 1 && diag0.outputHits == 0);

        const auto req1 = makeRoiReq(0.55f);
        const auto autoOut1 = renderRoi(autoSess, req1);
        const auto cpuOut1 = renderRoi(cpuRef, req1);
        assert(autoOut1.size() == cpuOut1.size());
        for (size_t i = 0; i < autoOut1.size(); ++i) {
            const int d = std::abs(int(autoOut1[i]) - int(cpuOut1[i]));
            assert(d <= 1);
        }
        const auto diag1 = sony2fuji::waveletCacheDiagnostics(autoSess);
        assert(diag1.filterRuns == diag0.filterRuns);
        assert(diag1.outputHits == diag0.outputHits + 1);
        sony2fuji_session_destroy(autoSess);
        sony2fuji_session_destroy(cpuRef);
        std::cout << "PASS: Auto ROI GPU fallback caches CPU wavelet result for subsequent drags\n";
    }
    return 0;
}

int main(int argc, char** argv) {
    assert(argc==2);
    if (std::strcmp(argv[1],"--release-wiring")==0) return releaseWiring();
    const char* argRaw=*argv[1] ? argv[1] : nullptr;
    const char* envRaw=std::getenv("RAWLAB_TEST_LENS_WAVELET_RAW");
    if (envRaw && !*envRaw) envRaw=nullptr;
    const char* rawPath=argRaw ? argRaw : envRaw;
    if (!rawPath) {
        std::cout << "SKIP wavelet_fallback: supply SONY2FUJI_TEST_LENS_WAVELET_RAW or RAWLAB_TEST_LENS_WAVELET_RAW\n";
        return 77;
    }
    if (!std::filesystem::is_regular_file(std::filesystem::u8path(rawPath))) {
        std::cerr << "FAIL wavelet_fallback: RAW sample does not exist: " << rawPath << '\n';
        return 1;
    }
    sony2fuji_request request{};
    request.version=SONY2FUJI_REQUEST_VERSION; request.struct_size=sizeof(request);
    request.input_type=SONY2FUJI_INPUT_RAW; request.input_path=rawPath;
    request.temperature=6500; request.brightness=request.contrast=request.saturation=1;
    request.wb_mode=SONY2FUJI_WB_TEMPERATURE; request.intent=SONY2FUJI_INTENT_FINAL;
    request.size_mode=SONY2FUJI_SIZE_FIT_LONG_EDGE; request.long_edge=128;
    request.output_target=SONY2FUJI_TARGET_BUFFER; request.output_format=SONY2FUJI_OUTPUT_RGB8;
    auto create=[](sony2fuji_gpu_mode mode) {
        sony2fuji_session* session=nullptr;
        assert(sony2fuji_session_create(&session)==SONY2FUJI_STATUS_OK);
        sony2fuji_gpu_config gpu{SONY2FUJI_GPU_CONFIG_VERSION,sizeof(gpu),mode};
        assert(sony2fuji_session_set_gpu_config(session,&gpu)==SONY2FUJI_STATUS_OK);
        sony2fuji_wavelet_denoise_config denoise{SONY2FUJI_WAVELET_DENOISE_CONFIG_VERSION,sizeof(denoise),1,10,72,100};
        assert(sony2fuji_session_set_wavelet_denoise(session,&denoise)==SONY2FUJI_STATUS_OK);
        return session;
    };
    auto render=[&](sony2fuji_session* session) {
        sony2fuji_buffer buffer{};
        assert(sony2fuji_process(session,&request,&buffer)==SONY2FUJI_STATUS_OK);
        assert(buffer.data && buffer.size_bytes>0);
        const auto* bytes=static_cast<const uint8_t*>(buffer.data);
        std::vector<uint8_t> output(bytes,bytes+buffer.size_bytes);
        sony2fuji_release_buffer(&buffer);
        return output;
    };
    auto* cpu=create(SONY2FUJI_GPU_OFF);
    const auto expected=render(cpu);
    sony2fuji_session_destroy(cpu);
    assert(failures==0);
    auto* automatic=create(SONY2FUJI_GPU_AUTO);
    assert(render(automatic)==expected);
    assert(failures>0);
    auto info=sony2fuji::waveletCacheDiagnostics(automatic);
    assert(info.filterRuns==2 && info.analysisHits==1 && info.outputHits==0);
    assert(render(automatic)==expected);
    info=sony2fuji::waveletCacheDiagnostics(automatic);
    assert(info.filterRuns==4 && info.analysisHits==3 && info.outputHits==0);
    sony2fuji_session_destroy(automatic);
    auto* forced=create(SONY2FUJI_GPU_FORCE);
    sony2fuji_buffer buffer{};
    assert(sony2fuji_process(forced,&request,&buffer)==SONY2FUJI_STATUS_PROCESSING_ERROR);
    assert(!buffer.data);
    sony2fuji_release_buffer(&buffer);
    sony2fuji_session_destroy(forced);
    std::cout << "PASS: C API Auto retries released RAW working image; Force reports GPU failure\n";
}
