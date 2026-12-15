import RawLabKit
import SwiftUI

struct IOSXmpPresetImportView: View {
    @Bindable var model: RawEditorViewModel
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
        model: RawEditorViewModel,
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
        NavigationStack {
            Form {
                Section {
                    TextField(L10n.text("预设名称"), text: $presetName)
                        .focused($nameFocused)
                        .autocorrectionDisabled()
                        .submitLabel(.done)
                        .onSubmit { nameFocused = false }
                        .accessibilityIdentifier("xmpPreset.name")
                } header: {
                    Text(L10n.text("预设名称"))
                } footer: {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(draft.sourceURL.lastPathComponent)
                        if let copyright = report.copyright, !copyright.isEmpty {
                            Text(copyright)
                        }
                    }
                }

                Section {
                    HStack(alignment: .top, spacing: 8) {
                        Image(systemName: "info.circle")
                            .foregroundStyle(.secondary)
                            .padding(.top, 2)
                        Text(L10n.text("导入后将保存至 RawLab 预设库，与原 XMP 文件完全脱离；不会向原文件或照片目录写入任何 sidecar 文件。"))
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    .accessibilityIdentifier("xmpPreset.detachedNotice")
                }

                if !warnings.isEmpty {
                    Section {
                        ForEach(Array(warnings.enumerated()), id: \.offset) { _, warning in
                            HStack(alignment: .top, spacing: 8) {
                                Image(systemName: "exclamationmark.triangle.fill")
                                    .foregroundStyle(.yellow)
                                    .font(.caption)
                                    .padding(.top, 2)
                                Text(warning)
                                    .font(.callout)
                                    .fixedSize(horizontal: false, vertical: true)
                            }
                        }
                    }
                    .accessibilityIdentifier("xmpPreset.warnings")
                }

                Section {
                    mappedSection
                }

                Section {
                    skippedSection
                }

                if let message {
                    Section {
                        Text(message)
                            .foregroundStyle(.red)
                            .fixedSize(horizontal: false, vertical: true)
                            .accessibilityIdentifier("xmpPreset.message")
                    }
                }

            }
            .navigationTitle(L10n.text("导入 XMP 预设"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(L10n.text("取消"), action: onCancel)
                        .accessibilityIdentifier("xmpPreset.cancel")
                }
                ToolbarItem(placement: .confirmationAction) {
                    Button(L10n.text("导入预设"), action: confirmImport)
                        .disabled(AdjustmentPreset.normalizedName(presetName).isEmpty || report.presetPayload == nil)
                        .accessibilityIdentifier("xmpPreset.confirm")
                }
            }
        }
        .tint(.yellow)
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
            } else {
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
                                .multilineTextAlignment(.trailing)
                        }
                    }
                    .padding(.vertical, 2)
                }
            }
        }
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
            } else {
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
        }
        .accessibilityIdentifier("xmpPreset.skipped")
    }

    private func confirmImport() {
        guard let payload = report.presetPayload else {
            message = XmpImportError.nothingMappable.localizedDescription
            return
        }
        do {
            _ = try model.presetStore.create(name: presetName, payload: payload)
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
