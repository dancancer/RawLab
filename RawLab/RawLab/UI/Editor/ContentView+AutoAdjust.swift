import RawLabKit
import SwiftUI

extension ContentView {
    var autoAdjustButton: some View {
        let disabledReason = viewModel.autoAdjustDisabledReason(for: settings)
        let busyOrUnavailable = !viewModel.hasImage || editorBusy || coordinator.autoAdjusting ||
            viewModel.previewRendering || viewModel.previewResizePending ||
            viewModel.quickPresetState.isPreparing
        let dimmed = disabledReason != nil
        return Button {
            if let reason = disabledReason {
                coordinator.showToolNotice(reason)
            } else {
                autoAdjust()
            }
        } label: {
            Image(systemName: "wand.and.stars")
                .font(.system(size: 19))
                .opacity(coordinator.autoAdjusting ? 0 : (dimmed ? 0.38 : 1))
                .overlay {
                    if coordinator.autoAdjusting {
                        ProgressView()
                            .tint(.white)
                            .controlSize(.small)
                    }
                }
                .frame(width: 44, height: 44)
                .contentShape(Rectangle())
        }
        .disabled(busyOrUnavailable)
        .accessibilityLabel(L10n.text("自动调整"))
        .accessibilityValue(coordinator.autoAdjusting ? L10n.text("正在自动调整…") : "")
        .accessibilityHint(disabledReason ?? "")
        .accessibilityIdentifier("editor.autoAdjust")
    }

    func autoAdjust() {
        guard !toolWorkspaceOpen, !viewModel.quickPresetsVisible,
              viewModel.hasImage, !coordinator.autoAdjusting, !editorBusy else { return }
        if let reason = viewModel.autoAdjustDisabledReason(for: settings) {
            coordinator.showToolNotice(reason)
            return
        }
        let snapshot = settings
        let revision = settingsRevision
        let sourceRevision = viewModel.sourceRevision
        coordinator.autoAdjusting = true
        let started = viewModel.runAutoAdjust(
            settings: snapshot,
            canCommit: {
                !toolWorkspaceOpen &&
                !viewModel.quickPresetsVisible &&
                !editorBusy &&
                viewModel.sourceRevision == sourceRevision &&
                settingsRevision == revision &&
                settings == snapshot
            },
            onApply: { updated in
                settings = updated
            },
            onComplete: {
                coordinator.autoAdjusting = false
            }
        )
        if !started {
            coordinator.autoAdjusting = false
        }
    }
}
