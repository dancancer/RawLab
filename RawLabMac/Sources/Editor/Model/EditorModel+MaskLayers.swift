import Foundation
import RawLabKit
import RawLabNative

extension EditorModel {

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

    static func defaultComponentPayload(for kind: LocalMaskComponentKind) -> LocalMaskComponentPayload? {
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
        case .raster:
            return nil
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
        case .raster: return L10n.text("图像蒙版")
        }
    }

    static func componentKindSymbol(_ kind: LocalMaskComponentKind) -> String {
        switch kind {
        case .linearGradient: return "rectangle.tophalf.inset.filled"
        case .radialGradient: return "circle.dashed"
        case .brush: return "paintbrush.pointed"
        case .luminanceRange: return "sun.min"
        case .colorRange: return "eyedropper"
        case .lowSatProtect: return "shield.lefthalf.filled"
        case .raster: return "photo"
        }
    }

    @discardableResult
    func createMaskLayer(kind: LocalMaskComponentKind) -> LocalMaskLayer? {
        guard let payload = Self.defaultComponentPayload(for: kind) else { return nil }
        closeObjectSelect()
        return appendMaskLayer(payload: payload)
    }

    @discardableResult
    func appendMaskLayer(payload: LocalMaskComponentPayload, name: String? = nil) -> LocalMaskLayer? {
        guard !settings.isHDREditing else { return nil }
        var stack = settings.localMaskSettings
        guard stack.layers.count < LocalMaskLimits.maxLayers else { return nil }
        let component = LocalMaskComponent(
            id: Self.makeLocalID(),
            op: .add,
            enabled: true,
            inverted: false,
            opacity: 100.0,
            payload: payload
        )
        let layerNumber = stack.layers.count + 1
        let layerName = Self.clampedMaskName(name ?? L10n.format("蒙版 %d", layerNumber))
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
        if payload.kind != .luminanceRange && payload.kind != .colorRange {
            maskRangeEyedropperEnabled = false
        }
        return layer
    }

    func selectMaskLayer(id: String) {
        guard let layer = settings.localMaskSettings.layers.first(where: { $0.id == id }) else { return }
        closeObjectSelect()
        selectedMaskLayerID = layer.id
        if let cid = selectedMaskComponentID, layer.components.contains(where: { $0.id == cid }) {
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
        guard let payload = Self.defaultComponentPayload(for: kind),
              let lIdx = stack.layers.firstIndex(where: { $0.id == targetLayerID }),
              stack.layers[lIdx].components.count < LocalMaskLimits.maxComponentsPerLayer else { return nil }
        let component = LocalMaskComponent(
            id: Self.makeLocalID(),
            op: op,
            enabled: true,
            inverted: false,
            opacity: 100.0,
            payload: payload
        )
        closeObjectSelect()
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
}
