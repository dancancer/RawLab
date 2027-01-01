import Foundation
import RawLabKit

final class AutoAdjustCancellation: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false

    func cancel() {
        lock.lock()
        cancelled = true
        lock.unlock()
    }

    var isCancelled: Bool {
        lock.lock()
        defer { lock.unlock() }
        return cancelled
    }
}

extension RawEditorViewModel {
    /// 当前照片不支持自动调整时的原因说明；返回 nil 表示支持。
    func autoAdjustDisabledReason(for settings: RawSettings) -> String? {
        guard hasImage else { return nil }
        if settings.isHDREditing {
            return L10n.text("HDR 模式暂不支持自动调整。")
        }
        if settings.processing.version < 3 {
            return L10n.text("自动调整仅支持处理版本 v3 及以上。")
        }
        if sourceIsX3f && settings.x3fMode == .legacy {
            return L10n.text("伪红外模式暂不支持自动调整。")
        }
        return nil
    }

    var isAutoAdjusting: Bool { lookPreviewState.autoAdjustCancellation != nil }

    func cancelAutoAdjust() {
        lookPreviewState.autoAdjustCancellation?.cancel()
        lookPreviewState.autoAdjustCancellation = nil
        pumpNextLookPreview()
    }

    /// 仅把自动调整结果写入八个基础普通滑杆，不动配方、外观、曲线、蒙版、裁切、降噪、锐化等其余项。
    static func applyingAutoAdjust(
        _ estimate: AutoAdjustEstimate,
        to current: RawSettings,
        isRaw: Bool,
        cameraWhiteBalance: Sony2FujiProcessor.RawWhiteBalance? = nil
    ) -> RawSettings {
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
                if let camera = cameraWhiteBalance, camera.isCalibrated {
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
                let tintRange = AdjustmentParameter.tint.spec(for: next, isRaw: false).range
                let clampedTemp = clamp(temp.rounded(), to: Adjustments.temperatureRange)
                let clampedTint = clamp(cleanZero(tint.rounded()), to: tintRange)
                next.whiteBalanceMode = .asShot
                next.temperature = clampedTemp
                next.tint = clampedTint
            }
        }
        return next
    }

    @discardableResult
    func runAutoAdjust(
        settings: RawSettings,
        canCommit: @escaping () -> Bool = { true },
        onApply: @escaping (RawSettings) -> Void,
        onComplete: @escaping () -> Void = {}
    ) -> Bool {
        guard hasImage,
              !isBusy,
              !isExportingHDR,
              lookPreviewState.autoAdjustCancellation == nil,
              autoAdjustDisabledReason(for: settings) == nil else {
            return false
        }
        // 先提交此前未保存的改动，保证自动调整单独占一步撤销。
        if editPersistence != nil, editorEditSource != nil {
            guard saveCurrentSettings(settings) else { return false }
        }

        let snapshot = settings
        let expectedSource = sourceRevision
        let isRaw = sourceKind == .raw
        let sourceFile = self.sourceFile
        let fullBuffer = draftBuffer.flatMap { (!$0.isProxy && $0.hasFullBitDepth) ? $0 : nil }
        let cameraWB = rawWhiteBalance
        let processor = self.processor
        let customOperation = lookPreviewState.autoAdjustOperation
        let cancellation = AutoAdjustCancellation()
        lookPreviewState.autoAdjustCancellation = cancellation
        bumpLookPreviewCancelEpoch()

        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            let outcome = Result<AutoAdjustEstimate, Error> {
                if cancellation.isCancelled { throw CancellationError() }
                if let customOperation {
                    if let sourceFile {
                        return try sourceFile.withReadAccess { url in
                            try customOperation(url, isRaw, fullBuffer, snapshot, { cancellation.isCancelled })
                        }
                    }
                    return try customOperation(nil, isRaw, fullBuffer, snapshot, { cancellation.isCancelled })
                }
                if let sourceFile {
                    return try sourceFile.withReadAccess { url in
                        try processor.estimateAutoAdjust(
                            url: url,
                            isRaw: isRaw,
                            fullSizeBuffer: fullBuffer,
                            settings: snapshot,
                            cancelled: { cancellation.isCancelled }
                        )
                    }
                }
                return try processor.estimateAutoAdjust(
                    url: nil,
                    isRaw: isRaw,
                    fullSizeBuffer: fullBuffer,
                    settings: snapshot,
                    cancelled: { cancellation.isCancelled }
                )
            }
            guard let self else { return }
            self.resultDelivery {
                guard self.lookPreviewState.autoAdjustCancellation === cancellation else {
                    onComplete()
                    return
                }
                self.lookPreviewState.autoAdjustCancellation = nil
                defer {
                    onComplete()
                    self.pumpNextLookPreview()
                }
                guard !cancellation.isCancelled,
                      self.sourceRevision == expectedSource,
                      !self.isBusy,
                      !self.isExportingHDR,
                      self.autoAdjustDisabledReason(for: snapshot) == nil,
                      canCommit() else {
                    return
                }
                switch outcome {
                case .success(let estimate):
                    let next = Self.applyingAutoAdjust(
                        estimate,
                        to: snapshot,
                        isRaw: isRaw,
                        cameraWhiteBalance: cameraWB
                    )
                    guard next != snapshot else { return }
                    onApply(next)
                case .failure(let error):
                    if error is CancellationError { return }
                    self.reportError(
                        error,
                        operation: .adjustment,
                        stage: "autoAdjust",
                        message: error.localizedDescription
                    )
                }
            }
        }
        return true
    }
}
