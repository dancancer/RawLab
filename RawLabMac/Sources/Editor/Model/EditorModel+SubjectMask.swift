import CoreGraphics
import Foundation
import RawLabKit

enum SubjectMaskState {
    case idle
    case running(SubjectMaskRequest)
    case failed(SubjectMaskFailure)
}

extension EditorModel {
    private static let subjectMaskQueue = DispatchQueue(label: "rawlab.subject-mask", qos: .userInitiated)

    var subjectMaskState: SubjectMaskState {
        get { toolState.subjectMaskState }
        set { toolState.subjectMaskState = newValue }
    }

    var isSelectingSubject: Bool {
        if case .running = subjectMaskState { return true }
        return false
    }

    var subjectMaskFailure: SubjectMaskFailure? {
        if case .failed(let failure) = subjectMaskState { return failure }
        return nil
    }

    var canSelectSubject: Bool {
        canAddSubjectMask && !isSelectingSubject && settings.localMaskSettings.layers.count < LocalMaskLimits.maxLayers
    }

    private var canAddSubjectMask: Bool {
        !settings.isHDREditing && geometryDraft == nil && pendingGeometryPresentation == nil
            && !exporting && adjustmentSheet == nil && result != nil
    }

    func selectSubject() {
        guard canSelectSubject, ParameterValueField.commitPendingInputs(), let file else { return }
        let request = SubjectMaskRequest()
        let snapshot = settings
        let detect = detectSubjectOperation
        subjectMaskState = .running(request)
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            guard let self, !request.isCancelled else { return }
            let image = Result {
                try self.ensureEngine().maskSpaceImage(file, settings: snapshot, edge: SubjectMaskDetector.imageLongEdge,
                                                       shouldCancel: { request.isCancelled })
            }
            // 识别不占用渲染队列，期间仍可继续调整照片。
            Self.subjectMaskQueue.async { [weak self] in
                let result = Result { try detect(image.get(), request) }
                DispatchQueue.main.async { [weak self] in
                    self?.finishSubjectMask(request, result: result, detectedWith: snapshot)
                }
            }
        }
    }

    func cancelSubjectMask() {
        if case .running(let request) = subjectMaskState { request.cancel() }
        subjectMaskState = .idle
    }

    /// 镜头校正会移动画面内容，而冻结的蒙版不跟着动，主体边缘可能错开，提醒用户重新选择。
    func noteSubjectMasksMayBeMisaligned() {
        guard !isSelectingSubject,
              settings.localMaskSettings.layers.contains(where: { $0.components.contains { $0.kind == .raster } }) else { return }
        subjectMaskState = .failed(.outdated)
    }

    private func finishSubjectMask(_ request: SubjectMaskRequest, result: Result<LocalMaskRaster, Error>, detectedWith snapshot: Adjustments) {
        // 取消、换照片都会先清掉当前请求，迟到的结果在这里丢弃。
        guard case .running(let current) = subjectMaskState, current === request else { return }
        guard !settings.isHDREditing else { return subjectMaskState = .idle }
        guard settings.lensSettings == snapshot.lensSettings, settings.x3fMode == snapshot.x3fMode else {
            return subjectMaskState = .failed(.outdated)
        }
        let raster: LocalMaskRaster
        switch result {
        case .success(let value): raster = value
        case .failure(let error): return subjectMaskState = .failed(error as? SubjectMaskFailure ?? .failed)
        }
        guard canAddSubjectMask, !scheduler.interacting else {
            // 正在拖动滑块或裁剪时先不写入，否则会和那次调整合成一步撤销。
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { [weak self] in
                self?.finishSubjectMask(request, result: result, detectedWith: snapshot)
            }
            return
        }
        _ = saveEditsAsync()
        guard settings.localMaskSettings.hasRasterBudget(for: raster),
              appendMaskLayer(payload: .raster(raster), name: L10n.text("主体")) != nil else {
            return subjectMaskState = .failed(.stackFull)
        }
        subjectMaskState = .idle
    }
}
