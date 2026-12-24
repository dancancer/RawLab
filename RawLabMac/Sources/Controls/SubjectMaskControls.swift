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
                Text(failure.message(unsupportedDevice: L10n.text("这台 Mac 不支持选择主体。")))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("localMasks.selectSubject.notice")
            }
        }
        .controlSize(.small)
    }
}
