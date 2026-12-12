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
        set { toolState.localEditMode = newValue }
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
              adjustmentSheet == nil,
              let comp = selectedMaskComponent else { return false }
        return comp.kind == .luminanceRange || comp.kind == .colorRange
    }

    var canUseLocalMaskCanvasTools: Bool {
        localEditMode == .localMasks && !settings.isHDREditing && geometryDraft == nil &&
            pendingGeometryPresentation == nil && !exporting && adjustmentSheet == nil && result != nil
    }

    var canUseSpotHealCanvasTools: Bool {
        localEditMode == .spotHeal && !settings.isHDREditing && geometryDraft == nil &&
            pendingGeometryPresentation == nil && !exporting && adjustmentSheet == nil && result != nil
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
        selectedSpotHealID = nil
        maskRangeEyedropperEnabled = false
        maskRangeEyedropperSampling = false
        maskRangeEyedropperNotice = nil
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
                // Keep existing component selection.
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
            // Keep existing spot selection.
        } else {
            selectedSpotHealID = items.last?.id
        }
    }

    // MARK: - Mask Layer & Component Operations

    static func makeLocalID() -> String {
        UUID().uuidString.lowercased()
    }

    static func clampedMaskName(_ raw: String) -> String {
        let stripped = String(raw.unicodeScalars.filter { $0.value >= 0x20 && $0.value != 0x7F })
            .trimmingCharacters(in: .whitespacesAndNewlines)
        guard stripped.utf8.count > LocalMaskLimits.maxNameBytes else { return stripped }
        var out = ""
        var bytes = 0
        for ch in stripped {
            let len = ch.utf8.count
            if bytes + len > LocalMaskLimits.maxNameBytes { break }
            out.append(ch)
            bytes += len
        }
        return out
    }

    static func defaultComponentPayload(for kind: LocalMaskComponentKind) -> LocalMaskComponentPayload {
        switch kind {
        case .linearGradient:
            return .linear(LocalMaskLinear(start: .init(x: 0.5, y: 0.15), end: .init(x: 0.5, y: 0.85), feather: 100.0))
        case .radialGradient:
            return .radial(LocalMaskRadial(center: .init(x: 0.5, y: 0.5), radiusX: 0.25, radiusY: 0.25, rotationDeg: 0.0, feather: 50.0, midpoint: 50.0))
        case .brush:
            return .brush(LocalMaskBrush(strokes: []))
        case .luminanceRange:
            return .luminanceRange(LocalMaskLuminanceRange(low: 0.25, high: 0.75, lowFeather: 0.1, highFeather: 0.1))
        case .colorRange:
            return .colorRange(LocalMaskColorRange(srcHue: 210.0, srcSaturation: 0.5, srcLuminance: 0.5, range: 50.0, hueRange: 50.0, satRange: 50.0, lumRange: 50.0))
        case .lowSatProtect:
            return .lowSatProtect(LocalMaskLowSatProtect(threshold: 0.35, feather: 0.25, strength: 100.0))
        }
    }

    static func componentKindTitle(_ kind: LocalMaskComponentKind) -> String {
        switch kind {
        case .linearGradient: return L10n.text("线性渐变")
        case .radialGradient: return L10n.text("径向渐变")
        case .brush: return L10n.text("画笔")
        case .luminanceRange: return L10n.text("亮度范围")
        case .colorRange: return L10n.text("颜色范围")
        case .lowSatProtect: return L10n.text("低饱和度保护")
        }
    }

    @discardableResult
    func createMaskLayer(kind: LocalMaskComponentKind) -> LocalMaskLayer? {
        guard !settings.isHDREditing else { return nil }
        var stack = settings.localMaskSettings
        guard stack.layers.count < LocalMaskLimits.maxLayers else { return nil }
        let component = LocalMaskComponent(
            id: Self.makeLocalID(),
            op: .add,
            enabled: true,
            inverted: false,
            opacity: 100.0,
            payload: Self.defaultComponentPayload(for: kind)
        )
        let layerNumber = stack.layers.count + 1
        let layerName = Self.clampedMaskName(L10n.format("蒙版 %d", layerNumber))
        let layer = LocalMaskLayer(
            id: Self.makeLocalID(),
            name: layerName,
            enabled: true,
            inverted: false,
            amount: 100.0,
            components: [component],
            adjustments: LocalMaskAdjustments()
        )
        stack.layers.append(layer)
        settings.localMaskSettings = stack
        selectedMaskLayerID = layer.id
        selectedMaskComponentID = component.id
        if kind != .luminanceRange && kind != .colorRange {
            maskRangeEyedropperEnabled = false
        }
        return layer
    }

    func selectMaskLayer(id: String) {
        guard let layer = settings.localMaskSettings.layers.first(where: { $0.id == id }) else { return }
        selectedMaskLayerID = layer.id
        if let cid = selectedMaskComponentID, layer.components.contains(where: { $0.id == cid }) {
            // Keep selected component if it belongs to this layer.
        } else {
            selectedMaskComponentID = layer.components.first?.id
        }
        cancelMaskRangeEyedropper()
        if maskOverlayEnabled {
            refreshMaskOverlayIfNeeded()
        }
    }

    func renameMaskLayer(id: String, name: String) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        guard let idx = stack.layers.firstIndex(where: { $0.id == id }) else { return }
        let clamped = Self.clampedMaskName(name)
        let finalName = clamped.isEmpty ? L10n.format("蒙版 %d", idx + 1) : clamped
        guard stack.layers[idx].name != finalName else { return }
        stack.layers[idx].name = finalName
        settings.localMaskSettings = stack
    }

    func toggleMaskLayerEnabled(id: String) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        guard let idx = stack.layers.firstIndex(where: { $0.id == id }) else { return }
        stack.layers[idx].enabled.toggle()
        settings.localMaskSettings = stack
    }

    func toggleMaskLayerInverted(id: String) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        guard let idx = stack.layers.firstIndex(where: { $0.id == id }) else { return }
        stack.layers[idx].inverted.toggle()
        settings.localMaskSettings = stack
    }

    func setMaskLayerAmount(id: String, amount: Double) {
        guard !settings.isHDREditing, amount.isFinite else { return }
        var stack = settings.localMaskSettings
        guard let idx = stack.layers.firstIndex(where: { $0.id == id }) else { return }
        let clamped = min(100.0, max(0.0, amount))
        guard stack.layers[idx].amount != clamped else { return }
        stack.layers[idx].amount = clamped
        settings.localMaskSettings = stack
    }

    func moveMaskLayer(id: String, delta: Int) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        guard let idx = stack.layers.firstIndex(where: { $0.id == id }) else { return }
        let dest = idx + delta
        guard stack.layers.indices.contains(dest), dest != idx else { return }
        let item = stack.layers.remove(at: idx)
        stack.layers.insert(item, at: dest)
        settings.localMaskSettings = stack
    }

    func moveMaskLayers(fromOffsets source: IndexSet, toOffset destination: Int) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        let moved = source.sorted().map { stack.layers[$0] }
        for idx in source.sorted(by: >) {
            stack.layers.remove(at: idx)
        }
        let adjustedDest = destination - source.filter { $0 < destination }.count
        let boundedDest = min(stack.layers.count, max(0, adjustedDest))
        stack.layers.insert(contentsOf: moved, at: boundedDest)
        settings.localMaskSettings = stack
    }

    func deleteMaskLayer(id: String) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        guard let idx = stack.layers.firstIndex(where: { $0.id == id }) else { return }
        stack.layers.remove(at: idx)
        settings.localMaskSettings = stack
        reconcileLocalEditSelections()
    }

    func resetAllLocalMasks() {
        guard !settings.isHDREditing, !settings.localMaskSettings.isEmpty else { return }
        ParameterValueField.cancelPendingInputs()
        cancelMaskRangeEyedropper()
        if isMaskBrushStrokeActive {
            cancelMaskBrushStroke()
        }
        activeBrushPreview.stroke = nil
        activeBrushPreview = ActiveBrushPreviewState()
        settings.localMaskSettings = LocalMaskStackSettings()
        reconcileLocalEditSelections()
        clearMaskOverlayCache()
    }

    @discardableResult
    func addMaskComponent(kind: LocalMaskComponentKind, op: LocalMaskBooleanOp = .add, toLayerID layerID: String? = nil) -> LocalMaskComponent? {
        guard !settings.isHDREditing else { return nil }
        let targetLayerID = layerID ?? selectedMaskLayerID
        guard let targetLayerID else {
            guard let created = createMaskLayer(kind: kind) else { return nil }
            return created.components.first
        }
        var stack = settings.localMaskSettings
        guard let lIdx = stack.layers.firstIndex(where: { $0.id == targetLayerID }),
              stack.layers[lIdx].components.count < LocalMaskLimits.maxComponentsPerLayer else { return nil }
        let component = LocalMaskComponent(
            id: Self.makeLocalID(),
            op: op,
            enabled: true,
            inverted: false,
            opacity: 100.0,
            payload: Self.defaultComponentPayload(for: kind)
        )
        stack.layers[lIdx].components.append(component)
        settings.localMaskSettings = stack
        selectedMaskLayerID = targetLayerID
        selectedMaskComponentID = component.id
        cancelMaskRangeEyedropper()
        return component
    }

    func updateMaskComponent(layerID: String, componentID: String, mutate: (inout LocalMaskComponent) -> Void) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        guard let lIdx = stack.layers.firstIndex(where: { $0.id == layerID }),
              let cIdx = stack.layers[lIdx].components.firstIndex(where: { $0.id == componentID }) else { return }
        var comp = stack.layers[lIdx].components[cIdx]
        mutate(&comp)
        comp = comp.canonicalClamped()
        guard comp != stack.layers[lIdx].components[cIdx] else { return }
        stack.layers[lIdx].components[cIdx] = comp
        guard stack.isValid else { return }
        settings.localMaskSettings = stack
    }

    func deleteMaskComponent(layerID: String, componentID: String) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        guard let lIdx = stack.layers.firstIndex(where: { $0.id == layerID }),
              let cIdx = stack.layers[lIdx].components.firstIndex(where: { $0.id == componentID }) else { return }
        stack.layers[lIdx].components.remove(at: cIdx)
        settings.localMaskSettings = stack
        reconcileLocalEditSelections()
    }

    func updateMaskLayerAdjustments(layerID: String, mutate: (inout LocalMaskAdjustments) -> Void) {
        guard !settings.isHDREditing else { return }
        var stack = settings.localMaskSettings
        guard let lIdx = stack.layers.firstIndex(where: { $0.id == layerID }) else { return }
        var adj = stack.layers[lIdx].adjustments
        mutate(&adj)
        adj = adj.canonicalClamped()
        guard adj != stack.layers[lIdx].adjustments else { return }
        stack.layers[lIdx].adjustments = adj
        settings.localMaskSettings = stack
    }

    func resetMaskLayerAdjustments(layerID: String) {
        updateMaskLayerAdjustments(layerID: layerID) { $0 = LocalMaskAdjustments() }
    }

    // MARK: - Point Decimation & Interactive Brush Strokes

    static func decimateMaskPoints(_ points: [LocalMaskPoint], maxCount: Int = LocalMaskLimits.maxPointsPerStroke) -> [LocalMaskPoint] {
        guard maxCount >= 2, points.count > maxCount else { return points }
        var result: [LocalMaskPoint] = []
        result.reserveCapacity(maxCount)
        let last = points.count - 1
        for i in 0..<maxCount {
            let idx = (i == maxCount - 1) ? last : Int((Double(i) * Double(last) / Double(maxCount - 1)).rounded())
            result.append(points[min(last, max(0, idx))])
        }
        return result
    }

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

        guard let target = ensureActiveBrushTarget() else {
            cancelAdjustmentInteraction()
            selectedMaskLayerID = entrySelection.layerID
            selectedMaskComponentID = entrySelection.componentID
            reconcileLocalEditSelections()
            return false
        }
        let stack = settings.localMaskSettings
        let layer = stack.layers[target.layerIndex]
        let component = layer.components[target.componentIndex]
        let currentBrush = component.brush
        let stackPoints = stack.totalBrushPoints
        guard currentBrush.strokes.count < LocalMaskLimits.maxStrokesPerBrush,
              stackPoints < LocalMaskLimits.maxTotalBrushPoints else {
            cancelAdjustmentInteraction()
            selectedMaskLayerID = entrySelection.layerID
            selectedMaskComponentID = entrySelection.componentID
            reconcileLocalEditSelections()
            return false
        }

        activeMaskBrushEntrySelection = entrySelection
        activeMaskBrushOtherPointsCount = stackPoints
        activeMaskBrushLayerHasAdjustments = layer.enabled && layer.amount > 0 && layer.adjustments.isActive
        activeMaskBrushLastInteractiveRenderTime = 0
        activeBrushPreview.stroke = .init(
            layerID: layer.id,
            componentID: component.id,
            radius: maskBrushRadius,
            feather: maskBrushFeather,
            flow: maskBrushFlow,
            density: maskBrushDensity,
            autoMask: maskBrushAutoMask,
            erase: maskBrushErase,
            points: [clampedPoint],
            awaitingOverlayEpoch: nil
        )
        if activeMaskBrushLayerHasAdjustments {
            submitInteractiveBrushPreviewIfNeeded(force: true)
        }
        return true
    }

    func appendMaskBrushPoint(_ sourcePoint: LocalMaskPoint) {
        guard var live = activeBrushPreview.stroke, live.awaitingOverlayEpoch == nil else { return }
        let clampedPoint = sourcePoint.clamped(to: LocalMaskLimits.brushCoordRange)
        let minStep = max(0.0012, live.radius * 0.10)
        if let last = live.points.last, hypot(last.x - clampedPoint.x, last.y - clampedPoint.y) < minStep {
            return
        }
        live.points.append(clampedPoint)
        // Keep bounded raw point buffer during drag; final decimation runs at commit.
        if live.points.count > LocalMaskLimits.maxPointsPerStroke * 4 {
            live.points = Self.decimateMaskPoints(live.points, maxCount: LocalMaskLimits.maxPointsPerStroke * 2)
        }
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
        var stack = previewSettings.localMaskSettings
        guard let lIdx = stack.layers.firstIndex(where: { $0.id == live.layerID }),
              let cIdx = stack.layers[lIdx].components.firstIndex(where: { $0.id == live.componentID }) else { return }
        let budget = min(LocalMaskLimits.maxPointsPerStroke, max(1, LocalMaskLimits.maxTotalBrushPoints - activeMaskBrushOtherPointsCount))
        let decimated = Self.decimateMaskPoints(live.points, maxCount: budget)
        let stroke = LocalMaskBrushStroke(
            radius: live.radius,
            feather: live.feather,
            flow: live.flow,
            density: live.density,
            autoMask: live.autoMask,
            erase: live.erase,
            points: decimated
        )
        var brush = stack.layers[lIdx].components[cIdx].brush
        guard brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush else { return }
        brush.strokes.append(stroke)
        stack.layers[lIdx].components[cIdx].brush = brush
        previewSettings.localMaskSettings = stack

        activeMaskBrushLastInteractiveRenderTime = now
        let interactiveEdge = min(renderPreviewLongEdge, 960)
        let work = renderWork(file: file, preview: previewSettings, edge: interactiveEdge, pass: .interactive)
        _ = submitScheduledRender(work, fileID: file.standardizedFileURL.path, pass: .interactive)
        if !workerActive {
            launchNextRender()
        }
    }

    func endMaskBrushStroke() {
        guard let live = activeBrushPreview.stroke, live.awaitingOverlayEpoch == nil else { return }
        let hadInteractive = scheduler.interacting
        if hadInteractive {
            scheduler.setInteracting(false)
        }

        var stack = settings.localMaskSettings
        var committed = false
        if !live.points.isEmpty,
           let lIdx = stack.layers.firstIndex(where: { $0.id == live.layerID }),
           let cIdx = stack.layers[lIdx].components.firstIndex(where: { $0.id == live.componentID }) {
            var brush = stack.layers[lIdx].components[cIdx].brush
            let stackPoints = stack.totalBrushPoints
            let budget = min(LocalMaskLimits.maxPointsPerStroke, max(1, LocalMaskLimits.maxTotalBrushPoints - stackPoints))
            if brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush && stackPoints < LocalMaskLimits.maxTotalBrushPoints {
                let decimated = Self.decimateMaskPoints(live.points, maxCount: budget)
                let stroke = LocalMaskBrushStroke(
                    radius: live.radius,
                    feather: live.feather,
                    flow: live.flow,
                    density: live.density,
                    autoMask: live.autoMask,
                    erase: live.erase,
                    points: decimated
                )
                brush.strokes.append(stroke)
                stack.layers[lIdx].components[cIdx].brush = brush
                committed = true
            }
        }

        activeMaskBrushEntrySelection = nil
        activeMaskBrushLayerHasAdjustments = false
        activeMaskBrushLastInteractiveRenderTime = 0
        activeMaskBrushOtherPointsCount = 0

        if committed {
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
            if maskOverlayEnabled && localEditMode == .localMasks,
               activeBrushPreview.stroke != nil,
               maskOverlayLoading {
                activeBrushPreview.stroke?.awaitingOverlayEpoch = maskOverlayRequestEpoch
            } else {
                activeBrushPreview.stroke = nil
            }
            if hadInteractive && !settingsChanged {
                schedule(forceExact: true)
            }
        } else {
            activeBrushPreview.stroke = nil
            finishAdjustmentInteraction()
            if hadInteractive {
                schedule(forceExact: true)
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

    // MARK: - Spot Heal / Clone Operations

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

    // MARK: - Stage-4 Aligned Range Eyedropper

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

    // MARK: - Magenta Mask Overlay Lifecycle

    func clearMaskOverlayCache() {
        maskOverlayRequestEpoch &+= 1
        maskOverlayLoading = false
        maskOverlayImage = nil
        if activeBrushPreview.stroke?.awaitingOverlayEpoch != nil {
            activeBrushPreview.stroke = nil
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
        let degradedLook = missingFilm || missingMasterRecipe
        let lut: URL? = degradedLook ? nil : (settings.masterRecipe?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) ?? selectedFilm?.url)
        let edge = min(renderPreviewLongEdge, 960)
        let source = sourceRevision
        maskOverlayRequestEpoch &+= 1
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

    // MARK: - Keyboard Shortcuts ([ / ], Shift+[ / Shift+], O)

    func handleLocalEditKeyDown(charactersIgnoringModifiers: String?, modifiers: NSEvent.ModifierFlags) -> Bool {
        guard !settings.isHDREditing,
              geometryDraft == nil,
              adjustmentSheet == nil,
              result != nil,
              let chars = charactersIgnoringModifiers else { return false }
        let mods = modifiers.intersection([.command, .control, .option, .shift])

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
