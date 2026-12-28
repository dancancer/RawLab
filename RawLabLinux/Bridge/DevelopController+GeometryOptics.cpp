#include "DevelopController.h"
#include "Agent/AgentController.h"

#include <algorithm>
#include <cmath>

namespace rawlab {

bool DevelopController::geometryGroupModified() const noexcept {
    return geometryModified() || lensCorrectionModified() || defringeModified();
}

bool DevelopController::geometryModified() const noexcept {
    return !state_.params.geometry.isDefault();
}

bool DevelopController::cropModified() const noexcept {
    const GeometryState g = state_.params.geometry.normalized();
    return !g.isCropDefault() || g.quarterTurns != 0 || g.flipHorizontal || g.flipVertical ||
           std::abs(g.straightenDegrees) > 1e-5;
}

bool DevelopController::perspectiveModified() const noexcept {
    return !state_.params.geometry.isPerspectiveDefault();
}

bool DevelopController::lensCorrectionModified() const noexcept {
    if (isRasterPhoto_) return false;
    return state_.params.lensCorrection.normalized(false).hasProfileSettings();
}

bool DevelopController::defringeModified() const noexcept {
    return state_.params.lensCorrection.normalized(isRasterPhoto_).hasDefringeSettings();
}

bool DevelopController::supportsLensProfileCorrection() const noexcept {
    return hasPhoto_ && !isRasterPhoto_;
}

bool DevelopController::postGeometryNativeSize(uint32_t& outWidth, uint32_t& outHeight) const noexcept {
    const uint32_t srcW = orientedSourceWidth_ > 0u ? orientedSourceWidth_
                                                    : (nativeWidth_ > 0u ? nativeWidth_ : static_cast<uint32_t>(std::max(0, imageWidth_)));
    const uint32_t srcH = orientedSourceHeight_ > 0u ? orientedSourceHeight_
                                                     : (nativeHeight_ > 0u ? nativeHeight_ : static_cast<uint32_t>(std::max(0, imageHeight_)));
    if (srcW == 0u || srcH == 0u) {
        outWidth = 0u;
        outHeight = 0u;
        return false;
    }
    if (state_.params.geometry.computeOutputSize(srcW, srcH, outWidth, outHeight)) {
        return true;
    }
    outWidth = nativeWidth_ > 0u ? nativeWidth_ : srcW;
    outHeight = nativeHeight_ > 0u ? nativeHeight_ : srcH;
    return outWidth > 0u && outHeight > 0u;
}

bool DevelopController::uncroppedCanvasSize(uint32_t& outWidth, uint32_t& outHeight) const noexcept {
    const uint32_t srcW = orientedSourceWidth_ > 0u ? orientedSourceWidth_
                                                    : (nativeWidth_ > 0u ? nativeWidth_ : static_cast<uint32_t>(std::max(0, imageWidth_)));
    const uint32_t srcH = orientedSourceHeight_ > 0u ? orientedSourceHeight_
                                                     : (nativeHeight_ > 0u ? nativeHeight_ : static_cast<uint32_t>(std::max(0, imageHeight_)));
    if (srcW == 0u || srcH == 0u) {
        outWidth = 0u;
        outHeight = 0u;
        return false;
    }
    if (state_.params.geometry.computeUncroppedCanvasSize(srcW, srcH, outWidth, outHeight)) {
        return true;
    }
    outWidth = srcW;
    outHeight = srcH;
    return true;
}

std::optional<double> DevelopController::activeCropAspectRatio() const noexcept {
    uint32_t cw = 0u;
    uint32_t ch = 0u;
    if (!uncroppedCanvasSize(cw, ch)) return std::nullopt;
    return resolveCropAspectRatio(
        static_cast<CropAspectPreset>(cropAspectPreset_),
        static_cast<double>(cw),
        static_cast<double>(ch),
        cropAspectLockedRatio_,
        cropAspectSwapped_
    );
}

QString DevelopController::croppedDimensionsText() const {
    uint32_t outW = 0u;
    uint32_t outH = 0u;
    if (!postGeometryNativeSize(outW, outH)) {
        return QStringLiteral("—");
    }
    return QStringLiteral("%1 × %2 px").arg(outW).arg(outH);
}

QVariantMap DevelopController::lensReport() const {
    QVariantMap out;
    const bool supported = supportsLensProfileCorrection();
    out.insert(QStringLiteral("supported"), supported);
    out.insert(QStringLiteral("valid"), supported && lensReport_.valid);
    out.insert(QStringLiteral("candidateCount"), supported ? static_cast<int>(lensReport_.candidates.size()) : 0);

    if (!supported) {
        out.insert(QStringLiteral("statusMessage"), trKey(QStringLiteral("仅 RAW 照片支持镜头校正。")));
        out.insert(QStringLiteral("detectedLensText"), QString());
        out.insert(QStringLiteral("selectedProfileTitle"), trKey(QStringLiteral("未匹配镜头")));
        out.insert(QStringLiteral("cropScaleText"), QString());
        out.insert(QStringLiteral("canEnableDistortion"), false);
        out.insert(QStringLiteral("canEnableTca"), false);
        out.insert(QStringLiteral("canEnableVignetting"), false);
        return out;
    }

    const LensCorrectionState lc = state_.params.lensCorrection.normalized(false);
    const LensCandidateInfo* candidate = lc.manual
        ? lensReport_.findCandidate(QString::fromStdString(lc.profileId))
        : lensReport_.uniqueMatchCandidate();

    QString detected;
    if (!lensReport_.cameraModel.isEmpty()) {
        detected = lensReport_.cameraModel;
    }
    if (!lensReport_.lensModel.isEmpty()) {
        if (!detected.isEmpty()) detected.append(QStringLiteral(" · "));
        detected.append(lensReport_.lensModel);
    }
    if (lensReport_.focalLength > 0.1f) {
        if (!detected.isEmpty()) detected.append(QStringLiteral(" · "));
        detected.append(QStringLiteral("%1 mm").arg(static_cast<double>(lensReport_.focalLength), 0, 'f', 0));
    }

    QString selectedTitle;
    if (lc.manual) {
        selectedTitle = candidate != nullptr ? candidate->title : trKey(QStringLiteral("选择镜头"));
    } else if (!lensReport_.activeProfile.title.isEmpty()) {
        selectedTitle = lensReport_.activeProfile.title;
    } else if (candidate != nullptr) {
        selectedTitle = candidate->title;
    } else {
        selectedTitle = trKey(QStringLiteral("未匹配镜头"));
    }

    QString statusMsg;
    if (!lensReport_.valid) {
        statusMsg = trKey(QStringLiteral("镜头信息尚未就绪"));
    } else {
        switch (lensReport_.state) {
            case SONY2FUJI_LENS_OFF:
                statusMsg = candidate != nullptr
                    ? trKey(QStringLiteral("已匹配镜头"))
                    : trKey(QStringLiteral("镜头校正已关闭"));
                break;
            case SONY2FUJI_LENS_MATCHED: {
                QStringList applied;
                if (lensReport_.appliedDistortion) applied.append(trKey(QStringLiteral("畸变")));
                if (lensReport_.appliedTca) applied.append(trKey(QStringLiteral("横向色差")));
                if (lensReport_.appliedVignetting) applied.append(trKey(QStringLiteral("暗角校正")));
                statusMsg = applied.isEmpty()
                    ? trKey(QStringLiteral("已匹配镜头"))
                    : QStringLiteral("%1 · %2").arg(trKey(QStringLiteral("已校正")), applied.join(QStringLiteral(" / ")));
                break;
            }
            case SONY2FUJI_LENS_NO_DATABASE:
                statusMsg = trKey(QStringLiteral("镜头数据库不可用"));
                break;
            case SONY2FUJI_LENS_NO_CAMERA:
                statusMsg = trKey(QStringLiteral("未找到机身或传感器尺寸信息"));
                break;
            case SONY2FUJI_LENS_AMBIGUOUS:
                statusMsg = trKey(QStringLiteral("有多个匹配镜头，请手动选择"));
                break;
            case SONY2FUJI_LENS_NO_CALIBRATION:
                statusMsg = trKey(QStringLiteral("此镜头没有所选校正的标定数据"));
                break;
            case SONY2FUJI_LENS_MISSING_FOCAL_LENGTH:
                statusMsg = trKey(QStringLiteral("照片缺少有效焦距，未应用校正"));
                break;
            case SONY2FUJI_LENS_EMBEDDED_GEOMETRY:
                statusMsg = trKey(QStringLiteral("DNG 已执行内嵌 Stage3 处理，未叠加校正"));
                break;
            case SONY2FUJI_LENS_UNSUPPORTED_INPUT:
                statusMsg = trKey(QStringLiteral("此输入不支持镜头校正"));
                break;
            case SONY2FUJI_LENS_NO_LENS:
            default:
                statusMsg = trKey(QStringLiteral("未匹配镜头，请手动选择"));
                break;
        }
    }

    const bool inputAllowed = lensReport_.valid &&
        lensReport_.state != SONY2FUJI_LENS_NO_DATABASE &&
        lensReport_.state != SONY2FUJI_LENS_NO_CAMERA &&
        lensReport_.state != SONY2FUJI_LENS_MISSING_FOCAL_LENGTH &&
        lensReport_.state != SONY2FUJI_LENS_EMBEDDED_GEOMETRY &&
        lensReport_.state != SONY2FUJI_LENS_UNSUPPORTED_INPUT;
    const bool canDistortion = lc.distortion || (inputAllowed && candidate != nullptr && candidate->hasDistortion);
    const bool canTca = lc.tca || (inputAllowed && candidate != nullptr && candidate->hasTca);
    const bool canVignetting = lc.vignetting || (inputAllowed && candidate != nullptr && candidate->hasVignetting);

    QString cropText;
    if (lensReport_.cropScale > 1.0005f) {
        const double pct = (1.0 - 1.0 / static_cast<double>(lensReport_.cropScale)) * 100.0;
        if (pct >= 0.05) {
            cropText = QStringLiteral("%1 %2%").arg(trKey(QStringLiteral("裁边"))).arg(pct, 0, 'f', 1);
        }
    }

    out.insert(QStringLiteral("statusMessage"), statusMsg);
    out.insert(QStringLiteral("detectedLensText"), detected);
    out.insert(QStringLiteral("selectedProfileTitle"), selectedTitle);
    out.insert(QStringLiteral("cropScaleText"), cropText);
    out.insert(QStringLiteral("canEnableDistortion"), canDistortion);
    out.insert(QStringLiteral("canEnableTca"), canTca);
    out.insert(QStringLiteral("canEnableVignetting"), canVignetting);
    return out;
}

QVariantList DevelopController::filteredLensCandidates(const QString& query) const {
    if (!supportsLensProfileCorrection()) return {};
    return lensReport_.candidatesToVariantList(query);
}

void DevelopController::exitCropToolInternal(bool renderCroppedIfNeeded) {
    if (!cropToolActive_ && !straightenInteracting_) return;
    const bool wasCrop = cropToolActive_;
    cropToolActive_ = false;
    framingBaseUncropped_ = false;
    straightenInteracting_ = false;
    finishHistoryGesture(QStringLiteral("geometry.crop"));
    if (dirtySave_ && autoSaveTimerEnabled_ && !saveTimer_.isActive()) {
        scheduleSave(false);
    }
    emit geometryUiChanged();
    if (wasCrop && hasPhoto_) {
        const bool needsCropRender = !state_.params.geometry.isCropDefault() ||
                                     (latestEditedFrame_ && latestEditedFrame_->isUncroppedFramingPreview);
        if (needsCropRender) {
            if (renderCroppedIfNeeded) {
                viewportNeedsCroppedRender_ = false;
                scheduleRender(false);
            } else {
                viewportNeedsCroppedRender_ = true;
            }
        }
    }
}

void DevelopController::setCropToolActive(bool active) {
    if (active && (!hasPhoto_ || (agent_ && agent_->takeoverLocked()))) return;
    if (active == cropToolActive_) return;
    if (active) {
        viewportNeedsCroppedRender_ = false;
        if (localTools_) localTools_->deactivateTools();
        if (comparingBefore_) {
            comparingBefore_ = false;
            emit comparingBeforeChanged();
        }
        if (loupe_ && loupe_->splitCompareActive()) {
            loupe_->setSplitCompareActive(false);
        }
        clearMaskPreviews(false);
        clearDetailRoiOverlay();
        if (!fitMode_ || std::abs(zoomScale_ - 1.0) > 1e-6 || std::abs(panX_) > 1e-6 || std::abs(panY_) > 1e-6) {
            fitMode_ = true;
            zoomScale_ = 1.0;
            panX_ = 0.0;
            panY_ = 0.0;
            syncViewportTransform();
            emit viewChanged();
        }
        cropToolActive_ = true;
        framingBaseUncropped_ = state_.params.geometry.isCropDefault() &&
                                latestEditedFrame_ &&
                                latestEditedFrame_->photoEpoch == photoEpoch_ &&
                                !settleTimer_.isActive();
        emit geometryUiChanged();
        const bool needUncroppedRender = !state_.params.geometry.isCropDefault() ||
                                         !latestEditedFrame_ ||
                                         !latestEditedFrame_->isUncroppedFramingPreview;
        if (needUncroppedRender && !state_.params.geometry.isCropDefault()) {
            scheduleRender(false);
        }
    } else {
        exitCropToolInternal(true);
    }
}

void DevelopController::setCropGridMode(int mode) {
    const int clamped = std::clamp(mode, 0, 2);
    if (clamped == cropGridMode_) return;
    cropGridMode_ = clamped;
    emit geometryUiChanged();
}

void DevelopController::commitGeometryChange(bool interactive, bool cropBoxOnly) {
    finalizeHistoryAfter();
    emit adjustmentsChanged();
    if (!hasPhoto_) return;
    if (!cropBoxOnly) {
        framingBaseUncropped_ = false;
    }
    const bool hasUncroppedCanvas =
        latestEditedFrame_ && latestEditedFrame_->photoEpoch == photoEpoch_ &&
        (latestEditedFrame_->isUncroppedFramingPreview || framingBaseUncropped_);
    const bool skipRenderForFraming =
        cropBoxOnly && cropToolActive_ && hasUncroppedCanvas && !settleTimer_.isActive();
    if (!skipRenderForFraming) {
        scheduleRender(interactive);
    }
    if (localTools_ && localTools_->localMasksToolActive()) {
        localTools_->requestMaskOverlayRefresh(interactive);
    }
    if (interactive) {
        geometryDirtyDuringDrag_ = true;
    } else {
        geometryDirtyDuringDrag_ = false;
        if (loupe_) loupe_->onGeometryOrLensChanged();
    }
    scheduleSave(interactive);
}

void DevelopController::setCropRect(double x, double y, double w, double h, bool interactive) {
    GeometryState next = state_.params.geometry;
    next.cropX = x;
    next.cropY = y;
    next.cropWidth = w;
    next.cropHeight = h;
    next = next.normalized();
    const QString gKey = QStringLiteral("geometry.crop");
    if (next == state_.params.geometry) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (!cropToolActive_ && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
            if (geometryDirtyDuringDrag_) {
                geometryDirtyDuringDrag_ = false;
                if (loupe_) loupe_->onGeometryOrLensChanged();
            }
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("裁切"), gKey, interactive);
    state_.params.geometry = next;
    commitGeometryChange(interactive, true);
}

void DevelopController::setCropComponentPercent(int component, double pct, bool interactive) {
    uint32_t cw = 0u;
    uint32_t ch = 0u;
    (void)uncroppedCanvasSize(cw, ch);
    const GeometryState next = rawlab::setCropComponentPercent(
        state_.params.geometry,
        component,
        pct,
        static_cast<double>(cw),
        static_cast<double>(ch),
        activeCropAspectRatio()
    );
    const QString gKey = QStringLiteral("geometry.cropComp.%1").arg(component);
    if (next == state_.params.geometry) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (!cropToolActive_ && settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
            if (geometryDirtyDuringDrag_) {
                geometryDirtyDuringDrag_ = false;
                if (loupe_) loupe_->onGeometryOrLensChanged();
            }
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("裁切"), gKey, interactive);
    state_.params.geometry = next;
    commitGeometryChange(interactive, true);
}

void DevelopController::setCropAspectPreset(int preset) {
    const int clamped = std::clamp(preset, 0, 5);
    cropAspectLockedRatio_.reset();
    cropAspectPreset_ = clamped;
    if (clamped == static_cast<int>(CropAspectPreset::Free)) {
        cropAspectSwapped_ = false;
    }
    emit geometryUiChanged();

    uint32_t cw = 0u;
    uint32_t ch = 0u;
    if (!uncroppedCanvasSize(cw, ch)) return;
    const auto ratio = activeCropAspectRatio();
    if (!ratio.has_value()) return;
    const GeometryState next = fitCropRectToAspect(state_.params.geometry, ratio, static_cast<double>(cw), static_cast<double>(ch));
    if (next == state_.params.geometry) return;
    recordHistoryBefore(QStringLiteral("画面比例"), {}, false);
    state_.params.geometry = next;
    commitGeometryChange(false, true);
}

void DevelopController::toggleCropAspectLock() {
    uint32_t cw = 0u;
    uint32_t ch = 0u;
    if (!uncroppedCanvasSize(cw, ch) || cw == 0u || ch == 0u) return;
    if (activeCropAspectRatio().has_value()) {
        cropAspectPreset_ = static_cast<int>(CropAspectPreset::Free);
        cropAspectLockedRatio_.reset();
        cropAspectSwapped_ = false;
    } else {
        const GeometryState g = state_.params.geometry.normalized();
        cropAspectLockedRatio_ = (g.cropWidth * static_cast<double>(cw)) /
                                 std::max(1e-6, g.cropHeight * static_cast<double>(ch));
        cropAspectSwapped_ = false;
    }
    emit geometryUiChanged();
}

void DevelopController::swapCropAspect() {
    if (!activeCropAspectRatio().has_value()) return;
    cropAspectSwapped_ = !cropAspectSwapped_;
    emit geometryUiChanged();

    uint32_t cw = 0u;
    uint32_t ch = 0u;
    if (!uncroppedCanvasSize(cw, ch)) return;
    const GeometryState next = fitCropRectToAspect(
        state_.params.geometry, activeCropAspectRatio(), static_cast<double>(cw), static_cast<double>(ch)
    );
    if (next == state_.params.geometry) return;
    recordHistoryBefore(QStringLiteral("交换横纵比例"), {}, false);
    state_.params.geometry = next;
    commitGeometryChange(false, true);
}

void DevelopController::rotateLeft90() {
    recordHistoryBefore(QStringLiteral("向左旋转 90°"), {}, false);
    state_.params.geometry = state_.params.geometry.rotatedByQuarterTurns(-1);
    if (cropAspectLockedRatio_.has_value() && *cropAspectLockedRatio_ > 1e-6) {
        cropAspectLockedRatio_ = 1.0 / *cropAspectLockedRatio_;
        emit geometryUiChanged();
    } else if (cropAspectPreset_ == static_cast<int>(CropAspectPreset::ThreeTwo) ||
               cropAspectPreset_ == static_cast<int>(CropAspectPreset::FourThree) ||
               cropAspectPreset_ == static_cast<int>(CropAspectPreset::SixteenNine)) {
        cropAspectSwapped_ = !cropAspectSwapped_;
        emit geometryUiChanged();
    }
    commitGeometryChange(false, false);
}

void DevelopController::rotateRight90() {
    recordHistoryBefore(QStringLiteral("向右旋转 90°"), {}, false);
    state_.params.geometry = state_.params.geometry.rotatedByQuarterTurns(1);
    if (cropAspectLockedRatio_.has_value() && *cropAspectLockedRatio_ > 1e-6) {
        cropAspectLockedRatio_ = 1.0 / *cropAspectLockedRatio_;
        emit geometryUiChanged();
    } else if (cropAspectPreset_ == static_cast<int>(CropAspectPreset::ThreeTwo) ||
               cropAspectPreset_ == static_cast<int>(CropAspectPreset::FourThree) ||
               cropAspectPreset_ == static_cast<int>(CropAspectPreset::SixteenNine)) {
        cropAspectSwapped_ = !cropAspectSwapped_;
        emit geometryUiChanged();
    }
    commitGeometryChange(false, false);
}

void DevelopController::toggleFlipHorizontal() {
    recordHistoryBefore(QStringLiteral("水平翻转"), {}, false);
    state_.params.geometry = state_.params.geometry.toggledFlipHorizontal();
    commitGeometryChange(false, false);
}

void DevelopController::toggleFlipVertical() {
    recordHistoryBefore(QStringLiteral("垂直翻转"), {}, false);
    state_.params.geometry = state_.params.geometry.toggledFlipVertical();
    commitGeometryChange(false, false);
}

void DevelopController::setStraightenDegrees(double deg, bool interactive) {
    if (straightenInteracting_ != interactive) {
        straightenInteracting_ = interactive;
        emit geometryUiChanged();
    }
    GeometryState next = state_.params.geometry;
    next.straightenDegrees = deg;
    next = next.normalized();
    const QString gKey = QStringLiteral("geometry.straighten");
    if (next == state_.params.geometry) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
            if (geometryDirtyDuringDrag_) {
                geometryDirtyDuringDrag_ = false;
                if (loupe_) loupe_->onGeometryOrLensChanged();
            }
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("拉直"), gKey, interactive);
    state_.params.geometry = next;
    commitGeometryChange(interactive, false);
}

void DevelopController::setPerspectiveHorizontal(double pct, bool interactive) {
    GeometryState next = state_.params.geometry;
    next.perspectiveHorizontal = std::isfinite(pct) ? (pct / 100.0) : 0.0;
    next = next.normalized();
    const QString gKey = QStringLiteral("geometry.perspH");
    if (next == state_.params.geometry) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
            if (geometryDirtyDuringDrag_) {
                geometryDirtyDuringDrag_ = false;
                if (loupe_) loupe_->onGeometryOrLensChanged();
            }
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("水平透视"), gKey, interactive);
    state_.params.geometry = next;
    commitGeometryChange(interactive, false);
}

void DevelopController::setPerspectiveVertical(double pct, bool interactive) {
    GeometryState next = state_.params.geometry;
    next.perspectiveVertical = std::isfinite(pct) ? (pct / 100.0) : 0.0;
    next = next.normalized();
    const QString gKey = QStringLiteral("geometry.perspV");
    if (next == state_.params.geometry) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
            if (geometryDirtyDuringDrag_) {
                geometryDirtyDuringDrag_ = false;
                if (loupe_) loupe_->onGeometryOrLensChanged();
            }
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("垂直透视"), gKey, interactive);
    state_.params.geometry = next;
    commitGeometryChange(interactive, false);
}

void DevelopController::resetCropAndTransform() {
    GeometryState next{};
    next.perspectiveHorizontal = state_.params.geometry.perspectiveHorizontal;
    next.perspectiveVertical = state_.params.geometry.perspectiveVertical;
    next = next.normalized();
    cropAspectPreset_ = 0;
    cropAspectLockedRatio_.reset();
    cropAspectSwapped_ = false;
    emit geometryUiChanged();
    if (next == state_.params.geometry) return;
    recordHistoryBefore(QStringLiteral("重置几何编辑"), {}, false);
    state_.params.geometry = next;
    commitGeometryChange(false, false);
}

void DevelopController::resetPerspective() {
    if (state_.params.geometry.isPerspectiveDefault()) return;
    recordHistoryBefore(QStringLiteral("重置透视"), {}, false);
    state_.params.geometry.perspectiveHorizontal = 0.0;
    state_.params.geometry.perspectiveVertical = 0.0;
    commitGeometryChange(false, false);
}

void DevelopController::resetGeometry() {
    cropAspectPreset_ = 0;
    cropAspectLockedRatio_.reset();
    cropAspectSwapped_ = false;
    emit geometryUiChanged();
    if (state_.params.geometry.isDefault()) return;
    recordHistoryBefore(QStringLiteral("重置几何编辑"), {}, false);
    state_.params.geometry = GeometryState{};
    commitGeometryChange(false, false);
}

void DevelopController::setLensProfileMode(bool manual) {
    if (hasPhoto_ && isRasterPhoto_) return;
    LensCorrectionState next = state_.params.lensCorrection;
    if (next.manual == manual) return;
    recordHistoryBefore(QStringLiteral("镜头校正"), {}, false);
    next.manual = manual;
    if (!manual) next.profileId.clear();
    state_.params.lensCorrection = next.normalized(false);
    commitCurveOrColorChange(false);
    if (loupe_) loupe_->onGeometryOrLensChanged();
    emit frameInfoChanged();
}

void DevelopController::selectLensProfile(const QString& profileId) {
    if (agent_ && agent_->takeoverLocked()) return;
    if (hasPhoto_ && isRasterPhoto_) return;
    LensCorrectionState next = state_.params.lensCorrection;
    next.manual = true;
    next.profileId = profileId.toStdString();
    next = next.normalized(false);
    if (next == state_.params.lensCorrection) return;
    recordHistoryBefore(QStringLiteral("镜头校正"), {}, false);
    state_.params.lensCorrection = next;
    commitCurveOrColorChange(false);
    if (loupe_) loupe_->onGeometryOrLensChanged();
    emit frameInfoChanged();
}

void DevelopController::setLensDistortion(bool enabled) {
    if (hasPhoto_ && isRasterPhoto_) return;
    if (state_.params.lensCorrection.distortion == enabled) return;
    recordHistoryBefore(QStringLiteral("畸变矫正"), {}, false);
    state_.params.lensCorrection.distortion = enabled;
    commitCurveOrColorChange(false);
    if (loupe_) loupe_->onGeometryOrLensChanged();
}

void DevelopController::setLensTca(bool enabled) {
    if (hasPhoto_ && isRasterPhoto_) return;
    if (state_.params.lensCorrection.tca == enabled) return;
    recordHistoryBefore(QStringLiteral("横向色差"), {}, false);
    state_.params.lensCorrection.tca = enabled;
    commitCurveOrColorChange(false);
    if (loupe_) loupe_->onGeometryOrLensChanged();
}

void DevelopController::setLensVignetting(bool enabled) {
    if (hasPhoto_ && isRasterPhoto_) return;
    if (state_.params.lensCorrection.vignetting == enabled) return;
    recordHistoryBefore(QStringLiteral("暗角校正"), {}, false);
    state_.params.lensCorrection.vignetting = enabled;
    commitCurveOrColorChange(false);
    if (loupe_) loupe_->onGeometryOrLensChanged();
}

void DevelopController::setLensAutoCrop(bool enabled) {
    if (hasPhoto_ && isRasterPhoto_) return;
    if (state_.params.lensCorrection.autoCrop == enabled) return;
    recordHistoryBefore(QStringLiteral("自动裁边"), {}, false);
    state_.params.lensCorrection.autoCrop = enabled;
    commitCurveOrColorChange(false);
    if (loupe_) loupe_->onGeometryOrLensChanged();
}

void DevelopController::resetLensProfileCorrection() {
    if (hasPhoto_ && isRasterPhoto_) return;
    LensCorrectionState next = state_.params.lensCorrection;
    next.distortion = false;
    next.tca = false;
    next.vignetting = false;
    next.autoCrop = true;
    next.manual = false;
    next.profileId.clear();
    next = next.normalized(false);
    if (next == state_.params.lensCorrection) return;
    recordHistoryBefore(QStringLiteral("重置镜头校正"), {}, false);
    state_.params.lensCorrection = next;
    commitCurveOrColorChange(false);
    if (loupe_) loupe_->onGeometryOrLensChanged();
    emit frameInfoChanged();
}

void DevelopController::setDefringePurpleAmount(double value, bool interactive) {
    LensCorrectionState next = state_.params.lensCorrection;
    next.defringePurpleAmount = static_cast<float>(value);
    next = next.normalized(isRasterPhoto_);
    const QString gKey = QStringLiteral("lens.defringePurpleAmount");
    if (next == state_.params.lensCorrection) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("紫边数量"), gKey, interactive);
    state_.params.lensCorrection = next;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setDefringePurpleHue(double value, bool interactive) {
    LensCorrectionState next = state_.params.lensCorrection;
    next.defringePurpleHue = static_cast<float>(value);
    next = next.normalized(isRasterPhoto_);
    const QString gKey = QStringLiteral("lens.defringePurpleHue");
    if (next == state_.params.lensCorrection) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("紫边色相"), gKey, interactive);
    state_.params.lensCorrection = next;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setDefringeGreenAmount(double value, bool interactive) {
    LensCorrectionState next = state_.params.lensCorrection;
    next.defringeGreenAmount = static_cast<float>(value);
    next = next.normalized(isRasterPhoto_);
    const QString gKey = QStringLiteral("lens.defringeGreenAmount");
    if (next == state_.params.lensCorrection) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("绿边数量"), gKey, interactive);
    state_.params.lensCorrection = next;
    commitCurveOrColorChange(interactive);
}

void DevelopController::setDefringeGreenHue(double value, bool interactive) {
    LensCorrectionState next = state_.params.lensCorrection;
    next.defringeGreenHue = static_cast<float>(value);
    next = next.normalized(isRasterPhoto_);
    const QString gKey = QStringLiteral("lens.defringeGreenHue");
    if (next == state_.params.lensCorrection) {
        if (!interactive) {
            finishHistoryGesture(gKey);
            if (settleTimer_.isActive() && hasPhoto_) scheduleRender(false);
        }
        return;
    }
    recordHistoryBefore(QStringLiteral("绿边色相"), gKey, interactive);
    state_.params.lensCorrection = next;
    commitCurveOrColorChange(interactive);
}

void DevelopController::resetDefringe() {
    LensCorrectionState next = state_.params.lensCorrection;
    next.defringePurpleAmount = LensCorrectionState::kDefaultDefringeAmount;
    next.defringePurpleHue = LensCorrectionState::kDefaultDefringeHue;
    next.defringeGreenAmount = LensCorrectionState::kDefaultDefringeAmount;
    next.defringeGreenHue = LensCorrectionState::kDefaultDefringeHue;
    next = next.normalized(isRasterPhoto_);
    if (next == state_.params.lensCorrection) return;
    recordHistoryBefore(QStringLiteral("重置去边"), {}, false);
    state_.params.lensCorrection = next;
    commitCurveOrColorChange(false);
}

void DevelopController::resetOpticsAll() {
    if (state_.params.lensCorrection.normalized(isRasterPhoto_).isDefault()) return;
    recordHistoryBefore(QStringLiteral("重置镜头校正"), {}, false);
    state_.params.lensCorrection = LensCorrectionState{};
    commitCurveOrColorChange(false);
    if (loupe_) loupe_->onGeometryOrLensChanged();
    emit frameInfoChanged();
}

}  // namespace rawlab
