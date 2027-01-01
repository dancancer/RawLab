import AppKit
import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative

enum MacLocalEditMode: Equatable, Sendable {
    case none
    case localMasks
    case spotHeal
}

extension EditorModel {
    var localEditMode: MacLocalEditMode {
        get { toolState.localEditMode }
        set {
            let wasLocalMasks = toolState.localEditMode == .localMasks
            toolState.localEditMode = newValue
            if wasLocalMasks && newValue != .localMasks {
                exitMaskLayerIsolation()
            }
        }
    }

    var isolatedMaskLayerID: String? {
        toolState.isolatedMaskLayerID
    }

    /// 只有在局部蒙版面板内、非 HDR、非几何草稿、非助手接管且图层存在时，“只看这一层”才生效。
    var activeIsolatedMaskLayerID: String? {
        guard let id = toolState.isolatedMaskLayerID,
              localEditMode == .localMasks,
              !settings.isHDREditing,
              geometryDraft == nil,
              !isAgentTakeoverLocked,
              settings.localMaskSettings.layers.contains(where: { $0.id == id }) else {
            return nil
        }
        return id
    }

    var isolatedMaskLayer: LocalMaskLayer? {
        guard let id = activeIsolatedMaskLayerID else { return nil }
        return settings.localMaskSettings.layers.first { $0.id == id }
    }

    /// 供 renewEditRevision 判断“只看这一层”开启期间，编辑停用图层或移除被看图层是否改变了当前画布画面。
    func isolatedMaskPreviewUnchanged(from old: Adjustments) -> Bool {
        guard let id = toolState.isolatedMaskLayerID,
              localEditMode == .localMasks,
              !settings.isHDREditing,
              geometryDraft == nil,
              !isAgentTakeoverLocked else {
            return true
        }
        guard settings.localMaskSettings.layers.contains(where: { $0.id == id }) else {
            return false
        }
        return settings.isolatingMaskLayer(id: id).rendersSamePixels(as: old.isolatingMaskLayer(id: id))
    }

    func toggleIsolateMaskLayer(id: String) {
        guard !settings.isHDREditing,
              localEditMode == .localMasks,
              geometryDraft == nil,
              !exporting,
              !isAgentTakeoverLocked,
              adjustmentSheet == nil else {
            return
        }
        if toolState.isolatedMaskLayerID == id {
            exitMaskLayerIsolation()
            return
        }
        guard settings.localMaskSettings.layers.contains(where: { $0.id == id }) else { return }
        closeObjectSelect()
        toolState.isolatedMaskLayerID = id
        maskIsolationRevision = UUID()
        exactPreviewCache.useScope(nil)
        clearDetailTiles(evictCache: true)
        if file != nil {
            schedule(forceExact: true, immediate: true)
        }
    }

    func exitMaskLayerIsolation(reschedule: Bool = true) {
        guard toolState.isolatedMaskLayerID != nil else { return }
        toolState.isolatedMaskLayerID = nil
        maskIsolationRevision = UUID()
        exactPreviewCache.useScope(nil)
        clearDetailTiles(evictCache: true)
        if reschedule, file != nil {
            schedule(forceExact: true, immediate: true)
        }
    }

    var selectedMaskLayerID: String? {
        get { toolState.selectedMaskLayerID }
        set { toolState.selectedMaskLayerID = newValue }
    }

    var selectedMaskComponentID: String? {
        get { toolState.selectedMaskComponentID }
        set { toolState.selectedMaskComponentID = newValue }
    }

    var maskOverlayEnabled: Bool {
        get { toolState.maskOverlayEnabled }
        set {
            let changed = toolState.maskOverlayEnabled != newValue
            toolState.maskOverlayEnabled = newValue
            if changed {
                if newValue {
                    refreshMaskOverlayIfNeeded()
                } else {
                    clearMaskOverlayCache()
                }
            }
        }
    }

    var maskBrushRadius: Double {
        get { toolState.maskBrushRadius }
        set { toolState.maskBrushRadius = min(LocalMaskLimits.brushRadiusRange.upperBound, max(LocalMaskLimits.brushRadiusRange.lowerBound, newValue)) }
    }

    var maskBrushFeather: Double {
        get { toolState.maskBrushFeather }
        set { toolState.maskBrushFeather = min(100.0, max(0.0, newValue)) }
    }

    var maskBrushFlow: Double {
        get { toolState.maskBrushFlow }
        set { toolState.maskBrushFlow = min(100.0, max(0.0, newValue)) }
    }

    var maskBrushDensity: Double {
        get { toolState.maskBrushDensity }
        set { toolState.maskBrushDensity = min(100.0, max(0.0, newValue)) }
    }

    var maskBrushAutoMask: Bool {
        get { toolState.maskBrushAutoMask }
        set { toolState.maskBrushAutoMask = newValue }
    }

    var maskBrushErase: Bool {
        get { toolState.maskBrushErase }
        set { toolState.maskBrushErase = newValue }
    }

    var maskRangeEyedropperEnabled: Bool {
        get { toolState.maskRangeEyedropperEnabled }
        set {
            let wasEnabled = toolState.maskRangeEyedropperEnabled
            toolState.maskRangeEyedropperEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .maskRange) }
        }
    }

    var maskRangeEyedropperSampling: Bool {
        get { toolState.maskRangeEyedropperSampling }
        set { toolState.maskRangeEyedropperSampling = newValue }
    }

    var maskRangeEyedropperNotice: String? {
        get { toolState.maskRangeEyedropperNotice }
        set { toolState.maskRangeEyedropperNotice = newValue }
    }

    var selectedSpotHealID: String? {
        get { toolState.selectedSpotHealID }
        set { toolState.selectedSpotHealID = newValue }
    }

    var spotHealToolMode: SpotHealMode {
        get { toolState.spotHealToolMode }
        set { toolState.spotHealToolMode = newValue }
    }

    var spotHealToolSourceMode: SpotHealSourceMode {
        get { toolState.spotHealToolSourceMode }
        set { toolState.spotHealToolSourceMode = newValue }
    }

    var spotHealToolRadius: Double {
        get { toolState.spotHealToolRadius }
        set { toolState.spotHealToolRadius = min(SpotHealLimits.radiusRange.upperBound, max(SpotHealLimits.radiusRange.lowerBound, newValue)) }
    }

    var spotHealToolFeather: Double {
        get { toolState.spotHealToolFeather }
        set { toolState.spotHealToolFeather = min(100.0, max(0.0, newValue)) }
    }

    var spotHealToolOpacity: Double {
        get { toolState.spotHealToolOpacity }
        set { toolState.spotHealToolOpacity = min(100.0, max(0.0, newValue)) }
    }

    var selectedMaskLayerIndex: Int? {
        guard let id = selectedMaskLayerID else { return nil }
        return settings.localMaskSettings.layers.firstIndex { $0.id == id }
    }

    var selectedMaskLayer: LocalMaskLayer? {
        guard let idx = selectedMaskLayerIndex else { return nil }
        return settings.localMaskSettings.layers[idx]
    }

    var selectedMaskComponentIndex: Int? {
        guard let layer = selectedMaskLayer, let cid = selectedMaskComponentID else { return nil }
        return layer.components.firstIndex { $0.id == cid }
    }

    var selectedMaskComponent: LocalMaskComponent? {
        guard let layer = selectedMaskLayer, let cIdx = selectedMaskComponentIndex else { return nil }
        return layer.components[cIdx]
    }

    var selectedSpotHealIndex: Int? {
        guard let id = selectedSpotHealID else { return nil }
        return settings.spotHealSettings.items.firstIndex { $0.id == id }
    }

    var selectedSpotHealItem: SpotHealItem? {
        guard let idx = selectedSpotHealIndex else { return nil }
        return settings.spotHealSettings.items[idx]
    }

    var maskRangeEyedropperActive: Bool {
        guard localEditMode == .localMasks,
              maskRangeEyedropperEnabled,
              !settings.isHDREditing,
              geometryDraft == nil,
              pendingGeometryPresentation == nil,
              !exporting,
              !isAgentTakeoverLocked,
              adjustmentSheet == nil,
              let comp = selectedMaskComponent else { return false }
        return comp.kind == .luminanceRange || comp.kind == .colorRange
    }

    private var localEditCanvasReady: Bool {
        localEditMode != .none && !settings.isHDREditing && geometryDraft == nil &&
            pendingGeometryPresentation == nil && !exporting && adjustmentSheet == nil && result != nil
    }

    /// 接管期间不能再画；已经打开的“选择对象”照旧，所以那时画布层要留着。
    var showsLocalEditCanvas: Bool { localEditCanvasReady && (!isAgentTakeoverLocked || objectSelect.state.isOpen) }

    var canUseLocalMaskCanvasTools: Bool {
        localEditMode == .localMasks && localEditCanvasReady && !isAgentTakeoverLocked
    }

    var canUseSpotHealCanvasTools: Bool {
        localEditMode == .spotHeal && localEditCanvasReady && !isAgentTakeoverLocked
    }

    func selectLocalCategory() {
        guard !settings.isHDREditing else { return }
        if localGroupExpanded || localEditMode != .none {
            let collapseExclusive = inspectorExpansionMode == .exclusive
            selectLocalEditMode(.none, restoreExpansion: true, keepCategoryOpen: false)
            if collapseExclusive {
                adjustmentNavigation.expandedGroup = nil
            }
        } else {
            let target = lastActiveLocalEditMode == .none ? .localMasks : lastActiveLocalEditMode
            selectLocalEditMode(target, restoreExpansion: false, keepCategoryOpen: true)
        }
    }

    func toggleLocalSubTool(_ target: MacLocalEditMode) {
        guard target != .none, !settings.isHDREditing else { return }
        if localEditMode == target {
            selectLocalEditMode(.none, restoreExpansion: false, keepCategoryOpen: true)
        } else {
            selectLocalEditMode(target, restoreExpansion: false, keepCategoryOpen: true)
        }
    }

    func activateLocalMaskTool(kind: LocalMaskComponentKind) {
        guard !settings.isHDREditing else { return }
        if localEditMode == .localMasks && selectedMaskComponent?.kind == kind {
            selectLocalEditMode(.none, restoreExpansion: true, keepCategoryOpen: false)
            return
        }
        let enterAndSelect = { [weak self] in
            guard let self, !self.settings.isHDREditing else { return }
            self.selectLocalEditMode(.localMasks, restoreExpansion: false, keepCategoryOpen: true)
            if self.selectedMaskComponent?.kind == kind { return }
            if let layer = self.selectedMaskLayer,
               let match = layer.components.first(where: { $0.kind == kind }) {
                self.selectedMaskComponentID = match.id
                if kind != .luminanceRange && kind != .colorRange {
                    self.maskRangeEyedropperEnabled = false
                }
                return
            }
            if let matchLayer = self.settings.localMaskSettings.layers.first(where: { layer in
                layer.components.contains { $0.kind == kind }
            }), let matchComp = matchLayer.components.first(where: { $0.kind == kind }) {
                self.selectMaskLayer(id: matchLayer.id)
                self.selectedMaskComponentID = matchComp.id
                return
            }
            _ = self.createMaskLayer(kind: kind)
        }
        if geometryDraft != nil {
            requestLeavingGeometryDraft(enterAndSelect)
        } else {
            enterAndSelect()
        }
    }

    func resetAllLocalAdjustments() {
        guard !settings.isHDREditing,
              !settings.localMaskSettings.isEmpty || !settings.spotHealSettings.isEmpty else { return }
        ParameterValueField.cancelPendingInputs()
        cancelMaskRangeEyedropper()
        if isMaskBrushStrokeActive {
            cancelMaskBrushStroke()
        }
        activeBrushPreview.stroke = nil
        activeBrushPreview = ActiveBrushPreviewState()
        endSpotHealGesture()
        var next = settings
        next.localMasks = nil
        next.spotHeal = nil
        settings = next
        reconcileLocalEditSelections()
        clearMaskOverlayCache()
    }

    func selectLocalEditMode(_ mode: MacLocalEditMode, restoreExpansion: Bool = true, keepCategoryOpen: Bool = false) {
        if settings.isHDREditing && mode != .none {
            localEditMode = .none
            localGroupExpanded = false
            cancelMaskRangeEyedropper()
            clearMaskOverlayCache()
            return
        }
        let apply = { [weak self] in
            guard let self else { return }
            self.cancelHSLTarget(); self.hslTargetEnabled = false
            self.cancelCurveTarget(); self.curveTargetEnabled = false
            self.cancelWBProbe(); self.wbEyedropperEnabled = false
            self.cancelPointColorEyedropper()
            self.cancelMaskRangeEyedropper()
            self.leaveObjectSelect()
            if mode != .none || keepCategoryOpen {
                self.setCaptureSharpeningMaskPreview(false)
            }
            self.endMaskBrushStroke()
            self.endSpotHealGesture()
            if self.hasActiveInteractiveCurveOrGrading {
                self.cancelAdjustmentInteraction()
            }
            ParameterValueField.cancelPendingInputs()
            if mode != .none || keepCategoryOpen {
                self.inspectorExpansion.suspendForModal(navigation: self.adjustmentNavigation)
            }
            if self.quickPresetsVisible { self.closeQuickPresets(restoreExpansion: false) }
            if mode != .none {
                self.lastActiveLocalEditMode = mode
                self.localGroupExpanded = true
            } else {
                self.localGroupExpanded = keepCategoryOpen
            }
            self.localEditMode = mode
            if mode == .none && !keepCategoryOpen && restoreExpansion {
                var nav = self.adjustmentNavigation
                var expansion = self.inspectorExpansion
                if expansion.restoreFromModal(navigation: &nav, isHDREditing: self.settings.isHDREditing) {
                    self.inspectorExpansion = expansion
                    self.adjustmentNavigation = nav
                }
            }
            self.reconcileLocalEditSelections()
            if mode == .localMasks && self.maskOverlayEnabled {
                self.refreshMaskOverlayIfNeeded()
            } else {
                self.clearMaskOverlayCache()
            }
        }
        if geometryDraft != nil && (mode != .none || keepCategoryOpen) {
            requestLeavingGeometryDraft(apply)
        } else {
            apply()
        }
    }

    func resetLocalEditsForNewSource() {
        selectedMaskLayerID = nil
        selectedMaskComponentID = nil
        exitMaskLayerIsolation(reschedule: false)
        selectedSpotHealID = nil
        // 换照片后重新显示蒙版区域，否则在上一张里关掉的显示会让人以为这张没有蒙版。
        toolState.maskOverlayEnabled = true
        maskRangeEyedropperEnabled = false
        maskRangeEyedropperSampling = false
        maskRangeEyedropperNotice = nil
        cancelSubjectMask()
        leaveObjectSelect()
        activeBrushPreview.stroke = nil
        activeBrushPreview = ActiveBrushPreviewState()
        activeMaskBrushEntrySelection = nil
        activeMaskBrushLayerHasAdjustments = false
        activeMaskBrushLastInteractiveRenderTime = 0
        activeMaskBrushOtherPointsCount = 0
        maskOverlayLoading = false
        activeSpotHealStrokeID = nil
        activeSpotHealStrokeRawPoints = []
        if settings.isHDREditing {
            localEditMode = .none
            localGroupExpanded = false
        }
    }

    func reconcileLocalEditSelections() {
        let layers = settings.localMaskSettings.layers
        if let isolatedID = toolState.isolatedMaskLayerID,
           !layers.contains(where: { $0.id == isolatedID }) {
            exitMaskLayerIsolation(reschedule: true)
        }
        if layers.isEmpty {
            selectedMaskLayerID = nil
            selectedMaskComponentID = nil
            maskRangeEyedropperEnabled = false
        } else {
            let layer: LocalMaskLayer
            if let lid = selectedMaskLayerID, let existing = layers.first(where: { $0.id == lid }) {
                layer = existing
            } else {
                layer = layers[0]
                selectedMaskLayerID = layer.id
            }
            if layer.components.isEmpty {
                selectedMaskComponentID = nil
            } else if let cid = selectedMaskComponentID, layer.components.contains(where: { $0.id == cid }) {
            } else {
                selectedMaskComponentID = layer.components[0].id
            }
            if let comp = selectedMaskComponent, comp.kind != .luminanceRange && comp.kind != .colorRange {
                maskRangeEyedropperEnabled = false
            }
        }

        let items = settings.spotHealSettings.items
        if items.isEmpty {
            selectedSpotHealID = nil
        } else if let sid = selectedSpotHealID, items.contains(where: { $0.id == sid }) {
        } else {
            selectedSpotHealID = items.last?.id
        }
    }
}
