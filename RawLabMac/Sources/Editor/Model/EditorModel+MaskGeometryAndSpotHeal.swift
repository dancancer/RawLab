import AppKit
import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative

extension EditorModel {

    static func decimateSpotHealPoints(_ points: [SpotHealPoint], maxCount: Int = SpotHealLimits.maxPointsPerStroke) -> [SpotHealPoint] {
        guard maxCount >= 2, points.count > maxCount else { return points }
        var result: [SpotHealPoint] = []
        result.reserveCapacity(maxCount)
        let last = points.count - 1
        for i in 0..<maxCount {
            let idx = (i == maxCount - 1) ? last : Int((Double(i) * Double(last) / Double(maxCount - 1)).rounded())
            result.append(points[min(last, max(0, idx))])
        }
        return result
    }

    var isMaskBrushStrokeActive: Bool {
        if let live = activeBrushPreview.stroke, live.awaitingOverlayEpoch == nil {
            return true
        }
        return false
    }

    static func brushStrokePreviewBehavior(
        erase: Bool,
        op: LocalMaskBooleanOp,
        componentInverted: Bool,
        layerInverted: Bool,
        isFirstEnabledComponent: Bool
    ) -> (isNoOp: Bool, erases: Bool) {
        if isFirstEnabledComponent && op == .subtract {
            return (isNoOp: true, erases: true)
        }
        let increasesRaw = !erase
        let increasesComponentWeight = componentInverted ? !increasesRaw : increasesRaw
        let increasesLayerAlpha = (op == .subtract) ? !increasesComponentWeight : increasesComponentWeight
        let increasesFinalMask = layerInverted ? !increasesLayerAlpha : increasesLayerAlpha
        return (isNoOp: false, erases: !increasesFinalMask)
    }

    private func canPrepareActiveBrushTarget() -> Bool {
        let stack = settings.localMaskSettings
        guard stack.totalBrushPoints < LocalMaskLimits.maxTotalBrushPoints else { return false }
        if let lIdx = selectedMaskLayerIndex {
            let layer = stack.layers[lIdx]
            if selectedMaskComponent?.kind == .raster { return !imageMaskBrushIsFull }
            if let cIdx = selectedMaskComponentIndex, case .brush(let brush) = layer.components[cIdx].payload {
                return brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush
            }
            if let brushComp = layer.components.first(where: { $0.kind == .brush }) {
                return brushComp.brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush
            }
            return layer.components.count < LocalMaskLimits.maxComponentsPerLayer
        }
        return stack.layers.count < LocalMaskLimits.maxLayers
    }

    private func ensureActiveBrushTarget() -> (layerIndex: Int, componentIndex: Int)? {
        if let lIdx = selectedMaskLayerIndex {
            let layer = settings.localMaskSettings.layers[lIdx]
            if let cIdx = selectedMaskComponentIndex, case .brush = layer.components[cIdx].payload {
                return (lIdx, cIdx)
            }
            if let brushIdx = layer.components.firstIndex(where: { $0.kind == .brush }) {
                selectedMaskComponentID = layer.components[brushIdx].id
                return (lIdx, brushIdx)
            }
            if addMaskComponent(kind: .brush, op: .add, toLayerID: layer.id) != nil,
               let nlIdx = selectedMaskLayerIndex, let ncIdx = selectedMaskComponentIndex {
                return (nlIdx, ncIdx)
            }
            return nil
        }
        if createMaskLayer(kind: .brush) != nil,
           let lIdx = selectedMaskLayerIndex, let cIdx = selectedMaskComponentIndex {
            return (lIdx, cIdx)
        }
        return nil
    }

    private func prepareMaskBrushTarget() -> MaskBrushTarget? {
        if let layerIndex = selectedMaskLayerIndex, selectedMaskComponent?.kind == .raster {
            var stack = settings.localMaskSettings
            guard let target = stack.imageMaskBrushTarget(layerIndex: layerIndex, erase: maskBrushErase) else { return nil }
            settings.localMaskSettings = stack
            return target
        }
        guard let target = ensureActiveBrushTarget() else { return nil }
        let layer = settings.localMaskSettings.layers[target.layerIndex]
        return MaskBrushTarget(layerID: layer.id, componentID: layer.components[target.componentIndex].id, erase: maskBrushErase)
    }

    @discardableResult
    func beginMaskBrushStroke(at sourcePoint: LocalMaskPoint) -> Bool {
        guard canUseLocalMaskCanvasTools, ParameterValueField.commitPendingInputs() else { return false }
        if isMaskBrushStrokeActive {
            endMaskBrushStroke()
        }
        guard canPrepareActiveBrushTarget() else { return false }
        let clampedPoint = sourcePoint.clamped(to: LocalMaskLimits.brushCoordRange)

        let entrySelection = (layerID: selectedMaskLayerID, componentID: selectedMaskComponentID)
        beginAdjustmentInteraction()
        scheduler.setInteracting(true)

        let target = prepareMaskBrushTarget()
        let stack = settings.localMaskSettings
        let stackPoints = stack.totalBrushPoints
        guard let target, let layer = stack.layers.first(where: { $0.id == target.layerID }),
              let component = layer.components.first(where: { $0.id == target.componentID }),
              component.brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush,
              target.hasPointBudget(usedPoints: stackPoints) else {
            cancelAdjustmentInteraction()
            selectedMaskLayerID = entrySelection.layerID
            selectedMaskComponentID = entrySelection.componentID
            reconcileLocalEditSelections()
            return false
        }

        activeMaskBrushEntrySelection = entrySelection
        activeMaskBrushOtherPointsCount = stackPoints
        let isolatedID = activeIsolatedMaskLayerID
        let visibleInPreview = isolatedID == nil || isolatedID == layer.id
        let effectiveEnabled = layer.enabled || isolatedID == layer.id
        activeMaskBrushLayerHasAdjustments = visibleInPreview && effectiveEnabled && layer.amount > 0 && layer.adjustments.isActive
        activeMaskBrushLastInteractiveRenderTime = 0
        activeBrushPreview.stroke = .init(
            layerID: target.layerID,
            componentID: target.componentID,
            radius: maskBrushRadius,
            feather: maskBrushFeather,
            flow: maskBrushFlow,
            density: maskBrushDensity,
            autoMask: maskBrushAutoMask,
            erase: target.erase,
            points: [clampedPoint],
            awaitingOverlayEpoch: nil,
            restoreComponentID: target.restoreComponentID
        )
        if activeMaskBrushLayerHasAdjustments {
            submitInteractiveBrushPreviewIfNeeded(force: true)
        }
        return true
    }

    func appendMaskBrushPoint(_ sourcePoint: LocalMaskPoint) {
        guard var live = activeBrushPreview.stroke, live.awaitingOverlayEpoch == nil,
              LocalMaskBrushStroke.append(sourcePoint, to: &live.points, radius: live.radius) else { return }
        activeBrushPreview.stroke = live
        if activeMaskBrushLayerHasAdjustments {
            submitInteractiveBrushPreviewIfNeeded(force: false)
        }
    }

    private func submitInteractiveBrushPreviewIfNeeded(force: Bool) {
        guard let file,
              let live = activeBrushPreview.stroke,
              live.awaitingOverlayEpoch == nil else { return }
        let now = CFAbsoluteTimeGetCurrent()
        if !force && (workerActive || now - activeMaskBrushLastInteractiveRenderTime < 0.08) {
            return
        }
        var previewSettings = geometryPreviewSettings
        guard let stack = live.committed(to: previewSettings.localMaskSettings,
                                         usedPoints: activeMaskBrushOtherPointsCount) else { return }
        previewSettings.localMaskSettings = stack
        if let isolatedID = activeIsolatedMaskLayerID {
            previewSettings = previewSettings.isolatingMaskLayer(id: isolatedID)
        }

        activeMaskBrushLastInteractiveRenderTime = now
        // 与滑块交互保持同分辨率（renderPreviewLongEdge），避免发布端因边长不等丢弃交互预览帧。
        let interactiveEdge = renderPreviewLongEdge
        let work = renderWork(file: file, preview: previewSettings, edge: interactiveEdge, pass: .interactive)
        _ = submitScheduledRender(work, fileID: file.standardizedFileURL.path, pass: .interactive)
        if !workerActive {
            launchNextRender()
        }
    }

    func endMaskBrushStroke() {
        guard let live = activeBrushPreview.stroke, live.awaitingOverlayEpoch == nil else { return }
        let hadInteractive = scheduler.interacting
        let layerHadAdjustments = activeMaskBrushLayerHasAdjustments
        if hadInteractive {
            scheduler.setInteracting(false)
        }

        let committed = live.committed(to: settings.localMaskSettings,
                                       usedPoints: settings.localMaskSettings.totalBrushPoints)

        activeMaskBrushEntrySelection = nil
        activeMaskBrushLayerHasAdjustments = false
        activeMaskBrushLastInteractiveRenderTime = 0
        activeMaskBrushOtherPointsCount = 0

        if let stack = committed {
            if maskOverlayEnabled && localEditMode == .localMasks {
                var waiting = live
                waiting.awaitingOverlayEpoch = maskOverlayRequestEpoch &+ 1
                activeBrushPreview.stroke = waiting
            } else {
                activeBrushPreview.stroke = nil
            }
            let settingsChanged = settings.localMaskSettings != stack
            settings.localMaskSettings = stack
            finishAdjustmentInteraction()
            if hadInteractive && (layerHadAdjustments || !settingsChanged) {
                // 抬笔后立即提交精确成片，避免 150ms 防抖或蒙版叠加层延误画面更新。
                schedule(forceExact: true, immediate: true)
            }
            if maskOverlayEnabled && localEditMode == .localMasks,
               activeBrushPreview.stroke != nil,
               (maskOverlayLoading || pendingMaskOverlayRefresh) {
                activeBrushPreview.stroke?.awaitingOverlayEpoch = pendingMaskOverlayRefresh
                    ? (maskOverlayRequestEpoch &+ 1)
                    : maskOverlayRequestEpoch
            } else {
                activeBrushPreview.stroke = nil
            }
        } else {
            activeBrushPreview.stroke = nil
            finishAdjustmentInteraction()
            if hadInteractive && layerHadAdjustments {
                schedule(forceExact: true, immediate: true)
            }
        }
    }

    func cancelMaskBrushStroke() {
        guard let live = activeBrushPreview.stroke, live.awaitingOverlayEpoch == nil else { return }
        _ = live
        let entrySelection = activeMaskBrushEntrySelection
        activeBrushPreview.stroke = nil
        activeBrushPreview = ActiveBrushPreviewState()
        activeMaskBrushEntrySelection = nil
        activeMaskBrushLayerHasAdjustments = false
        activeMaskBrushLastInteractiveRenderTime = 0
        activeMaskBrushOtherPointsCount = 0

        if interactionEntry != nil {
            cancelAdjustmentInteraction()
            if let entrySelection {
                selectedMaskLayerID = entrySelection.layerID
                selectedMaskComponentID = entrySelection.componentID
                reconcileLocalEditSelections()
            }
        } else {
            saveWork?.cancel()
            scheduler.setInteracting(false)
            schedule(forceExact: true)
        }
        if maskOverlayEnabled && localEditMode == .localMasks {
            refreshMaskOverlayIfNeeded()
        } else {
            clearMaskOverlayCache()
        }
    }


    static func defaultManualSource(near target: SpotHealPoint, radius: Double) -> SpotHealPoint {
        let offset = max(0.04, radius * 2.5)
        let sx = target.x + offset <= 0.98 ? target.x + offset : max(0.02, target.x - offset)
        let sy = target.y - offset >= 0.02 ? target.y - offset : min(0.98, target.y + offset)
        return SpotHealPoint(x: sx, y: sy).clamped()
    }

    @discardableResult
    func beginSpotHealGesture(at sourcePoint: SpotHealPoint, optionPressed: Bool = false) -> Bool {
        guard canUseSpotHealCanvasTools, ParameterValueField.commitPendingInputs() else { return false }
        let clamped = sourcePoint.clamped()
        if optionPressed {
            spotHealToolSourceMode = .manual
            if let sid = selectedSpotHealID {
                updateSpotHealItem(id: sid) { item in
                    item.sourceMode = .manual
                    item.source = clamped
                }
            }
            return false
        }

        var heal = settings.spotHealSettings
        guard heal.items.count < SpotHealLimits.maxItems else { return false }
        let id = Self.makeLocalID()
        let item = SpotHealItem(
            id: id,
            mode: spotHealToolMode,
            shape: .circle,
            sourceMode: spotHealToolSourceMode,
            enabled: true,
            radius: spotHealToolRadius,
            feather: spotHealToolFeather,
            opacity: spotHealToolOpacity,
            target: clamped,
            source: spotHealToolSourceMode == .manual ? Self.defaultManualSource(near: clamped, radius: spotHealToolRadius) : .init(x: 0.5, y: 0.5),
            points: []
        ).canonicalClamped()
        setInteracting(true)
        heal.items.append(item)
        activeSpotHealStrokeID = id
        activeSpotHealStrokeRawPoints = [clamped]
        selectedSpotHealID = id
        settings.spotHealSettings = heal
        return true
    }

    func appendSpotHealPoint(_ sourcePoint: SpotHealPoint) {
        guard let sid = activeSpotHealStrokeID else { return }
        let clamped = sourcePoint.clamped()
        if let last = activeSpotHealStrokeRawPoints.last {
            if hypot(last.x - clamped.x, last.y - clamped.y) < 0.002 { return }
        }
        activeSpotHealStrokeRawPoints.append(clamped)
        guard activeSpotHealStrokeRawPoints.count >= 2 else { return }
        var heal = settings.spotHealSettings
        guard let idx = heal.items.firstIndex(where: { $0.id == sid }) else { return }
        let existingPoints = heal.totalStrokePoints - (heal.items[idx].shape == .stroke ? heal.items[idx].points.count : 0)
        let budget = min(SpotHealLimits.maxPointsPerStroke, SpotHealLimits.maxTotalPoints - existingPoints)
        guard budget >= 2 else { return }
        let decimated = Self.decimateSpotHealPoints(activeSpotHealStrokeRawPoints, maxCount: budget)
        heal.items[idx].shape = .stroke
        heal.items[idx].points = decimated
        heal.items[idx] = heal.items[idx].canonicalClamped()
        settings.spotHealSettings = heal
    }

    func endSpotHealGesture() {
        guard activeSpotHealStrokeID != nil else { return }
        activeSpotHealStrokeID = nil
        activeSpotHealStrokeRawPoints = []
        if scheduler.interacting {
            setInteracting(false)
        }
    }

    /// 拖着渐变或污点时按 Esc：退回拖动前的样子，画布不再跟着指针走。
    func cancelLocalEditDrag() -> Bool {
        guard localEditMode != .none, interactionEntry != nil else { return false }
        cancelAdjustmentInteraction()
        endSpotHealGesture()
        return true
    }

    func updateSpotHealItem(id: String, mutate: (inout SpotHealItem) -> Void) {
        guard !settings.isHDREditing else { return }
        var heal = settings.spotHealSettings
        guard let idx = heal.items.firstIndex(where: { $0.id == id }) else { return }
        var item = heal.items[idx]
        mutate(&item)
        item = item.canonicalClamped()
        guard item != heal.items[idx] else { return }
        heal.items[idx] = item
        guard heal.isValid else { return }
        settings.spotHealSettings = heal
    }

    func deleteSpotHealItem(id: String) {
        guard !settings.isHDREditing else { return }
        var heal = settings.spotHealSettings
        guard let idx = heal.items.firstIndex(where: { $0.id == id }) else { return }
        heal.items.remove(at: idx)
        settings.spotHealSettings = heal
        reconcileLocalEditSelections()
    }

    func resetAllSpotHeal() {
        guard !settings.isHDREditing, !settings.spotHealSettings.isEmpty else { return }
        ParameterValueField.cancelPendingInputs()
        settings.spotHealSettings = SpotHealSettings()
        reconcileLocalEditSelections()
    }


    func cancelMaskRangeEyedropper() {
        maskRangeEyedropperEnabled = false
        maskRangeEyedropperSampling = false
        maskRangeEyedropperNotice = nil
    }

    func sampleLocalMaskRange(atOutputPoint point: CGPoint) {
        guard maskRangeEyedropperActive,
              ParameterValueField.commitPendingInputs(),
              let file,
              let layerID = selectedMaskLayerID,
              let componentID = selectedMaskComponentID,
              let component = selectedMaskComponent,
              component.kind == .luminanceRange || component.kind == .colorRange else {
            cancelMaskRangeEyedropper()
            return
        }
        guard point.x.isFinite, point.y.isFinite, (0...1).contains(point.x), (0...1).contains(point.y) else {
            maskRangeEyedropperNotice = L10n.text("请在照片区域内点击取样。")
            return
        }
        let snapshot = settings
        let source = sourceRevision
        let edge = renderPreviewLongEdge
        maskRangeEyedropperSampling = true
        maskRangeEyedropperNotice = nil
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            guard let self else { return }
            let outcome: Result<Stage4RangeSample?, Error>
            do {
                let activeEngine = try self.ensureEngine()
                let sample = try activeEngine.sampleStage4Range(file, settings: snapshot, edge: edge, outputPoint: point)
                outcome = .success(sample)
            } catch {
                outcome = .failure(error)
            }
            DispatchQueue.main.async { [weak self] in
                guard let self else { return }
                self.maskRangeEyedropperSampling = false
                guard self.sourceRevision == source,
                      self.selectedMaskLayerID == layerID,
                      self.selectedMaskComponentID == componentID else {
                    self.maskRangeEyedropperNotice = L10n.text("预览已变化，请重新取色。")
                    return
                }
                switch outcome {
                case .success(let sample):
                    guard let sample else {
                        self.maskRangeEyedropperNotice = L10n.text("此像素不可取样。")
                        return
                    }
                    self.updateMaskComponent(layerID: layerID, componentID: componentID) { comp in
                        switch comp.payload {
                        case .luminanceRange(let existing):
                            let halfWidth = max(0.05, (existing.high - existing.low) * 0.5)
                            comp.payload = .luminanceRange(sample.luminanceRangeMask(
                                halfWidth: halfWidth,
                                lowFeather: existing.lowFeather,
                                highFeather: existing.highFeather
                            ))
                        case .colorRange(let existing):
                            comp.payload = .colorRange(sample.colorRangeMask(
                                range: existing.range,
                                hueRange: existing.hueRange,
                                satRange: existing.satRange,
                                lumRange: existing.lumRange
                            ))
                        default:
                            break
                        }
                    }
                    self.maskRangeEyedropperNotice = nil
                    self.maskRangeEyedropperEnabled = false
                case .failure:
                    self.maskRangeEyedropperNotice = L10n.text("取色失败，请重试。")
                }
            }
        }
    }


    func clearMaskOverlayCache() {
        maskOverlayRequestEpoch &+= 1
        maskOverlayRequestedLayerID = nil
        maskOverlayLoading = false
        pendingMaskOverlayRefresh = false
        maskOverlayImage = nil
        if activeBrushPreview.stroke?.awaitingOverlayEpoch != nil {
            activeBrushPreview.stroke = nil
        }
    }

    var maskOverlayLUT: URL? {
        if missingFilm || missingMasterRecipe { return nil }
        return settings.masterRecipe?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) ?? selectedFilm?.url
    }

    /// 照片渲染正在执行或已排程时，将蒙版叠加层延后到成片发布后再入队，确保照片始终先于叠加层呈现。
    func scheduleMaskOverlayAfterPhotoIfNeeded() {
        guard maskOverlayEnabled,
              localEditMode == .localMasks,
              file != nil,
              !settings.isHDREditing,
              geometryDraft == nil,
              !settings.localMaskSettings.isEmpty else {
            clearMaskOverlayCache()
            return
        }
        if workerActive || scheduler.isBusy || immediateRenderScheduled {
            pendingMaskOverlayRefresh = true
        } else {
            pendingMaskOverlayRefresh = false
            refreshMaskOverlayIfNeeded()
        }
    }

    func refreshMaskOverlayIfNeeded() {
        guard maskOverlayEnabled,
              localEditMode == .localMasks,
              let file,
              !settings.isHDREditing,
              geometryDraft == nil,
              !settings.localMaskSettings.isEmpty else {
            clearMaskOverlayCache()
            return
        }
        let layers = settings.localMaskSettings.layers
        let targetLayerID = selectedMaskLayerID
        let targetLayerIndex: Int32
        if let targetLayerID, let idx = layers.firstIndex(where: { $0.id == targetLayerID }) {
            targetLayerIndex = Int32(idx)
        } else {
            targetLayerIndex = -1
        }
        let snapshot = settings
        let lut = maskOverlayLUT
        let edge = min(renderPreviewLongEdge, 960)
        let source = sourceRevision
        maskOverlayRequestEpoch &+= 1
        maskOverlayRequestedLayerID = targetLayerID
        let epoch = maskOverlayRequestEpoch
        maskOverlayLoading = true
        let readerLease = aiModelAccessTracker.beginReader()
        queue.async { [weak self] in
            defer { readerLease.end() }
            guard let self else { return }
            let image: CGImage?
            do {
                let activeEngine = try self.ensureEngine()
                image = try activeEngine.renderMaskOverlay(
                    file,
                    settings: snapshot,
                    lut: lut,
                    edge: edge,
                    layerIndex: targetLayerIndex,
                    layerID: targetLayerID,
                    opacity: 0.55,
                    interactive: true
                )
            } catch {
                image = nil
            }
            DispatchQueue.main.async { [weak self] in
                guard let self,
                      self.sourceRevision == source,
                      self.maskOverlayRequestEpoch == epoch else { return }
                self.maskOverlayLoading = false
                if self.activeBrushPreview.stroke?.awaitingOverlayEpoch != nil {
                    self.activeBrushPreview.stroke = nil
                }
                guard self.maskOverlayEnabled,
                      self.localEditMode == .localMasks,
                      !self.settings.isHDREditing,
                      self.geometryDraft == nil else { return }
                self.maskOverlayImage = image
            }
        }
    }


    func handleLocalEditKeyDown(charactersIgnoringModifiers: String?, modifiers: NSEvent.ModifierFlags) -> Bool {
        guard !settings.isHDREditing,
              geometryDraft == nil,
              adjustmentSheet == nil,
              result != nil,
              let chars = charactersIgnoringModifiers else { return false }
        let mods = modifiers.intersection([.command, .control, .option, .shift])

        if objectSelect.state.isOpen, mods.isEmpty, chars == "\r" || chars == "\u{3}" {
            finishObjectSelect()
            return true
        }
        if chars.lowercased() == "o", mods.isEmpty {
            guard localEditMode == .localMasks || !settings.localMaskSettings.isEmpty else { return false }
            maskOverlayEnabled.toggle()
            return true
        }

        let isDecrease = chars == "[" || chars == "{"
        let isIncrease = chars == "]" || chars == "}"
        guard isDecrease || isIncrease, mods.isSubset(of: [.shift]) else { return false }
        let shiftHeld = mods.contains(.shift) || chars == "{" || chars == "}"
        let sign = isIncrease ? 1.0 : -1.0

        if localEditMode == .localMasks {
            if shiftHeld {
                maskBrushFeather = min(100.0, max(0.0, maskBrushFeather + sign * 5.0))
            } else {
                let factor = isIncrease ? 1.18 : (1.0 / 1.18)
                maskBrushRadius = min(LocalMaskLimits.brushRadiusRange.upperBound,
                                      max(LocalMaskLimits.brushRadiusRange.lowerBound, maskBrushRadius * factor))
            }
            return true
        }
        if localEditMode == .spotHeal {
            if shiftHeld {
                let nextFeather = min(100.0, max(0.0, spotHealToolFeather + sign * 5.0))
                spotHealToolFeather = nextFeather
                if let sid = selectedSpotHealID {
                    updateSpotHealItem(id: sid) { $0.feather = nextFeather }
                }
            } else {
                let factor = isIncrease ? 1.18 : (1.0 / 1.18)
                let nextRadius = min(SpotHealLimits.radiusRange.upperBound,
                                     max(SpotHealLimits.radiusRange.lowerBound, spotHealToolRadius * factor))
                spotHealToolRadius = nextRadius
                if let sid = selectedSpotHealID {
                    updateSpotHealItem(id: sid) { $0.radius = nextRadius }
                }
            }
            return true
        }
        return false
    }
}
