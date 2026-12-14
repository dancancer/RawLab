#include "sony2fuji/ffi/sony2fuji_c.h"
#include "jni_internal.h"
#include "core/wavelet_denoise.h"
#include "core/hdr_rendering.h"
#include "core/hdr_pipeline.h"
#include "core/simd_hwy.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>

extern "C" void sony2fuji_release_blob(sony2fuji_blob* blob) {
    if (!blob) return;
    std::free(blob->data);
    blob->data = nullptr;
    blob->size_bytes = 0;
}

extern "C" const char* sony2fuji_status_message(sony2fuji_status status) {
    switch (status) {
        case SONY2FUJI_STATUS_OK: return "OK";
        case SONY2FUJI_STATUS_INVALID_ARGUMENT: return "Invalid argument";
        case SONY2FUJI_STATUS_UNSUPPORTED: return "Unsupported";
        case SONY2FUJI_STATUS_IO_ERROR: return "I/O error";
        case SONY2FUJI_STATUS_OUT_OF_MEMORY: return "Out of memory";
        case SONY2FUJI_STATUS_OUTPUT_IO_ERROR: return "Output I/O error";
        case SONY2FUJI_STATUS_CANCELLED: return "Cancelled";
        case SONY2FUJI_STATUS_PROCESSING_ERROR: return "Processing error";
        default: return "Unknown error";
    }
}

namespace sony2fuji {

bool validWaveletDenoiseOptions(const WaveletDenoiseOptions& options) {
    if (!validProcessingVersion(options.processingVersion)) return false;
    for (float value : {options.luma, options.chroma, options.coarse}) {
        if (!std::isfinite(value) || value < 0.0f || value > 100.0f) return false;
    }
    return true;
}

void validateHDRRenderOptions(const HDRRenderOptions&) {
    throw std::logic_error("HDR render pipeline is not linked into host JVM JNI library");
}

namespace hdr {

std::shared_ptr<const HDRLook> loadLookResource(const char*, std::string_view) {
    throw std::logic_error("HDR look loader is not linked into host JVM JNI library");
}

} // namespace hdr

namespace simd_hwy {

void convolveRowHorizontal(const float* src, float* dst, int width, const float* weights, int radius) noexcept {
    for (int x = 0; x < width; ++x) {
        float acc = src[x] * weights[0];
        for (int k = 1; k <= radius; ++k) {
            const int xl = std::max(0, x - k);
            const int xr = std::min(width - 1, x + k);
            acc += (src[xl] + src[xr]) * weights[k];
        }
        dst[x] = acc;
    }
}

void convolveRowVertical(const float* const* rowPtrs, float* dst, int width, const float* weights, int tapCount) noexcept {
    for (int x = 0; x < width; ++x) {
        float acc = 0.0f;
        for (int t = 0; t < tapCount; ++t) acc += rowPtrs[t][x] * weights[t];
        dst[x] = acc;
    }
}

void minMaxRowHorizontal(const float* src, float* dstMin, float* dstMax, int width, int radius) noexcept {
    for (int x = 0; x < width; ++x) {
        float lo = src[x], hi = src[x];
        const int x0 = std::max(0, x - radius), x1 = std::min(width - 1, x + radius);
        for (int k = x0; k <= x1; ++k) { lo = std::min(lo, src[k]); hi = std::max(hi, src[k]); }
        dstMin[x] = lo; dstMax[x] = hi;
    }
}

void minMaxRowVertical(const float* const* minRows, const float* const* maxRows, float* dstMin, float* dstMax, int width, int tapCount) noexcept {
    for (int x = 0; x < width; ++x) {
        float lo = minRows[0][x], hi = maxRows[0][x];
        for (int t = 1; t < tapCount; ++t) { lo = std::min(lo, minRows[t][x]); hi = std::max(hi, maxRows[t][x]); }
        dstMin[x] = lo; dstMax[x] = hi;
    }
}

void max3RowHorizontal(const float* src, float* dst, int width) noexcept {
    for (int x = 0; x < width; ++x) {
        dst[x] = std::max({src[std::max(0, x - 1)], src[x], src[std::min(width - 1, x + 1)]});
    }
}

void max3RowVertical(const float* row0, const float* row1, const float* row2, float* dst, int width) noexcept {
    for (int x = 0; x < width; ++x) dst[x] = std::max({row0[x], row1[x], row2[x]});
}

void sobelMagnitudeRow(const float* r0, const float* r1, const float* r2, float* dst, int width) noexcept {
    for (int x = 0; x < width; ++x) {
        const int xl = std::max(0, x - 1), xr = std::min(width - 1, x + 1);
        const float gx = -r0[xl] + r0[xr] - 2.0f * r1[xl] + 2.0f * r1[xr] - r2[xl] + r2[xr];
        const float gy = -r0[xl] - 2.0f * r0[x] - r0[xr] + r2[xl] + 2.0f * r2[x] + r2[xr];
        dst[x] = std::sqrt(gx * gx + gy * gy);
    }
}

} // namespace simd_hwy

} // namespace sony2fuji

extern "C" sony2fuji_status sony2fuji_point_color_preview_swatch(
    float,
    float,
    float,
    float,
    float,
    float,
    float*,
    float*
) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

extern "C" sony2fuji_status sony2fuji_inspect_raw_focus_point(
    const char*,
    sony2fuji_focus_point_info*
) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

extern "C" sony2fuji_status sony2fuji_project_focus_point(
    const sony2fuji_focus_point_info*,
    const sony2fuji_geometry_config*,
    const sony2fuji_perspective_config*,
    sony2fuji_focus_point_projection*
) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

extern "C" sony2fuji_status sony2fuji_session_project_focus_point(
    sony2fuji_session*,
    const char*,
    const sony2fuji_focus_point_info*,
    const sony2fuji_geometry_config*,
    const sony2fuji_perspective_config*,
    sony2fuji_focus_point_projection*
) {
    return SONY2FUJI_STATUS_UNSUPPORTED;
}

namespace rawlab::jni {

std::shared_ptr<Session> acquireSession(jlong) {
    throw std::invalid_argument("Processor is closed");
}

void handleSdrException(JNIEnv* env, const char* fallbackMessage) noexcept {
    if (env && !env->ExceptionCheck()) {
        if (jclass clazz = env->FindClass("java/lang/IllegalArgumentException")) {
            env->ThrowNew(clazz, fallbackMessage ? fallbackMessage : "Host JNI error");
            env->DeleteLocalRef(clazz);
        }
    }
}

BitmapPixels::BitmapPixels(JNIEnv* e, jobject bitmap, jint, jint, jint, bool)
    : env(e), value(bitmap) {
    throw std::runtime_error("BitmapPixels is not supported in host JVM test shim");
}

OutputBitmapLock::OutputBitmapLock(JNIEnv* e, jobject bmp, AndroidBitmapInfo&, uint32_t, uint32_t)
    : env(e), bitmap(bmp) {
    throw std::runtime_error("OutputBitmapLock is not supported in host JVM test shim");
}

} // namespace rawlab::jni
