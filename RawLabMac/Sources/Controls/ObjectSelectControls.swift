import RawLabKit
import SwiftUI

/// 「选择物体」打开时代替「选择主体」那一块：一句提示，下面一行按钮。
struct ObjectSelectControls: View {
    @Environment(\.locale) private var localizationLocale
    let model: EditorModel

    private var tool: ObjectSelectTool { model.objectSelect }

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline, spacing: 6) {
                if isWorking {
                    ProgressView().controlSize(.mini).alignmentGuide(.firstTextBaseline) { $0[.bottom] - 2 }
                }
                Text(text)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("localMasks.selectObject.hint")
            }
            // 一行和两行的提示来回换时，下面的内容不跟着跳。
            .frame(maxWidth: .infinity, minHeight: 28, alignment: .topLeading)
            ViewThatFits(in: .horizontal) {
                HStack(spacing: 6) { buttons }
                VStack(alignment: .leading, spacing: 4) { buttons }
            }
        }
        .controlSize(.small)
    }

    private var isWorking: Bool {
        switch tool.hint {
        case .modelMissing: return tool.modelState.isBusy
        case .preparing, .finding, .refining: return true
        default: return false
        }
    }

    @ViewBuilder private var buttons: some View {
        if tool.hint == .modelMissing {
            if !tool.modelState.isBusy {
                Button(L10n.text("下载模型"), action: tool.download)
                    .buttonStyle(.borderedProminent)
                    .accessibilityIdentifier("localMasks.selectObject.download")
            }
        } else {
            Button(L10n.text("退一步")) { model.changeObjectSelect { $0.stepBack() } }
                .disabled(!tool.state.canStepBack)
                .accessibilityIdentifier("localMasks.selectObject.stepBack")
        }
        Button(L10n.text("取消"), action: model.cancelObjectSelect)
            .accessibilityIdentifier("localMasks.selectObject.cancel")
        if tool.hint != .modelMissing {
            Button(L10n.text("完成"), action: model.finishObjectSelect)
                .buttonStyle(.borderedProminent)
                .disabled(!tool.state.canFinish)
                .accessibilityIdentifier("localMasks.selectObject.done")
        }
    }

    private var text: String {
        tool.hint?.text(modelState: tool.modelState) ?? ""
    }
}
