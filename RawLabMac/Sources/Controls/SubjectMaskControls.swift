import RawLabKit
import SwiftUI

struct SubjectMaskControls: View {
    @Environment(\.locale) private var localizationLocale
    let model: EditorModel

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 4) {
            if model.isSelectingSubject {
                HStack(spacing: 6) {
                    ProgressView().controlSize(.small)
                    Text(L10n.text("正在识别主体…")).font(.caption)
                    Spacer(minLength: 4)
                    Button(L10n.text("取消"), action: model.cancelSubjectMask)
                        .accessibilityIdentifier("localMasks.selectSubject.cancel")
                }
            } else {
                Button(action: model.selectSubject) {
                    Label(L10n.text("选择主体"), systemImage: "person.and.background.dotted")
                }
                .disabled(!model.canSelectSubject)
                .accessibilityIdentifier("localMasks.selectSubject")
            }
            if let failure = model.subjectMaskFailure {
                Text(failure.message)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("localMasks.selectSubject.notice")
            }
        }
        .controlSize(.small)
    }
}

private extension SubjectMaskFailure {
    var message: String {
        switch self {
        case .noSubject: return L10n.text("没有找到明显的主体。")
        case .unsupportedDevice: return L10n.text("这台 Mac 不支持选择主体。")
        case .maskTooLarge: return L10n.text("主体轮廓太复杂，蒙版超出大小上限。")
        case .stackFull: return L10n.text("蒙版数据已达上限，请先删除不用的蒙版。")
        case .outdated: return L10n.text("照片设置已变化，请重新选择主体。")
        case .failed: return L10n.text("选择主体失败，请重试。")
        }
    }
}
