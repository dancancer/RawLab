import RawLabKit
import SwiftUI

struct AutoAdjustButton: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var model: EditorModel

    var body: some View {
        let _ = localizationLocale
        let disabledReason = model.autoAdjustDisabledReason
        let helpText: String = {
            if model.autoAdjusting { return L10n.text("正在自动调整…") }
            if let disabledReason { return disabledReason }
            return L10n.text("自动调整")
        }()
        Button(action: model.autoAdjust) {
            // 计算时在原位用小转圈盖住图标，隐藏图标但不移出布局，避免按钮宽度跳动。
            Image(systemName: "wand.and.stars")
                .opacity(model.autoAdjusting ? 0 : 1)
                .overlay {
                    if model.autoAdjusting {
                        ProgressView()
                            .controlSize(.mini)
                    }
                }
        }
        .buttonStyle(.borderless)
        .disabled(!model.canAutoAdjust)
        .help(helpText)
        .accessibilityLabel(L10n.text("自动调整"))
        .accessibilityValue(model.autoAdjusting ? L10n.text("正在自动调整…") : "")
        .accessibilityHint(disabledReason ?? "")
        .accessibilityIdentifier("inspector.autoAdjust")
    }
}
