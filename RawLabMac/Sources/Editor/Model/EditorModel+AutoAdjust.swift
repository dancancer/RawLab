import RawLabKit
import RawLabNative
import Foundation

extension EditorModel {
    /// 当前照片不支持自动调整时的原因说明；返回 nil 表示支持。
    var autoAdjustDisabledReason: String? {
        guard let file else { return nil }
        if settings.isHDREditing {
            return L10n.text("HDR 模式暂不支持自动调整。")
        }
        if settings.processing.version < 3 {
            return L10n.text("旧处理版本暂不支持自动调整，请先升级至处理 v3 及以上。")
        }
        if RenderEngine.isX3fInput(file) && settings.x3fMode == .legacy {
            return L10n.text("伪红外模式暂不支持自动调整。")
        }
        return nil
    }

    var canAutoAdjust: Bool {
        file != nil && result != nil && autoAdjustDisabledReason == nil &&
            !importing && !autoAdjusting && !autoExposing && !exporting &&
            !aiState.isRunning && !isAgentTakeoverLocked &&
            geometryDraft == nil && adjustmentSheet == nil
    }

    /// 仅把自动调整结果写入基础普通滑杆，不动配方、外观、曲线、蒙版、裁切、降噪、锐化等其余项。
    static func applyingAutoAdjust(
        _ estimate: AutoAdjustEstimate,
        to current: Adjustments,
        isRaw: Bool
    ) -> Adjustments {
        func cleanZero(_ value: Double) -> Double { value == 0 ? 0 : value }
        func round2(_ value: Double) -> Double { cleanZero((value * 100.0).rounded() / 100.0) }
        func clamp(_ value: Double, to range: ClosedRange<Double>) -> Double {
            min(range.upperBound, max(range.lowerBound, value))
        }

        var next = current
        // 曝光（EV，界面方向与模型一致）
        let expRange = AdjustmentParameter.exposure.spec.range
        next.exposure = clamp(round2(estimate.exposure), to: expRange)

        // 对比度（核心输出界面增量 0 为不变，模型存 1 + 增量）
        let contrastRange = AdjustmentParameter.contrast.spec.range
        next.contrast = clamp(round2(1.0 + estimate.contrast), to: contrastRange)

        // 高光（核心输出界面方向负值压暗，模型取反存储）
        let highlightsRange = AdjustmentParameter.highlights.spec.range
        next.highlights = clamp(round2(-estimate.highlights), to: highlightsRange)

        // 阴影（界面方向与模型一致）
        let shadowsRange = AdjustmentParameter.shadows.spec.range
        next.shadows = clamp(round2(estimate.shadows), to: shadowsRange)

        // 黑点、白点、自然饱和度（核心输出 -1..1，ToneControlsSettings 存 -100..100）
        next.blackPoint = clamp(cleanZero((estimate.blackPoint * 100.0).rounded()), to: -100...100)
        next.whitePoint = clamp(cleanZero((estimate.whitePoint * 100.0).rounded()), to: -100...100)
        next.vibrance = clamp(cleanZero((estimate.vibrance * 100.0).rounded()), to: -100...100)

        // 白平衡：按核心返回的状态写入；UNAVAILABLE 时保持原有白平衡不动。
        switch estimate.whiteBalance {
        case .unavailable:
            break
        case .asShot(let temp, let tint):
            if isRaw {
                next.whiteBalanceMode = .asShot
                if let camera = next.asShotWhiteBalance {
                    next.temperature = camera.temperature
                    if !next.hasLegacyRecipeTint { next.tint = camera.tint }
                } else {
                    if temp > 0 { next.temperature = clamp(temp.rounded(), to: Adjustments.temperatureRange) }
                    if !next.hasLegacyRecipeTint { next.tint = clamp(cleanZero(tint.rounded()), to: Adjustments.tintRange) }
                }
            }
        case .temperature(let temp, let tint):
            if isRaw {
                let clampedTemp = clamp(temp.rounded(), to: Adjustments.temperatureRange)
                let clampedTint = clamp(cleanZero(tint.rounded()), to: Adjustments.tintRange)
                next.whiteBalanceMode = .custom
                next.temperature = clampedTemp
                if !next.hasLegacyRecipeTint {
                    next.tint = clampedTint
                }
            }
        case .relative(let temp, let tint):
            if !isRaw && !next.hasLegacyRecipeTint {
                let clampedTemp = clamp(temp.rounded(), to: Adjustments.temperatureRange)
                let clampedTint = clamp(cleanZero(tint.rounded()), to: Adjustments.tintRange)
                next.whiteBalanceMode = .asShot
                next.temperature = clampedTemp
                next.tint = clampedTint
            }
        }
        return next
    }

    func autoAdjust() {
        guard ParameterValueField.commitPendingInputs(), canAutoAdjust, let file else { return }
        // 先提交已有草稿，确保本次自动调整在撤销历史里独立占一步。
        guard saveEdits() else { return }
        let snapshot = settings
        let revision = editRevision
        let source = sourceRevision
        let opening = pendingOpenID
        let gpuMode = desiredEngineGPUMode
        let isRaw = !RenderEngine.isRasterInput(file)
        let operation = autoAdjustOperation
        let token = UUID()
        autoAdjustRequestToken = token
        autoAdjusting = true
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            let outcome = Result { try operation(file, snapshot, gpuMode) }
            DispatchQueue.main.async { [weak self] in
                guard let self, self.autoAdjustRequestToken == token else { return }
                self.autoAdjusting = false
                guard self.file == file,
                      self.sourceRevision == source,
                      self.pendingOpenID == opening,
                      self.editRevision == revision,
                      self.settings == snapshot,
                      !self.importing,
                      !self.exporting,
                      !self.isAgentTakeoverLocked,
                      self.geometryDraft == nil,
                      self.adjustmentSheet == nil,
                      self.autoAdjustDisabledReason == nil else { return }
                switch outcome {
                case .success(let estimate):
                    let next = Self.applyingAutoAdjust(estimate, to: self.settings, isRaw: isRaw)
                    guard next != self.settings else { return }
                    self.settings = next
                case .failure(let failure):
                    self.error = failure.localizedDescription
                }
            }
        }
    }
}
