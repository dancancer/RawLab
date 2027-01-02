#include "test_harness.h"
#include "base/cpu_executor.h"
#include "backends/gpu/common/hdr_gpu.h"
#include "base/image_stats.h"
#include "sony2fuji/ffi/sony2fuji_c.h"
#include "sony2fuji/ffi/sony2fuji_hdr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurface.h>
#endif
#if defined(__linux__) && !defined(__ANDROID__) && defined(SONY2FUJI_ENABLE_GLES) && !defined(SONY2FUJI_FAKE_EGL_GLES)
#include "../../Shared/tests/linux_software_egl_dmabuf_probe.h"
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

using rawlab::test::checkPass;

#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
struct IOSurfaceHolder {
    IOSurfaceRef ref = nullptr;
    ~IOSurfaceHolder() {
        if (ref) CFRelease(ref);
    }
    IOSurfaceHolder() = default;
    IOSurfaceHolder(const IOSurfaceHolder&) = delete;
    IOSurfaceHolder& operator=(const IOSurfaceHolder&) = delete;
};

void setDictInt(CFMutableDictionaryRef dict, CFStringRef key, int32_t value) {
    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &value);
    CFDictionarySetValue(dict, key, num);
    CFRelease(num);
}

IOSurfaceRef createTestIOSurface(uint32_t width, uint32_t height, uint32_t bpe, uint32_t pixelFormat) {
    CFMutableDictionaryRef props = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const int32_t bpr = static_cast<int32_t>(width * bpe);
    const int32_t allocSize = bpr * static_cast<int32_t>(height);
    setDictInt(props, kIOSurfaceWidth, static_cast<int32_t>(width));
    setDictInt(props, kIOSurfaceHeight, static_cast<int32_t>(height));
    setDictInt(props, kIOSurfaceBytesPerElement, static_cast<int32_t>(bpe));
    setDictInt(props, kIOSurfaceBytesPerRow, bpr);
    setDictInt(props, kIOSurfaceAllocSize, allocSize);
    setDictInt(props, kIOSurfacePixelFormat, static_cast<int32_t>(pixelFormat));
    IOSurfaceRef surf = IOSurfaceCreate(props);
    CFRelease(props);
    return surf;
}

uint16_t readHalfLE(const uint8_t* p) {
    uint16_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
#endif

sony2fuji_session* createSessionWithGpu(sony2fuji_gpu_mode mode) {
    sony2fuji_session* session = nullptr;
    if (sony2fuji_session_create(&session) != SONY2FUJI_STATUS_OK || !session) {
        return nullptr;
    }
    sony2fuji_gpu_config cfg{};
    cfg.version = SONY2FUJI_GPU_CONFIG_VERSION;
    cfg.struct_size = sizeof(cfg);
    cfg.mode = mode;
    if (sony2fuji_session_set_gpu_config(session, &cfg) != SONY2FUJI_STATUS_OK) {
        sony2fuji_session_destroy(session);
        return nullptr;
    }
    return session;
}

void testSurfaceCapsAndExecutorCAbi() {
    checkPass(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_AUTO, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "query_surface_caps rejects null out_caps");

    sony2fuji_gpu_surface_caps_v1 bad{};
    bad.version = 99;
    bad.struct_size = sizeof(bad);
    checkPass(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_AUTO, &bad) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "query_surface_caps rejects bad version");

    sony2fuji_gpu_surface_caps_v1 offCaps{};
    offCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    offCaps.struct_size = sizeof(offCaps);
    checkPass(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_OFF, &offCaps) == SONY2FUJI_STATUS_OK,
              "query_surface_caps handles GPU_OFF");
    checkPass(offCaps.supported_surface_kinds == 0u,
              "GPU_OFF reports zero supported surface kinds");

    sony2fuji_gpu_surface_caps_v1 invalidMode{};
    invalidMode.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    invalidMode.struct_size = sizeof(invalidMode);
    checkPass(sony2fuji_gpu_query_surface_caps(99u, &invalidMode) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "query_surface_caps rejects out-of-range gpu_mode");

#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
    sony2fuji_gpu_surface_caps_v1 autoCaps{};
    autoCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    autoCaps.struct_size = sizeof(autoCaps);
    checkPass(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_AUTO, &autoCaps) == SONY2FUJI_STATUS_OK,
              "query_surface_caps succeeds in GPU_AUTO on Metal");
    checkPass((autoCaps.supported_surface_kinds & (1u << SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE)) != 0u,
              "Metal GPU_AUTO reports SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE");
#endif

    const uint32_t budget = static_cast<uint32_t>(sony2fuji::CpuExecutor::budget());
    for (uint32_t stage : {0u, 1u, 2u, 3u}) {
        const uint32_t rec = sony2fuji_executor_recommended_concurrency(stage);
        checkPass(rec >= 1u && rec <= budget, "recommended concurrency bounded by CpuExecutor::budget()");
    }
}

void testSurfaceRenderValidationAndNonMetalRejection() {
    uint8_t dummyHandle = 1;
    std::vector<uint8_t> pixels(32u * 32u * 3u, 128u);

    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_BUFFER;
    opts.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    opts.input_pixels = pixels.data();
    opts.input_width = 32;
    opts.input_height = 32;
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.size_mode = SONY2FUJI_SIZE_EXACT;
    opts.target_width = 32;
    opts.target_height = 32;
    opts.output_target = SONY2FUJI_TARGET_GPU_SURFACE;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    sony2fuji_gpu_surface_desc_v1 badSurface{};
    badSurface.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    badSurface.struct_size = sizeof(badSurface);
    badSurface.surface_kind = SONY2FUJI_GPU_SURFACE_NONE;
    badSurface.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    badSurface.width = 32;
    badSurface.height = 32;
    badSurface.stride_bytes = 32 * 4;
    badSurface.native_handle = &dummyHandle;

    sony2fuji_session* autoSession = createSessionWithGpu(SONY2FUJI_GPU_AUTO);
    checkPass(autoSession != nullptr, "create AUTO session for validation");
    checkPass(sony2fuji_session_render_surface(autoSession, &opts, nullptr, nullptr, nullptr, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "render_surface rejects null target_surface");
    checkPass(sony2fuji_session_render_surface(autoSession, &opts, nullptr, &badSurface, nullptr, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "render_surface rejects SONY2FUJI_GPU_SURFACE_NONE cleanly in AUTO without faking success");

    sony2fuji_session* forceSession = createSessionWithGpu(SONY2FUJI_GPU_FORCE);
    checkPass(forceSession != nullptr, "create FORCE session for validation");
    checkPass(sony2fuji_session_render_surface(forceSession, &opts, nullptr, &badSurface, nullptr, nullptr) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "render_surface rejects SONY2FUJI_GPU_SURFACE_NONE cleanly in FORCE without faking success");

    sony2fuji_session* offSession = createSessionWithGpu(SONY2FUJI_GPU_OFF);
    checkPass(offSession != nullptr, "create OFF session for validation");
    badSurface.surface_kind = SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE;
    checkPass(sony2fuji_session_render_surface(offSession, &opts, nullptr, &badSurface, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
              "render_surface returns UNSUPPORTED when GPU_OFF");

    sony2fuji_session_destroy(offSession);
    sony2fuji_session_destroy(forceSession);
    sony2fuji_session_destroy(autoSession);
}

#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
void testMetalIOSurfaceRenderAndStats() {
    const uint32_t w = 64;
    const uint32_t h = 48;
    std::vector<uint8_t> srcRgb(static_cast<size_t>(w) * h * 3u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 3u;
            if (x == 0 && y == 0) {
                srcRgb[i + 0] = 255;
                srcRgb[i + 1] = 255;
                srcRgb[i + 2] = 255;
            } else if (x == 1 && y == 0) {
                srcRgb[i + 0] = 0;
                srcRgb[i + 1] = 0;
                srcRgb[i + 2] = 0;
            } else {
                srcRgb[i + 0] = static_cast<uint8_t>(20 + (x * 3) % 210);
                srcRgb[i + 1] = static_cast<uint8_t>(30 + (y * 4) % 200);
                srcRgb[i + 2] = static_cast<uint8_t>(40 + ((x + y) * 2) % 190);
            }
        }
    }

    sony2fuji_render_options_v1 bufOpts{};
    bufOpts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    bufOpts.struct_size = sizeof(bufOpts);
    bufOpts.input_type = SONY2FUJI_INPUT_BUFFER;
    bufOpts.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    bufOpts.input_pixels = srcRgb.data();
    bufOpts.input_width = w;
    bufOpts.input_height = h;
    bufOpts.input_color_space = SONY2FUJI_COLOR_SRGB;
    bufOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    bufOpts.size_mode = SONY2FUJI_SIZE_EXACT;
    bufOpts.target_width = w;
    bufOpts.target_height = h;
    bufOpts.output_target = SONY2FUJI_TARGET_BUFFER;
    bufOpts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    const char* editJson = R"({"schema_version":20,"edits":{"exposure":{"ev":0.25},"tone":{"contrast":1.1,"saturation":1.05}}})";

    sony2fuji_session* refSession = createSessionWithGpu(SONY2FUJI_GPU_FORCE);
    checkPass(refSession != nullptr, "create FORCE session for Metal surface test");
    if (!refSession) return;
    sony2fuji_buffer refBuf{};
    const sony2fuji_status refStatus = sony2fuji_session_render(refSession, &bufOpts, editJson, &refBuf, nullptr);
    checkPass(refStatus == SONY2FUJI_STATUS_OK, "reference buffer render succeeds");
    if (refStatus != SONY2FUJI_STATUS_OK || !refBuf.data) {
        sony2fuji_session_destroy(refSession);
        return;
    }

    IOSurfaceHolder bgraSurf;
    bgraSurf.ref = createTestIOSurface(w, h, 4, 'BGRA');
    checkPass(bgraSurf.ref != nullptr, "create BGRA IOSurface");

    sony2fuji_gpu_surface_desc_v1 surfDesc{};
    surfDesc.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    surfDesc.struct_size = sizeof(surfDesc);
    surfDesc.surface_kind = SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE;
    surfDesc.pixel_format = SONY2FUJI_PIXEL_BGRA8;
    surfDesc.width = w;
    surfDesc.height = h;
    surfDesc.stride_bytes = static_cast<uint32_t>(IOSurfaceGetBytesPerRow(bgraSurf.ref));
    surfDesc.native_handle = bgraSurf.ref;

    sony2fuji_render_options_v1 surfOpts = bufOpts;
    surfOpts.output_target = SONY2FUJI_TARGET_GPU_SURFACE;

    sony2fuji_image_stats_result_v1 histOnly{};
    histOnly.version = SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION;
    histOnly.struct_size = sizeof(histOnly);
    histOnly.flags = SONY2FUJI_STATS_HISTOGRAM;
    checkPass(sony2fuji_session_render_surface(refSession, &surfOpts, editJson, &surfDesc, &histOnly, nullptr) == SONY2FUJI_STATUS_OK,
              "Metal IOSurface BGRA8 render with histogram-only succeeds");
    checkPass(histOnly.clipping_computed == 0u && histOnly.clipping_mask.data == nullptr &&
              histOnly.clipping_mask.size_bytes == 0u,
              "F3: histogram-only stats omits clipping mask allocation");

    IOSurfaceLock(bgraSurf.ref, kIOSurfaceLockReadOnly, nullptr);
    const auto* surfBytes = static_cast<const uint8_t*>(IOSurfaceGetBaseAddress(bgraSurf.ref));
    const size_t surfStride = IOSurfaceGetBytesPerRow(bgraSurf.ref);
    const auto* refBytes = static_cast<const uint8_t*>(refBuf.data);
    bool pixelsMatch = true;
    for (uint32_t y = 0; y < h && pixelsMatch; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t sOff = static_cast<size_t>(y) * surfStride + static_cast<size_t>(x) * 4u;
            const size_t rOff = static_cast<size_t>(y) * refBuf.stride_bytes + static_cast<size_t>(x) * 4u;
            if (surfBytes[sOff + 2] != refBytes[rOff + 0] ||
                surfBytes[sOff + 1] != refBytes[rOff + 1] ||
                surfBytes[sOff + 0] != refBytes[rOff + 2] ||
                surfBytes[sOff + 3] != refBytes[rOff + 3]) {
                pixelsMatch = false;
                break;
            }
        }
    }
    IOSurfaceUnlock(bgraSurf.ref, kIOSurfaceLockReadOnly, nullptr);
    checkPass(pixelsMatch, "Metal IOSurface BGRA8 pixels match reference RGBA8 buffer");

    std::array<uint32_t, 768> cpuBins{};
    uint32_t cpuShadows = 0, cpuHighlights = 0;
    sony2fuji_buffer cpuClip{};
    checkPass(sony2fuji_analyze_image(&refBuf, SONY2FUJI_GPU_OFF, cpuBins.data(), &cpuShadows, &cpuHighlights, &cpuClip) == SONY2FUJI_STATUS_OK,
              "CPU reference analyze_image succeeds");
    bool binsMatch = std::equal(cpuBins.begin(), cpuBins.end(), histOnly.bins);
    checkPass(binsMatch && histOnly.shadows == cpuShadows && histOnly.highlights == cpuHighlights,
              "GPU-resident IOSurface histogram-only matches CPU stats");

    IOSurfaceHolder rgbaSurf;
    rgbaSurf.ref = createTestIOSurface(w, h, 4, 'RGBA');
    checkPass(rgbaSurf.ref != nullptr, "create RGBA IOSurface");
    sony2fuji_gpu_surface_desc_v1 rgbaDesc = surfDesc;
    rgbaDesc.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    rgbaDesc.native_handle = rgbaSurf.ref;
    rgbaDesc.stride_bytes = static_cast<uint32_t>(IOSurfaceGetBytesPerRow(rgbaSurf.ref));

    checkPass(sony2fuji_apply_params_json(refSession, editJson) == SONY2FUJI_STATUS_OK,
              "commit edit state for surface committed test");
    sony2fuji_image_stats_result_v1 withClip{};
    withClip.version = SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION;
    withClip.struct_size = sizeof(withClip);
    withClip.flags = SONY2FUJI_STATS_HISTOGRAM | SONY2FUJI_STATS_CLIPPING;
    checkPass(sony2fuji_session_render_surface_committed(refSession, &surfOpts, &rgbaDesc, &withClip, nullptr) == SONY2FUJI_STATUS_OK,
              "Metal IOSurface RGBA8 render_surface_committed with clipping succeeds");
    checkPass(withClip.clipping_computed == 1u && withClip.clipping_mask.data != nullptr &&
              withClip.clipping_mask.size_bytes == cpuClip.size_bytes,
              "GPU-resident stats with clipping populates clipping_mask");
    checkPass(std::memcmp(withClip.clipping_mask.data, cpuClip.data, cpuClip.size_bytes) == 0,
              "GPU-resident clipping_mask matches CPU clipping_mask byte-for-byte");

    sony2fuji_session* autoSession = createSessionWithGpu(SONY2FUJI_GPU_AUTO);
    sony2fuji_gpu_surface_desc_v1 d3dDesc = surfDesc;
    d3dDesc.surface_kind = SONY2FUJI_GPU_SURFACE_D3D11_SHARED_HANDLE;
    checkPass(sony2fuji_session_render_surface(autoSession, &surfOpts, editJson, &d3dDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
              "AUTO rejects non-Metal surface_kind with UNSUPPORTED cleanly");
    checkPass(sony2fuji_session_render_surface(refSession, &surfOpts, editJson, &d3dDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
              "FORCE rejects non-Metal surface_kind with UNSUPPORTED cleanly");

    sony2fuji_release_buffer(&withClip.clipping_mask);
    sony2fuji_release_buffer(&cpuClip);
    sony2fuji_release_buffer(&refBuf);
    sony2fuji_session_destroy(autoSession);
    sony2fuji_session_destroy(refSession);
}

void testMetalHdrDisplaySurface() {
    const uint32_t w = 16;
    const uint32_t h = 16;
    std::vector<float> hdrData(static_cast<size_t>(w) * h * 3u);
    std::vector<float> sdrData(static_cast<size_t>(w) * h * 3u);
    for (uint32_t i = 0; i < w * h; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(w * h - 1u);
        hdrData[i * 3u + 0] = 0.2f + 2.5f * t;
        hdrData[i * 3u + 1] = 0.15f + 1.8f * t;
        hdrData[i * 3u + 2] = 0.1f + 1.2f * t;
        sdrData[i * 3u + 0] = 0.1f + 0.7f * t;
        sdrData[i * 3u + 1] = 0.1f + 0.6f * t;
        sdrData[i * 3u + 2] = 0.1f + 0.5f * t;
    }

    sony2fuji_hdr_buffer_v1 hdrPlane{};
    hdrPlane.version = 1u;
    hdrPlane.struct_size = sizeof(hdrPlane);
    hdrPlane.data = hdrData.data();
    hdrPlane.size_bytes = hdrData.size() * sizeof(float);
    hdrPlane.width = w;
    hdrPlane.height = h;
    hdrPlane.stride_bytes = w * 3u * sizeof(float);
    hdrPlane.pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
    hdrPlane.color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;

    sony2fuji_hdr_buffer_v1 sdrPlane = hdrPlane;
    sdrPlane.data = sdrData.data();

    std::vector<uint8_t> refF16(static_cast<size_t>(w) * h * 8u, 0);
    checkPass(sony2fuji_hdr_display_into(&hdrPlane, &sdrPlane, 4.0f, 4.0f, 0u,
                                         refF16.data(), refF16.size(), w * 8u) == SONY2FUJI_STATUS_OK,
              "reference hdr_display_into RGBA16F succeeds");

    IOSurfaceHolder f16Surf;
    f16Surf.ref = createTestIOSurface(w, h, 8, 'RGhA');
    checkPass(f16Surf.ref != nullptr, "create RGBA16F IOSurface");

    sony2fuji_gpu_surface_desc_v1 f16Desc{};
    f16Desc.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    f16Desc.struct_size = sizeof(f16Desc);
    f16Desc.surface_kind = SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE;
    f16Desc.pixel_format = SONY2FUJI_PIXEL_RGBA16;
    f16Desc.width = w;
    f16Desc.height = h;
    f16Desc.stride_bytes = static_cast<uint32_t>(IOSurfaceGetBytesPerRow(f16Surf.ref));
    f16Desc.native_handle = f16Surf.ref;

    checkPass(sony2fuji_hdr_display_surface(&hdrPlane, &sdrPlane, 4.0f, 4.0f, 0u, &f16Desc) == SONY2FUJI_STATUS_OK,
              "hdr_display_surface RGBA16F succeeds on Metal");

    IOSurfaceLock(f16Surf.ref, kIOSurfaceLockReadOnly, nullptr);
    const auto* surfF16 = static_cast<const uint8_t*>(IOSurfaceGetBaseAddress(f16Surf.ref));
    const size_t surfF16Row = IOSurfaceGetBytesPerRow(f16Surf.ref);
    bool f16Match = true;
    for (uint32_t y = 0; y < h && f16Match; ++y) {
        for (uint32_t x = 0; x < w * 4u; ++x) {
            const uint16_t a = readHalfLE(surfF16 + static_cast<size_t>(y) * surfF16Row + x * 2u);
            const uint16_t b = readHalfLE(refF16.data() + (static_cast<size_t>(y) * w * 4u + x) * 2u);
            if (a != b) {
                const int diff = std::abs(static_cast<int>(a) - static_cast<int>(b));
                if (diff > 1) {
                    std::cerr << "RGBA16F mismatch at y=" << y << " col=" << x
                              << " surf=0x" << std::hex << a << " ref=0x" << b << std::dec << "\n";
                    f16Match = false;
                    break;
                }
            }
        }
    }
    IOSurfaceUnlock(f16Surf.ref, kIOSurfaceLockReadOnly, nullptr);
    checkPass(f16Match, "hdr_display_surface RGBA16F IOSurface matches hdr_display_into half-floats");

    const uint32_t bgraFlags = SONY2FUJI_HDR_DISPLAY_SDR | SONY2FUJI_HDR_DISPLAY_BGRA8_SRGB;
    std::vector<uint8_t> refBgra(static_cast<size_t>(w) * h * 4u, 0);
    checkPass(sony2fuji_hdr_display_into(&hdrPlane, &sdrPlane, 1.0f, 4.0f, bgraFlags,
                                         refBgra.data(), refBgra.size(), w * 4u) == SONY2FUJI_STATUS_OK,
              "reference hdr_display_into BGRA8 succeeds");

    IOSurfaceHolder bgraSurf;
    bgraSurf.ref = createTestIOSurface(w, h, 4, 'BGRA');
    checkPass(bgraSurf.ref != nullptr, "create BGRA8 HDR IOSurface");

    sony2fuji_gpu_surface_desc_v1 bgraDesc = f16Desc;
    bgraDesc.pixel_format = SONY2FUJI_PIXEL_BGRA8;
    bgraDesc.stride_bytes = static_cast<uint32_t>(IOSurfaceGetBytesPerRow(bgraSurf.ref));
    bgraDesc.native_handle = bgraSurf.ref;

    checkPass(sony2fuji_hdr_display_surface(&hdrPlane, &sdrPlane, 1.0f, 4.0f, bgraFlags, &bgraDesc) == SONY2FUJI_STATUS_OK,
              "hdr_display_surface BGRA8 sRGB succeeds on Metal");

    IOSurfaceLock(bgraSurf.ref, kIOSurfaceLockReadOnly, nullptr);
    const auto* surfBgra = static_cast<const uint8_t*>(IOSurfaceGetBaseAddress(bgraSurf.ref));
    const size_t surfBgraRow = IOSurfaceGetBytesPerRow(bgraSurf.ref);
    bool bgraMatch = true;
    for (uint32_t y = 0; y < h && bgraMatch; ++y) {
        if (std::memcmp(surfBgra + static_cast<size_t>(y) * surfBgraRow,
                        refBgra.data() + static_cast<size_t>(y) * w * 4u,
                        w * 4u) != 0) {
            bgraMatch = false;
        }
    }
    IOSurfaceUnlock(bgraSurf.ref, kIOSurfaceLockReadOnly, nullptr);
    checkPass(bgraMatch, "hdr_display_surface BGRA8 IOSurface matches hdr_display_into bytes");

    checkPass(sony2fuji_hdr_display_surface(&hdrPlane, &sdrPlane, 4.0f, 4.0f, 0u, &bgraDesc) == SONY2FUJI_STATUS_INVALID_ARGUMENT,
              "hdr_display_surface rejects BGRA8 surface when RGBA16F flags requested");
    {
        sony2fuji::hdr::ScopedHdrGpuMode offMode(sony2fuji::GpuMode::Off);
        checkPass(sony2fuji_hdr_display_surface(&hdrPlane, &sdrPlane, 4.0f, 4.0f, 0u, &f16Desc) == SONY2FUJI_STATUS_UNSUPPORTED,
                  "hdr_display_surface returns UNSUPPORTED when HDR GPU mode is Off");
    }
}

// Metal 2D 纹理边长上限是 16384。超限描述符会让 Metal 在框架内部断言并终止进程，
// 下面的用例真实调用 Metal：去掉尺寸检查后进程以 134 退出，走不到后面的断言。
constexpr uint32_t kMetalTextureSide = 16384;

sony2fuji_status hdrDisplaySurfaceStatus(uint32_t w) {
    const uint32_t h = 8;
    std::vector<float> hdrData(static_cast<size_t>(w) * h * 3u, 0.5f);
    std::vector<float> sdrData(static_cast<size_t>(w) * h * 3u, 0.4f);
    sony2fuji_hdr_buffer_v1 hdrPlane{};
    hdrPlane.version = 1u;
    hdrPlane.struct_size = sizeof(hdrPlane);
    hdrPlane.data = hdrData.data();
    hdrPlane.size_bytes = hdrData.size() * sizeof(float);
    hdrPlane.width = w;
    hdrPlane.height = h;
    hdrPlane.stride_bytes = w * 3u * sizeof(float);
    hdrPlane.pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
    hdrPlane.color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
    sony2fuji_hdr_buffer_v1 sdrPlane = hdrPlane;
    sdrPlane.data = sdrData.data();

    IOSurfaceHolder surf;
    surf.ref = createTestIOSurface(w, h, 8, 'RGhA');
    checkPass(surf.ref != nullptr, "create wide RGBA16F IOSurface");
    if (!surf.ref) return SONY2FUJI_STATUS_PROCESSING_ERROR;
    sony2fuji_gpu_surface_desc_v1 desc{};
    desc.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    desc.struct_size = sizeof(desc);
    desc.surface_kind = SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE;
    desc.pixel_format = SONY2FUJI_PIXEL_RGBA16;
    desc.width = w;
    desc.height = h;
    desc.stride_bytes = static_cast<uint32_t>(IOSurfaceGetBytesPerRow(surf.ref));
    desc.native_handle = surf.ref;
    return sony2fuji_hdr_display_surface(&hdrPlane, &sdrPlane, 4.0f, 4.0f, 0u, &desc);
}

sony2fuji_status renderSurfaceStatus(uint32_t w, sony2fuji_gpu_mode mode) {
    const uint32_t h = 8;
    std::vector<uint8_t> srcRgb(static_cast<size_t>(w) * h * 3u, 128);
    sony2fuji_render_options_v1 opts{};
    opts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    opts.struct_size = sizeof(opts);
    opts.input_type = SONY2FUJI_INPUT_BUFFER;
    opts.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    opts.input_pixels = srcRgb.data();
    opts.input_width = w;
    opts.input_height = h;
    opts.input_color_space = SONY2FUJI_COLOR_SRGB;
    opts.intent = SONY2FUJI_INTENT_PREVIEW;
    opts.size_mode = SONY2FUJI_SIZE_EXACT;
    opts.target_width = w;
    opts.target_height = h;
    opts.output_target = SONY2FUJI_TARGET_GPU_SURFACE;
    opts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    IOSurfaceHolder surf;
    surf.ref = createTestIOSurface(w, h, 4, 'BGRA');
    checkPass(surf.ref != nullptr, "create wide BGRA IOSurface");
    if (!surf.ref) return SONY2FUJI_STATUS_PROCESSING_ERROR;
    sony2fuji_gpu_surface_desc_v1 desc{};
    desc.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    desc.struct_size = sizeof(desc);
    desc.surface_kind = SONY2FUJI_GPU_SURFACE_METAL_IOSURFACE;
    desc.pixel_format = SONY2FUJI_PIXEL_BGRA8;
    desc.width = w;
    desc.height = h;
    desc.stride_bytes = static_cast<uint32_t>(IOSurfaceGetBytesPerRow(surf.ref));
    desc.native_handle = surf.ref;
    sony2fuji_session* session = createSessionWithGpu(mode);
    checkPass(session != nullptr, "create session for wide surface render");
    if (!session) return SONY2FUJI_STATUS_PROCESSING_ERROR;
    const sony2fuji_status status = sony2fuji_session_render_surface(session, &opts, nullptr, &desc, nullptr, nullptr);
    sony2fuji_session_destroy(session);
    return status;
}

void testMetalSurfacesRespectTextureSizeLimit() {
    checkPass(hdrDisplaySurfaceStatus(kMetalTextureSide) == SONY2FUJI_STATUS_OK,
              "hdr_display_surface accepts a surface exactly at the Metal texture limit");
    checkPass(hdrDisplaySurfaceStatus(kMetalTextureSide + 1u) == SONY2FUJI_STATUS_UNSUPPORTED,
              "hdr_display_surface reports UNSUPPORTED one pixel over the Metal texture limit");
    checkPass(hdrDisplaySurfaceStatus(17280u) == SONY2FUJI_STATUS_UNSUPPORTED,
              "hdr_display_surface reports UNSUPPORTED for a 17280-wide (Sony pixel-shift) surface");
    for (const auto mode : {SONY2FUJI_GPU_AUTO, SONY2FUJI_GPU_FORCE}) {
        checkPass(renderSurfaceStatus(kMetalTextureSide, mode) == SONY2FUJI_STATUS_OK,
                  "render_surface accepts a surface exactly at the Metal texture limit");
        checkPass(renderSurfaceStatus(kMetalTextureSide + 1u, mode) == SONY2FUJI_STATUS_UNSUPPORTED,
                  "render_surface reports UNSUPPORTED one pixel over the Metal texture limit");
    }
}
#endif

#if defined(__linux__) && !defined(__ANDROID__) && defined(SONY2FUJI_ENABLE_GLES) && !defined(SONY2FUJI_FAKE_EGL_GLES)
struct LinuxMemfdHolder {
    int32_t fd = -1;
    size_t sizeBytes = 0u;
    ~LinuxMemfdHolder() { if (fd >= 0) ::close(fd); }
    LinuxMemfdHolder() = default;
    LinuxMemfdHolder(const LinuxMemfdHolder&) = delete;
    LinuxMemfdHolder& operator=(const LinuxMemfdHolder&) = delete;
};

bool allocateLinuxMemfd(uint32_t strideBytes, uint32_t height, LinuxMemfdHolder& out) {
    const int fd = ::memfd_create("rawlab-m5-dmabuf", MFD_CLOEXEC);
    if (fd < 0) return false;
    const size_t alignedH = (static_cast<size_t>(height) + 63u) & ~size_t(63u);
    const size_t total = static_cast<size_t>(strideBytes) * alignedH;
    if (::ftruncate(fd, static_cast<off_t>(total)) != 0) {
        ::close(fd);
        return false;
    }
    out.fd = static_cast<int32_t>(fd);
    out.sizeBytes = total;
    return true;
}

void testLinuxDmabufRenderAndStats() {
    const bool expectDmabuf = rawlab::test::softwareEglExpectsDmabuf("m5_surface_contract");
    const uint32_t dmabufBit = 1u << SONY2FUJI_GPU_SURFACE_LINUX_DMABUF;
    sony2fuji_gpu_surface_caps_v1 autoCaps{};
    autoCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
    autoCaps.struct_size = sizeof(autoCaps);
    checkPass(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_AUTO, &autoCaps) == SONY2FUJI_STATUS_OK,
              "Linux GLES query_surface_caps succeeds in GPU_AUTO");
    if (expectDmabuf) {
        checkPass((autoCaps.supported_surface_kinds & dmabufBit) != 0u,
                  "Linux GLES GPU_AUTO reports SONY2FUJI_GPU_SURFACE_LINUX_DMABUF");
    } else {
        checkPass((autoCaps.supported_surface_kinds & dmabufBit) == 0u,
                  "Linux GLES GPU_AUTO honestly omits SONY2FUJI_GPU_SURFACE_LINUX_DMABUF when EGL lacks import ext");
        sony2fuji_gpu_surface_caps_v1 forceCaps{};
        forceCaps.version = SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION;
        forceCaps.struct_size = sizeof(forceCaps);
        checkPass(sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_FORCE, &forceCaps) == SONY2FUJI_STATUS_OK &&
                      (forceCaps.supported_surface_kinds & dmabufBit) == 0u,
                  "Linux GLES GPU_FORCE honestly omits SONY2FUJI_GPU_SURFACE_LINUX_DMABUF when EGL lacks import ext");
    }

    const uint32_t w = 64u;
    const uint32_t h = 48u;
    std::vector<uint8_t> srcRgb(static_cast<size_t>(w) * h * 3u);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const size_t i = (static_cast<size_t>(y) * w + x) * 3u;
            if (x == 0 && y == 0) { srcRgb[i] = 255; srcRgb[i + 1] = 255; srcRgb[i + 2] = 255; }
            else if (x == 1 && y == 0) { srcRgb[i] = 0; srcRgb[i + 1] = 0; srcRgb[i + 2] = 0; }
            else {
                srcRgb[i + 0] = static_cast<uint8_t>(20 + (x * 3) % 210);
                srcRgb[i + 1] = static_cast<uint8_t>(30 + (y * 4) % 200);
                srcRgb[i + 2] = static_cast<uint8_t>(40 + ((x + y) * 2) % 190);
            }
        }
    }

    sony2fuji_render_options_v1 bufOpts{};
    bufOpts.version = SONY2FUJI_RENDER_OPTIONS_V1_VERSION;
    bufOpts.struct_size = sizeof(bufOpts);
    bufOpts.input_type = SONY2FUJI_INPUT_BUFFER;
    bufOpts.input_pixel_format = SONY2FUJI_PIXEL_RGB8;
    bufOpts.input_pixels = srcRgb.data();
    bufOpts.input_width = w;
    bufOpts.input_height = h;
    bufOpts.input_color_space = SONY2FUJI_COLOR_SRGB;
    bufOpts.intent = SONY2FUJI_INTENT_PREVIEW;
    bufOpts.size_mode = SONY2FUJI_SIZE_EXACT;
    bufOpts.target_width = w;
    bufOpts.target_height = h;
    bufOpts.output_target = SONY2FUJI_TARGET_BUFFER;
    bufOpts.output_format = SONY2FUJI_OUTPUT_RGBA8;

    const char* editJson = R"({"schema_version":20,"edits":{"exposure":{"ev":0.25},"tone":{"contrast":1.1,"saturation":1.05}}})";
    sony2fuji_session* forceSess = createSessionWithGpu(SONY2FUJI_GPU_FORCE);
    checkPass(forceSess != nullptr, "create FORCE session for Linux DMA-BUF test");
    if (!forceSess) return;
    sony2fuji_buffer refBuf{};
    checkPass(sony2fuji_session_render(forceSess, &bufOpts, editJson, &refBuf, nullptr) == SONY2FUJI_STATUS_OK,
              "Linux GLES reference buffer render succeeds");
    if (!refBuf.data) { sony2fuji_session_destroy(forceSess); return; }

    std::array<uint32_t, 768> cpuBins{};
    uint32_t cpuShadows = 0u, cpuHighlights = 0u;
    sony2fuji_buffer cpuClip{};
    checkPass(sony2fuji_analyze_image(&refBuf, SONY2FUJI_GPU_OFF, cpuBins.data(), &cpuShadows, &cpuHighlights, &cpuClip) == SONY2FUJI_STATUS_OK,
              "CPU reference analyze_image succeeds on Linux");

    // 1. RGBA8 with padded stride + histogram-only stats (or fallback buffer verification when software EGL lacks DMA-BUF)
    const uint32_t paddedStride = w * 4u + 64u;
    LinuxMemfdHolder rgbaMem;
    checkPass(allocateLinuxMemfd(paddedStride, h, rgbaMem), "allocate RGBA8 Linux DMA-BUF memfd");
    sony2fuji_render_options_v1 surfOpts = bufOpts;
    surfOpts.output_target = SONY2FUJI_TARGET_GPU_SURFACE;
    sony2fuji_gpu_surface_desc_v1 rgbaDesc{};
    rgbaDesc.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
    rgbaDesc.struct_size = sizeof(rgbaDesc);
    rgbaDesc.surface_kind = SONY2FUJI_GPU_SURFACE_LINUX_DMABUF;
    rgbaDesc.pixel_format = SONY2FUJI_PIXEL_RGBA8;
    rgbaDesc.width = w;
    rgbaDesc.height = h;
    rgbaDesc.stride_bytes = paddedStride;
    rgbaDesc.native_handle = &rgbaMem.fd;

    if (!expectDmabuf) {
        checkPass(sony2fuji_session_render_surface(forceSess, &surfOpts, editJson, &rgbaDesc, nullptr, nullptr) ==
                      SONY2FUJI_STATUS_UNSUPPORTED,
                  "Linux GLES render_surface cleanly returns UNSUPPORTED when software EGL lacks DMA-BUF import");
        sony2fuji_session* autoSess = createSessionWithGpu(SONY2FUJI_GPU_AUTO);
        checkPass(autoSess != nullptr, "create AUTO session for fallback buffer verification");
        if (autoSess) {
            sony2fuji_buffer autoBuf{};
            checkPass(sony2fuji_session_render(autoSess, &bufOpts, editJson, &autoBuf, nullptr) == SONY2FUJI_STATUS_OK,
                      "Linux AUTO fallback buffer render succeeds");
            if (autoBuf.data) {
                const auto* a = static_cast<const uint8_t*>(autoBuf.data);
                const auto* r = static_cast<const uint8_t*>(refBuf.data);
                int maxDiff = 0;
                for (size_t idx = 0; idx < static_cast<size_t>(w) * h * 4u; ++idx) {
                    maxDiff = std::max(maxDiff, std::abs(static_cast<int>(a[idx]) - static_cast<int>(r[idx])));
                }
                checkPass(maxDiff <= 1, "Linux AUTO fallback buffer pixels match GLES reference within 1 DN");
                sony2fuji_release_buffer(&autoBuf);
            }
            sony2fuji_session_destroy(autoSess);
        }
        sony2fuji_release_buffer(&cpuClip);
        sony2fuji_release_buffer(&refBuf);
        sony2fuji_session_destroy(forceSess);
        return;
    }

    sony2fuji_image_stats_result_v1 histOnly{};
    histOnly.version = SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION;
    histOnly.struct_size = sizeof(histOnly);
    histOnly.flags = SONY2FUJI_STATS_HISTOGRAM;
    checkPass(sony2fuji_session_render_surface(forceSess, &surfOpts, editJson, &rgbaDesc, &histOnly, nullptr) == SONY2FUJI_STATUS_OK,
              "Linux DMA-BUF RGBA8 render_surface with histogram-only succeeds");
    checkPass(histOnly.clipping_computed == 0u && histOnly.clipping_mask.data == nullptr,
              "Linux DMA-BUF histogram-only omits clipping mask allocation");
    checkPass(std::equal(cpuBins.begin(), cpuBins.end(), histOnly.bins) &&
                  histOnly.shadows == cpuShadows && histOnly.highlights == cpuHighlights,
              "Linux DMA-BUF GPU histogram matches CPU reference");

    auto* rgbaMap = static_cast<const uint8_t*>(::mmap(nullptr, rgbaMem.sizeBytes, PROT_READ, MAP_SHARED, rgbaMem.fd, 0));
    checkPass(rgbaMap != MAP_FAILED, "mmap RGBA8 DMA-BUF for 0-DN pixel verification");
    if (rgbaMap != MAP_FAILED) {
        const auto* refBytes = static_cast<const uint8_t*>(refBuf.data);
        bool match = true;
        for (uint32_t y = 0; y < h && match; ++y) {
            if (std::memcmp(rgbaMap + static_cast<size_t>(y) * paddedStride,
                            refBytes + static_cast<size_t>(y) * refBuf.stride_bytes, w * 4u) != 0) {
                match = false;
            }
        }
        ::munmap(const_cast<uint8_t*>(rgbaMap), rgbaMem.sizeBytes);
        checkPass(match, "Linux DMA-BUF RGBA8 padded-stride pixels match GLES buffer 0-DN byte-for-byte");
    }

    // 2. BGRA8 committed render + clipping mask verification
    LinuxMemfdHolder bgraMem;
    checkPass(allocateLinuxMemfd(w * 4u, h, bgraMem), "allocate BGRA8 Linux DMA-BUF memfd");
    sony2fuji_gpu_surface_desc_v1 bgraDesc = rgbaDesc;
    bgraDesc.pixel_format = SONY2FUJI_PIXEL_BGRA8;
    bgraDesc.stride_bytes = w * 4u;
    bgraDesc.native_handle = &bgraMem.fd;
    checkPass(sony2fuji_apply_params_json(forceSess, editJson) == SONY2FUJI_STATUS_OK,
              "commit edit state for Linux DMA-BUF committed render");
    sony2fuji_image_stats_result_v1 withClip{};
    withClip.version = SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION;
    withClip.struct_size = sizeof(withClip);
    withClip.flags = SONY2FUJI_STATS_HISTOGRAM | SONY2FUJI_STATS_CLIPPING;
    checkPass(sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &bgraDesc, &withClip, nullptr) == SONY2FUJI_STATUS_OK,
              "Linux DMA-BUF BGRA8 render_surface_committed with clipping succeeds");
    checkPass(withClip.clipping_computed == 1u && withClip.clipping_mask.data != nullptr &&
                  withClip.clipping_mask.size_bytes == cpuClip.size_bytes &&
                  std::memcmp(withClip.clipping_mask.data, cpuClip.data, cpuClip.size_bytes) == 0,
              "Linux DMA-BUF GPU clipping_mask matches CPU reference byte-for-byte");
    auto* bgraMap = static_cast<const uint8_t*>(::mmap(nullptr, bgraMem.sizeBytes, PROT_READ, MAP_SHARED, bgraMem.fd, 0));
    checkPass(bgraMap != MAP_FAILED, "mmap BGRA8 DMA-BUF for 0-DN pixel verification");
    if (bgraMap != MAP_FAILED) {
        const auto* refBytes = static_cast<const uint8_t*>(refBuf.data);
        bool match = true;
        for (uint32_t y = 0; y < h && match; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t o = static_cast<size_t>(y) * w * 4u + static_cast<size_t>(x) * 4u;
                const size_t r = static_cast<size_t>(y) * refBuf.stride_bytes + static_cast<size_t>(x) * 4u;
                if (bgraMap[o + 2] != refBytes[r + 0] || bgraMap[o + 1] != refBytes[r + 1] ||
                    bgraMap[o + 0] != refBytes[r + 2] || bgraMap[o + 3] != refBytes[r + 3]) {
                    match = false; break;
                }
            }
        }
        ::munmap(const_cast<uint8_t*>(bgraMap), bgraMem.sizeBytes);
        checkPass(match, "Linux DMA-BUF BGRA8 pixels match GLES RGBA8 reference 0-DN");
    }

    // 3. Negative contract rejections (bad fd, undersized stride, wrong kind, export fallback)
    int32_t badFd = -1;
    sony2fuji_gpu_surface_desc_v1 badFdDesc = rgbaDesc;
    badFdDesc.native_handle = &badFd;
    checkPass(sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &badFdDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
              "Linux DMA-BUF rejects negative fd cleanly");
    sony2fuji_gpu_surface_desc_v1 badStrideDesc = rgbaDesc;
    badStrideDesc.stride_bytes = w * 2u;
    checkPass(sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &badStrideDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
              "Linux DMA-BUF rejects undersized stride cleanly");
    sony2fuji_gpu_surface_desc_v1 d3dDesc = rgbaDesc;
    d3dDesc.surface_kind = SONY2FUJI_GPU_SURFACE_D3D11_SHARED_HANDLE;
    checkPass(sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &d3dDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
              "Linux GLES rejects D3D11_SHARED_HANDLE cleanly");
    uint8_t foreignBytes[33];
    std::memset(foreignBytes, 0xA5, sizeof(foreignBytes));
    d3dDesc.flags = 2u;
    d3dDesc.native_handle = foreignBytes;
    const bool foreignOk =
        sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &d3dDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED &&
        std::all_of(foreignBytes, foreignBytes + sizeof(foreignBytes), [](uint8_t b) { return b == 0xA5; });
    checkPass(foreignOk, "Foreign surface_kind with export flag never writes through native_handle");

    // Undersized backing fd must be rejected via fstat without SIGBUS/SIGSEGV.
    LinuxMemfdHolder tinyMem;
    tinyMem.fd = ::memfd_create("rawlab-m5-tiny", MFD_CLOEXEC);
    checkPass(tinyMem.fd >= 0 && ::ftruncate(tinyMem.fd, 64) == 0, "allocate undersized 64-byte memfd");
    sony2fuji_gpu_surface_desc_v1 tinyDesc = rgbaDesc;
    tinyDesc.native_handle = &tinyMem.fd;
    checkPass(sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &tinyDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
              "Linux DMA-BUF rejects undersized backing fd cleanly without SIGBUS");

    // Unknown or conflicting flags must be rejected cleanly and reset zeroed ExportSlot.fd to -1.
    sony2fuji_gpu_surface_desc_v1 badFlagsDesc = rgbaDesc;
    badFlagsDesc.flags = 0x80u;
    checkPass(sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &badFlagsDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED,
              "Linux DMA-BUF rejects unknown flags cleanly");

    struct ConflictExportSlot {
        int32_t fd = 0; uint32_t fourcc = 0; uint32_t stride = 0; uint32_t offset = 0;
        uint64_t mod = 0; uint32_t planes = 0; uint32_t reserved = 0;
    } conflictSlot{};
    sony2fuji_gpu_surface_desc_v1 conflictDesc = rgbaDesc;
    conflictDesc.flags = 3u;
    conflictDesc.native_handle = &conflictSlot;
    checkPass(sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &conflictDesc, nullptr, nullptr) == SONY2FUJI_STATUS_UNSUPPORTED &&
                  conflictSlot.fd == -1,
              "Linux DMA-BUF rejects conflicting import+export flags and resets ExportSlot.fd to -1");

    struct ExportSlot {
        int32_t fd = -1; uint32_t fourcc = 0; uint32_t stride = 0; uint32_t offset = 0;
        uint64_t mod = 0; uint32_t planes = 0; uint32_t reserved = 0;
    } slot{};
    sony2fuji_gpu_surface_desc_v1 expDesc = rgbaDesc;
    expDesc.flags = 2u;
    expDesc.native_handle = &slot;
    const sony2fuji_status expSt = sony2fuji_session_render_surface_committed(forceSess, &surfOpts, &expDesc, nullptr, nullptr);
    if (expSt == SONY2FUJI_STATUS_OK) {
        checkPass(slot.fd >= 0 && slot.stride >= w * 4u && slot.planes == 1u, "Hardware DMA-BUF export returned valid fd");
        if (slot.fd >= 0) ::close(slot.fd);
    } else {
        checkPass(expSt == SONY2FUJI_STATUS_UNSUPPORTED && slot.fd == -1,
                  "Software EGL DMA-BUF export fails cleanly without leaking fd");
    }

    sony2fuji_release_buffer(&withClip.clipping_mask);
    sony2fuji_release_buffer(&cpuClip);
    sony2fuji_release_buffer(&refBuf);
    sony2fuji_session_destroy(forceSess);
}
#endif

}

int main() {
    rawlab::test::resetFailures();
    testSurfaceCapsAndExecutorCAbi();
    testSurfaceRenderValidationAndNonMetalRejection();
#if defined(__APPLE__) && defined(SONY2FUJI_ENABLE_METAL)
    testMetalIOSurfaceRenderAndStats();
    testMetalHdrDisplaySurface();
    testMetalSurfacesRespectTextureSizeLimit();
#endif
#if defined(__linux__) && !defined(__ANDROID__) && defined(SONY2FUJI_ENABLE_GLES) && !defined(SONY2FUJI_FAKE_EGL_GLES)
    testLinuxDmabufRenderAndStats();
#endif
    return rawlab::test::failureCount() == 0 ? 0 : 1;
}
