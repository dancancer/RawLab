#include "jni_internal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using namespace rawlab::jni;

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeWaveletDenoiseAvailable(JNIEnv*, jclass) {
    return sony2fuji_wavelet_denoise_available() != 0;
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeApplyParamsJson(
    JNIEnv* env, jobject, jlong id, jstring editStateJson) {
    try {
        UtfChars json(env, editStateJson);
        if (!json.chars || !*json.chars) throw std::invalid_argument("Missing edit state JSON");
        SessionGuard guard(id);
        check(sony2fuji_apply_params_json(guard.get(), json.chars), guard.get());
    } catch (...) { handleSdrException(env, "Failed to apply parameter JSON"); }
}

extern "C" JNIEXPORT void JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeApplyParamsBinary(
    JNIEnv* env, jobject, jlong id, jbyteArray frameBytes) {
    try {
        if (!frameBytes) throw std::invalid_argument("Missing binary parameter frame");
        const jsize len = env->GetArrayLength(frameBytes);
        if (len <= 0) throw std::invalid_argument("Empty binary parameter frame");
        std::vector<uint8_t> bytes(static_cast<size_t>(len));
        env->GetByteArrayRegion(frameBytes, 0, len, reinterpret_cast<jbyte*>(bytes.data()));
        if (env->ExceptionCheck()) throw std::invalid_argument("Failed to read binary parameter frame");
        SessionGuard guard(id);
        check(sony2fuji_apply_params_binary(guard.get(), bytes.data(), bytes.size()), guard.get());
    } catch (...) { handleSdrException(env, "Failed to apply binary parameter frame"); }
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeProcessCommitted(JNIEnv* env, jobject, jlong id,
    jstring inputPath, jobject inputPixels, jint inputWidth, jint inputHeight,
    jint inputPixelFormat, jstring outputPath, jint format, jint edge, jint longEdge,
    jboolean interactive, jboolean viewportPreview, jobject reusableBitmap, jlong cancellationGeneration,
    jintArray backendOut, jint metadataPrivacyFlags, jint jpegQuality) {
    try {
        UtfChars in(env, inputPath), out(env, outputPath);
        if (backendOut && env->GetArrayLength(backendOut) != 1) throw std::invalid_argument("Invalid backend output");
        SessionGuard guard(id);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        auto* session = guard.get();
        BitmapPixels inputBytes(env, inputPixels, inputWidth, inputHeight, inputPixelFormat);
        const auto options = makeRenderOptions(in.chars, inputBytes, inputWidth, inputHeight, inputPixelFormat,
            out.chars, format, edge, longEdge, interactive != JNI_FALSE, viewportPreview != JNI_FALSE, nullptr,
            false, static_cast<uint32_t>(metadataPrivacyFlags), jpegQuality);
        Buffer buffer;
        const auto status = sony2fuji_session_render_committed(
            session, &options, out.chars ? nullptr : &buffer.value, nullptr);
        if (out.chars && status == SONY2FUJI_STATUS_CANCELLED) std::remove(out.chars);
        check(status, session);
        if (!out.chars) check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        if (backendOut) {
            const auto backend = static_cast<jint>(sony2fuji_session_get_last_backend(session));
            env->SetIntArrayRegion(backendOut, 0, 1, &backend);
            if (env->ExceptionCheck()) return nullptr;
        }
        if (out.chars) return nullptr;
        return buildNativeFrame(env, session, buffer.value, reusableBitmap,
            interactive == JNI_FALSE, inputPixels == nullptr, &cancellation);
    } catch (...) { handleSdrException(env, "Not enough memory to develop this RAW"); }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeProcessRoiCommitted(JNIEnv* env, jobject, jlong id,
    jstring inputPath, jobject inputPixels, jint inputWidth, jint inputHeight,
    jint inputPixelFormat, jfloat x0, jfloat y0, jfloat x1, jfloat y1, jint maxOutputLongEdge,
    jlong cancellationGeneration) {
    try {
        UtfChars in(env, inputPath);
        if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1) || maxOutputLongEdge <= 0) {
            throw std::invalid_argument("Invalid ROI bounds");
        }
        sony2fuji_viewport_roi roi{sizeof(roi), 1u, x0, y0, x1, y1,
            static_cast<uint32_t>(std::clamp(maxOutputLongEdge, jint(1), jint(2048)))};
        SessionGuard guard(id);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        auto* session = guard.get();
        BitmapPixels inputBytes(env, inputPixels, inputWidth, inputHeight, inputPixelFormat);
        const auto options = makeRenderOptions(in.chars, inputBytes, inputWidth, inputHeight, inputPixelFormat,
            nullptr, 0, 1600, 0, false, true, &roi);
        Buffer buffer;
        sony2fuji_viewport_roi_result roiRes{};
        roiRes.struct_size = sizeof(roiRes);
        check(sony2fuji_session_render_committed(session, &options, &buffer.value, &roiRes), session);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        if (roiRes.active == 0) throw std::runtime_error("Viewport ROI result was not produced");
        LocalRef frame(env, buildNativeFrame(env, session, buffer.value, nullptr, false, false, &cancellation));
        if (!frame) return nullptr;
        const auto& cache = jniCache(env);
        LocalRef bounds(env, env->NewObject(cache.nativeRoiBounds.clazz, cache.nativeRoiBounds.ctor,
            static_cast<jint>(roiRes.native_x0), static_cast<jint>(roiRes.native_y0),
            static_cast<jint>(roiRes.native_x1), static_cast<jint>(roiRes.native_y1),
            static_cast<jint>(roiRes.full_native_width), static_cast<jint>(roiRes.full_native_height)));
        return bounds ? env->NewObject(cache.nativeRoiFrame.clazz, cache.nativeRoiFrame.ctor, frame.get(), bounds.get()) : nullptr;
    } catch (...) { handleSdrException(env, "Not enough memory to develop ROI"); }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeSampleHslCommitted(JNIEnv* env, jobject, jlong id,
    jstring inputPath, jobject inputPixels, jint inputWidth, jint inputHeight,
    jint inputPixelFormat, jint edge, jboolean interactive, jlong sourceRevision, jlong requestRevision,
    jfloat x, jfloat y, jlong cancellationGeneration) {
    try {
        UtfChars in(env, inputPath);
        SessionGuard guard(id);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        auto* session = guard.get();
        BitmapPixels inputBytes(env, inputPixels, inputWidth, inputHeight, inputPixelFormat);
        const auto options = makeRenderOptions(in.chars, inputBytes, inputWidth, inputHeight, inputPixelFormat,
            nullptr, 0, edge, 0, interactive != JNI_FALSE, edge > 0, nullptr, true);
        sony2fuji_hsl_probe* snapshot = nullptr;
        check(sony2fuji_session_create_hsl_probe_committed(session, &options,
            static_cast<uint64_t>(sourceRevision), static_cast<uint64_t>(requestRevision), &snapshot), session);
        std::unique_ptr<sony2fuji_hsl_probe, decltype(&sony2fuji_hsl_probe_destroy)> owned(snapshot, sony2fuji_hsl_probe_destroy);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        return sampleHslProbeResult(env, snapshot, sourceRevision, requestRevision, x, y);
    } catch (...) { handleSdrException(env, "Not enough memory for HSL probe"); }
    return nullptr;
}

extern "C" JNIEXPORT jintArray JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeGeometryCommitted(JNIEnv* env, jclass,
    jlong sessionId, jint width, jint height) {
    try {
        if (width <= 0 || height <= 0) throw std::invalid_argument("Invalid HDR geometry request");
        SessionGuard guard(sessionId);
        const auto execOptions = makeHdrRenderOptions(SONY2FUJI_INTENT_PREVIEW, 0);
        uint32_t outputWidth = 0, outputHeight = 0;
        sony2fuji_hdr_diagnostic_v1 diagnostic{SONY2FUJI_HDR_VERSION, sizeof(diagnostic)};
        if (sony2fuji_hdr_geometry_size_committed(guard.get(),
                static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                &execOptions, &outputWidth, &outputHeight, &diagnostic) != SONY2FUJI_STATUS_OK) {
            throw std::invalid_argument("Invalid HDR geometry");
        }
        const jint output[] = {jint(outputWidth), jint(outputHeight)};
        auto result = env->NewIntArray(2);
        if (result) env->SetIntArrayRegion(result, 0, 2, output);
        return result;
    } catch (const std::exception& error) { throwJava(env, "java/lang/IllegalArgumentException", error.what()); return nullptr; }
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeDecodeCameraRawCommitted(JNIEnv* env, jclass, jlong sessionId,
    jstring path, jint longEdge, jlong cancellationGeneration, jobject progressListener) {
    try {
        UtfChars source(env, path);
        if (!source.chars || !*source.chars || longEdge < 0 || longEdge > 65535) {
            throw std::invalid_argument("Invalid camera RAW HDR preview request");
        }
        SessionGuard guard(sessionId);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        ProgressScope progress(guard.get(), env, progressListener);
        if (cancellation.isCancelled()) throw NativeStatusError(SONY2FUJI_STATUS_CANCELLED);
        sony2fuji_hdr_decode_options_v1 options{SONY2FUJI_HDR_VERSION, sizeof(options),
            longEdge == 0 ? SONY2FUJI_INTENT_FINAL : SONY2FUJI_INTENT_PREVIEW, static_cast<uint32_t>(longEdge)};
        sony2fuji_hdr_image_pair_v1 result{SONY2FUJI_HDR_VERSION, sizeof(result)};
        sony2fuji_hdr_diagnostic_v1 diagnostic{SONY2FUJI_HDR_VERSION, sizeof(diagnostic)};
        const auto status = sony2fuji_hdr_decode_camera_raw_committed(
            guard.get(), source.chars, &options, &result, &diagnostic);
        return finishPair(&cancellation, status, diagnostic, result);
    } catch (...) { handleHdrException(env, "Not enough memory for camera RAW HDR decode"); }
    return 0;
}

extern "C" JNIEXPORT jlong JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderCommitted(JNIEnv* env, jclass, jlong sessionId,
    jlong sourceId, jint edge, jlong cancellationGeneration, jobject progressListener) {
    try {
        SessionGuard guard(sessionId);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        ProgressScope progress(guard.get(), env, progressListener);
        if (cancellation.isCancelled()) throw NativeStatusError(SONY2FUJI_STATUS_CANCELLED);
        const auto sourceOwner = acquireHdrPair(sourceId);
        const auto& source = sourceOwner->value;
        const auto execOptions = makeHdrRenderOptions(source.source_intent, edge);
        sony2fuji_hdr_image_pair_v1 result{SONY2FUJI_HDR_VERSION, sizeof(result)};
        sony2fuji_hdr_diagnostic_v1 diagnostic{SONY2FUJI_HDR_VERSION, sizeof(diagnostic)};
        const auto status = sony2fuji_hdr_render_committed(guard.get(), &source, &execOptions, &result, &diagnostic);
        return finishPair(&cancellation, status, diagnostic, result);
    } catch (...) { handleHdrException(env, "Not enough memory for HDR render"); }
    return 0;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderRoiCommitted(JNIEnv* env, jclass, jlong sessionId,
    jlong sourceId, jint edge, jfloat x0, jfloat y0, jfloat x1, jfloat y1, jint maxOutputLongEdge,
    jfloat baseContentHeadroom, jlong cancellationGeneration) {
    try {
        const auto roi = makeHdrRoi(x0, y0, x1, y1, maxOutputLongEdge, baseContentHeadroom);
        SessionGuard guard(sessionId);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        if (cancellation.isCancelled()) throw NativeStatusError(SONY2FUJI_STATUS_CANCELLED);
        const auto sourceOwner = acquireHdrPair(sourceId);
        const auto& source = sourceOwner->value;
        const auto execOptions = makeHdrRenderOptions(source.source_intent, edge);
        sony2fuji_hdr_image_pair_v1 result{SONY2FUJI_HDR_VERSION, sizeof(result)};
        sony2fuji_hdr_roi_result_v1 roiResult{SONY2FUJI_HDR_VERSION, sizeof(roiResult)};
        sony2fuji_hdr_diagnostic_v1 diagnostic{SONY2FUJI_HDR_VERSION, sizeof(diagnostic)};
        const auto status = sony2fuji_hdr_render_roi_committed(
            guard.get(), &source, &execOptions, &roi, &result, &roiResult, &diagnostic);
        return completeHdrRoiPair(env, cancellation, status, diagnostic, result, roiResult);
    } catch (...) { handleHdrException(env, "Not enough memory for HDR ROI render"); }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderCameraRawRoiCommitted(JNIEnv* env, jclass, jlong sessionId,
    jstring path, jint edge, jfloat x0, jfloat y0, jfloat x1, jfloat y1,
    jint maxOutputLongEdge, jfloat baseContentHeadroom, jlong cancellationGeneration) {
    try {
        UtfChars source(env, path);
        if (!source.chars || !*source.chars) throw std::invalid_argument("Invalid camera RAW HDR ROI request");
        const auto roi = makeHdrRoi(x0, y0, x1, y1, maxOutputLongEdge, baseContentHeadroom);
        const auto execOptions = makeHdrRenderOptions(SONY2FUJI_INTENT_PREVIEW, edge);
        SessionGuard guard(sessionId);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        if (cancellation.isCancelled()) throw NativeStatusError(SONY2FUJI_STATUS_CANCELLED);
        sony2fuji_hdr_image_pair_v1 result{SONY2FUJI_HDR_VERSION, sizeof(result)};
        sony2fuji_hdr_roi_result_v1 roiResult{SONY2FUJI_HDR_VERSION, sizeof(roiResult)};
        sony2fuji_hdr_diagnostic_v1 diagnostic{SONY2FUJI_HDR_VERSION, sizeof(diagnostic)};
        const auto status = sony2fuji_hdr_render_camera_raw_roi_committed(
            guard.get(), source.chars, &execOptions, &roi, &result, &roiResult, &diagnostic);
        return completeHdrRoiPair(env, cancellation, status, diagnostic, result, roiResult);
    } catch (...) { handleHdrException(env, "Not enough memory for camera RAW HDR ROI render"); }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeRenderFileRoiCommitted(JNIEnv* env, jclass, jlong sessionId,
    jstring path, jbyteArray expectedFingerprint, jint edge,
    jfloat x0, jfloat y0, jfloat x1, jfloat y1, jint maxOutputLongEdge, jfloat baseContentHeadroom,
    jlong cancellationGeneration) {
    try {
        if (!expectedFingerprint || env->GetArrayLength(expectedFingerprint) != 32) throw std::invalid_argument("Invalid HDR fingerprint");
        uint8_t expected[32]{};
        env->GetByteArrayRegion(expectedFingerprint, 0, 32, reinterpret_cast<jbyte*>(expected));
        if (env->ExceptionCheck()) throw std::invalid_argument("Failed to read HDR fingerprint");
        UtfChars source(env, path);
        if (!source.chars || !*source.chars) throw std::invalid_argument("Invalid HDR file ROI request");
        const auto roi = makeHdrRoi(x0, y0, x1, y1, maxOutputLongEdge, baseContentHeadroom);
        const auto execOptions = makeHdrRenderOptions(SONY2FUJI_INTENT_PREVIEW, edge);
        SessionGuard guard(sessionId);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        if (cancellation.isCancelled()) throw NativeStatusError(SONY2FUJI_STATUS_CANCELLED);
        sony2fuji_hdr_image_pair_v1 result{SONY2FUJI_HDR_VERSION, sizeof(result)};
        sony2fuji_hdr_roi_result_v1 roiResult{SONY2FUJI_HDR_VERSION, sizeof(roiResult)};
        sony2fuji_hdr_diagnostic_v1 diagnostic{SONY2FUJI_HDR_VERSION, sizeof(diagnostic)};
        const auto status = sony2fuji_hdr_render_file_roi_committed(
            guard.get(), source.chars, &execOptions, &roi, &result, &roiResult, &diagnostic);
        if (status == SONY2FUJI_STATUS_OK && std::memcmp(result.source_sha256, expected, 32) != 0) {
            sony2fuji_hdr_release_pair(&result);
            throw HDRStatusError(SONY2FUJI_STATUS_INVALID_ARGUMENT, {SONY2FUJI_HDR_VERSION, sizeof(diagnostic),
                SONY2FUJI_HDR_REASON_SOURCE_CHANGED, SONY2FUJI_HDR_FIELD_SOURCE});
        }
        return completeHdrRoiPair(env, cancellation, status, diagnostic, result, roiResult);
    } catch (...) { handleHdrException(env, "Not enough memory for HDR file ROI render"); }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeRoiSourceBoundsCommitted(JNIEnv* env, jclass, jlong sessionId,
    jint fullSourceWidth, jint fullSourceHeight, jint edge,
    jfloat x0, jfloat y0, jfloat x1, jfloat y1, jint maxOutputLongEdge, jfloat baseContentHeadroom) {
    try {
        if (fullSourceWidth <= 0 || fullSourceHeight <= 0) throw std::invalid_argument("Invalid HDR source bounds");
        const auto roi = makeHdrRoi(x0, y0, x1, y1, maxOutputLongEdge, baseContentHeadroom);
        const auto execOptions = makeHdrRenderOptions(SONY2FUJI_INTENT_PREVIEW, edge);
        SessionGuard guard(sessionId);
        sony2fuji_hdr_roi_source_bounds_v1 outBounds{SONY2FUJI_HDR_VERSION, sizeof(outBounds)};
        sony2fuji_hdr_diagnostic_v1 diagnostic{SONY2FUJI_HDR_VERSION, sizeof(diagnostic)};
        const auto status = sony2fuji_hdr_roi_source_bounds_committed(
            guard.get(), static_cast<uint32_t>(fullSourceWidth), static_cast<uint32_t>(fullSourceHeight),
            &execOptions, &roi, &outBounds, &diagnostic);
        if (status != SONY2FUJI_STATUS_OK) throw HDRStatusError(status, diagnostic);
        const auto& cache = jniCache(env);
        return env->NewObject(cache.nativeRoiBounds.clazz, cache.nativeRoiBounds.ctor,
            static_cast<jint>(outBounds.native_x0), static_cast<jint>(outBounds.native_y0),
            static_cast<jint>(outBounds.native_x1), static_cast<jint>(outBounds.native_y1),
            static_cast<jint>(outBounds.full_native_width), static_cast<jint>(outBounds.full_native_height));
    } catch (...) { handleHdrException(env, "Failed to compute HDR ROI source bounds"); }
    return nullptr;
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeHDRBridge_nativeSampleHslCommitted(JNIEnv* env, jclass, jlong sessionId,
    jlong sourceId, jint edge, jlong sourceRevision, jlong requestRevision, jfloat x, jfloat y,
    jlong cancellationGeneration) {
    try {
        const auto execOptions = makeHdrRenderOptions(SONY2FUJI_INTENT_PREVIEW, edge);
        SessionGuard guard(sessionId);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        if (cancellation.isCancelled()) throw NativeStatusError(SONY2FUJI_STATUS_CANCELLED);
        const auto sourceOwner = acquireHdrPair(sourceId);
        const auto& source = sourceOwner->value;
        sony2fuji_hsl_probe* probe = nullptr;
        sony2fuji_hdr_diagnostic_v1 diagnostic{SONY2FUJI_HDR_VERSION, sizeof(diagnostic)};
        const auto status = sony2fuji_hdr_create_hsl_probe_committed(guard.get(), &source, &execOptions,
            static_cast<uint64_t>(sourceRevision), static_cast<uint64_t>(requestRevision), &probe, &diagnostic);
        const std::unique_ptr<sony2fuji_hsl_probe, decltype(&sony2fuji_hsl_probe_destroy)> owner(probe, sony2fuji_hsl_probe_destroy);
        if (status == SONY2FUJI_STATUS_CANCELLED || cancellation.isCancelled()) throw NativeStatusError(SONY2FUJI_STATUS_CANCELLED);
        if (status != SONY2FUJI_STATUS_OK) throw HDRStatusError(status, diagnostic);
        return sampleHslProbeResult(env, probe, sourceRevision, requestRevision, x, y);
    } catch (...) { handleHdrException(env, "Not enough memory for HDR HSL probe"); }
    return nullptr;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeRawSupportsDetail(JNIEnv*, jobject, jlong id) {
    try {
        SessionGuard guard(id);
        sony2fuji_raw_source_info_v1 info{};
        info.version = SONY2FUJI_RAW_SOURCE_INFO_VERSION;
        info.struct_size = sizeof(info);
        if (sony2fuji_session_get_raw_source_info(guard.get(), &info) != SONY2FUJI_STATUS_OK) {
            return JNI_FALSE;
        }
        return (info.capabilities & SONY2FUJI_RAW_CAP_CAPTURE_SHARPENING) != 0 ? JNI_TRUE : JNI_FALSE;
    } catch (...) {
        return JNI_FALSE;
    }
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeGetCaptureSharpeningReport(JNIEnv* env, jclass, jlong id) {
    try {
        SessionGuard guard(id);
        sony2fuji_capture_sharpening_report_v1 report{};
        report.version = SONY2FUJI_CAPTURE_SHARPENING_REPORT_VERSION;
        report.struct_size = sizeof(report);
        if (sony2fuji_session_get_capture_sharpening_report(guard.get(), &report) != SONY2FUJI_STATUS_OK) {
            return nullptr;
        }
        const auto& cache = jniCache(env);
        return env->NewObject(
            cache.nativeCaptureSharpeningReport.clazz,
            cache.nativeCaptureSharpeningReport.ctor,
            report.requested != 0u ? JNI_TRUE : JNI_FALSE,
            report.eligible != 0u ? JNI_TRUE : JNI_FALSE,
            report.applied != 0u ? JNI_TRUE : JNI_FALSE,
            static_cast<jint>(report.auto_source),
            static_cast<jint>(report.noise_tiles),
            static_cast<jint>(report.iterations),
            static_cast<jlong>(report.clipped_pixels),
            static_cast<jfloat>(report.applied_sigma),
            static_cast<jfloat>(report.estimated_auto_sigma),
            static_cast<jfloat>(report.diffraction_sigma),
            static_cast<jfloat>(report.image_sigma),
            static_cast<jfloat>(report.pixel_pitch_um),
            static_cast<jfloat>(report.aperture),
            static_cast<jfloat>(report.corner_boost),
            static_cast<jfloat>(report.mean_mask));
    } catch (...) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return nullptr;
    }
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeRenderCaptureSharpeningMaskPreview(
    JNIEnv* env, jclass, jlong id, jstring inputPath,
    jfloat normX0, jfloat normY0, jfloat normX1, jfloat normY1,
    jint maxOutputLongEdge, jobject reusableBitmap) {
    try {
        UtfChars in(env, inputPath);
        if (!in.chars || !*in.chars || maxOutputLongEdge <= 0) return nullptr;
        if (!std::isfinite(normX0) || !std::isfinite(normY0) ||
            !std::isfinite(normX1) || !std::isfinite(normY1)) {
            return nullptr;
        }
        SessionGuard guard(id);
        Buffer buffer;
        const auto edge = static_cast<uint32_t>(std::clamp(maxOutputLongEdge, jint(1), jint(2048)));
        const auto status = sony2fuji_session_render_capture_sharpening_mask_preview(
            guard.get(), in.chars, normX0, normY0, normX1, normY1, edge, &buffer.value);
        if (status != SONY2FUJI_STATUS_OK || !buffer.value.data ||
            buffer.value.width == 0u || buffer.value.height == 0u) {
            return nullptr;
        }
        return writeRgba8Bitmap(env, buffer.value, reusableBitmap, nullptr);
    } catch (...) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        return nullptr;
    }
}
