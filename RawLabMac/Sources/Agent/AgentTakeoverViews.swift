import RawLabKit
import SwiftUI

struct AgentTakeoverStatusBar: View {
    @Bindable var controller: AgentSessionController
    @State private var showStepDetails = false

    private var sourceBadgeText: String {
        switch controller.activeSourceKind ?? .agentAssistant {
        case .agentMCP: return "MCP"
        case .agentCLI: return "CLI"
        case .agentAssistant: return L10n.text("暗房助手")
        }
    }

    private var latestStepText: String {
        if let last = controller.steps.last {
            return last.notice ?? last.title
        }
        return controller.activeSessionLabel.isEmpty
            ? L10n.text("Agent 正在调整当前照片")
            : controller.activeSessionLabel
    }

    var body: some View {
        HStack(spacing: 10) {
            HStack(spacing: 6) {
                Image(systemName: "bolt.shield.fill")
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(.yellow)
                Text(sourceBadgeText)
                    .font(.system(size: 11, weight: .semibold))
                    .foregroundStyle(.yellow)
                    .padding(.horizontal, 6)
                    .padding(.vertical, 2)
                    .background(Color.yellow.opacity(0.16), in: RoundedRectangle(cornerRadius: 4))
            }

            Divider().frame(height: 14)

            Text(L10n.text("Agent 接管中"))
                .font(.caption.weight(.semibold))
                .foregroundStyle(.primary)

            Text(latestStepText)
                .font(.caption)
                .foregroundStyle(.secondary)
                .lineLimit(1)
                .truncationMode(.tail)

            if !controller.steps.isEmpty {
                Button {
                    showStepDetails.toggle()
                } label: {
                    HStack(spacing: 4) {
                        Text(String(controller.steps.count))
                            .font(.caption.monospacedDigit())
                        Image(systemName: "list.bullet")
                            .font(.system(size: 10))
                    }
                    .padding(.horizontal, 6)
                    .padding(.vertical, 3)
                    .background(Color.primary.opacity(0.08), in: RoundedRectangle(cornerRadius: 4))
                }
                .buttonStyle(.plain)
                .accessibilityIdentifier("agent.takeover.stepsButton")
                .popover(isPresented: $showStepDetails) {
                    VStack(alignment: .leading, spacing: 8) {
                        Text(L10n.text("实时执行步骤"))
                            .font(.caption.weight(.semibold))
                            .foregroundStyle(.secondary)
                        Divider()
                        ForEach(controller.steps) { step in
                            HStack(alignment: .top, spacing: 8) {
                                stepStatusIcon(step.status)
                                VStack(alignment: .leading, spacing: 2) {
                                    Text("\(step.stepIndex). \(step.title)")
                                        .font(.caption.weight(.medium))
                                    if !step.detail.isEmpty {
                                        Text(step.detail)
                                            .font(.caption2)
                                            .foregroundStyle(.secondary)
                                            .lineLimit(step.notice == nil ? 2 : nil)
                                    }
                                }
                            }
                        }
                    }
                    .padding(12)
                    .frame(minWidth: 260, maxWidth: 340)
                }
            }

            Spacer(minLength: 4)

            Button(role: .destructive) {
                controller.stopActiveTakeover()
            } label: {
                HStack(spacing: 4) {
                    Image(systemName: "stop.fill")
                        .font(.system(size: 9))
                    Text(L10n.text("停止接管"))
                        .font(.caption.weight(.semibold))
                }
                .padding(.horizontal, 9)
                .padding(.vertical, 4)
                .background(Color.red.opacity(0.22), in: RoundedRectangle(cornerRadius: 5))
                .foregroundStyle(Color(nsColor: .systemRed))
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("agent.takeover.stopButton")
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 7)
        .background(.ultraThinMaterial, in: RoundedRectangle(cornerRadius: 7))
        .overlay(
            RoundedRectangle(cornerRadius: 7)
                .strokeBorder(Color.yellow.opacity(0.35), lineWidth: 1)
        )
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("agent.takeover.statusBar")
    }

    @ViewBuilder
    private func stepStatusIcon(_ status: AgentStepRecord.Status) -> some View {
        switch status {
        case .running:
            ProgressView().controlSize(.mini)
        case .completed:
            Image(systemName: "checkmark.circle.fill").font(.caption).foregroundStyle(.green)
        case .failed:
            Image(systemName: "xmark.circle.fill").font(.caption).foregroundStyle(.red)
        case .cancelled:
            Image(systemName: "stop.circle.fill").font(.caption).foregroundStyle(.orange)
        }
    }
}

struct RecentAgentEditBannerView: View {
    let banner: RecentAgentEditBannerState
    let onRestore: () -> Void
    let onDismiss: () -> Void

    var body: some View {
        HStack(spacing: 10) {
            Image(systemName: "clock.arrow.circlepath")
                .font(.system(size: 12, weight: .semibold))
                .foregroundStyle(.yellow)

            VStack(alignment: .leading, spacing: 1) {
                Text(L10n.text("最近由 Agent 调整"))
                    .font(.caption.weight(.semibold))
                if !banner.summary.isEmpty {
                    Text(banner.summary)
                        .font(.caption2)
                        .foregroundStyle(.secondary)
                        .lineLimit(1)
                        .truncationMode(.tail)
                }
            }

            Spacer(minLength: 8)

            Button {
                onRestore()
            } label: {
                Text(L10n.text("恢复到接管前"))
                    .font(.caption.weight(.semibold))
                    .padding(.horizontal, 9)
                    .padding(.vertical, 4)
                    .background(Color.yellow.opacity(0.18), in: RoundedRectangle(cornerRadius: 5))
                    .foregroundStyle(.yellow)
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("agent.recentBanner.restore")

            Button {
                onDismiss()
            } label: {
                Image(systemName: "xmark")
                    .font(.system(size: 10, weight: .semibold))
                    .foregroundStyle(.secondary)
            }
            .buttonStyle(.plain)
            .accessibilityLabel(L10n.text("关闭提示"))
            .accessibilityIdentifier("agent.recentBanner.dismiss")
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 7)
        .background(.ultraThinMaterial, in: RoundedRectangle(cornerRadius: 7))
        .overlay(
            RoundedRectangle(cornerRadius: 7)
                .strokeBorder(Color.primary.opacity(0.14), lineWidth: 1)
        )
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("agent.recentBanner")
    }
}

struct AgentTakeoverConfirmationSheet: View {
    let prompt: PendingTakeoverConfirmation
    let onDecision: (Bool) -> Void

    private var sourceTitle: String {
        switch prompt.sourceKind {
        case .agentMCP: return "MCP Client"
        case .agentCLI: return "RawLab CLI"
        case .agentAssistant: return L10n.text("暗房助手")
        }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 10) {
                Image(systemName: "bolt.shield.fill")
                    .font(.system(size: 22))
                    .foregroundStyle(.yellow)
                VStack(alignment: .leading, spacing: 2) {
                    Text(L10n.text("允许外部 Agent 接管当前窗口？"))
                        .font(.headline)
                    Text("\(sourceTitle) · \(prompt.windowID)")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
            }

            if !prompt.sourceNote.isEmpty {
                Text(prompt.sourceNote)
                    .font(.callout)
                    .padding(10)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 6))
                    .overlay(
                        RoundedRectangle(cornerRadius: 6)
                            .strokeBorder(Color.primary.opacity(0.08), lineWidth: 1)
                    )
            }

            VStack(alignment: .leading, spacing: 5) {
                Text(L10n.text("接管期间将自动锁定滑块与导出，保留缩放、A/B 对比与示波器检查，并创建接管前基线快照。可随时点击“停止接管”。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }

            HStack {
                Spacer()
                Button(L10n.text("拒绝")) {
                    onDecision(false)
                }
                .keyboardShortcut(.cancelAction)
                .accessibilityIdentifier("agent.takeoverModal.deny")

                Button {
                    onDecision(true)
                } label: {
                    Text(L10n.text("允许接管"))
                        .font(.callout.weight(.semibold))
                        .foregroundStyle(.black)
                        .padding(.horizontal, 14)
                        .padding(.vertical, 6)
                        .background(Color.yellow, in: RoundedRectangle(cornerRadius: 6))
                }
                .buttonStyle(.plain)
                .keyboardShortcut(.defaultAction)
                .accessibilityIdentifier("agent.takeoverModal.allow")
            }
        }
        .padding(20)
        .frame(width: 420)
        .background(Color(nsColor: .windowBackgroundColor))
        .accessibilityIdentifier("agent.takeoverModal")
    }
}

struct AgentCloudConsentSheet: View {
    let prompt: PendingCloudUploadConsent
    let onDecision: (Bool) -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 10) {
                Image(systemName: "icloud.and.arrow.up")
                    .font(.system(size: 22))
                    .foregroundStyle(.yellow)
                VStack(alignment: .leading, spacing: 2) {
                    Text(L10n.text("确认上传缩放预览图到云端 VLM？"))
                        .font(.headline)
                    Text(prompt.endpointHost)
                        .font(.caption.monospaced())
                        .foregroundStyle(.secondary)
                }
            }

            Text(L10n.text("暗房助手仅发送当前预览缩放 JPEG 与直方图遥测数据，绝不会上传您的原始 RAW 文件。可在设置中随时重置授权或切换回本地离线模型。"))
                .font(.callout)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)

            HStack {
                Spacer()
                Button(L10n.text("取消")) {
                    onDecision(false)
                }
                .keyboardShortcut(.cancelAction)
                .accessibilityIdentifier("agent.cloudConsent.cancel")

                Button {
                    onDecision(true)
                } label: {
                    Text(L10n.text("允许云端预览"))
                        .font(.callout.weight(.semibold))
                        .foregroundStyle(.black)
                        .padding(.horizontal, 14)
                        .padding(.vertical, 6)
                        .background(Color.yellow, in: RoundedRectangle(cornerRadius: 6))
                }
                .buttonStyle(.plain)
                .keyboardShortcut(.defaultAction)
                .accessibilityIdentifier("agent.cloudConsent.allow")
            }
        }
        .padding(20)
        .frame(width: 420)
        .background(Color(nsColor: .windowBackgroundColor))
        .accessibilityIdentifier("agent.cloudConsentModal")
    }
}
