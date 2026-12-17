import RawLabKit
import SwiftUI

extension EditorView {
    @ViewBuilder
    var agentCanvasOverlayBanners: some View {
        VStack(spacing: 6) {
            if model.agentController.isTakeoverActive {
                AgentTakeoverStatusBar(controller: model.agentController)
                    .padding(.horizontal, 12)
            } else if let banner = model.agentController.recentAgentEditBanner,
                      let file = model.file,
                      model.canonicalSnapshotPhotoKey(file) == banner.photoPath {
                RecentAgentEditBannerView(
                    banner: banner,
                    onRestore: { _ = model.restoreBeforeAgentEdit() },
                    onDismiss: { model.agentController.dismissRecentEditBanner() }
                )
                .padding(.horizontal, 12)
            }
        }
    }

    @ViewBuilder
    var agentAssistantSidebarPane: some View {
        if model.file != nil && model.agentController.assistantSidebarOpen {
            Divider()
            DarkroomAssistantView(model: model, seededProposalForPreview: seededAssistantProposal)
                .frame(width: 316)
        }
    }
}

struct AgentModalsViewModifier: ViewModifier {
    @Bindable var controller: AgentSessionController

    func body(content: Content) -> some View {
        content
            .sheet(item: Binding(
                get: { controller.pendingTakeoverConfirmation },
                set: { next in
                    if next == nil && controller.pendingTakeoverConfirmation != nil {
                        controller.resolveTakeoverConfirmation(allowed: false)
                    }
                }
            )) { prompt in
                AgentTakeoverConfirmationSheet(prompt: prompt) { allowed in
                    controller.resolveTakeoverConfirmation(allowed: allowed)
                }
            }
            .sheet(item: Binding(
                get: { controller.pendingCloudUploadConsent },
                set: { next in
                    if next == nil && controller.pendingCloudUploadConsent != nil {
                        controller.resolveCloudUploadConsent(allowed: false)
                    }
                }
            )) { prompt in
                AgentCloudConsentSheet(prompt: prompt) { allowed in
                    controller.resolveCloudUploadConsent(allowed: allowed)
                }
            }
    }
}
