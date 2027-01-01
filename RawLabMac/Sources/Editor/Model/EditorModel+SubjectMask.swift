import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative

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
        canAddDetectedMask && !isSelectingSubject && !objectSelect.state.isOpen && settings.localMaskSettings.layers.count < LocalMaskLimits.maxLayers
    }

    var canAddDetectedMask: Bool {
        !settings.isHDREditing && geometryDraft == nil && pendingGeometryPresentation == nil
            && !exporting && adjustmentSheet == nil && result != nil && !isAgentTakeoverLocked
    }

    /// 正在拖动滑块或裁剪时先不写入，否则会和那次调整合成一步撤销。
    var canWriteDetectedMask: Bool { canAddDetectedMask && !scheduler.interacting }

    enum SubjectMaskTarget: Equatable, Sendable {
        case subject
        case background
    }

    /// 把识别出来的蒙版加成一层，单独占一步撤销。额度不够时返回 false。
    func writeDetectedMask(_ raster: LocalMaskRaster, name: String, inverted: Bool = false) -> Bool {
        _ = saveEditsAsync()
        return settings.localMaskSettings.hasRasterBudget(for: raster)
            && appendMaskLayer(payload: .raster(raster), name: name, inverted: inverted) != nil
    }

    func selectSubject() {
        startSubjectMaskDetection(target: .subject)
    }

    func selectBackground() {
        startSubjectMaskDetection(target: .background)
    }

    private func startSubjectMaskDetection(target: SubjectMaskTarget) {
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
                    self?.finishSubjectMask(request, result: result, detectedWith: snapshot, target: target)
                }
            }
        }
    }

    func cancelSubjectMask() {
        if case .running(let request) = subjectMaskState { request.cancel() }
        subjectMaskState = .idle
    }

    /// 蒙版的镜头记录与现在的镜头设置不符时提醒用户重新选择。
    func updateSubjectMaskAlignment() {
        let mark = lensMark(of: settings)
        if toolState.subjectMaskLensMark != mark {
            toolState.subjectMaskLensMark = mark
            // 上一次选择失败的说明针对旧的镜头设置，不能盖住或冒充下面的提醒。
            if case .failed = subjectMaskState { subjectMaskState = .idle }
        }
        let misaligned = mark.isMisaligned(with: settings.localMaskSettings)
        if toolState.subjectMasksMisaligned != misaligned { toolState.subjectMasksMisaligned = misaligned }
        updateObjectSelectPhoto()
    }

    func lensMark(of settings: Adjustments) -> SubjectMaskLensMark {
        SubjectMaskLensMark(settings.lensSettings, correctionAvailable: canUseLensCorrection)
    }

    private func finishSubjectMask(_ request: SubjectMaskRequest, result: Result<LocalMaskRaster, Error>,
                                   detectedWith snapshot: Adjustments, target: SubjectMaskTarget) {
        // 取消、换照片都会先清掉当前请求，迟到的结果在这里丢弃。
        guard case .running(let current) = subjectMaskState, current === request else { return }
        guard !settings.isHDREditing else { return subjectMaskState = .idle }
        guard lensMark(of: settings) == lensMark(of: snapshot), settings.x3fMode == snapshot.x3fMode else {
            return subjectMaskState = .failed(.outdated)
        }
        let raster: LocalMaskRaster
        switch result {
        case .success(let value): raster = value.marked(lensMark(of: snapshot))
        case .failure(let error): return subjectMaskState = .failed(error as? SubjectMaskFailure ?? .failed)
        }
        guard canWriteDetectedMask else {
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { [weak self] in
                self?.finishSubjectMask(request, result: result, detectedWith: snapshot, target: target)
            }
            return
        }
        let name = target == .background ? L10n.text("背景") : L10n.text("主体")
        subjectMaskState = writeDetectedMask(raster, name: name, inverted: target == .background) ? .idle : .failed(.stackFull)
    }
}

extension RenderEngine {
    func maskSpaceImage(_ url: URL, settings: Adjustments, edge: Int, shouldCancel: @escaping () -> Bool) throws -> CGImage {
        var neutral = settings.subjectMaskInputSettings()
        let render = { [self] (settings: Adjustments) in
            try self.render(url, settings: settings, lut: nil, edge: edge, viewportPreview: true,
                            includeStatistics: false, includeClipping: false, shouldCancel: shouldCancel)
        }
        let rendered: RenderedImage?
        do {
            rendered = try render(neutral)
        } catch RenderError.aiNotReady {
            neutral.aiDenoiseEnabled = false
            rendered = try render(neutral)
        }
        guard let image = rendered?.image else { throw SubjectMaskFailure.failed }
        return image
    }
}
