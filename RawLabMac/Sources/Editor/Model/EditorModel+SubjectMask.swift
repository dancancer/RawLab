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
        switch subjectMaskState {
        case .failed(let failure): return failure
        case .running: return nil
        case .idle: return toolState.subjectMasksMisaligned ? .outdated : nil
        }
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

    /// 畸变校正会移动画面内容，而冻结的蒙版不跟着动，主体边缘可能错开，要提醒用户重新选择。
    /// 每张照片的每张蒙版记下第一次出现时的镜头设置，切换照片后仍保留；粘贴过蒙版的两张照片各记各的。照片里没有一张和当前设置对得上时才提醒，撤销或重新选择后提醒自然消失。
    func updateSubjectMaskAlignment() {
        let framing = lensFraming(of: settings)
        if toolState.subjectMaskFraming != framing {
            toolState.subjectMaskFraming = framing
            // 上一次选择失败的说明针对旧的镜头设置，不能盖住或冒充下面的提醒。
            if case .failed = subjectMaskState { subjectMaskState = .idle }
        }
        let rasters = settings.localMaskSettings.layers.flatMap(\.components).compactMap { component -> LocalMaskRaster? in
            if case .raster(let raster) = component.payload { return raster }
            return nil
        }
        for raster in rasters where !toolState.subjectMaskFramings.contains(where: { $0.photo == file && $0.raster == raster }) {
            toolState.subjectMaskFramings.append((file, raster, framing))
        }
        let misaligned = !rasters.isEmpty && !toolState.subjectMaskFramings.contains {
            $0.photo == file && $0.framing == framing && rasters.contains($0.raster)
        }
        if toolState.subjectMasksMisaligned != misaligned { toolState.subjectMasksMisaligned = misaligned }
    }

    /// 镜头设置里影响画面位置的部分。暗角和去紫边不移动画面；没开或用不了畸变校正时，其余几项也不起作用。
    private func lensFraming(of settings: Adjustments) -> LensCorrectionSettings {
        let lens = settings.lensSettings
        guard canUseLensCorrection, lens.distortion else { return LensCorrectionSettings() }
        return LensCorrectionSettings(distortion: true, autoCrop: lens.autoCrop, mode: lens.mode, profileID: lens.profileID,
                                      focalLength: lens.focalLength, cropFactor: lens.cropFactor)
    }

    private func finishSubjectMask(_ request: SubjectMaskRequest, result: Result<LocalMaskRaster, Error>, detectedWith snapshot: Adjustments) {
        // 取消、换照片都会先清掉当前请求，迟到的结果在这里丢弃。
        guard case .running(let current) = subjectMaskState, current === request else { return }
        guard !settings.isHDREditing else { return subjectMaskState = .idle }
        guard lensFraming(of: settings) == lensFraming(of: snapshot), settings.x3fMode == snapshot.x3fMode else {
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
        // 重新选择可能得到和旧蒙版相同的数据，这里补记它也适用于当前的镜头设置。
        toolState.subjectMaskFramings.append((file, raster, lensFraming(of: settings)))
        guard settings.localMaskSettings.hasRasterBudget(for: raster),
              appendMaskLayer(payload: .raster(raster), name: L10n.text("主体")) != nil else {
            return subjectMaskState = .failed(.stackFull)
        }
        subjectMaskState = .idle
    }
}
