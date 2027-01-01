#include "ffi/sony2fuji_c_internal.h"
#include "sony2fuji/auto_adjust.h"
#include "sony2fuji/ffi/sony2fuji_auto_adjust.h"

#include <array>
#include <cstring>
#include <new>
#include <utility>

namespace sony2fuji {

bool parseAutoAdjustScene(const std::string& name, AutoAdjustScene& scene) {
    static constexpr std::array<std::pair<const char*, AutoAdjustScene>, 9> kNames{{
        {"auto", AutoAdjustScene::Auto},
        {"night", AutoAdjustScene::Night},
        {"sunset", AutoAdjustScene::Sunset},
        {"silhouette", AutoAdjustScene::Silhouette},
        {"snow", AutoAdjustScene::Snow},
        {"stage", AutoAdjustScene::Stage},
        {"high_key", AutoAdjustScene::HighKey},
        {"low_key", AutoAdjustScene::LowKey},
        {"backlit", AutoAdjustScene::Backlit},
    }};
    for (const auto& [text, value] : kNames) {
        if (name == text) {
            scene = value;
            return true;
        }
    }
    return false;
}

sony2fuji_status sessionEstimateAutoAdjust(
    sony2fuji_session* session,
    const sony2fuji_request* request,
    AutoAdjustScene scene,
    AutoAdjustReport& report
) {
    SessionLease lease;
    RenderParams params;
    if (!SessionLease::acquire(session, lease) || !ffi_detail::toCoreRenderParams(request, params)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    lease.raw()->pipeline.clearX3fError();
    return toFfiStatus(lease.raw()->pipeline.estimateAutoAdjust(params, scene, report));
}

namespace {

bool toCoreAutoAdjustScene(sony2fuji_auto_adjust_scene scene, AutoAdjustScene& out) noexcept {
    switch (scene) {
        case SONY2FUJI_AUTO_ADJUST_SCENE_AUTO: out = AutoAdjustScene::Auto; return true;
        case SONY2FUJI_AUTO_ADJUST_SCENE_NIGHT: out = AutoAdjustScene::Night; return true;
        case SONY2FUJI_AUTO_ADJUST_SCENE_SUNSET: out = AutoAdjustScene::Sunset; return true;
        case SONY2FUJI_AUTO_ADJUST_SCENE_SILHOUETTE: out = AutoAdjustScene::Silhouette; return true;
        case SONY2FUJI_AUTO_ADJUST_SCENE_SNOW: out = AutoAdjustScene::Snow; return true;
        case SONY2FUJI_AUTO_ADJUST_SCENE_STAGE: out = AutoAdjustScene::Stage; return true;
        case SONY2FUJI_AUTO_ADJUST_SCENE_HIGH_KEY: out = AutoAdjustScene::HighKey; return true;
        case SONY2FUJI_AUTO_ADJUST_SCENE_LOW_KEY: out = AutoAdjustScene::LowKey; return true;
        case SONY2FUJI_AUTO_ADJUST_SCENE_BACKLIT: out = AutoAdjustScene::Backlit; return true;
        default: return false;
    }
}

sony2fuji_auto_adjust_white_balance toFfiWhiteBalance(AutoAdjustWhiteBalance wb) noexcept {
    switch (wb) {
        case AutoAdjustWhiteBalance::Unavailable: return SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE;
        case AutoAdjustWhiteBalance::AsShot: return SONY2FUJI_AUTO_ADJUST_WB_AS_SHOT;
        case AutoAdjustWhiteBalance::Temperature: return SONY2FUJI_AUTO_ADJUST_WB_TEMPERATURE;
        case AutoAdjustWhiteBalance::Relative: return SONY2FUJI_AUTO_ADJUST_WB_RELATIVE;
    }
    return SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE;
}

}  // namespace

}  // namespace sony2fuji

static_assert(sizeof(sony2fuji_auto_adjust_result_v1) == 56u,
              "sony2fuji_auto_adjust_result_v1 C ABI layout");

extern "C" {

sony2fuji_status sony2fuji_session_estimate_auto_adjust_json(
    sony2fuji_session* session,
    const sony2fuji_render_options_v1* options,
    const char* edit_state_json,
    sony2fuji_auto_adjust_scene scene,
    sony2fuji_auto_adjust_result_v1* out_result
) {
    if (!out_result ||
        out_result->version != SONY2FUJI_AUTO_ADJUST_RESULT_VERSION ||
        out_result->struct_size < sizeof(*out_result)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    // 版本和大小合法后先按 sizeof(*out_result) 清零，再检查其余参数，
    // 确保任何失败路径都不留脏值，也不会按调用方传入的过大 struct_size 越界写入。
    const uint32_t version = out_result->version;
    const uint32_t structSize = out_result->struct_size;
    std::memset(out_result, 0, sizeof(*out_result));
    out_result->version = version;
    out_result->struct_size = structSize;
    out_result->white_balance = SONY2FUJI_AUTO_ADJUST_WB_UNAVAILABLE;
    out_result->temperature = 6500.0f;

    sony2fuji::AutoAdjustScene coreScene = sony2fuji::AutoAdjustScene::Auto;
    if (!sony2fuji::toCoreAutoAdjustScene(scene, coreScene)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }
    SessionLease lease;
    sony2fuji::Pipeline::RenderExecutionOptions execOpts;
    if (!SessionLease::acquire(session, lease) ||
        !sony2fuji::ffi_detail::toCoreRenderExecutionOptions(options, execOpts)) {
        return SONY2FUJI_STATUS_INVALID_ARGUMENT;
    }

    try {
        lease.raw()->pipeline.clearX3fError();
        sony2fuji::AutoAdjustReport report;
        const sony2fuji_status status = toFfiStatus(
            lease.raw()->pipeline.estimateAutoAdjustWithOptions(execOpts, edit_state_json, coreScene, report));
        if (status != SONY2FUJI_STATUS_OK) {
            return status;
        }

        out_result->exposure_ev = report.exposureEv;
        out_result->white_balance = sony2fuji::toFfiWhiteBalance(report.whiteBalance);
        out_result->temperature = report.temperature;
        out_result->tint = report.tint;
        out_result->as_shot_temperature = report.asShotTemperature;
        out_result->as_shot_tint = report.asShotTint;
        out_result->contrast = report.contrast;
        out_result->highlights = report.highlights;
        out_result->shadows = report.shadows;
        out_result->black_point = report.blackPoint;
        out_result->white_point = report.whitePoint;
        out_result->vibrance = report.vibrance;
        return SONY2FUJI_STATUS_OK;
    } catch (const std::bad_alloc&) {
        return SONY2FUJI_STATUS_OUT_OF_MEMORY;
    } catch (...) {
        return SONY2FUJI_STATUS_PROCESSING_ERROR;
    }
}

}  // extern "C"
