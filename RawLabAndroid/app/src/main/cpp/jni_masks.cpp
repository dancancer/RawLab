#include "jni_internal.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace rawlab::jni {
namespace {

// lutools 输出直通 alpha，Android Bitmap 按预乘 alpha 绘制；不换算的话，未选中的地方也会染上蒙版颜色。
void premultiplyAlpha(sony2fuji_buffer& buffer) {
    auto* row = static_cast<uint8_t*>(buffer.data);
    for (uint32_t y = 0; y < buffer.height; ++y, row += buffer.stride_bytes) {
        for (uint8_t* pixel = row; pixel < row + static_cast<size_t>(buffer.width) * 4; pixel += 4) {
            for (int channel = 0; channel < 3; ++channel) {
                pixel[channel] = static_cast<uint8_t>((pixel[channel] * pixel[3] + 127) / 255);
            }
        }
    }
}

sony2fuji_status renderMaskOverlayImpl(
    JNIEnv* env,
    sony2fuji_session* session,
    const sony2fuji_render_options_v1& options,
    jint layerIndex,
    const char* layerId,
    jfloat opacity,
    jfloat tintR,
    jfloat tintG,
    jfloat tintB,
    jboolean applyGeometry,
    const CancellationScope& cancellation,
    jobject reusableBitmap,
    jobject* outBitmap
) {
    if (!std::isfinite(opacity) || opacity < 0.0f || opacity > 1.0f) {
        throw std::invalid_argument("Mask overlay opacity out of [0,1]");
    }
    if (!std::isfinite(tintR) || !std::isfinite(tintG) || !std::isfinite(tintB) ||
        tintR < 0.0f || tintR > 1.0f || tintG < 0.0f || tintG > 1.0f || tintB < 0.0f || tintB > 1.0f) {
        throw std::invalid_argument("Mask overlay tint out of [0,1]");
    }
    if (layerIndex < -1) {
        throw std::invalid_argument("Invalid mask overlay layer index");
    }

    sony2fuji_mask_overlay_options_v1 overlayOptions{};
    overlayOptions.version = SONY2FUJI_MASK_OVERLAY_OPTIONS_VERSION;
    overlayOptions.struct_size = sizeof(overlayOptions);
    overlayOptions.layer_index = static_cast<int32_t>(layerIndex);
    overlayOptions.layer_id = (layerId && *layerId) ? layerId : nullptr;
    overlayOptions.opacity = opacity;
    overlayOptions.tint_r = tintR;
    overlayOptions.tint_g = tintG;
    overlayOptions.tint_b = tintB;
    overlayOptions.apply_geometry = applyGeometry != JNI_FALSE ? 1u : 0u;
    overlayOptions.reserved0 = 0u;

    Buffer buffer;
    const auto status = sony2fuji_session_render_mask_overlay(
        session,
        &options,
        &overlayOptions,
        nullptr,
        &buffer.value
    );
    if (status != SONY2FUJI_STATUS_OK) {
        return status;
    }
    if (cancellation.isCancelled()) {
        return SONY2FUJI_STATUS_CANCELLED;
    }
    if (buffer.value.pixel_format == SONY2FUJI_PIXEL_RGBA8 && buffer.value.data) premultiplyAlpha(buffer.value);
    *outBitmap = writeRgba8Bitmap(env, buffer.value, reusableBitmap, &cancellation);
    return SONY2FUJI_STATUS_OK;
}

}
}

extern "C" JNIEXPORT jobject JNICALL
Java_com_rawlab_android_engine_NativeProcessor_nativeRenderMaskOverlayCommitted(
    JNIEnv* env,
    jobject,
    jlong id,
    jstring inputPath,
    jobject inputPixels,
    jint inputWidth,
    jint inputHeight,
    jint inputPixelFormat,
    jint edge,
    jboolean interactive,
    jint layerIndex,
    jstring layerId,
    jfloat opacity,
    jfloat tintR,
    jfloat tintG,
    jfloat tintB,
    jboolean applyGeometry,
    jobject reusableBitmap,
    jlong cancellationGeneration
) {
    using namespace rawlab::jni;
    try {
        UtfChars in(env, inputPath);
        UtfChars layerIdUtf(env, layerId);
        SessionGuard guard(id);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        auto* session = guard.get();
        BitmapPixels inputBytes(env, inputPixels, inputWidth, inputHeight, inputPixelFormat);
        const auto options = makeRenderOptions(
            in.chars,
            inputBytes,
            inputWidth,
            inputHeight,
            inputPixelFormat,
            nullptr,
            0,
            edge,
            0,
            interactive != JNI_FALSE,
            edge > 0,
            nullptr,
            true
        );
        jobject result = nullptr;
        const auto status = renderMaskOverlayImpl(
            env,
            session,
            options,
            layerIndex,
            layerIdUtf.chars,
            opacity,
            tintR,
            tintG,
            tintB,
            applyGeometry,
            cancellation,
            reusableBitmap,
            &result
        );
        check(status, session);
        return result;
    } catch (...) {
        handleSdrException(env, "Not enough memory to render mask overlay");
    }
    return nullptr;
}
