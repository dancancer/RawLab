import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import SwiftUI

final class MaskCanvasGestureSession {
    let beforeDraft: EditorToolDraft?
    let beforeLayerID: String?
    let beforeComponentID: String?
    let beforeSpotID: String?
    let handleHit: MaskCanvasHandleHit?
    let eyedropperMode: Bool
    var lastOutputNorm: CGPoint
    var didMutateDraft = false

    var rawBrushPoints: [LocalMaskPoint] = []
    var brushTargetLayerID: String?
    var brushTargetComponentID: String?
    var brushBaseStrokes: [LocalMaskBrushStroke] = []
    var imageMaskStroke: ImageMaskStroke?

    var createdSpotID: String?
    var rawSpotPoints: [SpotHealPoint] = []
    var spotIsStroke = false

    init(
        beforeDraft: EditorToolDraft?,
        beforeLayerID: String?,
        beforeComponentID: String?,
        beforeSpotID: String?,
        handleHit: MaskCanvasHandleHit?,
        eyedropperMode: Bool,
        startOutputNorm: CGPoint
    ) {
        self.beforeDraft = beforeDraft
        self.beforeLayerID = beforeLayerID
        self.beforeComponentID = beforeComponentID
        self.beforeSpotID = beforeSpotID
        self.handleHit = handleHit
        self.eyedropperMode = eyedropperMode
        self.lastOutputNorm = startOutputNorm
    }
}

extension ContentView {
    var maskRenderState: MaskCanvasRenderOverlayState {
        let objectOpen = localMasksSelected && !workingSettings.isHDREditing && coordinator.objectSelect.state.isOpen
        let objectDrag = coordinator.objectSelect.drag.map {
            ObjectSelectCanvas.Drag(start: $0.start, end: $0.end, moved: $0.moved)
        }
        return MaskCanvasRenderOverlayState(
            localMasks: workingSettings.localMaskSettings,
            spotHeal: workingSettings.spotHealSettings,
            geometry: workingSettings.geometrySettings,
            sourceNativeSize: viewModel.sourceNativeSize,
            outputNativeSize: viewModel.nativeImageSize ?? currentPreviewPixelSize,
            selectedMaskLayerID: coordinator.selectedMaskLayerID,
            selectedMaskComponentID: coordinator.selectedMaskComponentID,
            selectedSpotHealID: coordinator.selectedSpotHealID,
            isLocalMasksActive: localMasksSelected && !workingSettings.isHDREditing,
            isSpotHealActive: spotHealSelected && !workingSettings.isHDREditing,
            activeBrushRadius: coordinator.maskBrushRadius,
            activeBrushPoint: coordinator.maskActiveBrushPoint,
            activeSpotPoint: coordinator.maskActiveSpotPoint,
            activeSpotRadius: coordinator.spotHealRadius,
            eyedropperActive: coordinator.maskRangeEyedropperActive,
            isObjectSelectOpen: objectOpen,
            objectPrompt: coordinator.objectSelect.state.prompt,
            objectDrag: objectDrag
        )
    }

    private func makeObjectSelectCanvas(imageRect: CGRect) -> ObjectSelectCanvas {
        ObjectSelectCanvas(
            imageRect: imageRect,
            sourceSize: resolvedMaskSourceSize(),
            geometry: workingSettings.geometrySettings,
            prompt: coordinator.objectSelect.state.prompt,
            getDrag: {
                coordinator.objectSelect.drag.map {
                    ObjectSelectCanvas.Drag(start: $0.start, end: $0.end, moved: $0.moved)
                }
            },
            setDrag: { next in
                coordinator.objectSelect.drag = next.map {
                    ObjectSelectTool.Drag(start: $0.start, end: $0.end, moved: $0.moved)
                }
            },
            onDrawBox: { area in
                coordinator.changeObjectSelect { $0.draw(area) }
            },
            onTapPoint: { clicked, hit in
                let before = coordinator.objectSelect.state.prompt
                coordinator.changeObjectSelect { $0.click(x: clicked.x, y: clicked.y, hit: hit) }
                return coordinator.objectSelect.state.prompt != before
            }
        )
    }

    var maskToolInput: MaskCanvasToolInput? {
        guard (localMasksSelected || spotHealSelected),
              !workingSettings.isHDREditing,
              !editorBusy,
              !isSaving else {
            return nil
        }

        let source = viewModel.sourceRevision
        let draftID = workspaceDraftID
        let isMasks = localMasksSelected
        let isSpots = spotHealSelected
        let objectOpen = isMasks && coordinator.objectSelect.state.isOpen

        func isCurrent() -> Bool {
            viewModel.sourceRevision == source &&
                workspaceDraftID == draftID &&
                localMasksSelected == isMasks &&
                spotHealSelected == isSpots &&
                (coordinator.objectSelect.state.isOpen == objectOpen) &&
                !workingSettings.isHDREditing &&
                !editorBusy
        }

        // 选择物体期间保持 scope 恒定，避免识别结果异步返回时中断正在拖出的框。
        let scope = objectOpen
            ? "\(source)-\(draftID)-objectSelect"
            : "\(source)-\(draftID)-\(isMasks)-\(isSpots)-\(coordinator.selectedMaskLayerID ?? "")-\(coordinator.selectedMaskComponentID ?? "")-\(coordinator.maskRangeEyedropperActive)"

        return MaskCanvasToolInput(
            scope: scope,
            touchSlop: objectOpen ? ObjectSelectCanvas.touchSlop : 5.0,
            allowsHoldCommit: !objectOpen,
            coversCanvas: objectOpen,
            canAcceptPoint: { [self] viewPoint, imageRect in
                guard isCurrent() else { return false }
                if objectOpen {
                    return true
                }
                let state = maskRenderState
                if MaskCanvasGeometry.hitTestHandle(atViewPoint: viewPoint, state: state, imageRect: imageRect) != nil {
                    return true
                }
                if isMasks {
                    if coordinator.maskRangeEyedropperActive {
                        return selectedLocalMaskComponent()?.kind == .luminanceRange || selectedLocalMaskComponent()?.kind == .colorRange
                    }
                    let kind = selectedLocalMaskComponent()?.kind
                    return kind == .brush || kind == .raster
                }
                return isSpots
            },
            begin: { [self] viewPoint, outputNorm, imageRect in
                guard isCurrent() else { return }
                if objectOpen {
                    makeObjectSelectCanvas(imageRect: imageRect).down(at: viewPoint)
                    return
                }
                beginMaskCanvasGesture(viewPoint: viewPoint, outputNorm: outputNorm, imageRect: imageRect)
            },
            change: { [self] viewPoint, outputNorm, imageRect in
                guard isCurrent() else { return }
                if objectOpen {
                    makeObjectSelectCanvas(imageRect: imageRect).drag(to: viewPoint)
                    return
                }
                updateMaskCanvasGesture(outputNorm: outputNorm)
            },
            end: { [self] viewPoint, outputNorm, imageRect in
                guard isCurrent() else { return }
                if objectOpen {
                    makeObjectSelectCanvas(imageRect: imageRect).up(at: viewPoint, movedPastSlop: false)
                    return
                }
                endMaskCanvasGesture(outputNorm: outputNorm)
            },
            endWithMovement: { [self] viewPoint, outputNorm, imageRect, movedPastSlop in
                guard isCurrent() else { return }
                if objectOpen {
                    makeObjectSelectCanvas(imageRect: imageRect).up(at: viewPoint, movedPastSlop: movedPastSlop)
                    return
                }
                endMaskCanvasGesture(outputNorm: outputNorm)
            },
            tracking: objectOpen ? { [self] in coordinator.objectSelect.fingerDown = $0 } : nil,
            cancel: { [self] in
                if coordinator.objectSelect.drag != nil {
                    coordinator.objectSelect.drag = nil
                }
                cancelMaskCanvasGesture()
            }
        )
    }

    func selectedLocalMaskLayer() -> LocalMaskLayer? {
        let layers = workingSettings.localMaskSettings.layers
        if let id = coordinator.selectedMaskLayerID,
           let match = layers.first(where: { $0.id == id }) {
            return match
        }
        return layers.first
    }

    func selectedLocalMaskComponent() -> LocalMaskComponent? {
        guard let layer = selectedLocalMaskLayer() else { return nil }
        if let id = coordinator.selectedMaskComponentID,
           let match = layer.components.first(where: { $0.id == id }) {
            return match
        }
        return layer.components.first
    }

    private func resolvedMaskSourceSize() -> CGSize {
        MaskCanvasGeometry.resolvedSourceSize(
            sourceNativeSize: viewModel.sourceNativeSize,
            outputNativeSize: viewModel.nativeImageSize ?? currentPreviewPixelSize,
            geometry: workingSettings.geometrySettings
        )
    }

    private func beginMaskCanvasGesture(viewPoint: CGPoint, outputNorm: CGPoint, imageRect: CGRect) {
        let state = maskRenderState
        let hit = MaskCanvasGeometry.hitTestHandle(atViewPoint: viewPoint, state: state, imageRect: imageRect)
        let eyedropper = localMasksSelected && coordinator.maskRangeEyedropperActive && hit == nil
        let session = MaskCanvasGestureSession(
            beforeDraft: coordinator.workspaceDraft,
            beforeLayerID: coordinator.selectedMaskLayerID,
            beforeComponentID: coordinator.selectedMaskComponentID,
            beforeSpotID: coordinator.selectedSpotHealID,
            handleHit: hit,
            eyedropperMode: eyedropper,
            startOutputNorm: outputNorm
        )
        coordinator.toolState.maskCanvasSession = session

        if let hit {
            if case .spotTarget(let itemID) = hit {
                coordinator.selectedSpotHealID = itemID
            } else if case .spotSource(let itemID) = hit {
                coordinator.selectedSpotHealID = itemID
            }
            updateHandleDrag(hit: hit, outputNorm: outputNorm, session: session)
            return
        }

        if eyedropper {
            coordinator.maskRangeSampleNotice = nil
            return
        }

        if localMasksSelected,
           let layer = selectedLocalMaskLayer(),
           let comp = selectedLocalMaskComponent(),
           case .brush(let brush) = comp.payload {
            guard let clamped = maskBrushPoint(outputNorm) else { return }
            guard brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush else {
                coordinator.showToolNotice(L10n.text("当前画笔笔触已达上限。"))
                return
            }
            let remainingBudget = max(0, LocalMaskLimits.maxTotalBrushPoints - layer.brushPointCount)
            guard remainingBudget >= 1 else {
                coordinator.showToolNotice(L10n.text("当前蒙版画笔点数已达上限。"))
                return
            }
            session.brushTargetLayerID = layer.id
            session.brushTargetComponentID = comp.id
            session.brushBaseStrokes = brush.strokes
            session.rawBrushPoints = [clamped]
            coordinator.maskActiveBrushPoint = CGPoint(x: clamped.x, y: clamped.y)
            applyBrushStrokeUpdate(session: session, remainingBudget: remainingBudget)
            return
        }

        if localMasksSelected, let layer = selectedLocalMaskLayer(), selectedLocalMaskComponent()?.kind == .raster {
            guard let point = maskBrushPoint(outputNorm) else { return }
            guard let stroke = coordinator.beginImageMaskStroke(layerID: layer.id, at: point) else {
                coordinator.showToolNotice(L10n.text("手动笔画已达上限。请先删除不需要的画笔组件。"))
                return
            }
            session.imageMaskStroke = stroke
            applyImageMaskStroke(session: session, cursor: point)
            return
        }

        if spotHealSelected {
            let existing = workingSettings.spotHealSettings.items
            guard existing.count < SpotHealLimits.maxItems else {
                coordinator.showToolNotice(L10n.text("污点修复数量已达上限。"))
                return
            }
            let srcSize = resolvedMaskSourceSize()
            guard let srcPt = GeometryCoordinateMapper.outputNormToSourceNorm(
                outputNorm,
                sourceSize: srcSize,
                geometry: workingSettings.geometrySettings
            ) else { return }
            let target = SpotHealPoint(x: Double(srcPt.x), y: Double(srcPt.y)).clamped()
            let sourceOffsetX = target.x + 0.08 <= 1.0 ? target.x + 0.08 : max(0.0, target.x - 0.08)
            let manualSource = SpotHealPoint(x: sourceOffsetX, y: target.y).clamped()
            let newID = "spot-\(UUID().uuidString.prefix(12))"
            let item = SpotHealItem(
                id: newID,
                mode: coordinator.spotHealMode,
                shape: .circle,
                sourceMode: coordinator.spotHealSourceMode,
                enabled: true,
                radius: coordinator.spotHealRadius,
                feather: coordinator.spotHealFeather,
                opacity: coordinator.spotHealOpacity,
                target: target,
                source: coordinator.spotHealSourceMode == .manual ? manualSource : .init(x: 0.5, y: 0.5),
                points: []
            ).canonicalClamped()
            session.createdSpotID = newID
            session.rawSpotPoints = [target]
            coordinator.selectedSpotHealID = newID
            coordinator.maskActiveSpotPoint = CGPoint(x: target.x, y: target.y)
            beginDraftMutationIfNeeded(session)
            var next = workingSettings
            var spots = next.spotHealSettings
            spots.items.append(item)
            next.spotHealSettings = spots.canonicalClamped()
            workingSettings = next
        }
    }

    private func updateMaskCanvasGesture(outputNorm: CGPoint) {
        guard let session = coordinator.toolState.maskCanvasSession as? MaskCanvasGestureSession else { return }
        session.lastOutputNorm = outputNorm

        if let hit = session.handleHit {
            updateHandleDrag(hit: hit, outputNorm: outputNorm, session: session)
            return
        }

        if session.eyedropperMode {
            return
        }

        if session.imageMaskStroke != nil {
            guard let point = maskBrushPoint(outputNorm) else { return }
            session.imageMaskStroke?.extend(to: point)
            applyImageMaskStroke(session: session, cursor: point)
            return
        }

        if let layerID = session.brushTargetLayerID,
           let compID = session.brushTargetComponentID {
            guard let pt = maskBrushPoint(outputNorm) else { return }
            session.rawBrushPoints.append(pt)
            coordinator.maskActiveBrushPoint = CGPoint(x: pt.x, y: pt.y)
            let otherLayerPoints = workingSettings.localMaskSettings.layers
                .first(where: { $0.id == layerID })?
                .components
                .filter { $0.id != compID }
                .reduce(0) { $0 + $1.brushPointCount } ?? 0
            let basePoints = session.brushBaseStrokes.reduce(0) { $0 + $1.points.count }
            let remainingBudget = max(1, LocalMaskLimits.maxTotalBrushPoints - otherLayerPoints - basePoints)
            applyBrushStrokeUpdate(session: session, remainingBudget: remainingBudget)
            return
        }

        if let spotID = session.createdSpotID {
            let srcSize = resolvedMaskSourceSize()
            guard let srcPt = GeometryCoordinateMapper.outputNormToSourceNorm(
                outputNorm,
                sourceSize: srcSize,
                geometry: workingSettings.geometrySettings
            ) else { return }
            let pt = SpotHealPoint(x: Double(srcPt.x), y: Double(srcPt.y)).clamped()
            coordinator.maskActiveSpotPoint = CGPoint(x: pt.x, y: pt.y)
            session.rawSpotPoints.append(pt)
            if !session.spotIsStroke, let first = session.rawSpotPoints.first {
                if hypot(pt.x - first.x, pt.y - first.y) >= 0.004 {
                    session.spotIsStroke = true
                }
            }
            var next = workingSettings
            var spots = next.spotHealSettings
            if let idx = spots.items.firstIndex(where: { $0.id == spotID }) {
                var item = spots.items[idx]
                if session.spotIsStroke {
                    let decimated = MaskCanvasGeometry.decimateSpotPoints(session.rawSpotPoints, maxCount: SpotHealLimits.maxPointsPerStroke)
                    if decimated.count >= 2 {
                        item.shape = .stroke
                        item.points = decimated
                        item.target = decimated[0]
                    }
                } else {
                    item.shape = .circle
                    item.points = []
                    item.target = pt
                }
                spots.items[idx] = item.canonicalClamped()
                next.spotHealSettings = spots.canonicalClamped()
                workingSettings = next
            }
        }
    }

    private func endMaskCanvasGesture(outputNorm: CGPoint) {
        guard let session = coordinator.toolState.maskCanvasSession as? MaskCanvasGestureSession else {
            coordinator.maskActiveBrushPoint = nil
            coordinator.maskActiveSpotPoint = nil
            return
        }
        session.lastOutputNorm = outputNorm
        coordinator.maskActiveBrushPoint = nil
        coordinator.maskActiveSpotPoint = nil
        coordinator.toolState.maskCanvasSession = nil

        if session.eyedropperMode {
            sampleRangeMaskAtOutputPoint(outputNorm)
            return
        }

        if session.didMutateDraft {
            setSliderEditing(false)
            refreshMaskOverlayIfNeeded(interactive: false)
        }
    }

    private func cancelMaskCanvasGesture() {
        let session = coordinator.toolState.maskCanvasSession as? MaskCanvasGestureSession
        coordinator.toolState.maskCanvasSession = nil
        coordinator.maskActiveBrushPoint = nil
        coordinator.maskActiveSpotPoint = nil

        guard let session else { return }
        if session.didMutateDraft {
            coordinator.discardCanvasInteraction(restoring: session.beforeDraft)
            coordinator.selectedMaskLayerID = session.beforeLayerID
            coordinator.selectedMaskComponentID = session.beforeComponentID
            coordinator.selectedSpotHealID = session.beforeSpotID
            coordinator.cancelRulerFocus()
            coordinator.syncLocalWorkspaceSelectionFromSettings()
            coordinator.previewEditorDraft()
            refreshMaskOverlayIfNeeded(interactive: false)
        }
    }

    private func beginDraftMutationIfNeeded(_ session: MaskCanvasGestureSession) {
        guard !session.didMutateDraft else { return }
        session.didMutateDraft = true
        setSliderEditing(true)
    }

    private func updateHandleDrag(hit: MaskCanvasHandleHit, outputNorm: CGPoint, session: MaskCanvasGestureSession) {
        let srcSize = resolvedMaskSourceSize()
        let geometry = workingSettings.geometrySettings
        guard let srcCG = GeometryCoordinateMapper.outputNormToSourceNorm(
            outputNorm,
            sourceSize: srcSize,
            geometry: geometry
        ) else { return }
        let srcPoint = LocalMaskPoint(x: Double(srcCG.x), y: Double(srcCG.y))

        switch hit {
        case .linearStart(let compID), .linearEnd(let compID):
            guard let layerID = coordinator.selectedMaskLayerID else { return }
            beginDraftMutationIfNeeded(session)
            mutateLocalMaskComponent(layerID: layerID, componentID: compID) { comp in
                guard case .linear(var linear) = comp.payload else { return }
                let clamped = srcPoint.clamped(to: LocalMaskLimits.coordRange)
                if case .linearStart = hit {
                    linear.start = clamped
                } else {
                    linear.end = clamped
                }
                comp.payload = .linear(linear.canonicalClamped())
            }

        case .radialCenter(let compID), .radialRadiusX(let compID), .radialRadiusY(let compID), .radialRotation(let compID):
            guard let layerID = coordinator.selectedMaskLayerID else { return }
            beginDraftMutationIfNeeded(session)
            mutateLocalMaskComponent(layerID: layerID, componentID: compID) { comp in
                guard case .radial(var radial) = comp.payload else { return }
                let dx = srcPoint.x - radial.center.x
                let dy = srcPoint.y - radial.center.y
                let rad = radial.rotationDeg * (.pi / 180.0)
                let cosA = cos(rad)
                let sinA = sin(rad)
                switch hit {
                case .radialCenter:
                    radial.center = srcPoint.clamped(to: LocalMaskLimits.coordRange)
                case .radialRadiusX:
                    let proj = abs(dx * cosA + dy * sinA)
                    radial.radiusX = max(LocalMaskLimits.radialRadiusRange.lowerBound, min(LocalMaskLimits.radialRadiusRange.upperBound, proj))
                case .radialRadiusY:
                    let proj = abs(-dx * sinA + dy * cosA)
                    radial.radiusY = max(LocalMaskLimits.radialRadiusRange.lowerBound, min(LocalMaskLimits.radialRadiusRange.upperBound, proj))
                case .radialRotation:
                    if hypot(dx, dy) > 1e-4 {
                        radial.rotationDeg = atan2(dy, dx) * (180.0 / .pi)
                    }
                default:
                    break
                }
                comp.payload = .radial(radial.canonicalClamped())
            }

        case .spotTarget(let itemID), .spotSource(let itemID):
            beginDraftMutationIfNeeded(session)
            var next = workingSettings
            var spots = next.spotHealSettings
            if let idx = spots.items.firstIndex(where: { $0.id == itemID }) {
                var item = spots.items[idx]
                let clamped = SpotHealPoint(x: srcPoint.x, y: srcPoint.y).clamped()
                if case .spotTarget = hit {
                    let dx = clamped.x - item.target.x
                    let dy = clamped.y - item.target.y
                    item.target = clamped
                    if item.shape == .stroke {
                        item.points = item.points.map { SpotHealPoint(x: $0.x + dx, y: $0.y + dy).clamped() }
                    }
                } else {
                    item.sourceMode = .manual
                    item.source = clamped
                }
                spots.items[idx] = item.canonicalClamped()
                next.spotHealSettings = spots.canonicalClamped()
                workingSettings = next
            }
        }
    }

    private func maskBrushPoint(_ outputNorm: CGPoint) -> LocalMaskPoint? {
        GeometryCoordinateMapper.outputNormToSourceNorm(
            outputNorm,
            sourceSize: resolvedMaskSourceSize(),
            geometry: workingSettings.geometrySettings
        ).map { LocalMaskPoint(x: Double($0.x), y: Double($0.y)).clamped(to: LocalMaskLimits.brushCoordRange) }
    }

    private func applyImageMaskStroke(session: MaskCanvasGestureSession, cursor: LocalMaskPoint) {
        guard let stroke = session.imageMaskStroke else { return }
        coordinator.maskActiveBrushPoint = CGPoint(x: cursor.x, y: cursor.y)
        beginDraftMutationIfNeeded(session)
        coordinator.applyImageMaskStroke(stroke)
        refreshMaskOverlayIfNeeded(interactive: true)
    }

    private func applyBrushStrokeUpdate(session: MaskCanvasGestureSession, remainingBudget: Int) {
        guard let layerID = session.brushTargetLayerID,
              let compID = session.brushTargetComponentID else { return }
        let maxPts = min(LocalMaskLimits.maxPointsPerStroke, max(1, remainingBudget))
        let decimated = MaskCanvasGeometry.decimatePoints(session.rawBrushPoints, maxCount: maxPts)
        guard !decimated.isEmpty else { return }
        let newStroke = LocalMaskBrushStroke(
            radius: coordinator.maskBrushRadius,
            feather: coordinator.maskBrushFeather,
            flow: coordinator.maskBrushFlow,
            density: coordinator.maskBrushDensity,
            autoMask: coordinator.maskBrushAutoMask,
            erase: coordinator.maskBrushErase,
            points: decimated
        ).canonicalClamped()

        beginDraftMutationIfNeeded(session)
        mutateLocalMaskComponent(layerID: layerID, componentID: compID) { comp in
            var brush = LocalMaskBrush(strokes: session.brushBaseStrokes)
            brush.strokes.append(newStroke)
            comp.payload = .brush(brush.canonicalClamped())
        }
        refreshMaskOverlayIfNeeded(interactive: true)
    }

    func sampleRangeMaskAtOutputPoint(_ outputNorm: CGPoint) {
        guard localMasksSelected,
              !workingSettings.isHDREditing,
              let layerID = selectedLocalMaskLayer()?.id,
              let comp = selectedLocalMaskComponent(),
              (comp.kind == .luminanceRange || comp.kind == .colorRange) else {
            return
        }
        let sourceRev = viewModel.sourceRevision
        let draftID = workspaceDraftID
        let compID = comp.id
        let compKind = comp.kind
        let clampedOut = CGPoint(x: min(1, max(0, outputNorm.x)), y: min(1, max(0, outputNorm.y)))
        let snapshotSettings = workingSettings
        coordinator.maskRangeSampleNotice = L10n.text("正在取样…")

        viewModel.sampleLocalMaskStage4Range(outputPoint: clampedOut, settings: snapshotSettings) { sample in
            guard viewModel.sourceRevision == sourceRev,
                  workspaceDraftID == draftID,
                  localMasksSelected,
                  !workingSettings.isHDREditing else {
                return
            }
            guard let sample else {
                coordinator.maskRangeSampleNotice = L10n.text("取样失败，请重试。")
                return
            }
            setSliderEditing(true)
            mutateLocalMaskComponent(layerID: layerID, componentID: compID) { targetComp in
                switch compKind {
                case .luminanceRange:
                    let existing = targetComp.luminanceRange
                    let half = max(0.05, min(0.45, (existing.high - existing.low) * 0.5))
                    targetComp.payload = .luminanceRange(
                        sample.luminanceRangeMask(
                            halfWidth: half > 0.49 ? 0.15 : half,
                            lowFeather: existing.lowFeather,
                            highFeather: existing.highFeather
                        )
                    )
                case .colorRange:
                    let existing = targetComp.colorRange
                    targetComp.payload = .colorRange(
                        sample.colorRangeMask(
                            range: existing.range,
                            hueRange: existing.hueRange,
                            satRange: existing.satRange,
                            lumRange: existing.lumRange
                        )
                    )
                default:
                    break
                }
            }
            setSliderEditing(false)
            coordinator.maskRangeEyedropperActive = false
            coordinator.maskRangeSampleNotice = nil
            refreshMaskOverlayIfNeeded(interactive: false)
        }
    }

    func mutateLocalMaskLayer(layerID: String, _ transform: (inout LocalMaskLayer) -> Void) {
        var next = workingSettings
        var stack = next.localMaskSettings
        guard let idx = stack.layers.firstIndex(where: { $0.id == layerID }) else { return }
        var layer = stack.layers[idx]
        transform(&layer)
        stack.layers[idx] = layer.canonicalClamped()
        next.localMaskSettings = stack.canonicalClamped()
        workingSettings = next
    }

    func mutateLocalMaskComponent(layerID: String, componentID: String, _ transform: (inout LocalMaskComponent) -> Void) {
        mutateLocalMaskLayer(layerID: layerID) { layer in
            guard let idx = layer.components.firstIndex(where: { $0.id == componentID }) else { return }
            var comp = layer.components[idx]
            transform(&comp)
            layer.components[idx] = comp.canonicalClamped()
        }
    }

    func makeDefaultComponent(kind: LocalMaskComponentKind, op: LocalMaskBooleanOp = .add) -> LocalMaskComponent? {
        let compID = "comp-\(UUID().uuidString.prefix(12))"
        let payload: LocalMaskComponentPayload
        switch kind {
        case .linearGradient:
            payload = .linear(.init(start: .init(x: 0.5, y: 0.25), end: .init(x: 0.5, y: 0.75), feather: 100.0))
        case .radialGradient:
            payload = .radial(.init(center: .init(x: 0.5, y: 0.5), radiusX: 0.28, radiusY: 0.28, rotationDeg: 0.0, feather: 50.0, midpoint: 50.0))
        case .brush:
            payload = .brush(.init(strokes: []))
        case .luminanceRange:
            payload = .luminanceRange(.init(low: 0.25, high: 0.75, lowFeather: 0.1, highFeather: 0.1))
        case .colorRange:
            payload = .colorRange(.init(srcHue: 0.0, srcSaturation: 0.5, srcLuminance: 0.5, range: 50.0, hueRange: 50.0, satRange: 50.0, lumRange: 50.0))
        case .lowSatProtect:
            payload = .lowSatProtect(.init(threshold: 0.35, feather: 0.25, strength: 100.0))
        case .raster:
            return nil
        }
        return LocalMaskComponent(id: compID, op: op, enabled: true, inverted: false, opacity: 100.0, payload: payload)
    }

    func addLocalMaskLayer(kind: LocalMaskComponentKind) {
        guard !workingSettings.isHDREditing,
              workingSettings.localMaskSettings.layers.count < LocalMaskLimits.maxLayers,
              let comp = makeDefaultComponent(kind: kind, op: .add) else {
            return
        }
        let nextIndex = workingSettings.localMaskSettings.layers.count + 1
        let layerID = "mask-\(UUID().uuidString.prefix(12))"
        let defaultName = L10n.format("蒙版 %d", nextIndex)
        let layer = LocalMaskLayer(
            id: layerID,
            name: defaultName,
            enabled: true,
            inverted: false,
            amount: 100.0,
            components: [comp],
            adjustments: .init()
        ).canonicalClamped()

        setSliderEditing(true)
        var next = workingSettings
        var stack = next.localMaskSettings
        stack.layers.append(layer)
        next.localMaskSettings = stack.canonicalClamped()
        workingSettings = next
        setSliderEditing(false)

        coordinator.selectedMaskLayerID = layer.id
        coordinator.selectedMaskComponentID = comp.id
        coordinator.maskRangeEyedropperActive = (kind == .luminanceRange || kind == .colorRange)
        coordinator.maskRangeSampleNotice = nil
        refreshMaskOverlayIfNeeded(interactive: false)
    }

    func addComponentToSelectedLayer(kind: LocalMaskComponentKind, op: LocalMaskBooleanOp) {
        guard let layer = selectedLocalMaskLayer(),
              layer.components.count < LocalMaskLimits.maxComponentsPerLayer,
              let comp = makeDefaultComponent(kind: kind, op: op)?.canonicalClamped() else {
            return
        }
        setSliderEditing(true)
        mutateLocalMaskLayer(layerID: layer.id) { mutableLayer in
            mutableLayer.components.append(comp)
        }
        setSliderEditing(false)
        coordinator.selectedMaskComponentID = comp.id
        coordinator.maskRangeEyedropperActive = (kind == .luminanceRange || kind == .colorRange)
        coordinator.maskRangeSampleNotice = nil
        refreshMaskOverlayIfNeeded(interactive: false)
    }

    func refreshMaskOverlayIfNeeded(interactive: Bool = false) {
        if coordinator.objectSelect.state.isOpen {
            coordinator.refreshObjectOverlay()
            return
        }
        let shouldShow = coordinator.maskOverlayVisible && localMasksSelected && !workingSettings.isHDREditing
        viewModel.updateLocalMaskOverlay(
            visible: shouldShow,
            settings: workingSettings,
            layerID: coordinator.maskOverlayLayerID,
            interactive: interactive
        )
    }
}

extension LocalMaskComponentKind {
    var title: String {
        switch self {
        case .linearGradient: return L10n.text("线性渐变")
        case .radialGradient: return L10n.text("径向渐变")
        case .brush: return L10n.text("画笔")
        case .luminanceRange: return L10n.text("亮度范围")
        case .colorRange: return L10n.text("颜色范围")
        case .lowSatProtect: return L10n.text("低饱和保护")
        case .raster: return L10n.text("图像蒙版")
        }
    }

    var symbolName: String {
        switch self {
        case .linearGradient: return "rectangle.tophalf.inset.filled"
        case .radialGradient: return "circle.dashed.inset.filled"
        case .brush: return "paintbrush.pointed"
        case .luminanceRange: return "sun.min"
        case .colorRange: return "eyedropper"
        case .lowSatProtect: return "shield.lefthalf.filled"
        case .raster: return "photo"
        }
    }
}
