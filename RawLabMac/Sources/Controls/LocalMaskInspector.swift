import RawLabKit
import SwiftUI

struct LocalMaskInspector: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    let resetVersion: Int

    @State private var renamingLayerID: String?
    @State private var renameDraft = ""
    @State private var showAdjustmentsLight = true
    @State private var showAdjustmentsCurve = false
    @State private var showAdjustmentsColor = true
    @State private var showAdjustmentsEffects = false
    @State private var showAdjustmentsDetail = false
    @State private var curveSelectedPoint: Int? = nil
    @State private var curveHoverX: Double? = nil

    private var layers: [LocalMaskLayer] {
        model.settings.localMaskSettings.layers
    }

    var body: some View {
        let _ = localizationLocale
        ScrollView {
            VStack(alignment: .leading, spacing: 10) {
                if model.settings.isHDREditing {
                    Text(L10n.text("HDR 模式暂不支持局部蒙版。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .padding(10)
                        .accessibilityIdentifier("localMasks.hdrDisabled")
                } else {
                    headerBar
                    SubjectMaskControls(model: model)
                    if let isolated = model.isolatedMaskLayer {
                        MaskLayerIsolationBanner(layerName: displayName(for: isolated)) {
                            model.exitMaskLayerIsolation()
                        }
                    }
                    layerListSection
                    if let layer = model.selectedMaskLayer {
                        Divider()
                        layerControlsSection(layer)
                        Divider()
                        componentsSection(layer)
                        if let comp = model.selectedMaskComponent {
                            Divider()
                            componentParametersSection(layer: layer, component: comp)
                        }
                        Divider()
                        localAdjustmentsSection(layer)
                    }
                }
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 8)
            .frame(maxWidth: .infinity, alignment: .leading)
        }
        .disabled(model.result == nil && !model.settings.isHDREditing)
        .onChange(of: model.selectedMaskLayerID) { _, _ in
            curveSelectedPoint = nil
            curveHoverX = nil
        }
        .onChange(of: resetVersion) { _, _ in
            curveSelectedPoint = nil
            curveHoverX = nil
        }
    }

    private var headerBar: some View {
        HStack(spacing: 6) {
            Menu {
                ForEach(LocalMaskComponentKind.parametricCases, id: \.rawValue) { kind in
                    Button {
                        _ = model.createMaskLayer(kind: kind)
                    } label: {
                        Label(EditorModel.componentKindTitle(kind), systemImage: EditorModel.componentKindSymbol(kind))
                    }
                    .accessibilityIdentifier("localMasks.create.\(kind.rawValue)")
                }
            } label: {
                Label(L10n.text("新建蒙版"), systemImage: "plus")
                    .font(.system(size: 11, weight: .medium))
            }
            .menuStyle(.borderedButton)
            .controlSize(.small)
            .disabled(layers.count >= LocalMaskLimits.maxLayers)
            .accessibilityIdentifier("localMasks.create")

            Spacer(minLength: 4)

            Text("\(layers.count)/\(LocalMaskLimits.maxLayers)")
                .font(.caption2.monospacedDigit())
                .foregroundStyle(.secondary)

            Toggle(isOn: $model.maskOverlayEnabled) {
                Image(systemName: model.maskOverlayEnabled ? "eye" : "eye.slash")
            }
            .toggleStyle(.button)
            .controlSize(.small)
            .tint(model.maskOverlayEnabled ? Color(red: 1.0, green: 0.15, blue: 0.75) : .secondary)
            .help(L10n.text("显示或隐藏洋红色的蒙版区域，不影响调整效果 (O)"))
            .accessibilityLabel(L10n.text("洋红蒙版叠加"))
            .accessibilityIdentifier("localMasks.overlayToggle")
            .disabled(layers.isEmpty)

            Button {
                model.resetAllLocalMasks()
            } label: {
                Image(systemName: "arrow.counterclockwise")
            }
            .buttonStyle(.borderless)
            .controlSize(.small)
            .disabled(layers.isEmpty)
            .help(L10n.text("重置全部蒙版"))
            .accessibilityLabel(L10n.text("重置全部蒙版"))
            .accessibilityIdentifier("localMasks.resetAll")
        }
    }

    @ViewBuilder
    private var layerListSection: some View {
        if layers.isEmpty {
            Text(L10n.text("暂无局部蒙版图层。点击「新建蒙版」添加线性渐变、径向渐变、画笔或范围蒙版。"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.vertical, 6)
                .accessibilityIdentifier("localMasks.empty")
        } else {
            VStack(spacing: 4) {
                ForEach(Array(layers.enumerated()), id: \.element.id) { idx, layer in
                    layerRow(layer, index: idx)
                }
            }
        }
    }

    private func displayName(for layer: LocalMaskLayer) -> String {
        if !layer.name.isEmpty { return layer.name }
        let idx = layers.firstIndex(where: { $0.id == layer.id }) ?? 0
        return L10n.format("蒙版 %d", idx + 1)
    }

    private func layerRow(_ layer: LocalMaskLayer, index: Int) -> some View {
        let selected = layer.id == model.selectedMaskLayerID
        let isolated = layer.id == model.activeIsolatedMaskLayerID
        let dimmedByIsolation = model.activeIsolatedMaskLayerID != nil && !isolated
        let modified = layer.isActive || !layer.components.isEmpty
        return HStack(spacing: 4) {
            MaskEnabledCheckbox(isOn: layer.enabled, help: L10n.text(layer.enabled ? "停用此图层的调整" : "启用此图层的调整")) {
                model.toggleMaskLayerEnabled(id: layer.id)
            }
            .accessibilityIdentifier("localMasks.layer.enabled.\(index)")

            if renamingLayerID == layer.id {
                TextField(L10n.text("蒙版名称"), text: $renameDraft)
                    .textFieldStyle(.roundedBorder)
                    .font(.system(size: 11))
                    .onSubmit { commitRename(layer.id) }
                    .onExitCommand { renamingLayerID = nil }
                    .accessibilityIdentifier("localMasks.layer.renameField.\(index)")
            } else {
                Button {
                    model.selectMaskLayer(id: layer.id)
                } label: {
                    HStack(spacing: 5) {
                        Image(systemName: modified ? "circle.inset.filled" : "circle")
                            .font(.system(size: 9))
                            .foregroundStyle(selected ? Color.yellow : .secondary)
                        Text(layer.name.isEmpty ? L10n.format("蒙版 %d", index + 1) : layer.name)
                            .font(.system(size: 12, weight: selected || modified ? .semibold : .regular))
                            .lineLimit(1)
                            .truncationMode(.tail)
                            .foregroundStyle(layer.enabled || isolated ? .primary : .secondary)
                        Spacer(minLength: 2)
                        if isolated {
                            Image(systemName: "eye.fill")
                                .font(.system(size: 9))
                                .foregroundStyle(.orange)
                                .help(L10n.text("只看这一层"))
                                .accessibilityIdentifier("localMasks.layer.isolatedBadge.\(index)")
                        }
                        if layer.inverted {
                            Text(L10n.text("反相"))
                                .font(.system(size: 9, weight: .semibold))
                                .lineLimit(1)
                                .fixedSize()
                                .padding(.horizontal, 4)
                                .padding(.vertical, 1)
                                .background(Color.secondary.opacity(0.2), in: Capsule())
                        }
                    }
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .onTapGesture(count: 2) { beginRename(layer) }
                .accessibilityIdentifier("localMasks.layer.\(index)")
                .accessibilityAddTraits(selected ? .isSelected : [])
                .accessibilityValue(L10n.text(layer.enabled ? "已启用" : "已停用") + (modified ? ", " + L10n.text("已调整") : ""))
            }

            LocalMaskLayerTrailingControls(
                model: model,
                layer: layer,
                index: index,
                layerCount: layers.count,
                beginRename: beginRename
            )
        }
        .opacity(dimmedByIsolation ? 0.6 : 1.0)
        .padding(.horizontal, 6)
        .padding(.vertical, 5)
        .background(
            selected ? Color.yellow.opacity(0.14) : (isolated ? Color.orange.opacity(0.10) : Color.primary.opacity(0.04)),
            in: RoundedRectangle(cornerRadius: 6)
        )
        .overlay {
            if selected {
                RoundedRectangle(cornerRadius: 6).stroke(Color.yellow.opacity(0.55), lineWidth: 1)
            } else if isolated {
                RoundedRectangle(cornerRadius: 6).stroke(Color.orange.opacity(0.55), lineWidth: 1)
            }
        }
        .contextMenu {
            MaskLayerActionMenuItems(model: model, layer: layer, index: index)
        }
    }

    private func beginRename(_ layer: LocalMaskLayer) {
        if renamingLayerID == layer.id {
            commitRename(layer.id)
        } else {
            renameDraft = layer.name
            renamingLayerID = layer.id
        }
    }

    private func commitRename(_ layerID: String) {
        model.renameMaskLayer(id: layerID, name: renameDraft)
        renamingLayerID = nil
    }

    private func layerControlsSection(_ layer: LocalMaskLayer) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            ParameterRow(
                title: L10n.text("蒙版数量"),
                value: Binding(
                    get: { model.selectedMaskLayer?.amount ?? layer.amount },
                    set: { model.setMaskLayerAmount(id: layer.id, amount: $0) }
                ),
                range: 0...100,
                defaultValue: 100,
                unit: "%",
                precision: .standard,
                identifier: "localMasks.value.amount",
                onEditingChanged: model.setInteracting,
                externalResetRevision: resetVersion,
                compact: true
            )
            .id("layerAmount.\(layer.id).\(resetVersion)")
        }
    }

    private func componentsSection(_ layer: LocalMaskLayer) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 6) {
                Text(L10n.text("蒙版组件"))
                    .font(.system(size: 12, weight: .semibold))
                Spacer(minLength: 4)
                Text("\(layer.components.count)/\(LocalMaskLimits.maxComponentsPerLayer)")
                    .font(.caption2.monospacedDigit())
                    .foregroundStyle(.secondary)
                addComponentMenu(op: .add, label: "+", title: L10n.text("添加"), layer: layer, idSuffix: "add")
                addComponentMenu(op: .subtract, label: "−", title: L10n.text("减去"), layer: layer, idSuffix: "subtract")
                addComponentMenu(op: .intersect, label: "∩", title: L10n.text("交集"), layer: layer, idSuffix: "intersect")
            }

            if layer.components.isEmpty {
                Text(L10n.text("此图层暂无组件。使用 +、−、∩ 添加蒙版组件。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
            } else {
                VStack(spacing: 4) {
                    ForEach(Array(layer.components.enumerated()), id: \.element.id) { idx, comp in
                        componentRow(comp, index: idx, layerID: layer.id)
                    }
                }
            }
        }
    }

    private func addComponentMenu(
        op: LocalMaskBooleanOp,
        label: String,
        title: String,
        layer: LocalMaskLayer,
        idSuffix: String
    ) -> some View {
        Menu {
            ForEach(LocalMaskComponentKind.parametricCases, id: \.rawValue) { kind in
                Button {
                    _ = model.addMaskComponent(kind: kind, op: op, toLayerID: layer.id)
                } label: {
                    Label(EditorModel.componentKindTitle(kind), systemImage: EditorModel.componentKindSymbol(kind))
                }
            }
        } label: {
            Text(label)
                .font(.system(size: 11, weight: .semibold))
                .frame(minWidth: 20)
        }
        .menuStyle(.borderedButton)
        .controlSize(.small)
        .disabled(layer.components.count >= LocalMaskLimits.maxComponentsPerLayer)
        .help(title)
        .accessibilityLabel(title)
        .accessibilityIdentifier("localMasks.component.menu.\(idSuffix)")
    }

    private func componentRow(_ comp: LocalMaskComponent, index: Int, layerID: String) -> some View {
        let selected = comp.id == model.selectedMaskComponentID
        let modified = !comp.enabled || comp.inverted || comp.opacity < 100.0
        return HStack(spacing: 6) {
            MaskEnabledCheckbox(isOn: comp.enabled, help: L10n.text(comp.enabled ? "停用此组件" : "启用此组件")) {
                model.updateMaskComponent(layerID: layerID, componentID: comp.id) { $0.enabled.toggle() }
            }
            .accessibilityIdentifier("localMasks.component.enabled.\(index)")

            Button {
                model.closeObjectSelect()
                model.selectedMaskComponentID = comp.id
                if comp.kind != .luminanceRange && comp.kind != .colorRange {
                    model.cancelMaskRangeEyedropper()
                }
            } label: {
                HStack(spacing: 5) {
                    Text(opSymbol(comp.op))
                        .font(.system(size: 11, weight: .bold, design: .monospaced))
                        .foregroundStyle(opColor(comp.op))
                        .frame(width: 14)
                    Image(systemName: EditorModel.componentKindSymbol(comp.kind))
                        .font(.system(size: 11))
                    Text(EditorModel.componentKindTitle(comp.kind))
                        .font(.system(size: 11, weight: selected || modified ? .semibold : .regular))
                        .lineLimit(1)
                    if modified {
                        Image(systemName: "smallcircle.filled.circle")
                            .font(.system(size: 8))
                            .foregroundStyle(.yellow)
                            .accessibilityHidden(true)
                    }
                    Spacer(minLength: 2)
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("localMasks.component.\(index)")
            .accessibilityAddTraits(selected ? .isSelected : [])

            Menu {
                ForEach(LocalMaskBooleanOp.allCases, id: \.self) { op in
                    Button {
                        model.updateMaskComponent(layerID: layerID, componentID: comp.id) { $0.op = op }
                    } label: {
                        if comp.op == op {
                            Label(opTitle(op), systemImage: "checkmark")
                        } else {
                            Text(opTitle(op))
                        }
                    }
                }
            } label: {
                Text(opTitle(comp.op))
                    .font(.system(size: 10))
            }
            .menuStyle(.borderlessButton)
            .fixedSize()
            .accessibilityIdentifier("localMasks.component.op.\(index)")

            Button {
                model.updateMaskComponent(layerID: layerID, componentID: comp.id) { $0.inverted.toggle() }
            } label: {
                Image(systemName: "circle.lefthalf.filled")
                    .font(.system(size: 10))
                    .foregroundStyle(comp.inverted ? Color.yellow : .secondary)
            }
            .buttonStyle(.borderless)
            .help(L10n.text("反转组件"))
            .accessibilityIdentifier("localMasks.component.invert.\(index)")

            Button {
                model.deleteMaskComponent(layerID: layerID, componentID: comp.id)
            } label: {
                Image(systemName: "trash")
                    .font(.system(size: 10))
            }
            .buttonStyle(.borderless)
            .accessibilityIdentifier("localMasks.component.delete.\(index)")
        }
        .padding(.horizontal, 6)
        .padding(.vertical, 4)
        .background(selected ? Color.yellow.opacity(0.12) : Color.primary.opacity(0.03), in: RoundedRectangle(cornerRadius: 5))
    }

    private func componentOpacityRow(layer: LocalMaskLayer, component: LocalMaskComponent) -> some View {
        ParameterRow(
            title: L10n.text("组件不透明度"),
            value: Binding(
                get: { model.selectedMaskComponent?.opacity ?? component.opacity },
                set: { val in
                    model.updateMaskComponent(layerID: layer.id, componentID: component.id) { $0.opacity = val }
                }
            ),
            range: 0...100,
            defaultValue: 100,
            unit: "%",
            precision: .standard,
            identifier: "localMasks.component.value.opacity",
            onEditingChanged: model.setInteracting,
            externalResetRevision: resetVersion,
            compact: true
        )
        .id("compOpacity.\(component.id).\(resetVersion)")
    }

    @ViewBuilder
    private func componentParametersSection(layer: LocalMaskLayer, component: LocalMaskComponent) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(EditorModel.componentKindTitle(component.kind))
                .font(.system(size: 12, weight: .semibold))

            componentOpacityRow(layer: layer, component: component)

            switch component.payload {
            case .linear(let linear):
                ParameterRow(
                    title: L10n.text("羽化"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.linear.feather ?? linear.feather },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var lin = $0.linear; lin.feather = val; $0.linear = lin
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 100,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.linear.value.feather",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("linearFeather.\(component.id).\(resetVersion)")
                Text(L10n.text("在照片上拖动起点、终点或中点调整渐变。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)

            case .radial(let radial):
                ParameterRow(
                    title: L10n.text("羽化"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.radial.feather ?? radial.feather },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.radial; r.feather = val; $0.radial = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 50,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.radial.value.feather",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("radialFeather.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("中点"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.radial.midpoint ?? radial.midpoint },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.radial; r.midpoint = val; $0.radial = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 50,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.radial.value.midpoint",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("radialMidpoint.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("旋转角度"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.radial.rotationDeg ?? radial.rotationDeg },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.radial; r.rotationDeg = val; $0.radial = r
                            }
                        }
                    ),
                    range: -180...180,
                    defaultValue: 0,
                    unit: "°",
                    precision: .standard,
                    identifier: "localMasks.radial.value.rotation",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("radialRot.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("水平半径"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.radial.radiusX ?? radial.radiusX) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.radial; r.radiusX = val / 100.0; $0.radial = r
                            }
                        }
                    ),
                    range: 0.01...400.0,
                    defaultValue: 25.0,
                    unit: "%",
                    precision: .exposure,
                    identifier: "localMasks.radial.value.radiusX",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("radialRX.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("垂直半径"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.radial.radiusY ?? radial.radiusY) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.radial; r.radiusY = val / 100.0; $0.radial = r
                            }
                        }
                    ),
                    range: 0.01...400.0,
                    defaultValue: 25.0,
                    unit: "%",
                    precision: .exposure,
                    identifier: "localMasks.radial.value.radiusY",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("radialRY.\(component.id).\(resetVersion)")

            case .brush(let brush):
                MaskBrushToolControls(model: model, resetVersion: resetVersion)
                if model.maskBrushErase, layer.components.contains(where: { $0.kind == .raster }) {
                    Text(L10n.text("这里只擦除此画笔画过的区域。要擦除自动选区，请先选中图像蒙版组件。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("localMasks.brush.eraseHint")
                }

                HStack {
                    Text(L10n.format("笔画：%d / %d", brush.strokes.count, LocalMaskLimits.maxStrokesPerBrush))
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    Spacer()
                    Button(L10n.text("清除笔画")) {
                        model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                            $0.brush = LocalMaskBrush(strokes: [])
                        }
                    }
                    .controlSize(.small)
                    .disabled(brush.strokes.isEmpty)
                    .accessibilityIdentifier("localMasks.brush.clear")
                }

            case .luminanceRange(let lum):
                rangeEyedropperControls(idPrefix: "localMasks.lumRange")
                ParameterRow(
                    title: L10n.text("亮度下限"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.luminanceRange.low ?? lum.low) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.luminanceRange
                                r.low = min(r.high, max(0.0, val / 100.0))
                                $0.luminanceRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.lumRange.value.low",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("lumLow.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("亮度上限"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.luminanceRange.high ?? lum.high) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.luminanceRange
                                r.high = max(r.low, min(1.0, val / 100.0))
                                $0.luminanceRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 100,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.lumRange.value.high",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("lumHigh.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("暗部羽化"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.luminanceRange.lowFeather ?? lum.lowFeather) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.luminanceRange; r.lowFeather = val / 100.0; $0.luminanceRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 10,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.lumRange.value.lowFeather",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("lumLF.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("亮部羽化"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.luminanceRange.highFeather ?? lum.highFeather) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.luminanceRange; r.highFeather = val / 100.0; $0.luminanceRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 10,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.lumRange.value.highFeather",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("lumHF.\(component.id).\(resetVersion)")

            case .colorRange(let cr):
                HStack(spacing: 8) {
                    rangeEyedropperControls(idPrefix: "localMasks.colorRange")
                    Spacer(minLength: 4)
                    RoundedRectangle(cornerRadius: 4)
                        .fill(Color(hue: cr.srcHue / 360.0, saturation: cr.srcSaturation, brightness: cr.srcLuminance))
                        .frame(width: 28, height: 18)
                        .overlay(RoundedRectangle(cornerRadius: 4).stroke(Color.white.opacity(0.3), lineWidth: 1))
                }

                ParameterRow(
                    title: L10n.text("源色相"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.colorRange.srcHue ?? cr.srcHue },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.colorRange; r.srcHue = val; $0.colorRange = r
                            }
                        }
                    ),
                    range: 0...359.9,
                    defaultValue: 210,
                    unit: "°",
                    precision: .standard,
                    identifier: "localMasks.colorRange.value.srcHue",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("crHue.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("源饱和度"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.colorRange.srcSaturation ?? cr.srcSaturation) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.colorRange; r.srcSaturation = val / 100.0; $0.colorRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 50,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.colorRange.value.srcSat",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("crSat.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("源明亮度"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.colorRange.srcLuminance ?? cr.srcLuminance) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.colorRange; r.srcLuminance = val / 100.0; $0.colorRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 50,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.colorRange.value.srcLum",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("crLum.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("范围"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.colorRange.range ?? cr.range },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.colorRange; r.range = val; $0.colorRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 50,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.colorRange.value.range",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("crRange.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("色相范围"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.colorRange.hueRange ?? cr.hueRange },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.colorRange; r.hueRange = val; $0.colorRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 50,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.colorRange.value.hueRange",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("crHRange.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("饱和度范围"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.colorRange.satRange ?? cr.satRange },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.colorRange; r.satRange = val; $0.colorRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 50,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.colorRange.value.satRange",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("crSRange.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("明亮度范围"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.colorRange.lumRange ?? cr.lumRange },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.colorRange; r.lumRange = val; $0.colorRange = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 50,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.colorRange.value.lumRange",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("crLRange.\(component.id).\(resetVersion)")

            case .lowSatProtect(let lsp):
                ParameterRow(
                    title: L10n.text("饱和度阈值"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.lowSatProtect.threshold ?? lsp.threshold) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.lowSatProtect; r.threshold = val / 100.0; $0.lowSatProtect = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 35,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.lowSat.value.threshold",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("lspThresh.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("羽化"),
                    value: Binding(
                        get: { (model.selectedMaskComponent?.lowSatProtect.feather ?? lsp.feather) * 100.0 },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.lowSatProtect; r.feather = val / 100.0; $0.lowSatProtect = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 25,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.lowSat.value.feather",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("lspFeather.\(component.id).\(resetVersion)")

                ParameterRow(
                    title: L10n.text("保护强度"),
                    value: Binding(
                        get: { model.selectedMaskComponent?.lowSatProtect.strength ?? lsp.strength },
                        set: { val in
                            model.updateMaskComponent(layerID: layer.id, componentID: component.id) {
                                var r = $0.lowSatProtect; r.strength = val; $0.lowSatProtect = r
                            }
                        }
                    ),
                    range: 0...100,
                    defaultValue: 100,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.lowSat.value.strength",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("lspStrength.\(component.id).\(resetVersion)")

            case .raster(let raster):
                ParameterRow(
                    title: L10n.text("边缘羽化"),
                    value: Binding(
                        get: {
                            guard case .raster(let current)? = model.selectedMaskComponent?.payload else { return raster.feather }
                            return current.feather
                        },
                        set: { model.setImageMaskFeather(layerID: layer.id, componentID: component.id, feather: $0) }
                    ),
                    range: LocalMaskLimits.rasterFeatherRange,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.raster.value.feather",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                .id("rasterFeather.\(component.id).\(resetVersion)")

                Divider()
                Text(L10n.text("手动修改选区"))
                    .font(.system(size: 12, weight: .semibold))
                Text(L10n.text("在照片上涂抹即可修改选区：绘制会加入，擦除会去掉。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                if model.imageMaskBrushIsFull {
                    Label(L10n.text("手动笔画已达上限。请先删除不需要的画笔组件。"), systemImage: "exclamationmark.triangle")
                        .font(.caption)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("localMasks.raster.brushFull")
                }
                MaskBrushToolControls(model: model, resetVersion: resetVersion)
            }
        }
    }

    @ViewBuilder
    private func rangeEyedropperControls(idPrefix: String) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Button {
                model.maskRangeEyedropperNotice = nil
                model.maskRangeEyedropperEnabled.toggle()
            } label: {
                Label(L10n.text("吸管取样"), systemImage: "eyedropper")
                    .font(.system(size: 11, weight: model.maskRangeEyedropperEnabled ? .semibold : .regular))
            }
            .buttonStyle(.bordered)
            .controlSize(.small)
            .tint(model.maskRangeEyedropperEnabled ? .yellow : .secondary)
            .disabled(model.result == nil || model.maskRangeEyedropperSampling)
            .accessibilityIdentifier("\(idPrefix).eyedropper")

            if model.maskRangeEyedropperSampling {
                Text(L10n.text("正在取色…"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
            } else if let notice = model.maskRangeEyedropperNotice {
                Text(notice)
                    .font(.caption)
                    .foregroundStyle(.secondary)
            } else if model.maskRangeEyedropperEnabled {
                Text(L10n.text("点击照片取样（基于 Stage 4 线性色彩），按 Esc 取消。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        }
    }

    private func localAdjustmentsSection(_ layer: LocalMaskLayer) -> some View {
        let adj = layer.adjustments
        let lightChanged = adj.exposureEv != 0 || adj.contrast != 0 || adj.highlights != 0 ||
            adj.shadows != 0 || adj.whitePoint != 0 || adj.blackPoint != 0
        let curveChanged = adj.toneCurve.mode == .custom && !adj.toneCurve.isIdentity
        let colorChanged = adj.temperature != 0 || adj.tint != 0 || adj.saturation != 0 || adj.hueShift != 0
        let effectsChanged = adj.texture != 0 || adj.clarity != 0 || adj.dehaze != 0
        let detailChanged = adj.sharpening != 0 || adj.denoise != 0

        return VStack(alignment: .leading, spacing: 8) {
            HStack {
                HStack(spacing: 4) {
                    Text(L10n.text("局部调整"))
                        .font(.system(size: 12, weight: .semibold))
                    if adj.isActive {
                        Image(systemName: "smallcircle.filled.circle")
                            .font(.system(size: 9))
                            .foregroundStyle(.yellow)
                            .accessibilityLabel(L10n.text("已调整"))
                    }
                }
                Spacer()
                Button(L10n.text("重置局部调整")) {
                    model.resetMaskLayerAdjustments(layerID: layer.id)
                }
                .controlSize(.small)
                .disabled(!adj.isActive)
                .accessibilityIdentifier("localMasks.adjustments.reset")
            }
            if !layer.enabled { MaskLayerDisabledNotice { model.toggleMaskLayerEnabled(id: layer.id) } }
            disclosureGroup(L10n.text("光线"), changed: lightChanged, open: $showAdjustmentsLight) {
                ParameterRow(
                    title: L10n.text("曝光"),
                    value: adjBinding(layerID: layer.id, \.exposureEv),
                    range: -4...4,
                    defaultValue: 0,
                    unit: "EV",
                    precision: .exposure,
                    identifier: "localMasks.adj.exposure",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("对比度"),
                    value: adjPercentBinding(layerID: layer.id, \.contrast),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.contrast",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("高光"),
                    value: Binding(
                        get: { -(model.selectedMaskLayer?.adjustments.highlights ?? 0) * 100.0 },
                        set: { val in
                            model.updateMaskLayerAdjustments(layerID: layer.id) { $0.highlights = -val / 100.0 }
                        }
                    ),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.highlights",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("阴影"),
                    value: adjPercentBinding(layerID: layer.id, \.shadows),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.shadows",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("白场"),
                    value: adjPercentBinding(layerID: layer.id, \.whitePoint),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.whitePoint",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("黑场"),
                    value: adjPercentBinding(layerID: layer.id, \.blackPoint),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.blackPoint",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
            }

            disclosureGroup(L10n.text("曲线"), changed: curveChanged, open: $showAdjustmentsCurve) {
                localToneCurveEditor(layer: layer)
            }

            disclosureGroup(L10n.text("颜色"), changed: colorChanged, open: $showAdjustmentsColor) {
                ParameterRow(
                    title: L10n.text("色温"),
                    value: adjBinding(layerID: layer.id, \.temperature),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "",
                    precision: .standard,
                    identifier: "localMasks.adj.temperature",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("色调"),
                    value: adjBinding(layerID: layer.id, \.tint),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "",
                    precision: .standard,
                    identifier: "localMasks.adj.tint",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("饱和度"),
                    value: adjPercentBinding(layerID: layer.id, \.saturation),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.saturation",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("色相偏移"),
                    value: adjBinding(layerID: layer.id, \.hueShift),
                    range: -180...180,
                    defaultValue: 0,
                    unit: "°",
                    precision: .standard,
                    identifier: "localMasks.adj.hueShift",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
            }

            disclosureGroup(L10n.text("效果"), changed: effectsChanged, open: $showAdjustmentsEffects) {
                ParameterRow(
                    title: L10n.text("纹理"),
                    value: adjPercentBinding(layerID: layer.id, \.texture),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.texture",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("清晰度"),
                    value: adjPercentBinding(layerID: layer.id, \.clarity),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.clarity",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("去朦胧"),
                    value: adjPercentBinding(layerID: layer.id, \.dehaze),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.dehaze",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
            }

            disclosureGroup(L10n.text("细节"), changed: detailChanged, open: $showAdjustmentsDetail) {
                ParameterRow(
                    title: L10n.text("锐化"),
                    value: adjPercentBinding(layerID: layer.id, \.sharpening),
                    range: -100...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.sharpening",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
                ParameterRow(
                    title: L10n.text("降噪"),
                    value: adjPercentBinding(layerID: layer.id, \.denoise),
                    range: 0...100,
                    defaultValue: 0,
                    unit: "%",
                    precision: .standard,
                    identifier: "localMasks.adj.denoise",
                    onEditingChanged: model.setInteracting,
                    externalResetRevision: resetVersion,
                    compact: true
                )
            }
        }
        .id("localAdj.\(layer.id).\(resetVersion)")
    }

    private func localToneCurveEditor(layer: LocalMaskLayer) -> some View {
        let currentShape = model.selectedMaskLayer?.adjustments.toneCurve ?? layer.adjustments.toneCurve
        let curveBinding = Binding<ToneCurveSettings>(
            get: {
                let shape = model.selectedMaskLayer?.adjustments.toneCurve ?? layer.adjustments.toneCurve
                return ToneCurveSettings(mode: shape.mode, points: shape.points)
            },
            set: { next in
                let incoming = next.master
                if incoming.mode == .legacy || (incoming.points.count == 2 && incoming.isIdentity) {
                    model.updateMaskLayerAdjustments(layerID: layer.id) {
                        $0.toneCurve = ToneCurveShape()
                    }
                    return
                }
                let shape = ToneCurveShape(mode: .custom, points: incoming.points)
                guard shape.isValid else { return }
                model.updateMaskLayerAdjustments(layerID: layer.id) {
                    $0.toneCurve = shape
                }
            }
        )
        let isCurveModified = currentShape.mode == .custom && !currentShape.isIdentity
        let resetMaskCurve: () -> Void = {
            model.cancelAdjustmentInteraction()
            guard model.selectedMaskLayerID == layer.id,
                  !model.settings.isHDREditing,
                  ParameterValueField.commitPendingInputs(),
                  isCurveModified else { return }
            model.setInteracting(true)
            model.updateMaskLayerAdjustments(layerID: layer.id) {
                $0.toneCurve = ToneCurveShape()
            }
            curveSelectedPoint = nil
            model.setInteracting(false)
        }
        return VStack(alignment: .leading, spacing: 8) {
            ToneCurveCanvas(
                value: curveBinding,
                selectedPoint: $curveSelectedPoint,
                scope: "localMask.\(layer.id)",
                channel: .rgb,
                showSplitMarkers: false,
                allowsPointEditing: true,
                isLocalMask: true,
                histogramCurves: model.result?.histogramCurves ?? .empty,
                hoverNormalizedX: $curveHoverX,
                canResetChannel: { isCurveModified },
                onResetChannel: resetMaskCurve,
                isCurrent: { model.selectedMaskLayerID == layer.id && !model.settings.isHDREditing },
                canChange: { !model.settings.isHDREditing },
                prepareEditing: ParameterValueField.commitPendingInputs,
                onEditingChanged: model.setInteracting,
                onCancelled: model.cancelAdjustmentInteraction
            )
            .aspectRatio(1, contentMode: .fit)
            .frame(maxWidth: 340)
            .fixedSize(horizontal: false, vertical: true)
            .help(L10n.text("点击曲线添加或拖动控制点；按住 Option 慢速微调；双击、拖出画布或按 Delete 删除控制点。"))

            MacToneCurveCoordinateBar(
                shape: currentShape,
                selectedPoint: $curveSelectedPoint,
                hoverX: curveHoverX,
                sampledCurve: curveBinding.wrappedValue.sampledDisplayPoints(channel: .rgb, includeParametric: false),
                usesExposureStops: false,
                scope: "localMask.\(layer.id)",
                isCurrent: { model.selectedMaskLayerID == layer.id && !model.settings.isHDREditing },
                onEditingChanged: model.setInteracting,
                onUpdateShape: { updated in
                    if updated.points.count == 2 && updated.isIdentity {
                        model.updateMaskLayerAdjustments(layerID: layer.id) {
                            $0.toneCurve = ToneCurveShape()
                        }
                    } else if updated.isValid {
                        model.updateMaskLayerAdjustments(layerID: layer.id) {
                            $0.toneCurve = updated
                        }
                    }
                }
            )
        }
    }

    private func disclosureGroup<Content: View>(
        _ title: String,
        changed: Bool,
        open: Binding<Bool>,
        @ViewBuilder content: () -> Content
    ) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            Button {
                open.wrappedValue.toggle()
            } label: {
                HStack(spacing: 6) {
                    Image(systemName: open.wrappedValue ? "chevron.down" : "chevron.right")
                        .font(.system(size: 9, weight: .semibold))
                        .foregroundStyle(.secondary)
                        .frame(width: 10)
                    Text(title)
                        .font(.system(size: 11, weight: .semibold))
                    Spacer()
                    if changed {
                        Image(systemName: "smallcircle.filled.circle")
                            .font(.system(size: 8))
                            .foregroundStyle(.yellow)
                    }
                }
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            if open.wrappedValue {
                content()
            }
        }
    }

    private func adjBinding(layerID: String, _ path: WritableKeyPath<LocalMaskAdjustments, Double>) -> Binding<Double> {
        Binding(
            get: { model.selectedMaskLayer?.adjustments[keyPath: path] ?? 0.0 },
            set: { val in
                model.updateMaskLayerAdjustments(layerID: layerID) { $0[keyPath: path] = val }
            }
        )
    }

    private func adjPercentBinding(layerID: String, _ path: WritableKeyPath<LocalMaskAdjustments, Double>) -> Binding<Double> {
        Binding(
            get: { (model.selectedMaskLayer?.adjustments[keyPath: path] ?? 0.0) * 100.0 },
            set: { val in
                model.updateMaskLayerAdjustments(layerID: layerID) { $0[keyPath: path] = val / 100.0 }
            }
        )
    }

    private func opSymbol(_ op: LocalMaskBooleanOp) -> String {
        switch op {
        case .add: return "+"
        case .subtract: return "−"
        case .intersect: return "∩"
        }
    }

    private func opColor(_ op: LocalMaskBooleanOp) -> Color {
        switch op {
        case .add: return .green
        case .subtract: return .orange
        case .intersect: return .cyan
        }
    }

    private func opTitle(_ op: LocalMaskBooleanOp) -> String {
        switch op {
        case .add: return L10n.text("添加")
        case .subtract: return L10n.text("减去")
        case .intersect: return L10n.text("交集")
        }
    }
}
