import RawLabKit
import SwiftUI

/// “只看这一层”开启时显示在图层列表上方的提示条。
struct MaskLayerIsolationBanner: View {
    @Environment(\.locale) private var localizationLocale
    let layerName: String
    let showAll: () -> Void

    var body: some View {
        let _ = localizationLocale
        HStack(spacing: 6) {
            Image(systemName: "eye.fill")
                .font(.system(size: 10))
                .foregroundStyle(.orange)
                .accessibilityHidden(true)
            Text(L10n.format("只显示“%@”这一层的效果", layerName))
                .font(.caption)
                .foregroundStyle(.primary)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 4)
            Button(L10n.text("显示全部"), action: showAll)
                .buttonStyle(.bordered)
                .controlSize(.mini)
                .fixedSize()
                .accessibilityIdentifier("localMasks.isolate.showAll")
        }
        .padding(.horizontal, 8)
        .padding(.vertical, 6)
        .background(Color.orange.opacity(0.14), in: RoundedRectangle(cornerRadius: 6))
        .overlay(
            RoundedRectangle(cornerRadius: 6)
                .stroke(Color.orange.opacity(0.45), lineWidth: 1)
        )
        .accessibilityIdentifier("localMasks.isolate.banner")
    }
}

/// 图层行“⋯”按钮菜单与右键菜单共用的操作项。
struct MaskLayerActionMenuItems: View {
    @Environment(\.locale) private var localizationLocale
    let model: EditorModel
    let layer: LocalMaskLayer
    let index: Int

    var body: some View {
        let _ = localizationLocale
        Button(L10n.text("复制图层")) {
            _ = model.duplicateMaskLayer(id: layer.id, invert: false)
        }
        .disabled(!model.canDuplicateMaskLayer)
        .accessibilityIdentifier("localMasks.layer.duplicate.\(index)")

        Button(L10n.text("复制并反转")) {
            _ = model.duplicateMaskLayer(id: layer.id, invert: true)
        }
        .disabled(!model.canDuplicateMaskLayer)
        .accessibilityIdentifier("localMasks.layer.duplicateInvert.\(index)")

        Divider()

        Button {
            model.toggleIsolateMaskLayer(id: layer.id)
        } label: {
            if model.activeIsolatedMaskLayerID == layer.id {
                Label(L10n.text("只看这一层"), systemImage: "checkmark")
            } else {
                Text(L10n.text("只看这一层"))
            }
        }
        .accessibilityIdentifier("localMasks.layer.isolate.\(index)")
    }
}

/// 图层行右侧的 5 个原有按钮与“⋯”菜单按钮。
struct LocalMaskLayerTrailingControls: View {
    @Environment(\.locale) private var localizationLocale
    let model: EditorModel
    let layer: LocalMaskLayer
    let index: Int
    let layerCount: Int
    let beginRename: (LocalMaskLayer) -> Void

    var body: some View {
        let _ = localizationLocale
        HStack(spacing: 3) {
            Button { beginRename(layer) } label: { Image(systemName: "pencil").font(.system(size: 10)) }
                .buttonStyle(.borderless).help(L10n.text("重命名图层"))
                .accessibilityIdentifier("localMasks.layer.rename.\(index)")

            Button { model.toggleMaskLayerInverted(id: layer.id) } label: {
                Image(systemName: "circle.lefthalf.filled").font(.system(size: 11))
                    .foregroundStyle(layer.inverted ? Color.yellow : .secondary)
            }
            .buttonStyle(.borderless).help(L10n.text("反转蒙版"))
            .accessibilityIdentifier("localMasks.layer.invert.\(index)")

            Button { model.moveMaskLayer(id: layer.id, delta: -1) } label: { Image(systemName: "chevron.up").font(.system(size: 10)) }
                .buttonStyle(.borderless).disabled(index == 0).help(L10n.text("上移图层"))
                .accessibilityIdentifier("localMasks.layer.up.\(index)")

            Button { model.moveMaskLayer(id: layer.id, delta: 1) } label: { Image(systemName: "chevron.down").font(.system(size: 10)) }
                .buttonStyle(.borderless).disabled(index >= layerCount - 1).help(L10n.text("下移图层"))
                .accessibilityIdentifier("localMasks.layer.down.\(index)")

            Button { model.deleteMaskLayer(id: layer.id) } label: { Image(systemName: "trash").font(.system(size: 10)) }
                .buttonStyle(.borderless).help(L10n.text("删除图层"))
                .accessibilityIdentifier("localMasks.layer.delete.\(index)")

            Menu {
                MaskLayerActionMenuItems(model: model, layer: layer, index: index)
            } label: {
                Image(systemName: "ellipsis").font(.system(size: 11))
            }
            .menuStyle(.borderlessButton)
            .menuIndicator(.hidden)
            .fixedSize()
            .help(L10n.text("更多图层操作"))
            .accessibilityLabel(L10n.text("更多图层操作"))
            .accessibilityIdentifier("localMasks.layer.more.\(index)")
        }
    }
}
