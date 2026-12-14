import RawLabKit
import SwiftUI

extension ContentView {
    @ViewBuilder var adjustmentTransferMenu: some View {
        Button(L10n.text("我的预设"), action: showQuickPresets)
            .accessibilityIdentifier("preset.library.open")
        Button(L10n.text("调色快照")) {
            coordinator.showingSnapshots = true
        }
        .disabled(!viewModel.hasImage || editorBusy)
        .accessibilityIdentifier("snapshot.library.open")
        Button(L10n.text("复制调整")) { requestAdjustmentAction(.copy) }
            .disabled(!viewModel.hasImage || !viewModel.isLookAvailable(for: settings))
            .accessibilityIdentifier("adjustment.copy.open")
        Button(L10n.text("粘贴调整")) { requestAdjustmentAction(.paste) }
            .disabled(viewModel.adjustmentSession?.clipboard == nil).accessibilityIdentifier("adjustment.paste.open")
        Button(L10n.text("本次会话历史")) { requestAdjustmentAction(.history) }
            .accessibilityIdentifier("adjustment.history.open")
    }

    func showQuickPresets() { coordinator.showQuickPresets() }
    func closeQuickPresets() { coordinator.closeQuickPresets() }

    func undoQuickPreset() {
        cancelSliderInteraction()
        viewModel.undoQuickPreset(settings: settings)
    }

    func queuePresetAction(_ action: IOSAdjustmentAction) { coordinator.queuePresetAction(action) }
    func finishAdjustmentSheet() { coordinator.finishAdjustmentSheet() }
    func requestAdjustmentAction(_ action: IOSAdjustmentAction) { coordinator.requestAdjustmentAction(action) }
    func continueAdjustmentAction() { coordinator.continueAdjustmentAction() }
}
