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

std::optional<ObjectMaskOverlayJob> LocalToolsController::buildObjectMaskOverlayJob(
    const std::shared_ptr<const RasterMaskParams>& raster,
    bool hasFineEdge,
    uint64_t overlayEpoch
) const {
    if (!owner_->hasPhoto_ || !raster || !raster->isValid()) return std::nullopt;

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
    overlayState.params.aiDenoiseEnabled = false;
    // 选区只要照片的长宽比。Normal 模式要解码整张 X3F 才知道尺寸，Legacy 读文件头就有，两者比例只差千分之几。
    if (owner_->isX3fPhoto_ && overlayState.params.x3fMode == static_cast<uint32_t>(SONY2FUJI_X3F_NORMAL)) {
        // Normal 模式不允许镜头校正；叠加任务改用 Legacy 时一并关掉，避免 Legacy 误套原图没有的校正。
        overlayState.params.lensCorrection = LensCorrectionState{};
    }
    overlayState.params.x3fMode = static_cast<uint32_t>(SONY2FUJI_X3F_LEGACY);
    overlayState.params.localMasks = std::move(previewStack);

    const int limit = hasFineEdge ? 2048 : 1024;
    const int base = owner_->previewLongEdge_ > 0 ? owner_->previewLongEdge_ : limit;

    ObjectMaskOverlayJob job{};
    job.photoEpoch = owner_->photoEpoch_;
    job.overlayEpoch = overlayEpoch;
    job.photoPath = owner_->currentPath_.toStdString();
    if (owner_->isRasterPhoto_) {
        job.rasterSize = QSize(static_cast<int>(owner_->orientedSourceWidth_), static_cast<int>(owner_->orientedSourceHeight_));
        if (job.rasterSize.isEmpty()) return std::nullopt;
    }
    job.editStateJson = buildSessionEditStateJson(
        overlayState, owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr
    );
    job.longEdge = static_cast<uint32_t>(std::clamp(base, 256, limit));
    return job;
}

}  // namespace rawlab
