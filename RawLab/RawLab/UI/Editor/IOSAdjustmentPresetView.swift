import RawLabKit
import SwiftUI
import UniformTypeIdentifiers

struct IOSAdjustmentPresetView: View {
    @Bindable var model: RawEditorViewModel
    let settings: RawSettings
    var initialSave = false
    var initialXmpImport: XmpPresetImportDraft? = nil
    var onConsumeInitialXmpImport: (() -> Void)? = nil
    var onLibraryChanged: (() -> Void)? = nil
    let requestPhotoAction: (IOSAdjustmentAction) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var presets: [AdjustmentPreset] = []
    @State private var unreadable: [UnreadablePreset] = []
    @State private var libraryError: String?
    @State private var message: String?
    @State private var editing = false
    @State private var renaming: AdjustmentPreset?
    @State private var name = ""
    @State private var scope = "custom"
    @State private var fields = AdjustmentTransferField.common
    @State private var confirmation: Confirmation?
    @State private var started = false
    @State private var choosingXmpPreset = false
    @State private var xmpImportDraft: XmpPresetImportDraft?
    @FocusState private var nameFocused: Bool

    private enum Confirmation {
        case overwrite(AdjustmentPreset, AdjustmentTransferPayload), delete(AdjustmentPreset), deleteUnreadable(UnreadablePreset)
        var nameText: String {
            switch self {
            case .overwrite(let value, _), .delete(let value): return value.name
            case .deleteUnreadable(let value): return value.name ?? L10n.text("损坏的预设")
            }
        }
        var title: String {
            switch self {
            case .overwrite: return "覆盖预设？"
            case .delete, .deleteUnreadable: return "删除预设？"
            }
        }
    }
    private var title: String { editing ? renaming == nil ? "保存预设" : "重命名预设" : "我的预设" }

    private var scopePreview: Result<AdjustmentTransferPayload, Error> {
        Result { try model.previewAdjustmentPayload(scope: scope == "all" ? .all : scope == "modified" ? .modified : .custom(fields), settings: settings) }
    }

    var body: some View {
        Group {
            if let draft = xmpImportDraft {
                IOSXmpPresetImportView(
                    model: model,
                    draft: draft,
                    onCancel: { xmpImportDraft = nil; message = nil },
                    onImported: {
                        xmpImportDraft = nil
                        saved()
                        onLibraryChanged?()
                    }
                )
                .id(draft.id)
            } else {
                NavigationStack {
                    Form {
                        if editing { editorContent } else { libraryContent }
                        if let message {
                            Section { Text(message).foregroundStyle(.secondary).accessibilityIdentifier("preset.message") }
                        }
                    }
                    .navigationTitle(L10n.text(title)).navigationBarTitleDisplayMode(.inline)
                    .toolbar { ToolbarItem(placement: .cancellationAction) {
                        Button(L10n.text(editing ? "取消" : "关闭")) {
                            if editing { editing = false; renaming = nil; message = nil; nameFocused = false }
                            else { dismiss() }
                        }.accessibilityIdentifier("preset.close")
                    } }
                }
            }
        }
        .tint(.yellow)
        .onAppear {
            reload()
            if let pending = initialXmpImport {
                onConsumeInitialXmpImport?()
                editing = false; renaming = nil; message = nil; nameFocused = false
                xmpImportDraft = pending
            }
            guard !started else { return }
            started = true
            if initialSave && xmpImportDraft == nil && libraryError == nil && model.isLookAvailable(for: settings) {
                fields=settings.isHDREditing ? AdjustmentTransferField.hdrCommon : AdjustmentTransferField.common(analogAvailable: model.adjustmentAnalogAvailable)
                name = L10n.text("新预设"); editing = true; nameFocused = true
            }
        }
        .onChange(of: initialXmpImport) { _, pending in
            if let pending {
                onConsumeInitialXmpImport?()
                editing = false; renaming = nil; message = nil; nameFocused = false
                xmpImportDraft = pending
            }
        }
        .fileImporter(
            isPresented: $choosingXmpPreset,
            allowedContentTypes: [UTType(filenameExtension: "xmp") ?? .xml],
            allowsMultipleSelection: false
        ) { result in
            choosingXmpPreset = false
            handleXmpFileSelection(result)
        }
        .alert(L10n.text(confirmation?.title ?? "我的预设"), isPresented: Binding(
            get: { confirmation != nil }, set: { if !$0 { confirmation = nil } }), presenting: confirmation) { pending in
                switch pending {
                case .overwrite(let existing, let payload):
                    Button(L10n.text("覆盖"), role: .destructive) { perform { _ = try model.presetStore.overwrite(existing, payload: payload) } }
                    Button(L10n.text("另存")) { message = L10n.text("请输入不同的预设名称。"); nameFocused = true }
                case .delete(let existing):
                    Button(L10n.text("删除"), role: .destructive) { perform { try model.presetStore.delete(existing) } }
                case .deleteUnreadable(let entry):
                    Button(L10n.text("删除"), role: .destructive) { perform { try model.presetStore.delete(entry) } }
                        .accessibilityIdentifier("preset.deleteUnreadable.confirm")
                }
                Button(L10n.text("取消"), role: .cancel) {}
            } message: { pending in Text(pending.nameText) }
    }

    @ViewBuilder private var libraryContent: some View {
        Section {
            Button(L10n.text("保存当前调整为预设…")) { requestPhotoAction(.presetSave) }
                .disabled(!model.hasImage || model.isBusy || libraryError != nil || !model.isLookAvailable(for: settings)).accessibilityIdentifier("preset.create")
            Button(L10n.text("导入 XMP 预设…")) { choosingXmpPreset = true }
                .disabled(libraryError != nil).accessibilityIdentifier("preset.importXmp")
        }
        if let libraryError {
            Section {
                Text(libraryError).foregroundStyle(.secondary).accessibilityIdentifier("preset.libraryError")
                Button(L10n.text("重新载入"), action: reload).accessibilityIdentifier("preset.reload")
            }
        } else if presets.isEmpty && unreadable.isEmpty {
            Section {
                Text(L10n.text("尚无用户预设")).font(.headline)
                Text(L10n.text("保存所选调整，之后可应用到其他照片。")).foregroundStyle(.secondary)
            }
        } else {
            Section {
                ForEach(presets) { preset in
                    VStack(alignment: .leading, spacing: 8) {
                        Text(preset.name).font(.headline).fixedSize(horizontal: false, vertical: true)
                        DisclosureGroup(L10n.format("已选 %@ 项", String(AdjustmentTransferSummary(payload: preset.payload, analogAvailable: model.adjustmentAnalogAvailable).fieldCount))) {
                            IOSAdjustmentSummaryView(payload: preset.payload, lookName: model.adjustmentSummaryLookName,
                                identifier: "preset.summary.\(preset.id)", analogAvailable: model.adjustmentAnalogAvailable)
                        }
                        HStack {
                            Button(L10n.text("应用")) { requestPhotoAction(.presetApply(preset)) }
                                .frame(minWidth: 44, minHeight: 44)
                                .disabled(!model.hasImage || model.isBusy).accessibilityIdentifier("preset.apply.\(preset.id)")
                            Spacer()
                            Menu {
                                Button(L10n.text("应用到多张照片")) { requestPhotoAction(.presetApplyMultiple(preset)) }
                                    .disabled(!model.hasImage || model.isBusy).accessibilityIdentifier("preset.multiple.\(preset.id)")
                                Button(L10n.text("重命名")) {
                                    renaming = preset; name = preset.name; message = nil; editing = true; nameFocused = true
                                }.accessibilityIdentifier("preset.rename.\(preset.id)")
                                Button(L10n.text("删除"), role: .destructive) { confirmation = .delete(preset) }
                                    .accessibilityIdentifier("preset.delete.\(preset.id)")
                            } label: { Image(systemName: "ellipsis").frame(minWidth: 44, minHeight: 44) }
                                .accessibilityLabel(L10n.format("管理预设：%@", preset.name))
                                .accessibilityIdentifier("preset.manage.\(preset.id)")
                        }.buttonStyle(.borderless)
                    }.accessibilityElement(children: .contain).accessibilityIdentifier("preset.row.\(preset.id)")
                }
                ForEach(unreadable, id: \.json) { entry in
                    VStack(alignment: .leading, spacing: 8) {
                        Text(entry.name ?? L10n.text("损坏的预设")).font(.headline).fixedSize(horizontal: false, vertical: true)
                        Text(L10n.text("无法读取此条目，原文已保留")).font(.caption).foregroundStyle(.secondary)
                        HStack {
                            Spacer()
                            Button(L10n.text("删除"), role: .destructive) { confirmation = .deleteUnreadable(entry) }
                                .frame(minWidth: 44, minHeight: 44)
                                .accessibilityIdentifier("preset.deleteUnreadable")
                        }.buttonStyle(.borderless)
                    }.accessibilityElement(children: .contain).accessibilityIdentifier("preset.rowUnreadable")
                }
            }
        }
    }

    @ViewBuilder private var editorContent: some View {
        Section {
            TextField(L10n.text("预设名称"), text: $name).focused($nameFocused)
                .autocorrectionDisabled().submitLabel(.done).onSubmit { nameFocused = false }
                .accessibilityIdentifier("preset.name")
        }
        if renaming == nil {
            IOSAdjustmentScopeEditor(scope: $scope, fields: $fields, preview: scopePreview,
                lookName: model.adjustmentSummaryLookName, errorMessage: { model.adjustmentErrorMessage($0) }, identifier: "preset.save",
                fieldIdentifier:"preset",titleKey:"调整范围",allowed:model.adjustmentTransferFields(for: settings),
                allowMasksAndHeal: false)
        }
        Section {
            Button(L10n.text("保存预设"), action: save)
                .disabled(AdjustmentPreset.normalizedName(name).isEmpty || renaming == nil && (try? scopePreview.get()) == nil)
                .accessibilityIdentifier("preset.save.confirm")
        }
    }

    private func save() {
        if let renaming { perform { _ = try model.presetStore.rename(renaming, name: name) }; return }
        do {
            let selection: AdjustmentTransferScope = scope == "all" ? .all : scope == "modified" ? .modified : .custom(fields)
            let payload = try model.capturePresetAdjustments(scope: selection, settings: settings)
            do { _ = try model.presetStore.create(name: name, payload: payload); saved() }
            catch AdjustmentPresetError.duplicateName(let existing) {
                if let existing { confirmation = .overwrite(existing, payload) }
                else { message = model.presetErrorMessage(AdjustmentPresetError.duplicateName(nil)) }
            }
        } catch { message = model.presetErrorMessage(error) }
    }
    private func perform(_ action: () throws -> Void) {
        do { try action(); saved() }
        catch {
            message = model.presetErrorMessage(error)
            if error as? AdjustmentPresetError == .changed { editing = false; renaming = nil; reload() }
        }
    }
    private func saved() { editing = false; renaming = nil; message = nil; nameFocused = false; reload() }
    private func handleXmpFileSelection(_ result: Result<[URL], Error>) {
        let url: URL
        switch result {
        case .success(let urls):
            guard let picked = urls.first else { return }
            url = picked
        case .failure(let error):
            if !(error is CancellationError) {
                message = error.localizedDescription
            }
            return
        }
        do {
            let inspection = try model.inspectXmpPreset(at: url)
            if inspection.report.presetPayload != nil {
                message = nil
                xmpImportDraft = XmpPresetImportDraft(sourceURL: url, inspection: inspection)
            } else if inspection.report.kind == .enhancedProfile {
                message = L10n.text("此 XMP 文件为 Enhanced Profile（含 LUT 查找表），请通过「外观 → 导入外观」导入。")
            } else {
                message = XmpImportError.nothingMappable.localizedDescription
            }
        } catch {
            message = error.localizedDescription
        }
    }

    private func reload() {
        do {
            presets = try model.presetStore.list()
            unreadable = try model.presetStore.listUnreadable()
            libraryError = nil
        }
        catch { presets = []; unreadable = []; libraryError = model.presetErrorMessage(error) }
    }
}
