import RawLabKit
import SwiftUI

/// “选择主体”的状态和操作，由编辑页面传给蒙版面板。
struct IOSSubjectMaskInput {
    let selecting: Bool
    let available: Bool
    let failure: SubjectMaskFailure?
    var selectsOnlyObjects = false
    let select: () -> Void
    let cancel: () -> Void
}

struct IOSSubjectMaskButton: View {
    let input: IOSSubjectMaskInput

    var body: some View {
        Button(action: input.select) {
            Label(L10n.text("选择主体"), systemImage: "person.and.background.dotted")
                .font(.caption.weight(.semibold))
                .padding(.horizontal, 10)
                .frame(minWidth: 44, minHeight: 36)
        }
        .buttonStyle(.bordered)
        .tint(.yellow)
        .frame(minWidth: 44, minHeight: 44)
        .contentShape(Rectangle())
        .disabled(!input.available)
        .accessibilityIdentifier("localMask.selectSubject")
    }
}

/// 识别中显示进度和取消，失败时说明原因；其余时候不占位置。
struct IOSSubjectMaskStatus: View {
    let input: IOSSubjectMaskInput

    private func message(for failure: SubjectMaskFailure) -> String {
        if failure == .outdated, input.selectsOnlyObjects {
            return ObjectSelectState.Notice.photoChanged.text
        }
        return failure.message(unsupportedDevice: L10n.text("此设备不支持选择主体。"))
    }

    var body: some View {
        if input.selecting {
            HStack(spacing: 8) {
                ProgressView()
                Text(L10n.text("正在识别主体…"))
                    .font(.caption)
                    .accessibilityIdentifier("localMask.selectSubject.progress")
                Spacer(minLength: 4)
                Button(L10n.text("取消"), action: input.cancel)
                    .buttonStyle(EditorCompactActionStyle())
                    .accessibilityIdentifier("localMask.selectSubject.cancel")
            }
            .padding(.horizontal, 12)
        } else if let failure = input.failure {
            Text(message(for: failure))
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.horizontal, 12)
                .accessibilityIdentifier("localMask.selectSubject.notice")
        }
    }
}

struct IOSMaskLayerDisabledNotice: View {
    let enable: () -> Void

    var body: some View {
        HStack(spacing: 8) {
            Label(L10n.text("此图层已停用，调整不会生效。"), systemImage: "exclamationmark.triangle")
                .font(.caption)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("localMask.layer.disabledNotice")
            Spacer(minLength: 4)
            Button(L10n.text("启用"), action: enable)
                .buttonStyle(EditorCompactActionStyle(selected: true))
                .accessibilityIdentifier("localMask.layer.enable")
        }
        .padding(.horizontal, 12)
    }
}

/// 图像蒙版自己的选项。下面的画笔选项由面板接在后面，与画笔选区共用。
struct IOSImageMaskControls: View {
    @Binding var feather: Double
    let brushIsFull: Bool
    let onEditingChanged: (Bool) -> Void

    var body: some View {
        AdjustmentControl(
            title: L10n.text("边缘羽化"),
            value: $feather,
            range: LocalMaskLimits.rasterFeatherRange,
            step: 1,
            defaultValue: 0,
            unit: "%",
            formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
            identifier: "localMask.raster.feather",
            compactNumber: true,
            compactDecimals: 0,
            onEditingChanged: onEditingChanged
        )
        VStack(alignment: .leading, spacing: 4) {
            Text(L10n.text("手动修改选区"))
                .font(.caption.weight(.semibold))
            Text(L10n.text("在照片上涂抹即可修改选区：绘制会加入，擦除会去掉。"))
                .font(.caption)
                .foregroundStyle(.secondary)
            if brushIsFull {
                Label(L10n.text("手动笔画已达上限。请先删除不需要的画笔组件。"), systemImage: "exclamationmark.triangle")
                    .font(.caption)
                    .accessibilityIdentifier("localMask.raster.brushFull")
            }
        }
        .fixedSize(horizontal: false, vertical: true)
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.horizontal, 12)
    }
}

/// 选中手动画笔时擦除碰不到识别出的选区，看上去像没反应，所以放在画笔选项上面说明。
struct IOSBrushEraseHint: View {
    var body: some View {
        Text(L10n.text("这里只擦除此画笔画过的区域。要擦除自动选区，请先选中图像蒙版组件。"))
            .font(.caption)
            .foregroundStyle(.secondary)
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, 12)
            .accessibilityIdentifier("localMask.brush.eraseHint")
    }
}

/// 画笔的共用选项：画笔选区和图像蒙版的手动涂抹都用它。
struct IOSMaskBrushControls<Accessory: View>: View {
    @Binding var radius: Double
    @Binding var feather: Double
    @Binding var flow: Double
    @Binding var density: Double
    @Binding var autoMask: Bool
    @Binding var erase: Bool
    @ViewBuilder let accessory: Accessory

    var body: some View {
        VStack(spacing: 6) {
            HStack(spacing: 8) {
                Picker(L10n.text("画笔模式"), selection: $erase) {
                    Text(L10n.text("绘制")).tag(false)
                    Text(L10n.text("擦除")).tag(true)
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .accessibilityIdentifier("localMask.brush.mode")

                Button {
                    autoMask.toggle()
                } label: {
                    Text(L10n.text("自动蒙版"))
                }
                .buttonStyle(EditorCompactActionStyle(selected: autoMask))
                .accessibilityIdentifier("localMask.brush.autoMask")

                accessory
            }
            .padding(.horizontal, 12)

            AdjustmentControl(
                title: L10n.text("画笔大小"),
                value: $radius,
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
            percent(L10n.text("羽化"), $feather, defaultValue: 50, id: "feather")
            percent(L10n.text("流量"), $flow, defaultValue: 100, id: "flow")
            percent(L10n.text("浓度"), $density, defaultValue: 100, id: "density")
        }
    }

    private func percent(_ title: String, _ value: Binding<Double>, defaultValue: Double, id: String) -> some View {
        AdjustmentControl(
            title: title,
            value: value,
            range: LocalMaskLimits.percentRange,
            step: 1,
            defaultValue: defaultValue,
            unit: "%",
            formatter: { String(format: "%.0f", locale: L10n.locale, $0) },
            identifier: "localMask.brush.\(id)",
            compactNumber: true,
            compactDecimals: 0,
            onEditingChanged: { _ in }
        )
    }
}
