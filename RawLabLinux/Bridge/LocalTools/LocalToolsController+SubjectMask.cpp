#include "LocalToolsController.h"
#include "../DevelopController.h"
#include "../ObjectMask/ObjectMaskController.h"
#include "../SubjectMask/SubjectMaskController.h"
#include "../SubjectMask/SubjectMaskLensMark.h"
#include "../Ui/LocalMaskCurveController.h"

#include <QGuiApplication>

namespace rawlab {

LocalToolsController::~LocalToolsController() = default;

SubjectMaskController* LocalToolsController::subject() {
    // 用到时才建：它要听看图、批量导出和 Agent 的通知，那些都在本对象之后创建。
    if (!subject_) subject_ = std::make_unique<SubjectMaskController>(this, owner_);
    return subject_.get();
}

std::optional<SubjectMaskPhoto> LocalToolsController::subjectPhoto() const {
    if (!owner_->hasPhoto_) return std::nullopt;
    return SubjectMaskPhoto{owner_->currentPath_, owner_->photoEpoch_, subjectLensMark(owner_->state_), owner_->state_.params.x3fMode};
}

SubjectMaskRequest LocalToolsController::subjectRequest() const {
    SubjectMaskRequest request;
    request.photoPath = owner_->currentPath_.toStdString();
    request.rasterPhoto = owner_->isRasterPhoto_;
    request.editStateJson = buildSessionEditStateJson(
        subjectPictureState(owner_->state_, owner_->catalog_), owner_->catalog_, owner_->isRasterPhoto_, owner_->currentPath_, nullptr);
    request.gpuMode = static_cast<sony2fuji_gpu_mode>(owner_->gpuMode_);
    return request;
}

bool LocalToolsController::subjectReady() const {
    return owner_->hasPhoto_ && owner_->frameEpoch_ > 0u && !owner_->exporting_ && !owner_->cropToolActive_ &&
           !owner_->comparingBefore_ && !rangeEyedropperActive_ &&
           !(owner_->loupe_ && owner_->loupe_->splitCompareActive()) &&
           !(owner_->workflow_ && owner_->workflow_->batchExportRunning()) &&
           !(owner_->agent_ && owner_->agent_->takeoverLocked());
}

bool LocalToolsController::subjectHandsFree() const {
    return QGuiApplication::mouseButtons() == Qt::NoButton && !owner_->history_.gestureActive();
}

bool LocalToolsController::addSubjectLayer(
    const std::shared_ptr<const RasterMaskParams>& raster,
    const QString& layerNameKey,
    const QString& undoLabelKey,
    bool inverted
) {
    if (maskStack().layers.size() >= kLocalMaskMaxLayers) return false;
    MaskComponentState component = makeDefaultComponent(MaskComponentKind::Raster, MaskBooleanOp::Add);
    component.raster = raster;
    LocalMaskLayerState layer{};
    layer.id = generateLocalEditId("mask");
    layer.name = sanitizeLocalEditUtf8(owner_->trKey(layerNameKey).toStdString(), kLocalMaskMaxNameBytes);
    layer.inverted = inverted;
    layer.amount = 100.0f;
    layer.enabled = true;
    layer.components.push_back(std::move(component));
    LocalMaskStackState next = maskStack();
    next.layers.push_back(std::move(layer));
    if (!next.fitsBudget()) return false;
    if (owner_->dirtySave_) (void)owner_->flushPendingSave();
    owner_->recordHistoryBefore(undoLabelKey, {}, false);
    mutableMaskStack() = std::move(next);
    selectedLayerIndex_ = layerCount() - 1;
    selectedComponentIndex_ = 0;
    commitMaskMutation(false, true);
    owner_->enqueueAsyncSaveCurrent();
    return true;
}

}  // namespace rawlab
