#include "jni_internal.h"
#include "codecs/raster/raster_icc_color.h"
#include "codecs/raster/tiff_raster_decoder.h"

#include <algorithm>
#include <cstdint>
#include <new>
#include <stdexcept>

namespace {

using namespace rawlab::jni;

void handleTiffException(JNIEnv* env) noexcept {
    try {
        throw;
    } catch (const std::bad_alloc&) {
        throwJava(env, "java/lang/OutOfMemoryError", "Not enough memory for TIFF");
    } catch (const std::exception& error) {
        throwJava(env, "java/io/IOException", error.what());
    } catch (...) {
        throwJava(env, "java/io/IOException", "Unable to decode TIFF");
    }
}

}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_raster_NativeTiff_nativeValidate(JNIEnv* env, jobject, jstring path) {
    try {
        UtfChars source(env, path);
        if (!source.chars || !*source.chars)
            throw std::invalid_argument("Missing TIFF path");
        const auto info = rawlab::inspectTiff(source.chars);
        if (!info.iccProfile.empty()) {
            rawlab::validateRasterIccProfile(info.iccProfile.data(), info.iccProfile.size());
        }
    } catch (...) {
        handleTiffException(env);
    }
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_raster_NativeTiff_nativeDecode(
    JNIEnv* env, jobject, jstring path, jintArray outMeta) {
    try {
        if (!outMeta || env->GetArrayLength(outMeta) < 3)
            throw std::invalid_argument("Invalid TIFF metadata output array");
        UtfChars source(env, path);
        if (!source.chars || !*source.chars)
            throw std::invalid_argument("Missing TIFF path");
        const auto info = rawlab::inspectTiff(source.chars);
        if (!info.iccProfile.empty()) {
            rawlab::validateRasterIccProfile(info.iccProfile.data(), info.iccProfile.size());
        }
        const jint meta[3] = {
            static_cast<jint>(info.orientedWidth),
            static_cast<jint>(info.orientedHeight),
            static_cast<jint>(info.bitDepth),
        };
        if (info.bitDepth == 8) {
            const auto& cache = jniCache(env);
            LocalRef bitmap(env, env->CallStaticObjectMethod(
                cache.nativeFrame.clazz, cache.nativeFrame.allocateBitmap,
                static_cast<jint>(info.orientedWidth),
                static_cast<jint>(info.orientedHeight),
                static_cast<jobject>(nullptr)));
            if (env->ExceptionCheck()) return nullptr;
            if (!bitmap) throw std::bad_alloc();
            {
                AndroidBitmapInfo bmpInfo{};
                OutputBitmapLock lock(env, bitmap.get(), bmpInfo,
                    static_cast<uint32_t>(info.orientedWidth),
                    static_cast<uint32_t>(info.orientedHeight));
                auto* dst = static_cast<uint8_t*>(lock.locked);
                rawlab::decodeTiff8(source.chars, info, dst, bmpInfo.stride);
                if (!info.iccProfile.empty()) {
                    rawlab::convertRgba8ToSrgb(
                        dst,
                        static_cast<size_t>(info.orientedWidth),
                        static_cast<size_t>(info.orientedHeight),
                        bmpInfo.stride,
                        info.iccProfile.data(),
                        info.iccProfile.size());
                }
            }
            env->SetIntArrayRegion(outMeta, 0, 3, meta);
            return env->ExceptionCheck() ? nullptr : bitmap.release();
        }
        auto pixels = rawlab::decodeTiff16(source.chars, info);
        const size_t pixelCount =
            static_cast<size_t>(info.orientedWidth) * static_cast<size_t>(info.orientedHeight);
        if (!info.iccProfile.empty()) {
            rawlab::convertPng16ToSrgb(
                pixels.get(), pixelCount, info.iccProfile.data(), info.iccProfile.size());
        }
        jobject buffer = env->NewDirectByteBuffer(
            pixels.get(), static_cast<jlong>(pixelCount) * 8);
        if (!buffer) {
            if (!env->ExceptionCheck()) throw std::bad_alloc();
            return nullptr;
        }
        env->SetIntArrayRegion(outMeta, 0, 3, meta);
        if (env->ExceptionCheck()) return nullptr;
        pixels.release();
        return buffer;
    } catch (...) {
        handleTiffException(env);
    }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_raster_NativeTiff_nativeDecodeThumbnail(
    JNIEnv* env, jobject, jstring path, jint maxEdge) {
    try {
        UtfChars source(env, path);
        if (!source.chars || !*source.chars)
            throw std::invalid_argument("Missing TIFF path");
        const auto info = rawlab::inspectTiff(source.chars);
        if (!info.iccProfile.empty()) {
            rawlab::validateRasterIccProfile(info.iccProfile.data(), info.iccProfile.size());
        }
        const int clampedEdge = std::max<int>(1, static_cast<int>(maxEdge));
        const int ow = info.orientedWidth;
        const int oh = info.orientedHeight;
        int dstW = ow;
        int dstH = oh;
        if (std::max(ow, oh) > clampedEdge) {
            if (ow >= oh) {
                dstW = clampedEdge;
                dstH = std::max<int>(1, static_cast<int>(
                    (static_cast<uint64_t>(oh) * static_cast<uint64_t>(clampedEdge) +
                        static_cast<uint64_t>(ow) / 2u) / static_cast<uint64_t>(ow)));
            } else {
                dstH = clampedEdge;
                dstW = std::max<int>(1, static_cast<int>(
                    (static_cast<uint64_t>(ow) * static_cast<uint64_t>(clampedEdge) +
                        static_cast<uint64_t>(oh) / 2u) / static_cast<uint64_t>(oh)));
            }
        }
        const auto& cache = jniCache(env);
        LocalRef bitmap(env, env->CallStaticObjectMethod(
            cache.nativeFrame.clazz, cache.nativeFrame.allocateBitmap,
            static_cast<jint>(dstW), static_cast<jint>(dstH),
            static_cast<jobject>(nullptr)));
        if (env->ExceptionCheck()) return nullptr;
        if (!bitmap) throw std::bad_alloc();
        {
            AndroidBitmapInfo bmpInfo{};
            OutputBitmapLock lock(env, bitmap.get(), bmpInfo,
                static_cast<uint32_t>(dstW), static_cast<uint32_t>(dstH));
            auto* dst = static_cast<uint8_t*>(lock.locked);
            rawlab::decodeTiffThumbnail8(source.chars, info, dstW, dstH, dst, bmpInfo.stride);
            if (!info.iccProfile.empty()) {
                rawlab::convertRgba8ToSrgb(
                    dst, static_cast<size_t>(dstW), static_cast<size_t>(dstH),
                    bmpInfo.stride, info.iccProfile.data(), info.iccProfile.size());
            }
        }
        return bitmap.release();
    } catch (...) {
        handleTiffException(env);
    }
    return nullptr;
}
