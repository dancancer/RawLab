#include "jni_internal.h"
#include "png16_color.h"
#include "png16_decoder.h"

#if defined(__ANDROID__)
#include <android/api-level.h>
#include <android/hardware_buffer.h>
#include <android/hardware_buffer_jni.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>

namespace {

using namespace rawlab::jni;

#if defined(__ANDROID__)
struct SdrHardwareBufferGuard {
    AHardwareBuffer* buf = nullptr;
    SdrHardwareBufferGuard() = default;
    ~SdrHardwareBufferGuard() { if (buf) AHardwareBuffer_release(buf); }
    SdrHardwareBufferGuard(const SdrHardwareBufferGuard&) = delete;
    SdrHardwareBufferGuard& operator=(const SdrHardwareBufferGuard&) = delete;
};
#endif

struct StatsResultGuard {
    sony2fuji_image_stats_result_v1 value{};
    ~StatsResultGuard() { sony2fuji_release_buffer(&value.clipping_mask); }
};

void setIntOut(JNIEnv* env, jintArray arr, jint value) {
    if (!arr) return;
    env->SetIntArrayRegion(arr, 0, 1, &value);
}

} // namespace

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeSupportsHardwareBufferDisplay(JNIEnv*, jclass) {
#if !defined(__ANDROID__)
    return JNI_FALSE;
#else
    if (android_get_device_api_level() < 29) {
        return JNI_FALSE;
    }
    sony2fuji_gpu_surface_caps_v1 caps{SONY2FUJI_GPU_SURFACE_CAPS_V1_VERSION, sizeof(caps)};
    if (sony2fuji_gpu_query_surface_caps(SONY2FUJI_GPU_AUTO, &caps) != SONY2FUJI_STATUS_OK) {
        return JNI_FALSE;
    }
    const uint32_t ahbBit = 1u << static_cast<uint32_t>(SONY2FUJI_GPU_SURFACE_ANDROID_HARDWARE_BUFFER);
    return (caps.supported_surface_kinds & ahbBit) != 0u ? JNI_TRUE : JNI_FALSE;
#endif
}

extern "C" JNIEXPORT jint JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeRecommendedBatchConcurrency(JNIEnv*, jclass, jint stageKind) {
    const uint32_t safeStage = stageKind >= 0 ? static_cast<uint32_t>(stageKind) : 0u;
    const uint32_t recommended = sony2fuji_executor_recommended_concurrency(safeStage);
    return static_cast<jint>(std::clamp<uint32_t>(recommended, 1u, 8u));
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeRenderSdrHardwareBuffer(
    JNIEnv* env,
    jobject,
    jlong id,
    jstring editStateJson,
    jstring inputPath,
    jobject inputPixels,
    jint inputWidth,
    jint inputHeight,
    jint inputPixelFormat,
    jint edge,
    jint longEdge,
    jboolean interactive,
    jboolean viewportPreview,
    jint targetWidth,
    jint targetHeight,
    jboolean computeHistogram,
    jintArray histogramOut,
    jfloatArray wbOut,
    jintArray backendOut,
    jintArray statusOut,
    jlong cancellationGeneration
) {
    try {
        if (targetWidth <= 0 || targetHeight <= 0) {
            throw std::invalid_argument("Invalid HardwareBuffer surface dimensions");
        }
        if (histogramOut && env->GetArrayLength(histogramOut) != 768) {
            throw std::invalid_argument("Invalid histogram output array");
        }
        if (wbOut && env->GetArrayLength(wbOut) != 2) {
            throw std::invalid_argument("Invalid white balance output array");
        }
        if (backendOut && env->GetArrayLength(backendOut) != 1) {
            throw std::invalid_argument("Invalid backend output array");
        }
        if (statusOut && env->GetArrayLength(statusOut) != 1) {
            throw std::invalid_argument("Invalid status output array");
        }
        setIntOut(env, statusOut, static_cast<jint>(SONY2FUJI_STATUS_OK));
        if (env->ExceptionCheck()) return nullptr;

        UtfChars json(env, editStateJson), in(env, inputPath);
        if (editStateJson && (!json.chars || !*json.chars)) {
            throw std::invalid_argument("Missing edit state JSON");
        }

        SessionGuard guard(id);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        auto* session = guard.get();

        BitmapPixels inputBytes(env, inputPixels, inputWidth, inputHeight, inputPixelFormat);
        const auto options = makeRenderOptions(
            in.chars, inputBytes, inputWidth, inputHeight, inputPixelFormat,
            nullptr, SONY2FUJI_OUTPUT_RGBA8, edge, longEdge,
            interactive != JNI_FALSE, viewportPreview != JNI_FALSE, nullptr);

        StatsResultGuard statsGuard;
        statsGuard.value.version = SONY2FUJI_IMAGE_STATS_RESULT_V1_VERSION;
        statsGuard.value.struct_size = sizeof(statsGuard.value);
        statsGuard.value.flags = computeHistogram != JNI_FALSE ? SONY2FUJI_STATS_HISTOGRAM : 0u;
        sony2fuji_image_stats_result_v1* statsPtr =
            (computeHistogram != JNI_FALSE) ? &statsGuard.value : nullptr;

#if !defined(__ANDROID__)
        uint32_t dummyHandle = 1u;
        sony2fuji_gpu_surface_desc_v1 surf{};
        surf.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
        surf.struct_size = sizeof(surf);
        surf.surface_kind = SONY2FUJI_GPU_SURFACE_ANDROID_HARDWARE_BUFFER;
        surf.pixel_format = SONY2FUJI_PIXEL_RGBA8;
        surf.width = static_cast<uint32_t>(targetWidth);
        surf.height = static_cast<uint32_t>(targetHeight);
        surf.stride_bytes = static_cast<uint32_t>(targetWidth) * 4u;
        surf.native_handle = &dummyHandle;

        const sony2fuji_status status = json.chars
            ? sony2fuji_session_render_surface(session, &options, json.chars, &surf, statsPtr, nullptr)
            : sony2fuji_session_render_surface_committed(session, &options, &surf, statsPtr, nullptr);
        if (status == SONY2FUJI_STATUS_UNSUPPORTED &&
            sony2fuji_session_get_unsupported_reason(session) != SONY2FUJI_UNSUPPORTED_FORCE_GPU) {
            setIntOut(env, statusOut, static_cast<jint>(SONY2FUJI_STATUS_UNSUPPORTED));
            return nullptr;
        }
        check(status, session);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        if (backendOut) {
            setIntOut(env, backendOut, static_cast<jint>(sony2fuji_session_get_last_backend(session)));
            if (env->ExceptionCheck()) return nullptr;
        }
        setIntOut(env, statusOut, static_cast<jint>(SONY2FUJI_STATUS_UNSUPPORTED));
        return nullptr;
#else
        if (android_get_device_api_level() < 29) {
            setIntOut(env, statusOut, static_cast<jint>(SONY2FUJI_STATUS_UNSUPPORTED));
            return nullptr;
        }

        AHardwareBuffer_Desc request{};
        request.width = static_cast<uint32_t>(targetWidth);
        request.height = static_cast<uint32_t>(targetHeight);
        request.layers = 1u;
        request.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        request.usage = AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT;

        SdrHardwareBufferGuard hwBuffer;
        if (AHardwareBuffer_allocate(&request, &hwBuffer.buf) != 0 || !hwBuffer.buf) {
            setIntOut(env, statusOut, static_cast<jint>(SONY2FUJI_STATUS_UNSUPPORTED));
            return nullptr;
        }
        AHardwareBuffer_Desc actual{};
        AHardwareBuffer_describe(hwBuffer.buf, &actual);
        if (actual.format != AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM ||
            actual.width != static_cast<uint32_t>(targetWidth) ||
            actual.height != static_cast<uint32_t>(targetHeight) ||
            actual.stride < actual.width) {
            setIntOut(env, statusOut, static_cast<jint>(SONY2FUJI_STATUS_UNSUPPORTED));
            return nullptr;
        }

        sony2fuji_gpu_surface_desc_v1 surf{};
        surf.version = SONY2FUJI_GPU_SURFACE_DESC_V1_VERSION;
        surf.struct_size = sizeof(surf);
        surf.surface_kind = SONY2FUJI_GPU_SURFACE_ANDROID_HARDWARE_BUFFER;
        surf.pixel_format = SONY2FUJI_PIXEL_RGBA8;
        surf.width = actual.width;
        surf.height = actual.height;
        surf.stride_bytes = actual.stride * 4u;
        surf.usage_flags = static_cast<uint32_t>(actual.usage);
        surf.native_handle = hwBuffer.buf;

        const sony2fuji_status status = json.chars
            ? sony2fuji_session_render_surface(session, &options, json.chars, &surf, statsPtr, nullptr)
            : sony2fuji_session_render_surface_committed(session, &options, &surf, statsPtr, nullptr);
        if (status == SONY2FUJI_STATUS_UNSUPPORTED &&
            sony2fuji_session_get_unsupported_reason(session) != SONY2FUJI_UNSUPPORTED_FORCE_GPU) {
            setIntOut(env, statusOut, static_cast<jint>(SONY2FUJI_STATUS_UNSUPPORTED));
            return nullptr;
        }
        check(status, session);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);

        if (backendOut) {
            setIntOut(env, backendOut, static_cast<jint>(sony2fuji_session_get_last_backend(session)));
            if (env->ExceptionCheck()) return nullptr;
        }
        if (histogramOut && computeHistogram != JNI_FALSE) {
            jint signedBins[768];
            static_assert(sizeof(signedBins) == sizeof(statsGuard.value.bins));
            std::memcpy(signedBins, statsGuard.value.bins, sizeof(signedBins));
            env->SetIntArrayRegion(histogramOut, 0, 768, signedBins);
            if (env->ExceptionCheck()) return nullptr;
        }
        if (wbOut) {
            float kelvin = NAN, tint = NAN;
            if (inputPixels != nullptr ||
                sony2fuji_session_get_effective_raw_white_balance(session, &kelvin, &tint) != SONY2FUJI_STATUS_OK) {
                kelvin = NAN;
                tint = NAN;
            }
            const jfloat wbValues[2] = {kelvin, tint};
            env->SetFloatArrayRegion(wbOut, 0, 2, wbValues);
            if (env->ExceptionCheck()) return nullptr;
        }

        jobject javaBuffer = AHardwareBuffer_toHardwareBuffer(env, hwBuffer.buf);
        if (!javaBuffer && env->ExceptionCheck()) return nullptr;
        return javaBuffer;
#endif
    } catch (...) {
        handleSdrException(env, "Not enough memory to develop this RAW");
    }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_raster_NativePng16_nativeDecode(JNIEnv* env, jobject, jstring path,
    jint width, jint height, jint orientation) {
    try {
        UtfChars source(env, path);
        auto pixels = rawlab::decodePng16(source.chars, width, height, orientation);
        auto buffer = env->NewDirectByteBuffer(pixels.get(), int64_t(width) * height * 8);
        if (buffer) pixels.release();
        return buffer;
    } catch (const std::bad_alloc&) { throwJava(env, "java/lang/OutOfMemoryError", "Not enough memory for PNG");
    } catch (const std::exception& error) { throwJava(env, "java/io/IOException", error.what()); }
    return nullptr;
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_raster_NativePng16_nativeConvert(JNIEnv* env, jobject, jobject pixels, jbyteArray iccProfile) {
    try {
        auto* data = pixels ? static_cast<uint16_t*>(env->GetDirectBufferAddress(pixels)) : nullptr;
        const auto bytes = pixels ? env->GetDirectBufferCapacity(pixels) : -1;
        const jsize profileLength = iccProfile ? env->GetArrayLength(iccProfile) : 0;
        if (!data || bytes < 0 || bytes % 8 != 0 || profileLength <= 0) {
            throw std::invalid_argument("Invalid PNG color conversion buffer");
        }
        ByteArrayElements profile(env, iccProfile);
        if (env->ExceptionCheck()) return;
        rawlab::convertPng16ToSrgb(data, static_cast<size_t>(bytes / 8), profile.bytes, static_cast<size_t>(profileLength));
    } catch (const std::bad_alloc&) { throwJava(env, "java/lang/OutOfMemoryError", "Not enough memory for PNG");
    } catch (const std::exception& error) { throwJava(env, "java/io/IOException", error.what()); }
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_raster_NativePng16_nativeRelease(JNIEnv* env, jobject, jobject pixels) {
    rawlab::Png16Deleter{}(static_cast<uint16_t*>(env->GetDirectBufferAddress(pixels)));
}

extern "C" JNIEXPORT jint JNICALL
Java_com_rawlab_android_raster_NativeMpf_nativeInspectSdrJpegMpf(JNIEnv* env, jobject, jstring path) {
    try {
        UtfChars source(env, path);
        return source.chars ? static_cast<jint>(sony2fuji_inspect_sdr_jpeg_mpf(source.chars)) : -1;
    } catch (...) { return -1; }
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeRenderSharpenMaskPreview(
    JNIEnv* env, jclass, jobject sourceBitmap, jfloat radius, jfloat masking, jobject reusableBitmap) {
    try {
        AndroidBitmapInfo info{};
        if (!sourceBitmap || AndroidBitmap_getInfo(env, sourceBitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
            info.width == 0 || info.height == 0 || info.width > INT32_MAX || info.height > INT32_MAX) {
            throw std::invalid_argument("Invalid source bitmap for sharpen mask preview");
        }
        BitmapPixels pixels(env, sourceBitmap, static_cast<jint>(info.width), static_cast<jint>(info.height), SONY2FUJI_PIXEL_RGBA8);
        sony2fuji_buffer src{};
        src.data = const_cast<uint8_t*>(static_cast<const uint8_t*>(pixels.bytes));
        src.size_bytes = pixels.stride * static_cast<size_t>(info.height);
        src.width = info.width;
        src.height = info.height;
        src.stride_bytes = pixels.stride;
        src.pixel_format = SONY2FUJI_PIXEL_RGBA8;
        Buffer out;
        check(sony2fuji_render_sharpen_mask_preview(&src, radius, masking, &out.value));
        return writeRgba8Bitmap(env, out.value, reusableBitmap, nullptr);
    } catch (...) { handleSdrException(env, "Not enough memory for sharpen mask preview"); }
    return nullptr;
}
