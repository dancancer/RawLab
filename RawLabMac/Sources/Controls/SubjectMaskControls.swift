import RawLabKit
import SwiftUI

struct SubjectMaskControls: View {
    @Environment(\.locale) private var localizationLocale
    let model: EditorModel

    var body: some View {
        let _ = localizationLocale
        if model.objectSelect.state.isOpen {
            ObjectSelectControls(model: model)
        } else {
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
                    ViewThatFits(in: .horizontal) {
                        HStack(spacing: 6) {
                            selectSubjectButton
                            selectBackgroundButton
                            selectObjectButton
                        }
                        VStack(alignment: .leading, spacing: 4) {
                            HStack(spacing: 6) {
                                selectSubjectButton
                                selectBackgroundButton
                            }
                            selectObjectButton
                        }
                        VStack(alignment: .leading, spacing: 4) {
                            selectSubjectButton
                            selectBackgroundButton
                            selectObjectButton
                        }
                    }
                }
                if let failure = model.subjectMaskFailure {
                    notice(message(for: failure), identifier: "localMasks.selectSubject.notice")
                }
                if let shown = objectNotice {
                    notice(shown.text, identifier: "localMasks.selectObject.notice")
                }
            }
            .controlSize(.small)
        }
    }

    private var selectSubjectButton: some View {
        Button(action: model.selectSubject) {
            Label(L10n.text("选择主体"), systemImage: "person.and.background.dotted").fixedSize()
        }
        .disabled(!model.canSelectSubject)
        .accessibilityIdentifier("localMasks.selectSubject")
    }

    private var selectBackgroundButton: some View {
        Button(action: model.selectBackground) {
            Label(L10n.text("选择背景"), systemImage: "person.and.background.striped.horizontal").fixedSize()
        }
        .disabled(!model.canSelectSubject)
        .accessibilityIdentifier("localMasks.selectBackground")
    }

    private var selectObjectButton: some View {
        Button(action: model.selectObject) {
            Label(L10n.text("选择物体"), systemImage: "lasso.badge.sparkles").fixedSize()
        }
        .disabled(!model.canSelectObject)
        .accessibilityIdentifier("localMasks.selectObject")
    }

    private var objectNotice: ObjectSelectState.Notice? {
        model.objectSelect.isSupported ? model.objectSelect.state.notice : .unsupported
    }

    private func message(for failure: SubjectMaskFailure) -> String {
        if failure == .outdated, model.settings.localMaskSettings.selectsOnlyObjects { return ObjectSelectState.Notice.photoChanged.text }
        return failure.message(unsupportedDevice: L10n.text("这台 Mac 不支持选择主体。"))
    }

    private func notice(_ text: String, identifier: String) -> some View {
        Text(text)
            .font(.caption)
            .foregroundStyle(.secondary)
            .fixedSize(horizontal: false, vertical: true)
            .accessibilityIdentifier(identifier)
    }
}
