#include "jni_internal.h"

#include <cstddef>
#include <cstdint>

namespace {
using rawlab::jni::LocalRef;
}  // namespace

extern "C" JNIEXPORT jlongArray JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeEstimateJpegFileSize(
    JNIEnv* env, jclass, jobject previewBitmap, jint nativeWidth, jint nativeHeight,
    jint longEdge, jint jpegQuality, jint colorSpace, jint codec) {
    try {
        if (nativeWidth <= 0 || nativeHeight <= 0 || longEdge < 0) return nullptr;
        sony2fuji_jpeg_size_estimate_config_v1 config{};
        config.version = 1u;
        config.struct_size = sizeof(config);
        config.native_width = static_cast<uint32_t>(nativeWidth);
        config.native_height = static_cast<uint32_t>(nativeHeight);
        config.long_edge = static_cast<uint32_t>(longEdge);
        config.jpeg_quality = static_cast<uint32_t>(jpegQuality);
        config.color_space = static_cast<uint32_t>(colorSpace);
        config.codec = static_cast<uint32_t>(codec);

        sony2fuji_jpeg_size_estimate_result_v1 result{};
        result.version = 1u;
        result.struct_size = sizeof(result);

        sony2fuji_status status = SONY2FUJI_STATUS_OK;
        if (previewBitmap != nullptr) {
            AndroidBitmapInfo info{};
            if (AndroidBitmap_getInfo(env, previewBitmap, &info) == ANDROID_BITMAP_RESULT_SUCCESS &&
                info.format == ANDROID_BITMAP_FORMAT_RGBA_8888 &&
                info.width > 0 && info.height > 0 && info.stride >= uint64_t(info.width) * 4) {
                void* locked = nullptr;
                if (AndroidBitmap_lockPixels(env, previewBitmap, &locked) == ANDROID_BITMAP_RESULT_SUCCESS && locked != nullptr) {
                    sony2fuji_buffer buf{};
                    buf.data = locked;
                    buf.size_bytes = static_cast<size_t>(info.stride) * info.height;
                    buf.width = info.width;
                    buf.height = info.height;
                    buf.stride_bytes = info.stride;
                    buf.pixel_format = SONY2FUJI_PIXEL_RGBA8;
                    status = sony2fuji_estimate_jpeg_file_size(&buf, &config, &result);
                    AndroidBitmap_unlockPixels(env, previewBitmap);
                } else {
                    status = sony2fuji_estimate_jpeg_file_size(nullptr, &config, &result);
                }
            } else {
                status = sony2fuji_estimate_jpeg_file_size(nullptr, &config, &result);
            }
        } else {
            status = sony2fuji_estimate_jpeg_file_size(nullptr, &config, &result);
        }
        if (status != SONY2FUJI_STATUS_OK) return nullptr;
        LocalRef out(env, env->NewLongArray(6));
        if (!out || env->ExceptionCheck()) { env->ExceptionClear(); return nullptr; }
        const jlong values[6] = {
            static_cast<jlong>(result.estimated_bytes),
            static_cast<jlong>(result.min_bytes),
            static_cast<jlong>(result.max_bytes),
            static_cast<jlong>(result.output_width),
            static_cast<jlong>(result.output_height),
            static_cast<jlong>(result.used_image_sample),
        };
        env->SetLongArrayRegion(out.asLongArray(), 0, 6, values);
        if (env->ExceptionCheck()) { env->ExceptionClear(); return nullptr; }
        return static_cast<jlongArray>(out.release());
    } catch (...) {
        if (env->ExceptionCheck()) env->ExceptionClear();
    }
    return nullptr;
}
