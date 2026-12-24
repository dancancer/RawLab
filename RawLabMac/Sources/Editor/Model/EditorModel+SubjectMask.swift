import CoreGraphics
import CryptoKit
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
    /// 生成蒙版时的镜头设置记在它的 source 里，跟着蒙版复制、保存和撤销。没有这个记录的蒙版无从判断，不参与。
    func updateSubjectMaskAlignment() {
        let mark = lensMark(of: settings)
        if toolState.subjectMaskLensMark != mark {
            toolState.subjectMaskLensMark = mark
            // 上一次选择失败的说明针对旧的镜头设置，不能盖住或冒充下面的提醒。
            if case .failed = subjectMaskState { subjectMaskState = .idle }
        }
        let made = settings.localMaskSettings.layers.flatMap(\.components).compactMap { component -> Substring? in
            guard case .raster(let raster) = component.payload, let source = raster.source,
                  let prefix = source.range(of: Self.lensMarkPrefix, options: .backwards) else { return nil }
            // 别的工具也可能写出相似的 source，格式不完全相符的不当作记录。
            let value = source[prefix.upperBound...]
            let isMark = value == "off" || (value.count == 8 && value.allSatisfy { "0123456789abcdef".contains($0) })
            return isMark ? source[prefix.lowerBound...] : nil
        }
        let misaligned = !made.isEmpty && !made.contains { $0 == mark }
        if toolState.subjectMasksMisaligned != misaligned { toolState.subjectMasksMisaligned = misaligned }
    }

    private static let lensMarkPrefix = ";lens="

    /// 镜头设置里影响画面位置的部分。暗角和去紫边不移动画面；没开或用不了畸变校正时，其余几项也不起作用。
    private func lensMark(of settings: Adjustments) -> String {
        let lens = settings.lensSettings
        guard canUseLensCorrection, lens.distortion else { return Self.lensMarkPrefix + "off" }
        // 切回自动匹配后，上次手动选的配置编号还留着但不起作用，所以用核心实际采用的编号。
        let parts = [String(lens.autoCrop), lens.coreProfileID,
                     lens.focalLength.map { "\($0)" } ?? "", lens.cropFactor.map { "\($0)" } ?? ""]
        let digest = SHA256.hash(data: Data(parts.joined(separator: "\n").utf8))
        return Self.lensMarkPrefix + digest.prefix(4).map { String(format: "%02x", $0) }.joined()
    }

    private func finishSubjectMask(_ request: SubjectMaskRequest, result: Result<LocalMaskRaster, Error>, detectedWith snapshot: Adjustments) {
        // 取消、换照片都会先清掉当前请求，迟到的结果在这里丢弃。
        guard case .running(let current) = subjectMaskState, current === request else { return }
        guard !settings.isHDREditing else { return subjectMaskState = .idle }
        guard lensMark(of: settings) == lensMark(of: snapshot), settings.x3fMode == snapshot.x3fMode else {
            return subjectMaskState = .failed(.outdated)
        }
        let raster: LocalMaskRaster
        switch result {
        case .success(let value):
            raster = LocalMaskRaster(width: value.width, height: value.height, data: value.data,
                                     source: (value.source ?? "") + lensMark(of: snapshot)) ?? value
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
