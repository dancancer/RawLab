import RawLabKit
import Foundation

extension BatchExportModel: EditorBatchExportHandle {}

extension RawEditorViewModel: EditorCoordinatorBackend {
    var quickPresetStateIsPreparing: Bool { quickPresetState.isPreparing }
    var hasActiveAdjustmentInteraction: Bool { adjustmentInteraction != nil }
    var isRawSource: Bool { sourceKind == .raw }
    var isRasterSource: Bool { sourceKind == .raster }
    var isX3fSource: Bool { sourceIsX3f }

    var cameraWhiteBalance: (temperature: Double, tint: Double, isCalibrated: Bool)? {
        guard let rawWhiteBalance else { return nil }
        return (rawWhiteBalance.temperature, rawWhiteBalance.tint, rawWhiteBalance.isCalibrated)
    }

    func updateCoordinatorPreview(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality) {
        updateCoordinatorPreview(settings: settings, includeHistogram: includeHistogram, quality: quality, isolatedMaskLayerID: nil)
    }

    func updateCoordinatorPreview(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality, isolatedMaskLayerID: String?) {
        let vmQuality: RawEditorViewModel.PreviewQuality = quality == .interactive ? .interactive : .final
        updatePreview(
            settings: settings,
            includeHistogram: includeHistogram,
            quality: vmQuality,
            histogramDelay: nil,
            isolatedMaskLayerID: isolatedMaskLayerID
        )
    }

    func scheduleCoordinatorPreviewUpdate(settings: RawSettings, delay: TimeInterval, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality) {
        scheduleCoordinatorPreviewUpdate(settings: settings, delay: delay, includeHistogram: includeHistogram, quality: quality, isolatedMaskLayerID: nil)
    }

    func scheduleCoordinatorPreviewUpdate(settings: RawSettings, delay: TimeInterval, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality, isolatedMaskLayerID: String?) {
        let vmQuality: RawEditorViewModel.PreviewQuality = quality == .interactive ? .interactive : .final
        schedulePreviewUpdate(
            settings: settings,
            delay: delay,
            includeHistogram: includeHistogram,
            quality: vmQuality,
            histogramDelay: nil,
            isolatedMaskLayerID: isolatedMaskLayerID
        )
    }

    func returnBatchSelectionToCollection() {
        batchSelection.selection.returnToCollection()
    }

    func clearAdjustmentHistoryRequest() {
        adjustmentHistoryResults = []
        adjustmentHistoryRequest = nil
    }

    func performAdjustmentHistoryStep(undo: Bool) -> [IOSAdjustmentTransferOutcome] {
        performAdjustmentHistory(undo: undo)
    }

    func cancelActiveImageImport() {
        cancelImageImport()
    }

    func appendCurrentBatchSelectionPhoto() {
        if let photo = currentAdjustmentPhoto {
            batchSelection.append(photo)
        }
    }
}

/// 交给 `onChange` 比较的大块设置。直接传值时，每份几 KB 的设置会留在编辑页的视图里，再被外面几十层修饰逐层复制，
/// 能用满 iPhone 主线程 1 MB 的栈；这里只在视图里留一个引用，比较的仍是内容。
struct ObservedValue<Value: Equatable>: Equatable {
    private final class Box {
        let value: Value
        init(_ value: Value) { self.value = value }
    }
    private let box: Box
    var value: Value { box.value }

    init(_ value: Value) { box = Box(value) }

    static func == (lhs: Self, rhs: Self) -> Bool { lhs.box === rhs.box || lhs.value == rhs.value }
}
