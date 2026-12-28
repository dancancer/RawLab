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
    var onLayout: ((CGRect) -> Void)? = nil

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
        .modifier(PanTipFrameProbe(enabled: onLayout != nil) { onLayout?($0) })
        .accessibilityIdentifier("localMask.selectObject")
    }
}

/// 工具未打开时展示不支持说明（C10）或最近一次提示（如额度已满）。
struct IOSObjectSelectStatus: View {
    let input: IOSObjectSelectInput

    var shownNotice: ObjectSelectState.Notice? {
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
    @ObservationIgnored var onNotExpensive: (() -> Void)?
    @ObservationIgnored private var monitor: NWPathMonitor?
    @ObservationIgnored private let queue = DispatchQueue(label: "rawlab.object-mask.netpath", qos: .utility)

    func start() {
        guard monitor == nil else { return }
        let next = NWPathMonitor()
        next.pathUpdateHandler = { [weak self] path in
            let expensive = path.isExpensive
            DispatchQueue.main.async {
                self?.isExpensive = expensive
                if !expensive { self?.onNotExpensive?() }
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

private struct EditorUsesSidePanelKey: EnvironmentKey {
    static let defaultValue = false
}

extension EnvironmentValues {
    var editorUsesSidePanel: Bool {
        get { self[EditorUsesSidePanelKey.self] }
        set { self[EditorUsesSidePanelKey.self] = newValue }
    }
}

/// 「选择物体」打开时替换整个局部蒙版面板与底部 X/✓ 栏：绘制步骤等高防抖提示 + 一排 >=44pt 操作按钮。
struct IOSObjectSelectWorkspaceView: View {
    private static let drawingHints: [ObjectSelectState.Hint] = [
        .preparing, .draw, .finding, .correct, .stillWrong, .refining,
        // 画框时也可能出现的提示，同样不能让照片移动。
        .notice(.nothingFound), .notice(.edgesNotRefined), .notice(.tooManyPoints), .notice(.failed),
        .notice(.maskTooLarge), .notice(.outOfMemory), .notice(.stackFull)
    ]

    @Environment(\.locale) private var localizationLocale
    @Environment(\.editorUsesSidePanel) private var environmentSidePanel
    let coordinator: EditorCoordinator
    var expensiveNetworkOverride: Bool? = nil
    var isSidePanel: Bool? = nil
    var onButtonLayout: (([String: CGRect]) -> Void)? = nil
    @State private var networkMonitor = IOSExpensiveNetworkMonitor()
    @State private var measuredButtons: [String: CGRect] = [:]

    private var tool: ObjectSelectTool { coordinator.objectSelect }

    private var effectiveSidePanel: Bool {
        isSidePanel ?? environmentSidePanel
    }

    private var isExpensiveNetwork: Bool {
        expensiveNetworkOverride ?? networkMonitor.isExpensive
    }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 8) {
            hintRow

            ViewThatFits(in: .horizontal) {
                HStack(spacing: 8) { actionButtons }
                VStack(alignment: .leading, spacing: 6) { actionButtons }
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .onAppear {
            if expensiveNetworkOverride == nil {
                networkMonitor.onNotExpensive = { [weak coordinator] in coordinator?.objectSelectNetworkIsNotExpensive() }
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

    var hintText: String {
        if tool.meteredNetworkPromptPending && tool.hint == .modelMissing && !tool.modelState.isBusy {
            return L10n.text("当前网络可能按流量计费。")
        }
        return tool.hint?.text(modelState: tool.modelState) ?? ""
    }

    var isDoneDisabled: Bool {
        !tool.state.canFinish
    }

    func performDownloadAction() {
        coordinator.downloadObjectSelectModel(isExpensiveNetwork: isExpensiveNetwork)
    }

    private func recordButtonFrame(_ id: String, _ rect: CGRect) {
        measuredButtons[id] = rect
        onButtonLayout?(measuredButtons)
    }

    @ViewBuilder
    private var hintRow: some View {
        if effectiveSidePanel {
            // 侧栏（iPad、横屏手机）高度不影响照片位置：至少两行，不截断。
            HStack(alignment: .firstTextBaseline, spacing: 8) {
                if isWorking { ProgressView().controlSize(.small) }
                Text(hintText)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(2...)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("localMask.selectObject.hint")
            }
            .frame(maxWidth: .infinity, alignment: .topLeading)
        } else if tool.hint == .modelMissing {
            // 缺模型/下载/错误提示不设行数上限，避免“84 MB”与报错被截断。
            HStack(alignment: .firstTextBaseline, spacing: 8) {
                if isWorking { ProgressView().controlSize(.small) }
                Text(hintText)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .lineLimit(nil)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("localMask.selectObject.hint")
            }
            .frame(maxWidth: .infinity, minHeight: 38, alignment: .topLeading)
        } else {
            // 竖屏手机绘制阶段按各绘制提示中最长一条定高（不含下载/报错文案），防止画布在手指下跳动且不截断。
            ZStack(alignment: .topLeading) {
                ForEach(Array(Self.drawingHints.enumerated()), id: \.offset) { _, sample in
                    HStack(alignment: .firstTextBaseline, spacing: 8) {
                        if sample == .preparing || sample == .finding || sample == .refining {
                            ProgressView().controlSize(.small)
                        }
                        Text(sample.text(modelState: .unavailable))
                            .font(.caption)
                            .lineLimit(nil)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    .hidden()
                    .accessibilityHidden(true)
                }
                HStack(alignment: .firstTextBaseline, spacing: 8) {
                    if isWorking { ProgressView().controlSize(.small) }
                    Text(hintText)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .lineLimit(nil)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("localMask.selectObject.hint")
                }
            }
            // 最大的几档字号会把照片和按钮挤出小屏幕。
            .dynamicTypeSize(...DynamicTypeSize.accessibility1)
            .frame(maxWidth: .infinity, minHeight: 38, alignment: .topLeading)
        }
    }

    @ViewBuilder
    private var actionButtons: some View {
        if tool.hint == .modelMissing {
            if !tool.modelState.isBusy {
                Button(action: performDownloadAction) {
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
                .modifier(PanTipFrameProbe(enabled: onButtonLayout != nil) { recordButtonFrame("download", $0) })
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
            .modifier(PanTipFrameProbe(enabled: onButtonLayout != nil) { recordButtonFrame("stepBack", $0) })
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
        .modifier(PanTipFrameProbe(enabled: onButtonLayout != nil) { recordButtonFrame("cancel", $0) })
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
            .disabled(isDoneDisabled)
            .modifier(PanTipFrameProbe(enabled: onButtonLayout != nil) { recordButtonFrame("done", $0) })
            .accessibilityIdentifier("localMask.selectObject.done")
        }
    }
}

struct EditorCompactActionStyle: ButtonStyle {
    var selected = false
    @Environment(\.isEnabled) private var isEnabled

    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .font(.caption.weight(.medium))
            .padding(.horizontal, 8)
            .frame(minWidth: 44, minHeight: 32)
            .foregroundStyle(selected ? Color.yellow : Color.secondary)
            .background(selected ? Color.yellow.opacity(0.12) : .clear, in: RoundedRectangle(cornerRadius: 6))
            .overlay { RoundedRectangle(cornerRadius: 6).strokeBorder(selected ? Color.yellow.opacity(0.5) : Color.secondary.opacity(0.35)) }
            .opacity(isEnabled ? (configuration.isPressed ? 0.7 : 1) : 0.4)
            .frame(minHeight: 44)
            .contentShape(Rectangle())
    }
}

/// 打开「选择物体」时浮在画布顶部的双指移动提示卡：不抢焦点，不遮挡旁侧触控，两个按钮均 >=44x44pt。
struct IOSObjectSelectPanTip: View {
    struct LayoutFrames: Equatable {
        var card: CGRect = .zero
        var neverButton: CGRect = .zero
        var closeButton: CGRect = .zero
    }

    @Environment(\.locale) private var localizationLocale
    let tool: ObjectSelectTool
    var onLayout: ((LayoutFrames) -> Void)? = nil
    @State private var measuredFrames = LayoutFrames()

    var body: some View {
        let _ = localizationLocale
        ViewThatFits(in: .horizontal) {
            HStack(spacing: 4) {
                tipLabel
                buttonRow
            }
            VStack(alignment: .leading, spacing: 0) {
                tipLabel
                    .padding(.trailing, 8)
                    .padding(.top, 6)
                HStack(spacing: 4) {
                    Spacer(minLength: 0)
                    buttonRow
                }
            }
        }
        .dynamicTypeSize(...DynamicTypeSize.accessibility1)
        .padding(.leading, 12)
        .padding(.trailing, 4)
        .background(Color.black.opacity(0.82), in: RoundedRectangle(cornerRadius: 14))
        .overlay {
            RoundedRectangle(cornerRadius: 14)
                .strokeBorder(Color.white.opacity(0.16), lineWidth: 1)
        }
        .contentShape(RoundedRectangle(cornerRadius: 14))
        .modifier(PanTipFrameProbe(enabled: onLayout != nil) { rect in
            measuredFrames.card = rect
            onLayout?(measuredFrames)
        })
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("localMask.selectObject.panTip")
    }

    private var tipLabel: some View {
        HStack(spacing: 8) {
            Image(systemName: "hand.draw")
                .font(.caption.weight(.semibold))
                .foregroundStyle(.yellow)
                .accessibilityHidden(true)
            Text(L10n.text("放大后想移动照片：用两根手指拖动。"))
                .font(.caption)
                .foregroundStyle(.white)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("localMask.selectObject.panTip.text")
        }
    }

    private var buttonRow: some View {
        HStack(spacing: 0) {
            Button {
                tool.closePanTip(forever: true)
            } label: {
                Text(L10n.text("不再提醒"))
                    .font(.caption.weight(.semibold))
                    .lineLimit(1)
                    .fixedSize()
                    .padding(.horizontal, 10)
                    .padding(.vertical, 5)
                    .background(Color.yellow.opacity(0.2), in: Capsule())
                    .foregroundStyle(.yellow)
                    .frame(minWidth: 44, minHeight: 44)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .focusable(false)
            .modifier(PanTipFrameProbe(enabled: onLayout != nil) { rect in
                measuredFrames.neverButton = rect
                onLayout?(measuredFrames)
            })
            .accessibilityIdentifier("localMask.selectObject.panTip.never")

            Button {
                tool.closePanTip()
            } label: {
                Image(systemName: "xmark")
                    .font(.system(size: 12, weight: .semibold))
                    .foregroundStyle(.white.opacity(0.75))
                    .frame(width: 44, height: 44)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .focusable(false)
            .modifier(PanTipFrameProbe(enabled: onLayout != nil) { rect in
                measuredFrames.closeButton = rect
                onLayout?(measuredFrames)
            })
            .accessibilityLabel(L10n.text("关闭提示"))
            .accessibilityIdentifier("localMask.selectObject.panTip.close")
        }
    }
}

private struct PanTipFrameProbe: ViewModifier {
    let enabled: Bool
    let onChange: (CGRect) -> Void

    func body(content: Content) -> some View {
        if enabled {
            content.onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { onChange($0) }
        } else {
            content
        }
    }
}

/// 统一排布画布顶部提示栈与左右上角照片信息/直方图：顶部提示卡出现时自动下移角落浮层，保持旁侧区域手势透传。
struct IOSTopCanvasOverlayLayout<TopCenter: View, TopLeading: View, TopTrailing: View>: ViewModifier {
    @ViewBuilder let topCenter: () -> TopCenter
    @ViewBuilder let topLeading: (CGFloat) -> TopLeading
    @ViewBuilder let topTrailing: (CGFloat) -> TopTrailing
    @State private var topCenterHeight: CGFloat = 0

    private var cornerTopInset: CGFloat {
        max(44, topCenterHeight > 4 ? topCenterHeight + 8 : 44)
    }

    func body(content: Content) -> some View {
        content
            .overlay(alignment: .topTrailing) {
                topTrailing(cornerTopInset)
            }
            .overlay(alignment: .topLeading) {
                topLeading(cornerTopInset)
            }
            .overlay(alignment: .top) {
                topCenter()
                    .onGeometryChange(for: CGFloat.self) { proxy in
                        ceil(proxy.size.height)
                    } action: { next in
                        if topCenterHeight != next {
                            topCenterHeight = next
                        }
                    }
            }
    }
}
