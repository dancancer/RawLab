#include "jni_internal.h"
#include "codecs/hdr/hdr_heif.h"
#include "codecs/raster/display_image_portable_internal.h"
#include "codecs/raster/tiff_raster_decoder.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>

namespace {

using namespace rawlab::jni;

void handleHeifException(JNIEnv* env) noexcept {
    try {
        throw;
    } catch (const std::bad_alloc&) {
        throwJava(env, "java/lang/OutOfMemoryError", "Not enough memory for HEIF");
    } catch (const sony2fuji::hdr::Error& error) {
        throwJava(env, error.status == sony2fuji::RenderStatus::OutOfMemory
            ? "java/lang/OutOfMemoryError" : "java/io/IOException", error.what());
    } catch (const std::exception& error) {
        throwJava(env, "java/io/IOException", error.what());
    } catch (...) {
        throwJava(env, "java/io/IOException", "Unable to decode HEIF");
    }
}

sony2fuji::hdr::SDRHEIFLimits mobileLimits() {
    sony2fuji::hdr::SDRHEIFLimits limits;
    limits.maxPixels = sony2fuji::kMaxMobileRasterPixels;
    // 16 位像素在会话里沿用 PNG、TIFF 的上限，更大的图改用 8 位打开。
    limits.reduceDepthAbove = rawlab::kMaxTiff16Pixels;
    return limits;
}

jobject rgba8Bitmap(JNIEnv* env, const void* pixels, uint32_t width, uint32_t height, size_t stride) {
    const auto& cache = jniCache(env);
    LocalRef bitmap(env, env->CallStaticObjectMethod(
        cache.nativeFrame.clazz, cache.nativeFrame.allocateBitmap,
        static_cast<jint>(width), static_cast<jint>(height), static_cast<jobject>(nullptr)));
    if (env->ExceptionCheck()) return nullptr;
    if (!bitmap) throw std::bad_alloc();
    {
        AndroidBitmapInfo info{};
        OutputBitmapLock lock(env, bitmap.get(), info, width, height);
        const auto* input = static_cast<const uint8_t*>(pixels);
        auto* output = static_cast<uint8_t*>(lock.locked);
        for (uint32_t row = 0; row < height; ++row)
            std::memcpy(output + size_t(row) * info.stride, input + size_t(row) * stride, size_t(width) * 4);
    }
    return bitmap.release();
}

}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_rawlab_android_raster_NativeHeif_nativeSize(JNIEnv* env, jobject, jstring path) {
    try {
        UtfChars source(env, path);
        if (!source.chars || !*source.chars)
            throw std::invalid_argument("Missing HEIF path");
        const auto info = sony2fuji::hdr::inspectSDRHEIFFile(source.chars, mobileLimits());
        const jint size[2] = {static_cast<jint>(info.width), static_cast<jint>(info.height)};
        LocalRef result(env, env->NewIntArray(2));
        if (!result) return nullptr;
        env->SetIntArrayRegion(static_cast<jintArray>(result.get()), 0, 2, size);
        return static_cast<jintArray>(result.release());
    } catch (...) {
        handleHeifException(env);
    }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_raster_NativeHeif_nativeDecode(
    JNIEnv* env, jobject, jstring path, jintArray outSize) {
    try {
        if (!outSize || env->GetArrayLength(outSize) < 2)
            throw std::invalid_argument("Invalid HEIF size output array");
        UtfChars source(env, path);
        if (!source.chars || !*source.chars)
            throw std::invalid_argument("Missing HEIF path");
        const auto image = sony2fuji::hdr::decodeSDRHEIFFile(source.chars, nullptr, mobileLimits());
        const jint size[2] = {static_cast<jint>(image.width), static_cast<jint>(image.height)};
        env->SetIntArrayRegion(outSize, 0, 2, size);
        if (env->ExceptionCheck()) return nullptr;
        if (image.bitsPerComponent == 8)
            return rgba8Bitmap(env, image.pixels.data(), image.width, image.height, size_t(image.width) * 4);
        // NativePng16.release 用 free 归还这块内存。
        rawlab::Tiff16Pixels pixels(static_cast<uint16_t*>(std::malloc(image.pixels.size())));
        if (!pixels) throw std::bad_alloc();
        std::memcpy(pixels.get(), image.pixels.data(), image.pixels.size());
        jobject buffer = env->NewDirectByteBuffer(pixels.get(), static_cast<jlong>(image.pixels.size()));
        if (!buffer) {
            if (!env->ExceptionCheck()) throw std::bad_alloc();
            return nullptr;
        }
        pixels.release();
        return buffer;
    } catch (...) {
        handleHeifException(env);
    }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_raster_NativeHeif_nativeDecodeThumbnail(
    JNIEnv* env, jobject, jstring path, jint maxEdge) {
    using namespace sony2fuji;
    try {
        UtfChars source(env, path);
        if (!source.chars || !*source.chars)
            throw std::invalid_argument("Missing HEIF path");
        const uint32_t edge = static_cast<uint32_t>(std::max<jint>(1, maxEdge));
        const auto image = hdr::decodeSDRHEIFThumbnail(source.chars, edge, mobileLimits());
        uint32_t width = image.width, height = image.height;
        portable_raster::previewTargetSize(image.width, image.height, edge, width, height);
        if (width == image.width && height == image.height)
            return rgba8Bitmap(env, image.pixels.data(), width, height, size_t(width) * 4);
        OwnedPixelBuffer full, scaled;
        if (portable_raster::allocatePixelBuffer(image.width, image.height, PixelBufferFormat::RGBA8, full) != RenderStatus::Ok)
            throw std::bad_alloc();
        for (uint32_t row = 0; row < image.height; ++row)
            std::memcpy(static_cast<uint8_t*>(full.data) + size_t(row) * full.strideBytes,
                image.pixels.data() + size_t(row) * image.width * 4, size_t(image.width) * 4);
        if (portable_raster::downsampleRgba8(full, width, height, scaled) != RenderStatus::Ok)
            throw std::bad_alloc();
        return rgba8Bitmap(env, scaled.data, width, height, scaled.strideBytes);
    } catch (...) {
        handleHeifException(env);
    }
    return nullptr;
}
