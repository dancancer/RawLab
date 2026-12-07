import RawLabKit
import SwiftUI

private enum LocalMaskAdjustmentTab: String, CaseIterable, Identifiable {
    case light, color, curve, effects, detail
    var id: String { rawValue }
    var title: String {
        switch self {
        case .light: return L10n.text("光线")
        case .color: return L10n.text("颜色")
        case .curve: return L10n.text("曲线")
        case .effects: return L10n.text("效果")
        case .detail: return L10n.text("细节")
        }
    }
}

struct IOSLocalMasksWorkspaceView: View {
    @Binding var settings: RawSettings
    @Binding var selectedLayerID: String?
    @Binding var selectedComponentID: String?
    @Binding var maskOverlayVisible: Bool
    @Binding var maskOverlaySelectedLayerOnly: Bool
    @Binding var brushRadius: Double
    @Binding var brushFeather: Double
    @Binding var brushFlow: Double
    @Binding var brushDensity: Double
    @Binding var brushAutoMask: Bool
    @Binding var brushErase: Bool
    @Binding var rangeEyedropperActive: Bool
    var rangeSampleNotice: String?
    let onEditingChanged: (Bool) -> Void
    let onAddLayer: (LocalMaskComponentKind) -> Void
    let onAddComponent: (LocalMaskComponentKind, LocalMaskBooleanOp) -> Void
    let onOverlayStateChanged: () -> Void

    @Environment(\.adjustmentFine) private var fine
    @Environment(\.adjustmentInputContext) private var inputContext
    @State private var adjustmentTab: LocalMaskAdjustmentTab = .light
    @State private var curveSelectedPoint = 0
    @State private var showingRenameAlert = false
    @State private var renameDraft = ""
    @State private var renamingLayerID: String?

    private var stack: LocalMaskStackSettings { settings.localMaskSettings }
    private var layers: [LocalMaskLayer] { stack.layers }

    private var activeLayer: LocalMaskLayer? {
        if let selectedLayerID, let match = layers.first(where: { $0.id == selectedLayerID }) {
            return match
        }
        return layers.first
    }

    private var activeComponent: LocalMaskComponent? {
        guard let layer = activeLayer else { return nil }
        if let selectedComponentID, let match = layer.components.first(where: { $0.id == selectedComponentID }) {
            return match
        }
        return layer.components.first
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            layerStripSection

            if let layer = activeLayer {
                layerHeaderControls(layer)
                componentStripSection(layer)
                if let comp = activeComponent {
                    componentDetailControls(layer: layer, component: comp)
                }
                Divider().padding(.horizontal, 12)
                localAdjustmentsSection(layer)
            } else {
                emptyMasksState
            }
        }
        .padding(.vertical, 4)
        .alert(L10n.text("重命名蒙版"), isPresented: $showingRenameAlert) {
            TextField(L10n.text("蒙版名称"), text: $renameDraft)
            Button(L10n.text("确定")) {
                if let id = renamingLayerID {
                    updateLayer(id: id) { $0.name = clampUTF8(renameDraft, maxBytes: LocalMaskLimits.maxNameBytes) }
                }
                renamingLayerID = nil
            }
            Button(L10n.text("取消"), role: .cancel) {
                renamingLayerID = nil
            }
        }
    }

    // MARK: - Layer Strip

    private var layerStripSection: some View {
        ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 6) {
                Menu {
                    ForEach(LocalMaskComponentKind.allCases, id: \.rawValue) { kind in
                        Button {
                            onAddLayer(kind)
                        } label: {
                            Label(componentKindTitle(kind), systemImage: componentKindSymbol(kind))
                        }
                    }
                } label: {
                    Label(L10n.text("新建蒙版"), systemImage: "plus.circle.fill")
                        .font(.caption.weight(.semibold))
                        .padding(.horizontal, 10)
                        .frame(minHeight: 36)
                }
                .buttonStyle(.bordered)
                .tint(.yellow)
                .disabled(layers.count >= LocalMaskLimits.maxLayers)
                .accessibilityIdentifier("localMask.addLayer")

                ForEach(Array(layers.enumerated()), id: \.element.id) { index, layer in
                    let isSelected = layer.id == activeLayer?.id
                    let title = layer.name.isEmpty ? L10n.format("蒙版 %d", index + 1) : layer.name
                    HStack(spacing: 4) {
                        Button {
                            onEditingChanged(true)
                            updateLayer(id: layer.id) { $0.enabled.toggle() }
                            onEditingChanged(false)
                            onOverlayStateChanged()
                        } label: {
                            Image(systemName: layer.enabled ? "eye.fill" : "eye.slash")
                                .font(.caption2)
                                .frame(minWidth: 28, minHeight: 32)
                                .foregroundStyle(layer.enabled ? (isSelected ? Color.yellow : Color.primary) : Color.secondary)
                        }
                        .buttonStyle(.plain)
                        .accessibilityLabel(L10n.text(layer.enabled ? "隐藏蒙版" : "显示蒙版"))
                        .accessibilityIdentifier("localMask.layer.eye.\(index)")

                        Button {
                            selectedLayerID = layer.id
                            selectedComponentID = layer.components.first?.id
                            rangeEyedropperActive = false
                            onOverlayStateChanged()
                        } label: {
                            HStack(spacing: 4) {
                                Text(title)
                                    .font(.caption.weight(isSelected ? .semibold : .regular))
                                    .lineLimit(1)
                                if layer.adjustments.isActive {
                                    Circle()
                                        .fill(Color.yellow)
                                        .frame(width: 5, height: 5)
                                        .accessibilityHidden(true)
                                }
                            }
                            .padding(.trailing, 8)
                            .frame(minHeight: 32)
                        }
                        .buttonStyle(.plain)
                        .accessibilityValue(L10n.text(layer.adjustments.isActive ? "已调整" : "未调整"))
                        .accessibilityIdentifier("localMask.layer.\(index)")
                    }
                    .padding(.leading, 4)
                    .background(
                        RoundedRectangle(cornerRadius: 8)
                            .fill(isSelected ? Color.yellow.opacity(0.16) : Color.secondary.opacity(0.12))
                    )
                    .overlay(
                        RoundedRectangle(cornerRadius: 8)
                            .strokeBorder(isSelected ? Color.yellow.opacity(0.65) : Color.clear, lineWidth: 1)
                    )
                    .opacity(layer.enabled ? 1.0 : 0.65)
                }
            }
            .padding(.horizontal, 12)
        }
    }

    private func layerHeaderControls(_ layer: LocalMaskLayer) -> some View {
        let index = layers.firstIndex(where: { $0.id == layer.id }) ?? 0
        return VStack(spacing: 4) {
            HStack(spacing: 6) {
                Button {
                    onEditingChanged(true)
                    updateLayer(id: layer.id) { $0.inverted.toggle() }
                    onEditingChanged(false)
                    onOverlayStateChanged()
                } label: {
                    Label(L10n.text("反相"), systemImage: "circle.lefthalf.filled")
                }
                .buttonStyle(EditorCompactActionStyle(selected: layer.inverted))
                .accessibilityIdentifier("localMask.layer.invert")

                Button {
                    renameDraft = layer.name.isEmpty ? L10n.format("蒙版 %d", index + 1) : layer.name
                    renamingLayerID = layer.id
                    showingRenameAlert = true
                } label: {
                    Label(L10n.text("重命名"), systemImage: "pencil")
                }
                .buttonStyle(EditorCompactActionStyle())
                .accessibilityIdentifier("localMask.layer.rename")

                Button {
                    moveLayer(id: layer.id, delta: -1)
                } label: {
                    Image(systemName: "arrow.left")
                }
                .buttonStyle(EditorCompactActionStyle())
                .disabled(index <= 0)
                .accessibilityLabel(L10n.text("上移图层"))
                .accessibilityIdentifier("localMask.layer.moveUp")

                Button {
                    moveLayer(id: layer.id, delta: 1)
                } label: {
                    Image(systemName: "arrow.right")
                }
                .buttonStyle(EditorCompactActionStyle())
                .disabled(index >= layers.count - 1)
                .accessibilityLabel(L10n.text("下移图层"))
                .accessibilityIdentifier("localMask.layer.moveDown")

                Spacer(minLength: 4)

                Button(role: .destructive) {
                    deleteLayer(id: layer.id)
                } label: {
                    Image(systemName: "trash")
                        .foregroundStyle(.red)
                        .frame(minWidth: 36, minHeight: 36)
                }
                .buttonStyle(.plain)
                .accessibilityLabel(L10n.text("删除蒙版"))
                .accessibilityIdentifier("localMask.layer.delete")
            }
            .padding(.horizontal, 12)

            AdjustmentControl(
                title: L10n.text("蒙版强度"),
                value: layerBinding(layer.id, keyPath: \.amount),
                range: LocalMaskLimits.percentRange,
                step: 1,
                defaultValue: 100,
                unit: "%",
                formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                identifier: "localMask.layer.amount",
                compactNumber: true,
                compactDecimals: 0,
                onEditingChanged: { editing in
                    onEditingChanged(editing)
                    if !editing { onOverlayStateChanged() }
                }
            )
        }
    }

    // MARK: - Component Strip & Parameters

    private func componentStripSection(_ layer: LocalMaskLayer) -> some View {
        ScrollView(.horizontal, showsIndicators: false) {
            HStack(spacing: 6) {
                Menu {
                    ForEach(LocalMaskBooleanOp.allCases, id: \.rawValue) { op in
                        Menu(booleanOpTitle(op)) {
                            ForEach(LocalMaskComponentKind.allCases, id: \.rawValue) { kind in
                                Button {
                                    onAddComponent(kind, op)
                                } label: {
                                    Label(componentKindTitle(kind), systemImage: componentKindSymbol(kind))
                                }
                            }
                        }
                    }
                } label: {
                    Label(L10n.text("添加选区"), systemImage: "plus")
                        .font(.caption)
                        .padding(.horizontal, 8)
                        .frame(minHeight: 32)
                }
                .buttonStyle(.bordered)
                .disabled(layer.components.count >= LocalMaskLimits.maxComponentsPerLayer)
                .accessibilityIdentifier("localMask.addComponent")

                ForEach(Array(layer.components.enumerated()), id: \.element.id) { idx, comp in
                    let selected = comp.id == activeComponent?.id
                    Button {
                        selectedComponentID = comp.id
                        if comp.kind != .luminanceRange && comp.kind != .colorRange {
                            rangeEyedropperActive = false
                        }
                    } label: {
                        HStack(spacing: 4) {
                            Image(systemName: componentKindSymbol(comp.kind))
                                .font(.caption2)
                            Text("\(booleanOpShortSymbol(comp.op)) \(componentKindTitle(comp.kind))")
                                .font(.caption2.weight(selected ? .semibold : .regular))
                        }
                        .padding(.horizontal, 8)
                        .frame(minHeight: 32)
                        .foregroundStyle(comp.enabled ? (selected ? Color.yellow : Color.primary) : Color.secondary)
                        .background(
                            RoundedRectangle(cornerRadius: 6)
                                .fill(selected ? Color.yellow.opacity(0.14) : Color.secondary.opacity(0.1))
                        )
                        .overlay(
                            RoundedRectangle(cornerRadius: 6)
                                .strokeBorder(selected ? Color.yellow.opacity(0.55) : Color.clear, lineWidth: 1)
                        )
                    }
                    .buttonStyle(.plain)
                    .accessibilityIdentifier("localMask.component.\(idx)")
                }
            }
            .padding(.horizontal, 12)
        }
    }

    private func componentDetailControls(layer: LocalMaskLayer, component: LocalMaskComponent) -> some View {
        VStack(spacing: 6) {
            HStack(spacing: 6) {
                Picker(L10n.text("布尔运算"), selection: componentBinding(layer.id, component.id, keyPath: \.op)) {
                    ForEach(LocalMaskBooleanOp.allCases, id: \.rawValue) { op in
                        Text(booleanOpTitle(op)).tag(op)
                    }
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .accessibilityIdentifier("localMask.component.op")

                Button {
                    onEditingChanged(true)
                    updateComponent(layerID: layer.id, componentID: component.id) { $0.enabled.toggle() }
                    onEditingChanged(false)
                    onOverlayStateChanged()
                } label: {
                    Image(systemName: component.enabled ? "checkmark.circle.fill" : "circle")
                }
                .buttonStyle(EditorCompactActionStyle(selected: component.enabled))
                .accessibilityLabel(L10n.text(component.enabled ? "禁用选区" : "启用选区"))
                .accessibilityIdentifier("localMask.component.enabled")

                Button {
                    onEditingChanged(true)
                    updateComponent(layerID: layer.id, componentID: component.id) { $0.inverted.toggle() }
                    onEditingChanged(false)
                    onOverlayStateChanged()
                } label: {
                    Text(L10n.text("反相"))
                }
                .buttonStyle(EditorCompactActionStyle(selected: component.inverted))
                .accessibilityIdentifier("localMask.component.invert")

                Button(role: .destructive) {
                    deleteComponent(layerID: layer.id, componentID: component.id)
                } label: {
                    Image(systemName: "trash")
                        .foregroundStyle(.red)
                        .frame(minWidth: 32, minHeight: 32)
                }
                .buttonStyle(.plain)
                .disabled(layer.components.count <= 1)
                .accessibilityLabel(L10n.text("删除选区"))
                .accessibilityIdentifier("localMask.component.delete")
            }
            .padding(.horizontal, 12)

            AdjustmentControl(
                title: L10n.text("选区不透明度"),
                value: componentBinding(layer.id, component.id, keyPath: \.opacity),
                range: LocalMaskLimits.percentRange,
                step: 1,
                defaultValue: 100,
                unit: "%",
                formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                identifier: "localMask.component.opacity",
                compactNumber: true,
                compactDecimals: 0,
                onEditingChanged: { editing in
                    onEditingChanged(editing)
                    if !editing { onOverlayStateChanged() }
                }
            )

            switch component.payload {
            case .linear(let linear):
                AdjustmentControl(
                    title: L10n.text("羽化"),
                    value: linearBinding(layer.id, component.id, keyPath: \.feather),
                    range: LocalMaskLimits.percentRange,
                    step: 1,
                    defaultValue: 100,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.linear.feather",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                Text(L10n.format("羽化 %.0f%% · 在照片上拖动起止控制点", linear.feather))
                    .font(.caption2)
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
                    .padding(.horizontal, 12)

            case .radial:
                AdjustmentControl(
                    title: L10n.text("羽化"),
                    value: radialBinding(layer.id, component.id, keyPath: \.feather),
                    range: LocalMaskLimits.percentRange,
                    step: 1,
                    defaultValue: 50,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.radial.feather",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("中点"),
                    value: radialBinding(layer.id, component.id, keyPath: \.midpoint),
                    range: LocalMaskLimits.percentRange,
                    step: 1,
                    defaultValue: 50,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.radial.midpoint",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("旋转角度"),
                    value: radialBinding(layer.id, component.id, keyPath: \.rotationDeg),
                    range: LocalMaskLimits.rotationRange,
                    step: 1,
                    defaultValue: 0,
                    unit: "°",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.radial.rotation",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )

            case .brush(let brush):
                brushControls(layer: layer, component: component, brush: brush)

            case .luminanceRange:
                rangeSamplerBar(hint: L10n.text("点按照片取样亮度范围"))
                AdjustmentControl(
                    title: L10n.text("亮度下限"),
                    value: lumRangeBinding(layer.id, component.id, keyPath: \.low),
                    range: LocalMaskLimits.unitRange,
                    step: 0.01,
                    defaultValue: 0.25,
                    unit: "",
                    formatter: { String(format: "%.2f", locale: L10n.locale, $0) },
                    identifier: "localMask.lum.low",
                    compactNumber: true,
                    compactDecimals: 2,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("亮度上限"),
                    value: lumRangeBinding(layer.id, component.id, keyPath: \.high),
                    range: LocalMaskLimits.unitRange,
                    step: 0.01,
                    defaultValue: 0.75,
                    unit: "",
                    formatter: { String(format: "%.2f", locale: L10n.locale, $0) },
                    identifier: "localMask.lum.high",
                    compactNumber: true,
                    compactDecimals: 2,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("暗部羽化"),
                    value: lumRangeBinding(layer.id, component.id, keyPath: \.lowFeather),
                    range: LocalMaskLimits.unitRange,
                    step: 0.01,
                    defaultValue: 0.1,
                    unit: "",
                    formatter: { String(format: "%.2f", locale: L10n.locale, $0) },
                    identifier: "localMask.lum.lowFeather",
                    compactNumber: true,
                    compactDecimals: 2,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("亮部羽化"),
                    value: lumRangeBinding(layer.id, component.id, keyPath: \.highFeather),
                    range: LocalMaskLimits.unitRange,
                    step: 0.01,
                    defaultValue: 0.1,
                    unit: "",
                    formatter: { String(format: "%.2f", locale: L10n.locale, $0) },
                    identifier: "localMask.lum.highFeather",
                    compactNumber: true,
                    compactDecimals: 2,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )

            case .colorRange(let color):
                HStack(spacing: 8) {
                    RoundedRectangle(cornerRadius: 4)
                        .fill(Color(hue: color.srcHue / 360.0, saturation: color.srcSaturation, brightness: max(0.05, color.srcLuminance)))
                        .frame(width: 24, height: 24)
                        .overlay(RoundedRectangle(cornerRadius: 4).strokeBorder(.secondary.opacity(0.4)))
                    Text(String(format: "H %.0f° · S %.0f%% · L %.0f%%", locale: L10n.locale, color.srcHue, color.srcSaturation * 100, color.srcLuminance * 100))
                        .font(.caption2)
                        .monospacedDigit()
                        .foregroundStyle(.secondary)
                }
                .padding(.horizontal, 12)
                rangeSamplerBar(hint: L10n.text("点按照片取样颜色范围"))
                AdjustmentControl(
                    title: L10n.text("色彩容差"),
                    value: colorRangeBinding(layer.id, component.id, keyPath: \.range),
                    range: LocalMaskLimits.percentRange,
                    step: 1,
                    defaultValue: 50,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.color.range",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("色相范围"),
                    value: colorRangeBinding(layer.id, component.id, keyPath: \.hueRange),
                    range: LocalMaskLimits.percentRange,
                    step: 1,
                    defaultValue: 50,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.color.hueRange",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("饱和度范围"),
                    value: colorRangeBinding(layer.id, component.id, keyPath: \.satRange),
                    range: LocalMaskLimits.percentRange,
                    step: 1,
                    defaultValue: 50,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.color.satRange",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("明度范围"),
                    value: colorRangeBinding(layer.id, component.id, keyPath: \.lumRange),
                    range: LocalMaskLimits.percentRange,
                    step: 1,
                    defaultValue: 50,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.color.lumRange",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )

            case .lowSatProtect:
                AdjustmentControl(
                    title: L10n.text("低饱和阈值"),
                    value: lowSatBinding(layer.id, component.id, keyPath: \.threshold),
                    range: LocalMaskLimits.unitRange,
                    step: 0.01,
                    defaultValue: 0.35,
                    unit: "",
                    formatter: { String(format: "%.2f", locale: L10n.locale, $0) },
                    identifier: "localMask.lowSat.threshold",
                    compactNumber: true,
                    compactDecimals: 2,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("过渡羽化"),
                    value: lowSatBinding(layer.id, component.id, keyPath: \.feather),
                    range: LocalMaskLimits.unitRange,
                    step: 0.01,
                    defaultValue: 0.25,
                    unit: "",
                    formatter: { String(format: "%.2f", locale: L10n.locale, $0) },
                    identifier: "localMask.lowSat.feather",
                    compactNumber: true,
                    compactDecimals: 2,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
                AdjustmentControl(
                    title: L10n.text("保护强度"),
                    value: lowSatBinding(layer.id, component.id, keyPath: \.strength),
                    range: LocalMaskLimits.percentRange,
                    step: 1,
                    defaultValue: 100,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.lowSat.strength",
                    compactNumber: true,
                    compactDecimals: 0,
                    onEditingChanged: { editing in
                        onEditingChanged(editing)
                        if !editing { onOverlayStateChanged() }
                    }
                )
            }
        }
    }

    private func brushControls(layer: LocalMaskLayer, component: LocalMaskComponent, brush: LocalMaskBrush) -> some View {
        VStack(spacing: 6) {
            HStack(spacing: 8) {
                Picker(L10n.text("画笔模式"), selection: $brushErase) {
                    Text(L10n.text("绘制")).tag(false)
                    Text(L10n.text("橡皮")).tag(true)
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .accessibilityIdentifier("localMask.brush.mode")

                Button {
                    brushAutoMask.toggle()
                } label: {
                    Text(L10n.text("自动蒙版"))
                }
                .buttonStyle(EditorCompactActionStyle(selected: brushAutoMask))
                .accessibilityIdentifier("localMask.brush.autoMask")

                if !brush.strokes.isEmpty {
                    Button {
                        onEditingChanged(true)
                        updateComponent(layerID: layer.id, componentID: component.id) {
                            $0.payload = .brush(.init(strokes: []))
                        }
                        onEditingChanged(false)
                        onOverlayStateChanged()
                    } label: {
                        Text(L10n.text("清空笔触"))
                    }
                    .buttonStyle(EditorCompactActionStyle())
                    .accessibilityIdentifier("localMask.brush.clear")
                }
            }
            .padding(.horizontal, 12)

            AdjustmentControl(
                title: L10n.text("画笔大小"),
                value: $brushRadius,
                range: LocalMaskLimits.brushRadiusRange,
                step: 0.002,
                defaultValue: 0.03,
                unit: "%",
                formatter: { String(format: "%.1f", locale: L10n.locale, $0 * 100) },
                displayScale: 100,
                identifier: "localMask.brush.radius",
                compactNumber: true,
                compactDecimals: 1,
                onEditingChanged: { _ in }
            )
            AdjustmentControl(
                title: L10n.text("羽化"),
                value: $brushFeather,
                range: LocalMaskLimits.percentRange,
                step: 1,
                defaultValue: 50,
                unit: "%",
                formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                identifier: "localMask.brush.feather",
                compactNumber: true,
                compactDecimals: 0,
                onEditingChanged: { _ in }
            )
            AdjustmentControl(
                title: L10n.text("流量"),
                value: $brushFlow,
                range: LocalMaskLimits.percentRange,
                step: 1,
                defaultValue: 100,
                unit: "%",
                formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                identifier: "localMask.brush.flow",
                compactNumber: true,
                compactDecimals: 0,
                onEditingChanged: { _ in }
            )
            AdjustmentControl(
                title: L10n.text("浓度"),
                value: $brushDensity,
                range: LocalMaskLimits.percentRange,
                step: 1,
                defaultValue: 100,
                unit: "%",
                formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
                identifier: "localMask.brush.density",
                compactNumber: true,
                compactDecimals: 0,
                onEditingChanged: { _ in }
            )
        }
    }

    private func rangeSamplerBar(hint: String) -> some View {
        HStack(spacing: 8) {
            Button {
                rangeEyedropperActive.toggle()
            } label: {
                Label(L10n.text("吸管取样"), systemImage: "eyedropper")
            }
            .buttonStyle(EditorCompactActionStyle(selected: rangeEyedropperActive))
            .accessibilityIdentifier("localMask.range.eyedropper")

            Text(rangeSampleNotice ?? hint)
                .font(.caption)
                .foregroundStyle(.secondary)
                .lineLimit(1)
            Spacer(minLength: 4)
        }
        .padding(.horizontal, 12)
    }

    // MARK: - 16 Local Adjustments

    private func localAdjustmentsSection(_ layer: LocalMaskLayer) -> some View {
        VStack(spacing: 8) {
            ScrollView(.horizontal, showsIndicators: false) {
                HStack(spacing: 6) {
                    ForEach(LocalMaskAdjustmentTab.allCases) { tab in
                        let active = tab == adjustmentTab
                        let modified = isTabModified(tab, adjustments: layer.adjustments)
                        Button {
                            adjustmentTab = tab
                        } label: {
                            HStack(spacing: 4) {
                                Text(tab.title)
                                    .font(.caption.weight(active ? .semibold : .regular))
                                if modified {
                                    Circle()
                                        .fill(Color.yellow)
                                        .frame(width: 4, height: 4)
                                        .accessibilityHidden(true)
                                }
                            }
                            .padding(.horizontal, 10)
                            .frame(minHeight: 34)
                            .foregroundStyle(active ? Color.yellow : Color.primary)
                            .background(
                                RoundedRectangle(cornerRadius: 8)
                                    .fill(active ? Color.yellow.opacity(0.14) : Color.secondary.opacity(0.1))
                            )
                        }
                        .buttonStyle(.plain)
                        .accessibilityValue(L10n.text(modified ? "已调整" : "未调整"))
                        .accessibilityIdentifier("localMask.adjTab.\(tab.rawValue)")
                    }
                }
                .padding(.horizontal, 12)
            }

            switch adjustmentTab {
            case .light:
                AdjustmentControl(
                    title: L10n.text("曝光"),
                    value: adjustmentBinding(layer.id, keyPath: \.exposureEv),
                    range: LocalMaskLimits.exposureEvRange,
                    step: 0.05,
                    defaultValue: 0,
                    unit: "EV",
                    formatter: { String(format: "%+.2f", locale: L10n.locale, $0) },
                    identifier: "localMask.adj.exposureEv",
                    onEditingChanged: onEditingChanged
                )
                unitSlider(layerID: layer.id, title: L10n.text("对比度"), keyPath: \.contrast, id: "contrast")
                unitSlider(layerID: layer.id, title: L10n.text("高光"), keyPath: \.highlights, id: "highlights")
                unitSlider(layerID: layer.id, title: L10n.text("阴影"), keyPath: \.shadows, id: "shadows")
                unitSlider(layerID: layer.id, title: L10n.text("白色色阶"), keyPath: \.whitePoint, id: "whitePoint")
                unitSlider(layerID: layer.id, title: L10n.text("黑色色阶"), keyPath: \.blackPoint, id: "blackPoint")

            case .color:
                AdjustmentControl(
                    title: L10n.text("色温"),
                    value: adjustmentBinding(layer.id, keyPath: \.temperature),
                    range: LocalMaskLimits.whiteBalanceDeltaRange,
                    step: 1,
                    defaultValue: 0,
                    unit: "",
                    formatter: { String(format: "%+.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.adj.temperature",
                    onEditingChanged: onEditingChanged
                )
                AdjustmentControl(
                    title: L10n.text("色调"),
                    value: adjustmentBinding(layer.id, keyPath: \.tint),
                    range: LocalMaskLimits.whiteBalanceDeltaRange,
                    step: 1,
                    defaultValue: 0,
                    unit: "",
                    formatter: { String(format: "%+.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.adj.tint",
                    onEditingChanged: onEditingChanged
                )
                unitSlider(layerID: layer.id, title: L10n.text("饱和度"), keyPath: \.saturation, id: "saturation")
                AdjustmentControl(
                    title: L10n.text("色相偏移"),
                    value: adjustmentBinding(layer.id, keyPath: \.hueShift),
                    range: LocalMaskLimits.hueShiftRange,
                    step: 1,
                    defaultValue: 0,
                    unit: "°",
                    formatter: { String(format: "%+.0f", locale: L10n.locale, $0) },
                    identifier: "localMask.adj.hueShift",
                    onEditingChanged: onEditingChanged
                )

            case .curve:
                localCurveEditor(layer)

            case .effects:
                unitSlider(layerID: layer.id, title: L10n.text("纹理"), keyPath: \.texture, id: "texture")
                unitSlider(layerID: layer.id, title: L10n.text("清晰度"), keyPath: \.clarity, id: "clarity")
                unitSlider(layerID: layer.id, title: L10n.text("去雾"), keyPath: \.dehaze, id: "dehaze")

            case .detail:
                unitSlider(layerID: layer.id, title: L10n.text("锐化"), keyPath: \.sharpening, id: "sharpening")
                AdjustmentControl(
                    title: L10n.text("降噪"),
                    value: adjustmentBinding(layer.id, keyPath: \.denoise),
                    range: LocalMaskLimits.unitRange,
                    step: 0.01,
                    defaultValue: 0,
                    unit: "%",
                    formatter: { String(format: "%.0f", locale: L10n.locale, $0 * 100) },
                    displayScale: 100,
                    identifier: "localMask.adj.denoise",
                    onEditingChanged: onEditingChanged
                )
            }
        }
    }

    private func unitSlider(layerID: String, title: String, keyPath: WritableKeyPath<LocalMaskAdjustments, Double>, id: String) -> some View {
        AdjustmentControl(
            title: title,
            value: adjustmentBinding(layerID, keyPath: keyPath),
            range: LocalMaskLimits.signedUnitRange,
            step: 0.01,
            defaultValue: 0,
            unit: "%",
            formatter: { String(format: "%+.0f", locale: L10n.locale, $0 * 100) },
            displayScale: 100,
            identifier: "localMask.adj.\(id)",
            onEditingChanged: onEditingChanged
        )
    }

    private func localCurveEditor(_ layer: LocalMaskLayer) -> some View {
        let shape = layer.adjustments.toneCurve
        let effective = shape.mode == .custom ? shape : ToneCurveShape.identity
        let curveBinding = Binding<ToneCurveSettings>(
            get: {
                ToneCurveSettings(mode: .custom, points: effective.points)
            },
            set: { next in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                let nextShape = ToneCurveShape(mode: next.isIdentity ? .legacy : .custom, points: next.points)
                guard nextShape.isValid else { return }
                updateLayer(id: layer.id) { $0.adjustments.toneCurve = nextShape }
            }
        )
        let safeIdx = min(curveSelectedPoint, max(0, effective.points.count - 1))
        let pt = effective.points[safeIdx]
        return VStack(spacing: 6) {
            ToneCurveCanvas(
                value: curveBinding,
                selected: $curveSelectedPoint,
                scope: "\(inputContext.id).localMask.\(layer.id)",
                channel: .rgb,
                showSplitMarkers: false,
                allowsPointEditing: true,
                fine: fine,
                isCurrent: inputContext.isCurrent,
                canChange: inputContext.canChange,
                onEditingChanged: onEditingChanged,
                onCancelled: inputContext.onInteractionCancelled
            )
            .frame(width: 184, height: 184)

            HStack(spacing: 8) {
                Text(String(format: "X %.0f · Y %.0f", locale: L10n.locale, pt.x * 255, pt.y * 255))
                    .font(.caption)
                    .monospacedDigit()
                    .foregroundStyle(.secondary)
                Spacer(minLength: 4)
                Button {
                    let current = curveBinding.wrappedValue
                    guard let insertIdx = current.points.indices.dropFirst().max(by: {
                        current.points[$0].x - current.points[$0 - 1].x < current.points[$1].x - current.points[$1 - 1].x
                    }) else { return }
                    let a = current.points[insertIdx - 1]
                    let b = current.points[insertIdx]
                    onEditingChanged(true)
                    curveBinding.wrappedValue = current.inserting(x: (a.x + b.x) / 2, y: (a.y + b.y) / 2)
                    onEditingChanged(false)
                    curveSelectedPoint = insertIdx
                } label: {
                    Image(systemName: "plus")
                }
                .buttonStyle(EditorCompactActionStyle())
                .disabled(effective.points.count >= 33)
                .accessibilityLabel(L10n.text("添加控制点"))
                .accessibilityIdentifier("localMask.curve.add")

                Button {
                    let current = curveBinding.wrappedValue
                    guard current.isInterior(safeIdx) else { return }
                    onEditingChanged(true)
                    curveBinding.wrappedValue = current.removing(index: safeIdx)
                    onEditingChanged(false)
                    curveSelectedPoint = max(0, safeIdx - 1)
                } label: {
                    Image(systemName: "minus")
                }
                .buttonStyle(EditorCompactActionStyle())
                .disabled(!curveBinding.wrappedValue.isInterior(safeIdx))
                .accessibilityLabel(L10n.text("删除控制点"))
                .accessibilityIdentifier("localMask.curve.remove")

                Button(L10n.text("重置")) {
                    onEditingChanged(true)
                    updateLayer(id: layer.id) { $0.adjustments.toneCurve = .init() }
                    onEditingChanged(false)
                    curveSelectedPoint = 0
                }
                .buttonStyle(EditorCompactActionStyle())
                .disabled(shape.isIdentity)
                .accessibilityIdentifier("localMask.curve.reset")
            }
            .padding(.horizontal, 14)
        }
    }

    private var emptyMasksState: some View {
        VStack(spacing: 8) {
            Text(L10n.text("点击“新建蒙版”添加渐变、画笔或范围选区，对局部区域进行独立调色。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
                .padding(.horizontal, 16)
        }
        .frame(maxWidth: .infinity)
        .padding(.vertical, 12)
    }

    // MARK: - Bindings & Helpers

    private func layerBinding<T>(_ layerID: String, keyPath: WritableKeyPath<LocalMaskLayer, T>) -> Binding<T> {
        Binding(
            get: { layers.first(where: { $0.id == layerID })?[keyPath: keyPath] ?? LocalMaskLayer()[keyPath: keyPath] },
            set: { newValue in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                updateLayer(id: layerID) { $0[keyPath: keyPath] = newValue }
            }
        )
    }

    private func componentBinding<T>(_ layerID: String, _ componentID: String, keyPath: WritableKeyPath<LocalMaskComponent, T>) -> Binding<T> {
        Binding(
            get: {
                layers.first(where: { $0.id == layerID })?
                    .components.first(where: { $0.id == componentID })?[keyPath: keyPath]
                    ?? LocalMaskComponent()[keyPath: keyPath]
            },
            set: { newValue in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                onEditingChanged(true)
                updateComponent(layerID: layerID, componentID: componentID) { $0[keyPath: keyPath] = newValue }
                onEditingChanged(false)
                onOverlayStateChanged()
            }
        )
    }

    private func linearBinding(_ layerID: String, _ componentID: String, keyPath: WritableKeyPath<LocalMaskLinear, Double>) -> Binding<Double> {
        Binding(
            get: {
                layers.first(where: { $0.id == layerID })?
                    .components.first(where: { $0.id == componentID })?
                    .linear[keyPath: keyPath] ?? LocalMaskLinear()[keyPath: keyPath]
            },
            set: { newValue in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                updateComponent(layerID: layerID, componentID: componentID) { $0.linear[keyPath: keyPath] = newValue }
            }
        )
    }

    private func radialBinding(_ layerID: String, _ componentID: String, keyPath: WritableKeyPath<LocalMaskRadial, Double>) -> Binding<Double> {
        Binding(
            get: {
                layers.first(where: { $0.id == layerID })?
                    .components.first(where: { $0.id == componentID })?
                    .radial[keyPath: keyPath] ?? LocalMaskRadial()[keyPath: keyPath]
            },
            set: { newValue in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                updateComponent(layerID: layerID, componentID: componentID) { $0.radial[keyPath: keyPath] = newValue }
            }
        )
    }

    private func lumRangeBinding(_ layerID: String, _ componentID: String, keyPath: WritableKeyPath<LocalMaskLuminanceRange, Double>) -> Binding<Double> {
        Binding(
            get: {
                layers.first(where: { $0.id == layerID })?
                    .components.first(where: { $0.id == componentID })?
                    .luminanceRange[keyPath: keyPath] ?? LocalMaskLuminanceRange()[keyPath: keyPath]
            },
            set: { newValue in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                updateComponent(layerID: layerID, componentID: componentID) { $0.luminanceRange[keyPath: keyPath] = newValue }
            }
        )
    }

    private func colorRangeBinding(_ layerID: String, _ componentID: String, keyPath: WritableKeyPath<LocalMaskColorRange, Double>) -> Binding<Double> {
        Binding(
            get: {
                layers.first(where: { $0.id == layerID })?
                    .components.first(where: { $0.id == componentID })?
                    .colorRange[keyPath: keyPath] ?? LocalMaskColorRange()[keyPath: keyPath]
            },
            set: { newValue in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                updateComponent(layerID: layerID, componentID: componentID) { $0.colorRange[keyPath: keyPath] = newValue }
            }
        )
    }

    private func lowSatBinding(_ layerID: String, _ componentID: String, keyPath: WritableKeyPath<LocalMaskLowSatProtect, Double>) -> Binding<Double> {
        Binding(
            get: {
                layers.first(where: { $0.id == layerID })?
                    .components.first(where: { $0.id == componentID })?
                    .lowSatProtect[keyPath: keyPath] ?? LocalMaskLowSatProtect()[keyPath: keyPath]
            },
            set: { newValue in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                updateComponent(layerID: layerID, componentID: componentID) { $0.lowSatProtect[keyPath: keyPath] = newValue }
            }
        )
    }

    private func adjustmentBinding(_ layerID: String, keyPath: WritableKeyPath<LocalMaskAdjustments, Double>) -> Binding<Double> {
        Binding(
            get: {
                layers.first(where: { $0.id == layerID })?.adjustments[keyPath: keyPath] ?? 0
            },
            set: { newValue in
                guard inputContext.isCurrent(), inputContext.canChange() else { return }
                updateLayer(id: layerID) { $0.adjustments[keyPath: keyPath] = newValue }
            }
        )
    }

    private func updateLayer(id: String, _ transform: (inout LocalMaskLayer) -> Void) {
        var next = settings
        var updatedStack = next.localMaskSettings
        guard let idx = updatedStack.layers.firstIndex(where: { $0.id == id }) else { return }
        var layer = updatedStack.layers[idx]
        transform(&layer)
        updatedStack.layers[idx] = layer.canonicalClamped()
        next.localMaskSettings = updatedStack.canonicalClamped()
        settings = next
    }

    private func updateComponent(layerID: String, componentID: String, _ transform: (inout LocalMaskComponent) -> Void) {
        updateLayer(id: layerID) { layer in
            guard let idx = layer.components.firstIndex(where: { $0.id == componentID }) else { return }
            var comp = layer.components[idx]
            transform(&comp)
            layer.components[idx] = comp.canonicalClamped()
        }
    }

    private func moveLayer(id: String, delta: Int) {
        var next = settings
        var updatedStack = next.localMaskSettings
        guard let idx = updatedStack.layers.firstIndex(where: { $0.id == id }) else { return }
        let target = idx + delta
        guard updatedStack.layers.indices.contains(target) else { return }
        onEditingChanged(true)
        updatedStack.layers.swapAt(idx, target)
        next.localMaskSettings = updatedStack.canonicalClamped()
        settings = next
        onEditingChanged(false)
        onOverlayStateChanged()
    }

    private func deleteLayer(id: String) {
        onEditingChanged(true)
        var next = settings
        var updatedStack = next.localMaskSettings
        updatedStack.layers.removeAll { $0.id == id }
        next.localMaskSettings = updatedStack.canonicalClamped()
        settings = next
        onEditingChanged(false)
        selectedLayerID = next.localMaskSettings.layers.first?.id
        selectedComponentID = next.localMaskSettings.layers.first?.components.first?.id
        rangeEyedropperActive = false
        onOverlayStateChanged()
    }

    private func deleteComponent(layerID: String, componentID: String) {
        onEditingChanged(true)
        updateLayer(id: layerID) { layer in
            guard layer.components.count > 1 else { return }
            layer.components.removeAll { $0.id == componentID }
        }
        onEditingChanged(false)
        selectedComponentID = activeLayer?.components.first?.id
        rangeEyedropperActive = false
        onOverlayStateChanged()
    }

    private func isTabModified(_ tab: LocalMaskAdjustmentTab, adjustments: LocalMaskAdjustments) -> Bool {
        switch tab {
        case .light:
            return adjustments.exposureEv != 0 || adjustments.contrast != 0 || adjustments.highlights != 0 ||
                adjustments.shadows != 0 || adjustments.whitePoint != 0 || adjustments.blackPoint != 0
        case .color:
            return adjustments.temperature != 0 || adjustments.tint != 0 || adjustments.saturation != 0 || adjustments.hueShift != 0
        case .curve:
            return adjustments.toneCurve.mode == .custom && !adjustments.toneCurve.isIdentity
        case .effects:
            return adjustments.texture != 0 || adjustments.clarity != 0 || adjustments.dehaze != 0
        case .detail:
            return adjustments.sharpening != 0 || adjustments.denoise != 0
        }
    }

    private func componentKindTitle(_ kind: LocalMaskComponentKind) -> String {
        switch kind {
        case .linearGradient: return L10n.text("线性渐变")
        case .radialGradient: return L10n.text("径向渐变")
        case .brush: return L10n.text("画笔")
        case .luminanceRange: return L10n.text("亮度范围")
        case .colorRange: return L10n.text("颜色范围")
        case .lowSatProtect: return L10n.text("低饱和保护")
        }
    }

    private func componentKindSymbol(_ kind: LocalMaskComponentKind) -> String {
        switch kind {
        case .linearGradient: return "rectangle.tophalf.inset.filled"
        case .radialGradient: return "circle.dashed.inset.filled"
        case .brush: return "paintbrush.pointed"
        case .luminanceRange: return "sun.min"
        case .colorRange: return "eyedropper"
        case .lowSatProtect: return "shield.lefthalf.filled"
        }
    }

    private func booleanOpTitle(_ op: LocalMaskBooleanOp) -> String {
        switch op {
        case .add: return L10n.text("添加")
        case .subtract: return L10n.text("减去")
        case .intersect: return L10n.text("相交")
        }
    }

    private func booleanOpShortSymbol(_ op: LocalMaskBooleanOp) -> String {
        switch op {
        case .add: return "+"
        case .subtract: return "−"
        case .intersect: return "∩"
        }
    }

    private func clampUTF8(_ value: String, maxBytes: Int) -> String {
        let stripped = String(value.unicodeScalars.filter { $0.value >= 0x20 && $0.value != 0x7F })
        guard stripped.utf8.count > maxBytes else { return stripped }
        var out = ""
        var bytes = 0
        for ch in stripped {
            let len = ch.utf8.count
            if bytes + len > maxBytes { break }
            out.append(ch)
            bytes += len
        }
        return out
    }
}
