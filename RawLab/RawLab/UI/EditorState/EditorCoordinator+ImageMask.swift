import Foundation
import RawLabKit

/// 图像蒙版需要照片模型提供的部分。
@MainActor
protocol EditorImageMaskSource: AnyObject {
    var sourceIsHDR: Bool { get }
    func detectSubject(settings: RawSettings, request: SubjectMaskRequest) async throws -> LocalMaskRaster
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
        localMaskToolActive && !isSelectingSubject && backend?.hasImage == true
            && workingSettings.localMaskSettings.layers.count < LocalMaskLimits.maxLayers
    }

    func selectSubject() {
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
            await self?.finishSubjectMask(request, result: result, detectedWith: snapshot, source: source)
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
                                   detectedWith snapshot: RawSettings, source: UUID) async {
        // 取消、离开工具、提交草稿都会先清掉当前请求；照片换了但界面还没跟上时，靠照片版本认出来。
        func isCurrent() -> Bool {
            guard case .running(let current) = toolState.subjectMaskState, current === request else { return false }
            return backend?.sourceRevision == source && !settings.isHDREditing
        }
        while isCurrent(), case .success = result, !localMaskToolActive || isAdjustingSlider {
            // 正在涂抹、拖动滑块或弹着对话框时先不写入，否则会和那次调整合成一步撤销。
            try? await Task.sleep(nanoseconds: 100_000_000)
        }
        guard isCurrent() else {
            if case .running(let current) = toolState.subjectMaskState, current === request { toolState.subjectMaskState = .idle }
            return
        }
        var next = workingSettings
        let mark = subjectMaskLensMark(of: snapshot)
        guard subjectMaskLensMark(of: next) == mark, next.x3fMode == snapshot.x3fMode else {
            toolState.subjectMaskState = .failed(.outdated)
            return
        }
        let raster: LocalMaskRaster
        switch result {
        case .success(let value): raster = value.marked(mark)
        case .failure(let error):
            toolState.subjectMaskState = .failed(error as? SubjectMaskFailure ?? .failed)
            return
        }
        guard next.localMaskSettings.layers.count < LocalMaskLimits.maxLayers,
              next.localMaskSettings.hasRasterBudget(for: raster) else {
            toolState.subjectMaskState = .failed(.stackFull)
            return
        }
        let component = LocalMaskComponent(id: "comp-\(UUID().uuidString.prefix(12))", payload: .raster(raster))
        let layer = LocalMaskLayer(id: "mask-\(UUID().uuidString.prefix(12))", name: L10n.text("主体"), components: [component])
        next.localMaskSettings.layers.append(layer)
        toolState.subjectMaskState = .idle
        workingSettings = next
        selectedMaskLayerID = layer.id
        selectedMaskComponentID = component.id
        maskRangeEyedropperActive = false
        maskRangeSampleNotice = nil
    }

    private func subjectMaskLensMark(of settings: RawSettings) -> SubjectMaskLensMark {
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
