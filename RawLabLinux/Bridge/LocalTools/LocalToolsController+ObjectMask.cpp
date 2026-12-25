#include "LocalToolsController.h"
#include "../DevelopController.h"
#include "../ObjectMask/ObjectMaskController.h"
#include "../SubjectMask/SubjectMaskLensMark.h"

#include <algorithm>

namespace rawlab {

ObjectMaskController* LocalToolsController::object() {
    if (!object_) object_ = std::make_unique<ObjectMaskController>(this, owner_);
    return object_.get();
}

bool LocalToolsController::objectOpen() const noexcept {
    return object_ && object_->isOpen();
}

void LocalToolsController::cancelObjectSelect() {
    if (object_) object_->closeTool();
}

void LocalToolsController::leaveObjectSelect() {
    if (object_) object_->leave();
}

std::optional<ObjectMaskPhoto> LocalToolsController::objectPhoto() const {
    if (!owner_->hasPhoto_) return std::nullopt;
    return ObjectMaskPhoto{owner_->currentPath_, owner_->photoEpoch_, subjectLensMark(owner_->state_), owner_->state_.params.x3fMode};
}

uint64_t LocalToolsController::requestObjectMaskOverlay(
    const std::shared_ptr<const RasterMaskParams>& raster,
    bool hasFineEdge
) {
    if (!owner_->hasPhoto_ || !owner_->worker_ || !raster || !raster->isValid()) return 0u;

    MaskComponentState component = makeDefaultComponent(MaskComponentKind::Raster, MaskBooleanOp::Add);
    component.raster = raster;
    LocalMaskLayerState layer{};
    layer.id = "object_preview";
    layer.components.push_back(std::move(component));
    LocalMaskStackState previewStack{};
    previewStack.layers.push_back(std::move(layer));

    DarkroomState overlayState = owner_->state_;
    overlayState.params.rasterInput = owner_->isRasterPhoto_;
    overlayState.params.x3fInput = owner_->isX3fPhoto_;
    overlayState.params.localMasks = std::move(previewStack);

    DevelopJob job{};
    job.type = DevelopJob::Type::LocalMaskOverlay;
    job.photoEpoch = owner_->photoEpoch_;
    job.paramEpoch = owner_->paramEpoch_;
    job.overlayEpoch = ++localOverlayEpoch_;
    job.photoPath = owner_->currentPath_.toStdString();
    job.params = overlayState.params;
    job.editStateJson = buildSessionEditStateJson(overlayState, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr);
    const int limit = hasFineEdge ? 2048 : 1024;
    const int base = owner_->previewLongEdge_ > 0 ? owner_->previewLongEdge_ : limit;
    job.previewLongEdge = static_cast<uint32_t>(std::clamp(base, 256, limit));
    job.interactive = true;
    job.gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    job.ai = owner_->ai_->sessionConfig();
    job.maskOverlayLayerIndex = 0;
    job.maskOverlayLayerId = "object_preview";
    objectOverlayEpoch_ = job.overlayEpoch;
    owner_->worker_->enqueueLocalMaskOverlay(std::move(job));
    return objectOverlayEpoch_;
}

}  // namespace rawlab
