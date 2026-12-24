import RawLabKit
import SwiftUI

/// 画笔的共用选项：画笔组件和图像蒙版的手动涂抹都用它。
struct MaskBrushToolControls: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel
    let resetVersion: Int

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            Picker(L10n.text("画笔模式"), selection: $model.maskBrushErase) {
                Text(L10n.text("绘制")).tag(false)
                Text(L10n.text("擦除")).tag(true)
            }
            .pickerStyle(.segmented)
            .controlSize(.small)
            .accessibilityIdentifier("localMasks.brush.erase")

            Toggle(L10n.text("自动蒙版（边缘感知）"), isOn: $model.maskBrushAutoMask)
                .controlSize(.small)
                .accessibilityIdentifier("localMasks.brush.autoMask")

            ParameterRow(
                title: L10n.text("画笔大小"),
                value: Binding(
                    get: { model.maskBrushRadius * 100.0 },
                    set: { model.maskBrushRadius = $0 / 100.0 }
                ),
                range: 0.05...50.0,
                defaultValue: 3.0,
                unit: "%",
                precision: .exposure,
                identifier: "localMasks.brush.value.radius",
                externalResetRevision: resetVersion,
                compact: true
            )

            ParameterRow(
                title: L10n.text("羽化"),
                value: $model.maskBrushFeather,
                range: 0...100,
                defaultValue: 50,
                unit: "%",
                precision: .standard,
                identifier: "localMasks.brush.value.feather",
                externalResetRevision: resetVersion,
                compact: true
            )

            ParameterRow(
                title: L10n.text("流量"),
                value: $model.maskBrushFlow,
                range: 0...100,
                defaultValue: 100,
                unit: "%",
                precision: .standard,
                identifier: "localMasks.brush.value.flow",
                externalResetRevision: resetVersion,
                compact: true
            )

            ParameterRow(
                title: L10n.text("浓度"),
                value: $model.maskBrushDensity,
                range: 0...100,
                defaultValue: 100,
                unit: "%",
                precision: .standard,
                identifier: "localMasks.brush.value.density",
                externalResetRevision: resetVersion,
                compact: true
            )
        }
    }
}

/// 启用或停用图层、组件。这里不用眼睛图标，因为它会被理解成只隐藏蒙版区域。
struct MaskEnabledCheckbox: View {
    let isOn: Bool
    let help: String
    let toggle: () -> Void

    var body: some View {
        Toggle("", isOn: Binding(get: { isOn }, set: { _ in toggle() }))
            .toggleStyle(.checkbox)
            .labelsHidden()
            .controlSize(.mini)
            .help(help)
            .accessibilityLabel(help)
    }
}

struct MaskLayerDisabledNotice: View {
    let enable: () -> Void

    var body: some View {
        HStack(spacing: 6) {
            Label(L10n.text("此图层已停用，调整不会生效。"), systemImage: "exclamationmark.triangle")
                .font(.caption)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 4)
            Button(L10n.text("启用"), action: enable)
                .controlSize(.small)
                .accessibilityIdentifier("localMasks.adjustments.enableLayer")
        }
    }
}
