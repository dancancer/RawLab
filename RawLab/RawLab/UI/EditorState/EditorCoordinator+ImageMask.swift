import CoreGraphics
import Foundation
import RawLabKit

/// 图像蒙版需要照片模型提供的部分。
@MainActor
protocol EditorImageMaskSource: AnyObject {
    var sourceIsHDR: Bool { get }
    var objectMaskPackage: ObjectMaskModelPackage? { get }
    func detectSubject(settings: RawSettings, request: SubjectMaskRequest) async throws -> LocalMaskRaster
    func makeObjectMaskCore(package: ObjectMaskModelPackage?) -> ObjectMaskCore?
    func loadObjectMaskPicture(
        settings: RawSettings,
        request: SubjectMaskRequest,
        deliver: @escaping (Result<CGImage, Error>) -> Void
    )
    func updateObjectSelectOverlay(settings: RawSettings?, layerID: String?, fineEdge: Bool)
    func restoreObjectMaskDetailIfNeeded()
}

extension EditorImageMaskSource {
    var objectMaskPackage: ObjectMaskModelPackage? { nil }
    func makeObjectMaskCore(package: ObjectMaskModelPackage?) -> ObjectMaskCore? { nil }
    func loadObjectMaskPicture(
        settings: RawSettings,
        request: SubjectMaskRequest,
        deliver: @escaping (Result<CGImage, Error>) -> Void
    ) {
        deliver(.failure(ObjectMaskFailure.unsupported))
    }
    func updateObjectSelectOverlay(settings: RawSettings?, layerID: String?, fineEdge: Bool) {}
    func restoreObjectMaskDetailIfNeeded() {}
}

extension EditorCoordinator {
    var isSelectingSubject: Bool {
        if case .running = toolState.subjectMaskState { return true }
        return false
    }

    var subjectMaskFailure: SubjectMaskFailure? {
        switch toolState.subjectMaskState {
        case .failed(let failure): return failure
        case .running: return nil
        case .idle:
            let settings = workingSettings
            return subjectMaskLensMark(of: settings).isMisaligned(with: settings.localMaskSettings) ? .outdated : nil
        }
    }

    var canSelectSubject: Bool {
        localMaskToolActive && !isSelectingSubject && !objectSelect.state.isOpen && backend?.hasImage == true
            && workingSettings.localMaskSettings.layers.count < LocalMaskLimits.maxLayers
    }

    var canWriteDetectedMask: Bool {
        localMaskToolActive && !isAdjustingSlider && toolState.maskCanvasSession == nil
            && !objectSelect.fingerDown && objectSelect.drag == nil
    }

    enum SubjectMaskTarget: Equatable, Sendable {
        case subject
        case background
    }

    /// 写入识别出的图像蒙版（C7：先清理临时工具态并选中新图层，最后更新 `workingSettings`，避免闪现旧图层区域）。
    func writeDetectedMask(
        _ raster: LocalMaskRaster,
        mark: SubjectMaskLensMark,
        name: String,
        inverted: Bool = false,
        beforeWrite: () -> Void = {}
    ) -> Bool {
        var next = workingSettings
        let marked = raster.marked(mark)
        guard next.localMaskSettings.layers.count < LocalMaskLimits.maxLayers,
              next.localMaskSettings.hasRasterBudget(for: marked) else {
            return false
        }
        let component = LocalMaskComponent(id: "comp-\(UUID().uuidString.prefix(12))", payload: .raster(marked))
        let layer = LocalMaskLayer(
            id: "mask-\(UUID().uuidString.prefix(12))",
            name: name,
            enabled: true,
            inverted: inverted,
            amount: 100.0,
            components: [component],
            adjustments: LocalMaskAdjustments()
        )
        next.localMaskSettings.layers.append(layer)
        beforeWrite()
        selectedMaskLayerID = layer.id
        selectedMaskComponentID = component.id
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
        workingSettings = next
        return true
    }

    func selectSubject() {
        startSubjectMaskDetection(target: .subject)
    }

    func selectBackground() {
        startSubjectMaskDetection(target: .background)
    }

    private func startSubjectMaskDetection(target: SubjectMaskTarget) {
        guard canSelectSubject, let backend else { return }
        let request = SubjectMaskRequest()
        let snapshot = workingSettings
        let source = backend.sourceRevision
        toolState.subjectMaskState = .running(request)
        Task { [weak self] in
            let result: Result<LocalMaskRaster, Error>
            do {
                result = .success(try await backend.detectSubject(settings: snapshot, request: request))
            } catch {
                result = .failure(error)
            }
            await self?.finishSubjectMask(request, result: result, detectedWith: snapshot, source: source, target: target)
        }
    }

    func cancelSubjectMask() {
        switch toolState.subjectMaskState {
        case .idle: return
        case .running(let request): request.cancel()
        case .failed: break
        }
        toolState.subjectMaskState = .idle
    }

    private func finishSubjectMask(_ request: SubjectMaskRequest, result: Result<LocalMaskRaster, Error>,
                                   detectedWith snapshot: RawSettings, source: UUID,
                                   target: SubjectMaskTarget) async {
        // 取消、离开工具、提交草稿都会先清掉当前请求；照片换了但界面还没跟上时，靠照片版本认出来。
        func isCurrent() -> Bool {
            guard case .running(let current) = toolState.subjectMaskState, current === request else { return false }
            return backend?.sourceRevision == source && !settings.isHDREditing
        }
        while isCurrent(), case .success = result, !canWriteDetectedMask {
            // 正在涂抹、拖动滑块或弹着对话框时先不写入，否则会和那次调整合成一步撤销。
            try? await Task.sleep(nanoseconds: 100_000_000)
        }
        guard isCurrent() else {
            if case .running(let current) = toolState.subjectMaskState, current === request { toolState.subjectMaskState = .idle }
            return
        }
        let next = workingSettings
        let mark = subjectMaskLensMark(of: snapshot)
        guard subjectMaskLensMark(of: next) == mark, next.x3fMode == snapshot.x3fMode else {
            toolState.subjectMaskState = .failed(.outdated)
            return
        }
        let raster: LocalMaskRaster
        switch result {
        case .success(let value): raster = value
        case .failure(let error):
            toolState.subjectMaskState = .failed(error as? SubjectMaskFailure ?? .failed)
            return
        }
        let name = target == .background ? L10n.text("背景") : L10n.text("主体")
        let written = writeDetectedMask(raster, mark: mark, name: name, inverted: target == .background) {
            toolState.subjectMaskState = .idle
        }
        if !written {
            toolState.subjectMaskState = .failed(.stackFull)
        }
    }

    // MARK: - 复制图层与只看这一层

    var canDuplicateMaskLayer: Bool {
        localMaskToolActive && !objectSelect.state.isOpen && backend?.hasImage == true
            && workingSettings.localMaskSettings.layers.count < LocalMaskLimits.maxLayers
    }

    @discardableResult
    func duplicateMaskLayer(id: String, invert: Bool) -> LocalMaskLayer? {
        guard canDuplicateMaskLayer, !isAdjustingSlider, toolState.maskCanvasSession == nil else { return nil }
        let outcome = workingSettings.localMaskSettings.duplicatingLayer(
            id: id,
            invert: invert,
            copySuffix: L10n.text("副本"),
            fallbackName: { L10n.format("蒙版 %d", $0 + 1) }
        )
        switch outcome {
        case .success(let duplicated):
            // 先收尾上一次交互，保证复制图层始终单独占一步撤销。
            workspaceDraft?.finishInteraction()
            if case .failed(.stackFull) = toolState.subjectMaskState { toolState.subjectMaskState = .idle }
            selectedMaskLayerID = duplicated.layer.id
            selectedMaskComponentID = duplicated.layer.components.first?.id
            maskRangeEyedropperActive = false
            maskRangeSampleNotice = nil
            var next = workingSettings
            next.localMaskSettings = duplicated.stack
            workingSettings = next
            return duplicated.layer
        case .failure(.stackBudgetExceeded):
            if !isSelectingSubject { toolState.subjectMaskState = .failed(.stackFull) }
            return nil
        case .failure(.layerNotFound), .failure(.layerLimitReached):
            return nil
        }
    }

    var isolatedMaskLayerID: String? {
        toolState.isolatedMaskLayerID
    }

    /// 只有在局部蒙版工具内、非 HDR、未开选择物体且该图层存在时，“只看这一层”才生效。
    var activeIsolatedMaskLayerID: String? {
        guard let id = toolState.isolatedMaskLayerID,
              localMasksSelected,
              isEditorDraftActive,
              !workingSettings.isHDREditing,
              !objectSelect.state.isOpen,
              workingSettings.localMaskSettings.layers.contains(where: { $0.id == id }) else {
            return nil
        }
        return id
    }

    var isolatedMaskLayer: LocalMaskLayer? {
        guard let id = activeIsolatedMaskLayerID else { return nil }
        return workingSettings.localMaskSettings.layers.first { $0.id == id }
    }

    func toggleIsolateMaskLayer(id: String) {
        guard localMaskToolActive, !objectSelect.state.isOpen, !isAdjustingSlider,
              toolState.maskCanvasSession == nil else { return }
        if toolState.isolatedMaskLayerID == id {
            exitMaskLayerIsolation(reschedule: true)
            return
        }
        guard workingSettings.localMaskSettings.layers.contains(where: { $0.id == id }) else { return }
        toolState.isolatedMaskLayerID = id
        backend?.clearMaskIsolationPreviewCaches()
        previewEditorDraft()
    }

    func exitMaskLayerIsolation(reschedule: Bool = true) {
        guard toolState.isolatedMaskLayerID != nil else { return }
        toolState.isolatedMaskLayerID = nil
        backend?.clearMaskIsolationPreviewCaches()
        if reschedule {
            previewEditorDraft()
        }
    }

    func reconcileIsolatedMaskLayer(reschedule: Bool = true) {
        guard let id = toolState.isolatedMaskLayerID else { return }
        let stillValid = localMasksSelected
            && isEditorDraftActive
            && !workingSettings.isHDREditing
            && !objectSelect.state.isOpen
            && workingSettings.localMaskSettings.layers.contains(where: { $0.id == id })
        if !stillValid {
            exitMaskLayerIsolation(reschedule: reschedule)
        }
    }

    func subjectMaskLensMark(of settings: RawSettings) -> SubjectMaskLensMark {
        let normalX3f = backend?.isX3fSource == true && settings.x3fMode == .normal
        // HDR 图片按 SDR 编辑时没有带上镜头信息，畸变校正不起作用。
        let hdrPicture = backend?.isRasterSource == true && backend?.sourceIsHDR == true
        return SubjectMaskLensMark(settings.lensSettings, correctionAvailable: !normalX3f && !hdrPicture)
    }
}

/// 图像蒙版上正在画的一笔。每次移动都从起笔前的蒙版重新写入整笔，所以画的过程中看到的就是最后保存的。
struct ImageMaskStroke {
    fileprivate let base: LocalMaskStackSettings
    fileprivate let target: MaskBrushTarget
    fileprivate var stroke: LocalMaskBrushStroke

    mutating func extend(to point: LocalMaskPoint) {
        LocalMaskBrushStroke.append(point, to: &stroke.points, radius: stroke.radius)
    }
}

extension EditorCoordinator {
    /// 蒙版区域只画哪个图层，nil 表示全部。默认和 Mac 一样只画选中的图层：
    /// 叠在一起时，在一个图层里擦掉的地方会被别的图层盖住，看上去像没擦。
    var maskOverlayLayerID: String? {
        guard maskOverlaySelectedLayerOnly else { return nil }
        // 撤销后选中的图层可能已经不在了。
        return workingSettings.localMaskSettings.layers.first { $0.id == selectedMaskLayerID }?.id
    }

    /// 已到上限、不能再画时返回 nil。
    func beginImageMaskStroke(layerID: String, at point: LocalMaskPoint) -> ImageMaskStroke? {
        var stack = workingSettings.localMaskSettings
        guard let layerIndex = stack.layers.firstIndex(where: { $0.id == layerID }),
              let target = stack.imageMaskBrushTarget(layerIndex: layerIndex, erase: maskBrushErase),
              target.hasPointBudget(usedPoints: stack.totalBrushPoints) else { return nil }
        let stroke = LocalMaskBrushStroke(radius: maskBrushRadius, feather: maskBrushFeather, flow: maskBrushFlow,
                                          density: maskBrushDensity, autoMask: maskBrushAutoMask,
                                          points: [point.clamped(to: LocalMaskLimits.brushCoordRange)])
        return ImageMaskStroke(base: stack, target: target, stroke: stroke)
    }

    func applyImageMaskStroke(_ stroke: ImageMaskStroke) {
        guard let stack = stroke.base.committing(stroke.stroke, to: stroke.target, usedPoints: stroke.base.totalBrushPoints) else { return }
        var next = workingSettings
        next.localMaskSettings = stack
        workingSettings = next
    }
}
