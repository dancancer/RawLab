#include "ffi/sony2fuji_c_internal.h"
#include "sony2fuji/auto_adjust.h"

#include <array>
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

}  // namespace sony2fuji
