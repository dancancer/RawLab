import Network
import Observation
import RawLabKit
import SwiftUI

/// 蒙版工具条与状态提示所用的「选择物体」入口参数。
struct IOSObjectSelectInput {
    let supported: Bool
    let available: Bool
    let notice: ObjectSelectState.Notice?
    let select: () -> Void
}

struct IOSObjectSelectButton: View {
    let input: IOSObjectSelectInput

    var body: some View {
        Button(action: input.select) {
            Label(L10n.text("选择物体"), systemImage: "lasso.badge.sparkles")
                .font(.caption.weight(.semibold))
                .padding(.horizontal, 10)
                .frame(minWidth: 44, minHeight: 36)
        }
        .buttonStyle(.bordered)
        .tint(.yellow)
        .frame(minWidth: 44, minHeight: 44)
        .contentShape(Rectangle())
        .disabled(!input.available)
        .accessibilityIdentifier("localMask.selectObject")
    }
}

/// 工具未打开时展示不支持说明（C10）或最近一次提示（如额度已满）。
struct IOSObjectSelectStatus: View {
    let input: IOSObjectSelectInput

    private var shownNotice: ObjectSelectState.Notice? {
        input.supported ? input.notice : .unsupported
    }

    var body: some View {
        if let shownNotice {
            Text(shownNotice.text)
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.horizontal, 12)
                .accessibilityIdentifier("localMask.selectObject.notice")
        }
    }
}

/// 监听当前网络是否按流量计费（蜂窝或热点）。
@Observable
final class IOSExpensiveNetworkMonitor {
    var isExpensive = false
    @ObservationIgnored private var monitor: NWPathMonitor?
    @ObservationIgnored private let queue = DispatchQueue(label: "rawlab.object-mask.netpath", qos: .utility)

    func start() {
        guard monitor == nil else { return }
        let next = NWPathMonitor()
        next.pathUpdateHandler = { [weak self] path in
            let expensive = path.isExpensive
            DispatchQueue.main.async {
                self?.isExpensive = expensive
            }
        }
        monitor = next
        next.start(queue: queue)
    }

    func stop() {
        monitor?.cancel()
        monitor = nil
    }
}

/// 「选择物体」打开时替换整个局部蒙版面板与底部 X/✓ 栏：两行固定高度提示 + 一排 >=44pt 操作按钮。
struct IOSObjectSelectWorkspaceView: View {
    @Environment(\.locale) private var localizationLocale
    let coordinator: EditorCoordinator
    var expensiveNetworkOverride: Bool? = nil
    @State private var networkMonitor = IOSExpensiveNetworkMonitor()

    private var tool: ObjectSelectTool { coordinator.objectSelect }

    private var isExpensiveNetwork: Bool {
        expensiveNetworkOverride ?? networkMonitor.isExpensive
    }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 8) {
            HStack(alignment: .firstTextBaseline, spacing: 8) {
                if isWorking {
                    ProgressView()
                        .controlSize(.small)
                }
                Text(hintText)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(2, reservesSpace: true)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("localMask.selectObject.hint")
            }
            // 固定两行提示高度，避免单行与双行切换时画布在手指下跳动。
            .frame(maxWidth: .infinity, minHeight: 38, alignment: .topLeading)

            ViewThatFits(in: .horizontal) {
                HStack(spacing: 8) { actionButtons }
                VStack(alignment: .leading, spacing: 6) { actionButtons }
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .onAppear {
            if expensiveNetworkOverride == nil {
                networkMonitor.start()
            }
        }
        .onDisappear {
            networkMonitor.stop()
        }
    }

    private var isWorking: Bool {
        if tool.meteredNetworkPromptPending { return false }
        switch tool.hint {
        case .modelMissing: return tool.modelState.isBusy
        case .preparing, .finding, .refining: return true
        default: return false
        }
    }

    private var hintText: String {
        if tool.meteredNetworkPromptPending && tool.hint == .modelMissing && !tool.modelState.isBusy {
            return L10n.text("当前网络可能按流量计费。")
        }
        return tool.hint?.text(modelState: tool.modelState) ?? ""
    }

    @ViewBuilder
    private var actionButtons: some View {
        if tool.hint == .modelMissing {
            if !tool.modelState.isBusy {
                Button {
                    coordinator.downloadObjectSelectModel(isExpensiveNetwork: isExpensiveNetwork)
                } label: {
                    Text(L10n.text("下载模型"))
                        .font(.caption.weight(.semibold))
                        .padding(.horizontal, 12)
                        .frame(minWidth: 44, minHeight: 36)
                }
                .buttonStyle(.borderedProminent)
                .tint(.yellow)
                .foregroundStyle(.black)
                .frame(minWidth: 44, minHeight: 44)
                .contentShape(Rectangle())
                .accessibilityIdentifier("localMask.selectObject.download")
            }
        } else {
            Button(action: coordinator.stepBackObjectSelect) {
                Text(L10n.text("退一步"))
                    .font(.caption.weight(.medium))
                    .padding(.horizontal, 10)
                    .frame(minWidth: 44, minHeight: 36)
            }
            .buttonStyle(.bordered)
            .frame(minWidth: 44, minHeight: 44)
            .contentShape(Rectangle())
            .disabled(!tool.state.canStepBack)
            .accessibilityIdentifier("localMask.selectObject.stepBack")
        }

        Button(action: coordinator.cancelObjectSelect) {
            Text(L10n.text("取消"))
                .font(.caption.weight(.medium))
                .padding(.horizontal, 10)
                .frame(minWidth: 44, minHeight: 36)
        }
        .buttonStyle(.bordered)
        .frame(minWidth: 44, minHeight: 44)
        .contentShape(Rectangle())
        .accessibilityIdentifier("localMask.selectObject.cancel")

        if tool.hint != .modelMissing {
            Spacer(minLength: 0)
            Button(action: coordinator.finishObjectSelect) {
                Text(L10n.text("完成"))
                    .font(.caption.weight(.semibold))
                    .padding(.horizontal, 14)
                    .frame(minWidth: 44, minHeight: 36)
            }
            .buttonStyle(.borderedProminent)
            .tint(.yellow)
            .foregroundStyle(.black)
            .frame(minWidth: 44, minHeight: 44)
            .contentShape(Rectangle())
            .disabled(!tool.state.canFinish)
            .accessibilityIdentifier("localMask.selectObject.done")
        }
    }
}
