#include "jni_internal.h"

#include <algorithm>
#include <cstdint>
#include <new>
#include <stdexcept>

// HDR 亮度统计与显示映射的 JNI 绑定：像素数学全部在共享核心，这里只做直接 Bitmap 锁、数组钉住与状态翻译。
namespace {

using namespace rawlab::jni;

constexpr uint32_t kDisplayRowBand = 16u;

// 钉住期间不得调用其他 JNI 函数，异常一律在释放之后抛出。
struct CriticalArray {
    JNIEnv* env;
    jarray array;
    jint mode;
    void* data;
    CriticalArray(JNIEnv* e, jarray a, jint m) : env(e), array(a), mode(m), data(e->GetPrimitiveArrayCritical(a, nullptr)) {}
    ~CriticalArray() { if (data) env->ReleasePrimitiveArrayCritical(array, data, mode); }
    CriticalArray(const CriticalArray&) = delete;
    CriticalArray& operator=(const CriticalArray&) = delete;
};

struct F16BitmapLock {
    JNIEnv* env;
    jobject bitmap;
    void* locked = nullptr;

    F16BitmapLock(JNIEnv* e, jobject bmp, AndroidBitmapInfo& info, uint32_t expectedWidth, uint32_t expectedHeight)
        : env(e), bitmap(bmp) {
        if (!bmp) throw std::invalid_argument("Missing output bitmap");
        if (AndroidBitmap_getInfo(e, bmp, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
            info.format != ANDROID_BITMAP_FORMAT_RGBA_F16 ||
            info.width != expectedWidth || info.height != expectedHeight ||
            info.stride < static_cast<uint64_t>(expectedWidth) * 8u) {
            throw std::invalid_argument("Invalid RGBA_F16 output bitmap");
        }
        const int rc = AndroidBitmap_lockPixels(e, bmp, &locked);
        if (rc == ANDROID_BITMAP_RESULT_ALLOCATION_FAILED) throw std::bad_alloc();
        if (rc != ANDROID_BITMAP_RESULT_SUCCESS || !locked) {
            locked = nullptr;
            throw std::runtime_error("Cannot lock RGBA_F16 output bitmap");
        }
    }

    ~F16BitmapLock() { if (locked) AndroidBitmap_unlockPixels(env, bitmap); }
    F16BitmapLock(const F16BitmapLock&) = delete;
    F16BitmapLock& operator=(const F16BitmapLock&) = delete;
};

sony2fuji_hdr_buffer_v1 floatPlane(void* data, uint64_t floats, uint32_t width, uint32_t height, uint64_t strideFloats) {
    sony2fuji_hdr_buffer_v1 plane{};
    plane.version = SONY2FUJI_HDR_VERSION;
    plane.struct_size = sizeof(plane);
    plane.data = data;
    plane.size_bytes = floats * sizeof(float);
    plane.width = width;
    plane.height = height;
    plane.stride_bytes = strideFloats * sizeof(float);
    plane.pixel_format = SONY2FUJI_HDR_RGB32F_LINEAR;
    plane.color_encoding = SONY2FUJI_HDR_LINEAR_SRGB;
    return plane;
}

bool validHdrFloatPlane(const sony2fuji_hdr_buffer_v1& buffer) {
    return buffer.data && buffer.width > 0 && buffer.height > 0 &&
        buffer.pixel_format == SONY2FUJI_HDR_RGB32F_LINEAR &&
        buffer.stride_bytes >= static_cast<uint64_t>(buffer.width) * 3u * sizeof(float);
}

sony2fuji_hdr_buffer_v1 rowSlice(const sony2fuji_hdr_buffer_v1& source, uint32_t firstRow, uint32_t rows) {
    sony2fuji_hdr_buffer_v1 slice = source;
    slice.data = const_cast<uint8_t*>(
        static_cast<const uint8_t*>(source.data) + static_cast<uint64_t>(firstRow) * source.stride_bytes);
    slice.height = rows;
    slice.size_bytes = static_cast<uint64_t>(rows - 1u) * source.stride_bytes +
        static_cast<uint64_t>(source.width) * 3u * sizeof(float);
    return slice;
}

void throwDisplayStatus(JNIEnv* env, sony2fuji_status status) {
    if (status == SONY2FUJI_STATUS_OUT_OF_MEMORY) {
        throwJava(env, "java/lang/OutOfMemoryError", "Not enough memory for HDR display");
    } else if (status == SONY2FUJI_STATUS_INVALID_ARGUMENT || status == SONY2FUJI_STATUS_UNSUPPORTED) {
        throwJava(env, "java/lang/IllegalArgumentException", "Invalid or non-finite HDR display input");
    } else {
        throwJava(env, "java/lang/IllegalStateException", "HDR display mapping failed");
    }
}

void handleDisplayException(JNIEnv* env) noexcept {
    try {
        throw;
    } catch (const std::bad_alloc&) {
        throwJava(env, "java/lang/OutOfMemoryError", "Not enough memory for HDR display");
    } catch (const std::invalid_argument& error) {
        throwJava(env, "java/lang/IllegalArgumentException", error.what());
    } catch (const std::exception& error) {
        throwJava(env, "java/lang/IllegalStateException", error.what());
    } catch (...) {
        throwJava(env, "java/lang/IllegalStateException", "HDR display mapping failed");
    }
}

jmethodID resolveCancelRunMethod(JNIEnv* env, jobject cancelCallback, LocalRef& runnableClassRef) {
    if (!cancelCallback) return nullptr;
    runnableClassRef.reset(env->FindClass("java/lang/Runnable"));
    if (!runnableClassRef) return nullptr;
    jmethodID runMethod = env->GetMethodID(static_cast<jclass>(runnableClassRef.get()), "run", "()V");
    if (!runMethod) throw std::runtime_error("Missing Runnable.run()");
    return runMethod;
}

} // namespace

extern "C" JNIEXPORT jint JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeAnalyzeLuminance(JNIEnv* env, jclass, jfloatArray values,
    jint width, jint height, jint stride, jintArray bins, jfloatArray peak) {
    if (!values || !bins || !peak || width <= 0 || height <= 0 || stride <= 0 ||
        env->GetArrayLength(bins) < static_cast<jsize>(SONY2FUJI_HDR_LUMINANCE_BINS) || env->GetArrayLength(peak) < 1) {
        throwJava(env, "java/lang/IllegalArgumentException", "Invalid HDR statistics request");
        return 0;
    }
    const auto length = static_cast<uint64_t>(env->GetArrayLength(values));
    uint32_t counts[SONY2FUJI_HDR_LUMINANCE_BINS] = {};
    uint32_t above = 0;
    float peakValue = 1;
    sony2fuji_status status = SONY2FUJI_STATUS_OUT_OF_MEMORY;
    {
        CriticalArray pixels(env, values, JNI_ABORT);
        if (pixels.data) {
            const auto plane = floatPlane(pixels.data, length, uint32_t(width), uint32_t(height), uint64_t(stride));
            status = sony2fuji_hdr_analyze_luminance(&plane, counts, &above, &peakValue);
        }
    }
    if (status != SONY2FUJI_STATUS_OK) {
        throwDisplayStatus(env, status);
        return 0;
    }
    env->SetIntArrayRegion(bins, 0, static_cast<jsize>(SONY2FUJI_HDR_LUMINANCE_BINS), reinterpret_cast<const jint*>(counts));
    env->SetFloatArrayRegion(peak, 0, 1, &peakValue);
    return static_cast<jint>(above);
}

extern "C" JNIEXPORT jint JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeAnalyzePairLuminance(JNIEnv* env, jclass, jlong pairId,
    jintArray bins, jfloatArray peak) {
    try {
        if (!bins || !peak ||
            env->GetArrayLength(bins) < static_cast<jsize>(SONY2FUJI_HDR_LUMINANCE_BINS) || env->GetArrayLength(peak) < 1) {
            throw std::invalid_argument("Invalid HDR statistics request");
        }
        const auto pairOwner = acquireHdrPair(pairId);
        const auto& hdr = pairOwner->value.hdr;
        if (!validHdrFloatPlane(hdr)) {
            throw std::invalid_argument("Invalid HDR float plane");
        }
        uint32_t counts[SONY2FUJI_HDR_LUMINANCE_BINS] = {};
        uint32_t above = 0;
        float peakValue = 1;
        const auto status = sony2fuji_hdr_analyze_luminance(&hdr, counts, &above, &peakValue);
        if (status != SONY2FUJI_STATUS_OK) {
            throwDisplayStatus(env, status);
            return 0;
        }
        env->SetIntArrayRegion(bins, 0, static_cast<jsize>(SONY2FUJI_HDR_LUMINANCE_BINS), reinterpret_cast<const jint*>(counts));
        env->SetFloatArrayRegion(peak, 0, 1, &peakValue);
        return static_cast<jint>(above);
    } catch (...) { handleDisplayException(env); }
    return 0;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayPairBitmap(JNIEnv* env, jclass, jlong pairId,
    jfloat displayHeadroom, jfloat contentHeadroom, jint flags, jobject bitmap, jobject cancelCallback) {
    try {
        const auto pairOwner = acquireHdrPair(pairId);
        const auto& hdr = pairOwner->value.hdr;
        const auto& sdr = pairOwner->value.sdr;
        if (!validHdrFloatPlane(hdr) || !validHdrFloatPlane(sdr) ||
            sdr.width != hdr.width || sdr.height != hdr.height) {
            throw std::invalid_argument("Invalid HDR display pair");
        }
        AndroidBitmapInfo info{};
        F16BitmapLock lock(env, bitmap, info, hdr.width, hdr.height);
        sony2fuji_status status = SONY2FUJI_STATUS_OK;
        if (!cancelCallback) {
            const uint64_t dstSize = static_cast<uint64_t>(info.height - 1u) * info.stride +
                static_cast<uint64_t>(info.width) * 8u;
            status = sony2fuji_hdr_display_into(&hdr, &sdr, displayHeadroom, contentHeadroom,
                static_cast<uint32_t>(flags), lock.locked, dstSize, info.stride);
        } else {
            LocalRef runnableClass(env, nullptr);
            jmethodID runMethod = resolveCancelRunMethod(env, cancelCallback, runnableClass);
            if (env->ExceptionCheck()) return JNI_FALSE;
            for (uint32_t firstRow = 0; firstRow < hdr.height; firstRow += kDisplayRowBand) {
                env->CallVoidMethod(cancelCallback, runMethod);
                if (env->ExceptionCheck()) return JNI_FALSE;
                const uint32_t rows = std::min(kDisplayRowBand, hdr.height - firstRow);
                const auto hdrSlice = rowSlice(hdr, firstRow, rows);
                const auto sdrSlice = rowSlice(sdr, firstRow, rows);
                uint8_t* dstSlice = static_cast<uint8_t*>(lock.locked) + static_cast<uint64_t>(firstRow) * info.stride;
                const uint64_t dstSize = static_cast<uint64_t>(rows - 1u) * info.stride +
                    static_cast<uint64_t>(info.width) * 8u;
                status = sony2fuji_hdr_display_into(&hdrSlice, &sdrSlice, displayHeadroom, contentHeadroom,
                    static_cast<uint32_t>(flags), dstSlice, dstSize, info.stride);
                if (status != SONY2FUJI_STATUS_OK) break;
            }
        }
        if (status == SONY2FUJI_STATUS_OK) return JNI_TRUE;
        if (status == SONY2FUJI_STATUS_PROCESSING_ERROR) return JNI_FALSE;
        throwDisplayStatus(env, status);
    } catch (...) { handleDisplayException(env); }
    return JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeDisplayFloatBitmap(JNIEnv* env, jclass, jfloatArray hdr,
    jfloatArray sdr, jint width, jint height, jfloat displayHeadroom, jfloat contentHeadroom, jint flags,
    jobject bitmap, jobject cancelCallback) {
    try {
        const uint64_t pixels = width > 0 && height > 0 ? static_cast<uint64_t>(width) * static_cast<uint64_t>(height) : 0;
        if (!hdr || !sdr || pixels == 0 ||
            static_cast<uint64_t>(env->GetArrayLength(hdr)) < pixels * 3u ||
            static_cast<uint64_t>(env->GetArrayLength(sdr)) < pixels * 3u) {
            throw std::invalid_argument("Invalid HDR display request");
        }
        AndroidBitmapInfo info{};
        F16BitmapLock lock(env, bitmap, info, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        LocalRef runnableClass(env, nullptr);
        jmethodID runMethod = resolveCancelRunMethod(env, cancelCallback, runnableClass);
        if (env->ExceptionCheck()) return JNI_FALSE;
        const uint64_t rowFloats = static_cast<uint64_t>(width) * 3u;
        sony2fuji_status status = SONY2FUJI_STATUS_OK;
        for (uint32_t firstRow = 0; firstRow < static_cast<uint32_t>(height); firstRow += kDisplayRowBand) {
            if (runMethod) {
                env->CallVoidMethod(cancelCallback, runMethod);
                if (env->ExceptionCheck()) return JNI_FALSE;
            }
            const uint32_t rows = std::min(kDisplayRowBand, static_cast<uint32_t>(height) - firstRow);
            const uint64_t offset = static_cast<uint64_t>(firstRow) * rowFloats;
            const uint64_t sliceFloats = static_cast<uint64_t>(rows) * rowFloats;
            uint8_t* dstSlice = static_cast<uint8_t*>(lock.locked) + static_cast<uint64_t>(firstRow) * info.stride;
            const uint64_t dstSize = static_cast<uint64_t>(rows - 1u) * info.stride +
                static_cast<uint64_t>(info.width) * 8u;
            {
                CriticalArray hdrPixels(env, hdr, JNI_ABORT);
                if (!hdrPixels.data) throw std::bad_alloc();
                CriticalArray sdrPixels(env, sdr, JNI_ABORT);
                if (!sdrPixels.data) throw std::bad_alloc();
                const auto hdrPlane = floatPlane(static_cast<float*>(hdrPixels.data) + offset, sliceFloats,
                    static_cast<uint32_t>(width), rows, rowFloats);
                const auto sdrPlane = floatPlane(static_cast<float*>(sdrPixels.data) + offset, sliceFloats,
                    static_cast<uint32_t>(width), rows, rowFloats);
                status = sony2fuji_hdr_display_into(&hdrPlane, &sdrPlane, displayHeadroom, contentHeadroom,
                    static_cast<uint32_t>(flags), dstSlice, dstSize, info.stride);
            }
            if (status != SONY2FUJI_STATUS_OK) break;
        }
        if (status == SONY2FUJI_STATUS_OK) return JNI_TRUE;
        if (status == SONY2FUJI_STATUS_PROCESSING_ERROR) return JNI_FALSE;
        throwDisplayStatus(env, status);
    } catch (...) { handleDisplayException(env); }
    return JNI_FALSE;
}
