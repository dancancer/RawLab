import RawLabKit
import SwiftUI

struct XmpPresetImportView: View {
    @Bindable var model: EditorModel
    let draft: XmpPresetImportDraft
    let onCancel: () -> Void
    let onImported: () -> Void

    @State private var presetName: String
    @State private var mappedExpanded = true
    @State private var skippedExpanded = true
    @State private var message: String?
    @State private var overwriteCandidate: (AdjustmentPreset, AdjustmentTransferPayload)?
    @FocusState private var nameFocused: Bool

    init(
        model: EditorModel,
        draft: XmpPresetImportDraft,
        onCancel: @escaping () -> Void,
        onImported: @escaping () -> Void
    ) {
        self.model = model
        self.draft = draft
        self.onCancel = onCancel
        self.onImported = onImported
        _presetName = State(initialValue: draft.inspection.displayName)
    }

    private var report: XmpImportReport { draft.inspection.report }
    private var mappedFields: [AdjustmentTransferField] { report.mappedTransferFields }
    private var warnings: [String] { report.localizedWarnings }

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack {
                Text(L10n.text("导入 XMP 预设"))
                    .font(.title2.weight(.semibold))
                Spacer()
                Button(L10n.text("取消"), action: onCancel)
                    .keyboardShortcut(.cancelAction)
                    .accessibilityIdentifier("xmpPreset.cancel")
            }

            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.text("预设名称"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                TextField(L10n.text("预设名称"), text: $presetName)
                    .textFieldStyle(.roundedBorder)
                    .focused($nameFocused)
                    .accessibilityIdentifier("xmpPreset.name")
                HStack(spacing: 8) {
                    Text(draft.sourceURL.lastPathComponent)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                    if let copyright = report.copyright, !copyright.isEmpty {
                        Text("· " + copyright)
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
            }

            HStack(alignment: .top, spacing: 8) {
                Image(systemName: "info.circle")
                    .foregroundStyle(.secondary)
                    .padding(.top, 1)
                Text(L10n.text("导入后将保存至 RawLab 预设库，与原 XMP 文件完全脱离；不会向原文件或照片目录写入任何 sidecar 文件。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            .padding(10)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.secondary.opacity(0.1), in: RoundedRectangle(cornerRadius: 8))
            .accessibilityIdentifier("xmpPreset.detachedNotice")

            if !warnings.isEmpty {
                VStack(alignment: .leading, spacing: 6) {
                    ForEach(Array(warnings.enumerated()), id: \.offset) { _, warning in
                        HStack(alignment: .top, spacing: 8) {
                            Image(systemName: "exclamationmark.triangle.fill")
                                .foregroundStyle(.yellow)
                                .font(.caption)
                                .padding(.top, 2)
                            Text(warning)
                                .font(.caption)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                    }
                }
                .padding(10)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color.yellow.opacity(0.12), in: RoundedRectangle(cornerRadius: 8))
                .overlay {
                    RoundedRectangle(cornerRadius: 8)
                        .strokeBorder(Color.yellow.opacity(0.35), lineWidth: 1)
                }
                .accessibilityIdentifier("xmpPreset.warnings")
            }

            ScrollView {
                VStack(alignment: .leading, spacing: 12) {
                    mappedSection
                    Divider()
                    skippedSection
                }
            }
            .frame(minHeight: 200, maxHeight: 420)

            if let message {
                Text(message)
                    .font(.callout)
                    .foregroundStyle(.red)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("xmpPreset.message")
            }

            HStack {
                Spacer()
                Button(L10n.text("导入预设"), action: confirmImport)
                    .buttonStyle(.borderedProminent)
                    .keyboardShortcut(.defaultAction)
                    .disabled(AdjustmentPreset.normalizedName(presetName).isEmpty || report.presetPayload == nil)
                    .accessibilityIdentifier("xmpPreset.confirm")
            }
        }
        .padding(24)
        .frame(width: 600)
        .frame(minHeight: 480, maxHeight: 780)
        .tint(.yellow)
        .onAppear { nameFocused = true }
        .alert(
            L10n.text("覆盖预设？"),
            isPresented: Binding(
                get: { overwriteCandidate != nil },
                set: { if !$0 { overwriteCandidate = nil } }
            ),
            presenting: overwriteCandidate
        ) { pending in
            Button(L10n.text("覆盖"), role: .destructive) {
                do {
                    _ = try model.presetStore.overwrite(pending.0, payload: pending.1)
                    model.presetLibraryRevision &+= 1
                    onImported()
                } catch {
                    message = model.presetErrorMessage(error)
                }
            }
            Button(L10n.text("另存")) {
                message = L10n.text("请输入不同的预设名称。")
                nameFocused = true
            }
            Button(L10n.text("取消"), role: .cancel) {}
        } message: { pending in
            Text(pending.0.name).fixedSize(horizontal: false, vertical: true)
        }
    }

    @ViewBuilder
    private var mappedSection: some View {
        let summary = report.presetPayload.map {
            AdjustmentTransferSummary(payload: $0, analogAvailable: model.adjustmentAnalogAvailable)
        }
        DisclosureGroup(
            L10n.format("已近似映射项（%@ 项）", String(mappedFields.count)),
            isExpanded: $mappedExpanded
        ) {
            if mappedFields.isEmpty {
                Text(L10n.text("没有可映射的调整参数。"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .padding(.top, 4)
            } else {
                VStack(alignment: .leading, spacing: 6) {
                    ForEach(mappedFields, id: \.rawValue) { field in
                        HStack(alignment: .firstTextBaseline, spacing: 8) {
                            Text(field.displayTitle)
                                .font(.callout.weight(.medium))
                            Spacer(minLength: 8)
                            if let summary {
                                Text(summary.valueText(for: field, lookName: model.adjustmentSummaryLookName))
                                    .font(.callout)
                                    .foregroundStyle(.secondary)
                                    .monospacedDigit()
                            }
                        }
                        .padding(.vertical, 2)
                    }
                }
                .padding(.top, 4)
            }
        }
        .font(.headline)
        .accessibilityIdentifier("xmpPreset.mapped")
    }

    @ViewBuilder
    private var skippedSection: some View {
        DisclosureGroup(
            L10n.format("已忽略 / 不支持项（%@ 项）", String(report.skippedItems.count)),
            isExpanded: $skippedExpanded
        ) {
            if report.skippedItems.isEmpty {
                Text(L10n.text("没有被忽略或不支持的项。"))
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .padding(.top, 4)
            } else {
                VStack(alignment: .leading, spacing: 6) {
                    ForEach(report.skippedItems) { item in
                        VStack(alignment: .leading, spacing: 2) {
                            Text(item.key)
                                .font(.callout.weight(.medium))
                            Text(item.localizedReason)
                                .font(.caption)
                                .foregroundStyle(.secondary)
                                .fixedSize(horizontal: false, vertical: true)
                        }
                        .padding(.vertical, 2)
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.top, 4)
            }
        }
        .font(.headline)
        .accessibilityIdentifier("xmpPreset.skipped")
    }

    private func confirmImport() {
        guard let payload = report.presetPayload else {
            message = XmpImportError.nothingMappable.localizedDescription
            return
        }
        do {
            _ = try model.presetStore.create(name: presetName, payload: payload)
            model.presetLibraryRevision &+= 1
            onImported()
        } catch AdjustmentPresetError.duplicateName(let existing) {
            if let existing {
                overwriteCandidate = (existing, payload)
            } else {
                message = model.presetErrorMessage(AdjustmentPresetError.duplicateName(nil))
            }
        } catch {
            message = model.presetErrorMessage(error)
        }
    }
}
