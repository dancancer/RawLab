#include "AiDenoiseController.h"
#include "../DevelopController.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

AiDenoiseController::PhotoIdentity AiDenoiseController::currentIdentity() const {
    const SdrDevelopParams& params = owner_->state_.params;
    PhotoIdentity out;
    out.path = owner_->currentPath_;
    out.deviceId = deviceId_;
    out.processingVersion = params.processingVersion;
    out.x3fMode = params.x3fMode;
    out.wbMode = params.wbMode;
    // “拍摄时”模式下，读到相机数值会回填色温和色调，但不改变白平衡本身。
    const bool customWb = params.wbMode == static_cast<uint32_t>(SONY2FUJI_WB_TEMPERATURE);
    if (customWb) out.temperature = params.wbTempKelvin;
    if (owner_->state_.hasActiveRecipeOverlay()) {
        if (customWb) out.tint = params.wbTint;
        const float overlayTint = owner_->state_.recipeOverlay->tint;
        if (overlayTint != 0.0f && params.lookStrength > 0.0f) {
            out.recipeTint = overlayTint;
            out.recipeStrength = params.lookStrength;
        }
    } else {
        const bool recipe = owner_->state_.lookKind == QStringLiteral("recipe") &&
                            owner_->catalog_.findMasterRecipe(owner_->state_.lookId) != nullptr;
        // 配方的色调叠加在相机数值上，并随配方强度变化，“拍摄时”模式也一样。相机数值要等第一帧才知道，
        // 所以这里只记偏移；换算成绝对色调的话，读到相机数值就会多处理一次。
        const float recipeTint = recipe ? params.wbTint * params.lookStrength : 0.0f;
        if (recipe && (customWb || recipeTint != 0.0f)) {
            out.recipeTint = recipeTint;
        } else if (customWb) {
            out.tint = params.wbTint;
        }
    }
    out.quality = params.aiDenoiseQuality;
    out.lens = params.lensCorrection;
    return out;
}

bool AiDenoiseController::editable() const {
    return supportsPhoto() && !owner_->exporting_ && !owner_->cropToolActive_ &&
           !(owner_->agent_ && owner_->agent_->takeoverLocked());
}

bool AiDenoiseController::supportsPhoto() const noexcept {
    return owner_->hasPhoto_ && !owner_->isRasterPhoto_;
}

bool AiDenoiseController::active() const noexcept {
    return supportsPhoto() && owner_->state_.params.aiDenoiseEnabled;
}

double AiDenoiseController::strength() const noexcept {
    return owner_->state_.params.aiDenoiseStrength;
}

bool AiDenoiseController::qualityMode() const noexcept {
    return owner_->state_.params.aiDenoiseQuality;
}

QString AiDenoiseController::photoBlockReason() const {
    if (owner_->isX3fPhoto_ && owner_->state_.params.x3fMode == static_cast<uint32_t>(SONY2FUJI_X3F_NORMAL)) {
        return text("此 X3F 显影模式不支持 AI 降噪。");
    }
    if (!deviceId_.isEmpty()) {
        const auto& devices = capability_.inventory.devices;
        const bool available = std::any_of(devices.begin(), devices.end(), [this](const AiDevice& device) {
            return device.id == deviceId_ && device.available;
        });
        if (!available) return text("所选 AI 显卡不可用，请重新选择。");
    }
    return {};
}

bool AiDenoiseController::canStart() const {
    return editable() && aiModelUsable(state_) && !modelCancel_ && photoBlockReason().isEmpty();
}

bool AiDenoiseController::canRetry() const {
    const auto* failure = std::get_if<AiFailed>(&state_);
    const auto* ready = std::get_if<AiReady>(&state_);
    return canStart() && ((failure && failure->stage == AiFailed::Stage::Prepare) ||
                          (ready && ready->photo == AiReady::Photo::Cancelled));
}

QString AiDenoiseController::photoStatusText() const {
    if (!owner_->hasPhoto_) return {};
    if (owner_->isRasterPhoto_) return text("AI 降噪仅支持 RAW 照片。");
    if (!aiModelUsable(state_)) return modelStatusText();
    if (const auto* preparing = std::get_if<AiPreparing>(&state_)) {
        const QString title = phaseText(preparing->phase);
        return preparing->total > 0u
            ? QStringLiteral("%1 · %2/%3").arg(title).arg(preparing->completed).arg(preparing->total) : title;
    }
    if (const auto* failure = std::get_if<AiFailed>(&state_); failure && failure->stage == AiFailed::Stage::Prepare) {
        return failure->message;
    }
    if (const auto* ready = std::get_if<AiReady>(&state_)) {
        if (ready->photo == AiReady::Photo::Applied) return text("已应用 AI 降噪；曝光和外观调整复用结果。");
        if (ready->photo == AiReady::Photo::Cancelled) return text("AI 降噪已取消。");
    }
    const QString blocked = photoBlockReason();
    return blocked.isEmpty() ? text("支持多种 RAW 格式。首次处理时间取决于设备，完成后可复用结果。") : blocked;
}

void AiDenoiseController::setEnabled(bool enabled) {
    if (enabled == requested()) return;
    if (enabled) {
        if (canStart()) requestPhoto();
        return;
    }
    // 裁剪时也要能关闭，否则画面和导出对话框里的“关闭 AI 降噪”点了没有反应。
    if (owner_->exporting_ || (owner_->agent_ && owner_->agent_->takeoverLocked())) return;
    const bool wasActive = active();
    resetPhotoTask();
    if (!wasActive) return;
    owner_->recordHistoryBefore(QStringLiteral("AI 降噪"), {}, false);
    owner_->state_.params.aiDenoiseEnabled = false;
    owner_->applyDetailEffectsMutation(false, false, false);
}

void AiDenoiseController::setStrength(double value, bool interactive) {
    if (!std::isfinite(value) || !active() || !editable()) return;
    const float clamped = static_cast<float>(std::clamp(value, 0.0, 100.0));
    const QString gesture = QStringLiteral("detail.aiDenoiseStrength");
    if (clamped == owner_->state_.params.aiDenoiseStrength) {
        if (!interactive) {
            owner_->finishHistoryGesture(gesture);
            if (owner_->settleTimer_.isActive()) owner_->scheduleRender(false);
        }
        return;
    }
    owner_->recordHistoryBefore(QStringLiteral("AI 降噪强度"), gesture, interactive);
    owner_->state_.params.aiDenoiseStrength = clamped;
    owner_->applyDetailEffectsMutation(interactive, false, false);
}

void AiDenoiseController::setQualityMode(bool quality) {
    if (quality == qualityMode() || !editable() || std::holds_alternative<AiPreparing>(state_)) return;
    owner_->recordHistoryBefore(QStringLiteral("AI 降噪模式"), {}, false);
    owner_->state_.params.aiDenoiseQuality = quality;
    if (active()) requestPhoto();
    owner_->applyDetailEffectsMutation(false, false, false);
}

void AiDenoiseController::retry() {
    if (!canRetry()) return;
    requestPhoto();
    if (active()) owner_->scheduleRender(false);
}

void AiDenoiseController::requestPhoto() {
    resetPhotoTask();
    manualRequest_ = !active();
    synchronize(0);
}

bool AiDenoiseController::syncForRender() {
    if (requested()) {
        synchronize(services_.debounceMs);
    } else if (requestedIdentity_) {
        resetPhotoTask();
    }
    return !previewBlocked();
}

void AiDenoiseController::synchronize(int delayMs) {
    // 每次渲染都会走到这里，只保证检测过一次；重新检测由打开面板或用户点击触发。
    if (!probeRequested_) activate();
    if (!aiModelUsable(state_) || modelCancel_) return;
    if (const QString reason = photoBlockReason(); !reason.isEmpty()) {
        stopPrepare();
        requestedIdentity_.reset();
        manualRequest_ = false;
        dispatch(ai_event::PrepareFailed{reason});
        return;
    }
    // 处理失败后只接受明确的重试，避免每次拖动滑杆都重新占用显卡。
    const auto* failure = std::get_if<AiFailed>(&state_);
    if (failure && failure->stage == AiFailed::Stage::Prepare && requestedIdentity_) return;
    const PhotoIdentity identity = currentIdentity();
    if (requestedIdentity_ && *requestedIdentity_ == identity) return;
    stopPrepare();
    requestedIdentity_ = identity;
    dispatch(ai_event::PrepareStarted{});
    debounce_.start(delayMs);
}

void AiDenoiseController::startPrepare() {
    const auto token = std::make_shared<std::atomic<bool>>(false);
    prepareCancel_ = token;

    DarkroomState state = owner_->state_;
    state.params.rasterInput = owner_->isRasterPhoto_;
    state.params.x3fInput = owner_->isX3fPhoto_;
    AiPrepareRequest request;
    request.photoPath = owner_->currentPath_.toStdString();
    request.editStateJson = buildSessionEditStateJson(state, owner_->catalog_, false, owner_->currentPath_, nullptr);
    request.session = sessionConfig();

    queue_->post([this, token, request = std::move(request), core = services_.core]() mutable {
        request.lensDatabasePath = DevelopWorker::discoverLensDatabasePath();
        const AiPrepareResult result = core->prepare(request, [this, &token](int phase, uint64_t completed, uint64_t total) {
            if (token->load(std::memory_order_acquire)) return false;
            QMetaObject::invokeMethod(this, [this, token, phase, completed, total] {
                if (prepareCancel_ == token) dispatch(ai_event::PrepareProgress{phase, completed, total});
            }, Qt::QueuedConnection);
            return true;
        });
        QMetaObject::invokeMethod(this, [this, token, result] { finishPrepare(token, result); }, Qt::QueuedConnection);
    });
}

void AiDenoiseController::finishPrepare(const CancelFlag& token, const AiPrepareResult& result) {
    if (prepareCancel_ != token) return;
    prepareCancel_.reset();
    const bool firstUse = manualRequest_;
    manualRequest_ = false;
    switch (result.status) {
        case AiPrepareResult::Status::Ready:
            dispatch(ai_event::PrepareSucceeded{});
            if (!firstUse) {
                owner_->scheduleRender(false);
            } else {
                owner_->recordHistoryBefore(QStringLiteral("AI 降噪"), {}, false);
                owner_->state_.params.aiDenoiseEnabled = true;
                owner_->applyDetailEffectsMutation(false, false, false);
            }
            return;
        case AiPrepareResult::Status::Cancelled:
            dispatch(ai_event::PrepareCancelled{});
            break;
        case AiPrepareResult::Status::Failed:
            dispatch(ai_event::PrepareFailed{result.error});
            break;
    }
    if (!active()) requestedIdentity_.reset();
}

void AiDenoiseController::cancelPrepare() {
    if (!std::holds_alternative<AiPreparing>(state_)) return;
    stopPrepare();
    manualRequest_ = false;
    if (!active()) requestedIdentity_.reset();
    dispatch(ai_event::PrepareCancelled{});
}

void AiDenoiseController::stopPrepare() {
    debounce_.stop();
    if (prepareCancel_) prepareCancel_->store(true, std::memory_order_release);
    prepareCancel_.reset();
}

void AiDenoiseController::resetPhotoTask() {
    stopPrepare();
    requestedIdentity_.reset();
    notReadyIdentity_.reset();
    manualRequest_ = false;
    dispatch(ai_event::PhotoReset{});
}

void AiDenoiseController::onRenderFailure(bool notReady, const QString& message) {
    if (!applied()) return;
    if (!notReady) {
        dispatch(ai_event::PrepareFailed{message});
        return;
    }
    // 结果文件可能被清理或照片被替换，重新处理一次；同样的输入再次未就绪就停下，避免无休止地占用显卡。
    if (notReadyIdentity_ && notReadyIdentity_ == requestedIdentity_) {
        dispatch(ai_event::PrepareFailed{text("AI 降噪结果连续未就绪，请重试。")});
        return;
    }
    notReadyIdentity_ = requestedIdentity_;
    requestedIdentity_.reset();
    dispatch(ai_event::PhotoReset{});
    synchronize(0);
}

}  // namespace rawlab
