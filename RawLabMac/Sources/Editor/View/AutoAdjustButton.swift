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
            HStack(spacing: 4) {
                if model.autoAdjusting {
                    ProgressView()
                        .controlSize(.mini)
                }
                Text(L10n.text("自动"))
            }
        }
        .buttonStyle(.bordered)
        .controlSize(.small)
        .tint(.secondary)
        .fixedSize()
        .disabled(!model.canAutoAdjust)
        .help(helpText)
        .accessibilityLabel(L10n.text("自动调整"))
        .accessibilityValue(model.autoAdjusting ? L10n.text("正在自动调整…") : "")
        .accessibilityHint(disabledReason ?? "")
        .accessibilityIdentifier("inspector.autoAdjust")
    }
}
