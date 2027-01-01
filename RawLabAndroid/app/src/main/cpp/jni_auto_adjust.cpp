#include "jni_internal.h"
#include "sony2fuji/ffi/sony2fuji_auto_adjust.h"

namespace rawlab::jni {
namespace {

constexpr jsize kAutoAdjustFloatCount = 11;

}  // namespace
}  // namespace rawlab::jni

using namespace rawlab::jni;

extern "C" JNIEXPORT jfloatArray JNICALL
Java_com_rawlab_android_engine_NativeAutoAdjustBridge_nativeEstimateAutoAdjust(
    JNIEnv* env, jclass, jlong id,
    jstring editStateJson, jstring inputPath,
    jobject inputPixels, jint inputWidth, jint inputHeight, jint inputPixelFormat,
    jint scene, jintArray wbStatusOut, jlong cancellationGeneration) {
    try {
        UtfChars json(env, editStateJson), in(env, inputPath);
        if (!json.chars || !*json.chars) throw std::invalid_argument("Missing edit state JSON");
        if (!wbStatusOut || env->GetArrayLength(wbStatusOut) < 1) {
            throw std::invalid_argument("Missing white balance output");
        }
        SessionGuard guard(id);
        CancellationScope cancellation(guard.session(), cancellationGeneration);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);
        auto* session = guard.get();
        BitmapPixels inputBytes(env, inputPixels, inputWidth, inputHeight, inputPixelFormat);
        auto options = makeRenderOptions(
            in.chars, inputBytes, inputWidth, inputHeight, inputPixelFormat,
            nullptr, 0, 0, 0, false, false, nullptr, true);
        // 自动调整始终按原尺寸与终稿意图测光，与命令行和桌面端保持一致。
        options.intent = SONY2FUJI_INTENT_FINAL;
        sony2fuji_auto_adjust_result_v1 result{};
        result.version = SONY2FUJI_AUTO_ADJUST_RESULT_VERSION;
        result.struct_size = sizeof(result);
        check(sony2fuji_session_estimate_auto_adjust_json(
            session, &options, json.chars, static_cast<sony2fuji_auto_adjust_scene>(scene), &result), session);
        check(cancellation.isCancelled() ? SONY2FUJI_STATUS_CANCELLED : SONY2FUJI_STATUS_OK);

        const jint wbStatus = static_cast<jint>(result.white_balance);
        env->SetIntArrayRegion(wbStatusOut, 0, 1, &wbStatus);
        if (env->ExceptionCheck()) return nullptr;

        const jfloat values[kAutoAdjustFloatCount] = {
            result.exposure_ev,
            result.temperature,
            result.tint,
            result.as_shot_temperature,
            result.as_shot_tint,
            result.contrast,
            result.highlights,
            result.shadows,
            result.black_point,
            result.white_point,
            result.vibrance,
        };
        LocalRef out(env, env->NewFloatArray(kAutoAdjustFloatCount));
        if (!out) return nullptr;
        env->SetFloatArrayRegion(out.asFloatArray(), 0, kAutoAdjustFloatCount, values);
        if (env->ExceptionCheck()) return nullptr;
        return static_cast<jfloatArray>(out.release());
    } catch (...) { handleSdrException(env, "Not enough memory for auto adjust"); }
    return nullptr;
}
