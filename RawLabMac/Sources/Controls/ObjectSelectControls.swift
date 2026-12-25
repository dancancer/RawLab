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
        switch tool.hint {
        case nil: return ""
        case .modelMissing: return tool.modelState.objectMaskText
        case .preparing: return L10n.text("正在准备照片…可以先画框。")
        case .draw: return L10n.text("贴着物体拖一个框，把它整个圈进去。也可以直接点物体。")
        case .finding: return L10n.text("正在识别物体…")
        case .correct: return L10n.text("点没选上的地方会加上，点多选的地方会去掉。")
        case .stillWrong: return L10n.text("还是不对？可以重新画框，或者退回到开头，直接点物体。")
        case .refining: return L10n.text("正在处理边缘…")
        case .notice(let notice): return notice.text
        }
    }
}

extension ObjectSelectState.Notice {
    var text: String {
        switch self {
        case .nothingFound: return L10n.text("这里没有找到清楚的物体。换个地方点，或拖一个框把它圈进去。")
        case .edgesNotRefined: return L10n.text("这次的边缘没有修细，可以用画笔修整。")
        case .photoChanged: return L10n.text("照片设置已变化，请重新选择物体。")
        case .tooManyPoints: return L10n.text("点已经够多了。先按「完成」，再用画笔修改。")
        case .failed: return L10n.text("选择物体失败，请重试。")
        case .unsupported: return L10n.text("此设备不支持选择物体。")
        case .maskTooLarge: return L10n.text("物体轮廓太复杂，蒙版超出大小上限。")
        case .outOfMemory: return L10n.text("可用内存不够。请关掉一些应用后再试。")
        case .stackFull: return L10n.text("蒙版数据已达上限，请先删除不用的蒙版。")
        }
    }
}

extension AIModelPackageState {
    var objectMaskText: String {
        switch self {
        case .downloading(let done, let total):
            return L10n.format("正在下载识别模型… %@ / %@ MB", AIModelPackageError.formatProgressMegabytes(done),
                               AIModelPackageError.formatMegabytes(total))
        case .verifying, .installing: return L10n.text("正在检查并安装识别模型…")
        // 装好以后文件坏了也走这里。
        case .failed(.memberVerificationFailed, _, _): return L10n.text("下载的文件不完整，已删除。请重新下载。")
        case .failed(let error, _, _): return error.macLocalizedMessage
        case .notInstalled(let bytes, _), .cancelled(let bytes, _):
            return L10n.format("使用「%@」要先下载识别模型，约 %@ MB，只需下载一次。", L10n.text("选择物体"),
                               AIModelPackageError.formatMegabytes(bytes))
        case .installed(_, _, let removeError?): return removeError.macLocalizedMessage
        case .installed(_, let bytes, _): return "\(AIModelPackageError.formatMegabytes(bytes)) MB"
        case .unavailable: return L10n.text("选择物体失败，请重试。")
        }
    }
}
