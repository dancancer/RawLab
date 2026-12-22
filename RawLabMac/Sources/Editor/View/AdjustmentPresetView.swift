import AppKit
import RawLabKit
import RawLabNative
import SwiftUI
import UniformTypeIdentifiers

struct AdjustmentPresetView: View {
    @Bindable var model: EditorModel
    var startSaving = false
    let onApplyCurrent: (AdjustmentPreset) -> Void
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
    @State private var includeCaptureSharpening = false
    @State private var applying: AdjustmentPreset?
    @State private var confirmation: Confirmation?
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
    private var selectedScope: AdjustmentTransferScope {
        let cs = model.canTransferCaptureSharpening && includeCaptureSharpening
        switch scope {
        case "all": return .all(includeCaptureSharpening: cs)
        case "modified": return .modified(includeCaptureSharpening: cs)
        default: return .custom(fields, includeCaptureSharpening: cs)
        }
    }

    private var scopePreview: Result<AdjustmentTransferPayload, Error> {
        Result { try model.previewAdjustmentPayload(scope: selectedScope) }
    }

    var body: some View {
        Group {
            if let applying {
                AdjustmentTransferView(model: model, kind: .paste, preset: applying, onClose: { self.applying = nil; reload() })
                    .id(applying.id)
            } else if let draft = xmpImportDraft {
                XmpPresetImportView(
                    model: model,
                    draft: draft,
                    onCancel: { xmpImportDraft = nil; message = nil },
                    onImported: { xmpImportDraft = nil; saved() }
                )
                .id(draft.id)
            } else {
                VStack(alignment: .leading, spacing: 16) {
                    HStack {
                        Text(L10n.text(title)).font(.title2.weight(.semibold))
                        Spacer()
                        Button(L10n.text(editing ? "取消" : "关闭")) {
                            if editing { editing = false; renaming = nil; message = nil }
                            else { dismiss() }
                        }.keyboardShortcut(.cancelAction).accessibilityIdentifier("preset.close")
                    }
                    if editing { editorContent } else { libraryContent }
                    if let message {
                        Text(message).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                            .accessibilityIdentifier("preset.message")
                    }
                }.padding(24).frame(width: 600).frame(minHeight: 380, maxHeight: 680).tint(.yellow)
            }
        }
        .onAppear {
            reload()
            if let pending = model.pendingXmpPresetImport {
                model.pendingXmpPresetImport = nil
                xmpImportDraft = pending
            } else if startSaving && libraryError == nil && model.canCapturePresetPhoto {
                startEditor()
            }
        }
        .onChange(of: model.pendingXmpPresetImport) { _, pending in
            if let pending {
                model.pendingXmpPresetImport = nil
                editing = false; renaming = nil; message = nil
                xmpImportDraft = pending
            }
        }
        .onChange(of: model.presetLibraryRevision) { _, _ in reload() }
        .sheet(isPresented: Binding(get: { model.geometryDraftDeparturePending }, set: { _ in })) {
            MacGeometryDeparturePrompt(model: model)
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
            } message: { pending in Text(pending.nameText).fixedSize(horizontal: false, vertical: true) }
    }

    private var libraryContent: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 10) {
                Button(L10n.text("保存当前调整为预设…")) {
                    model.preparePresetAction(startEditor)
                }.buttonStyle(.borderedProminent).disabled(!model.canCapturePresetPhoto || libraryError != nil)
                    .accessibilityIdentifier("preset.create")
                Button(L10n.text("导入 XMP 预设…")) {
                    importXmpPreset()
                }.disabled(libraryError != nil)
                    .accessibilityIdentifier("preset.importXmp")
            }
            if let libraryError {
                Text(libraryError).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("preset.libraryError")
                Button(L10n.text("重新载入"), action: reload).accessibilityIdentifier("preset.reload")
                Spacer(minLength: 0)
            } else if presets.isEmpty && unreadable.isEmpty {
                VStack(alignment: .leading, spacing: 8) {
                    Text(L10n.text("尚无用户预设")).font(.headline)
                    Text(L10n.text("保存所选调整，之后可应用到其他照片。")).foregroundStyle(.secondary)
                }.padding(.vertical, 24).frame(maxWidth: .infinity, alignment: .leading)
                Spacer(minLength: 0)
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 0) {
                        ForEach(presets) { preset in
                            VStack(alignment: .leading, spacing: 8) {
                            HStack(spacing: 12) {
                                VStack(alignment: .leading, spacing: 4) {
                                    Text(preset.name).font(.headline).lineLimit(2).help(preset.name)
                                    Text(L10n.format("已选 %@ 项", String(AdjustmentTransferSummary(payload: preset.payload, analogAvailable: model.adjustmentAnalogAvailable).fieldCount))).font(.caption).foregroundStyle(.secondary)
                                }.frame(maxWidth: .infinity, alignment: .leading)
                                Button(L10n.text("应用到当前照片")) { onApplyCurrent(preset) }
                                    .disabled(!model.canUsePresetPhoto).accessibilityIdentifier("preset.apply.\(preset.id)")
                                Menu {
                                    Button(L10n.text("应用到多张照片")) {
                                        model.preparePresetAction { applying = preset; message = nil }
                                    }.disabled(!model.canApplyPresetToPhotos)
                                    Button(L10n.text("重命名")) { renaming = preset; name = preset.name; message = nil; editing = true; nameFocused = true }
                                    Button(L10n.text("删除"), role: .destructive) { confirmation = .delete(preset) }
                                } label: { Image(systemName: "ellipsis") }
                                    .menuStyle(.borderlessButton).fixedSize()
                                    .accessibilityLabel(L10n.format("管理预设：%@", preset.name))
                                    .accessibilityIdentifier("preset.manage.\(preset.id)")
                            }
                            DisclosureGroup(L10n.text("查看调整范围")) {
                                AdjustmentSummaryView(payload: preset.payload, lookName: model.adjustmentSummaryLookName,
                                    identifier: "preset.summary.\(preset.id)", analogAvailable: model.adjustmentAnalogAvailable)
                            }
                            }.padding(.vertical, 12).accessibilityIdentifier("preset.row.\(preset.id)")
                            Divider()
                        }
                        ForEach(unreadable, id: \.json) { entry in
                            HStack(spacing: 12) {
                                VStack(alignment: .leading, spacing: 4) {
                                    Text(entry.name ?? L10n.text("损坏的预设")).font(.headline).lineLimit(2)
                                    Text(L10n.text("无法读取此条目，原文已保留")).font(.caption).foregroundStyle(.secondary)
                                }.frame(maxWidth: .infinity, alignment: .leading)
                                Button(L10n.text("删除"), role: .destructive) { confirmation = .deleteUnreadable(entry) }
                                    .accessibilityIdentifier("preset.deleteUnreadable")
                            }.padding(.vertical, 12).accessibilityIdentifier("preset.rowUnreadable")
                            Divider()
                        }
                    }
                }.frame(minHeight: 220, maxHeight: 460)
            }
        }
    }

    private var editorContent: some View {
        VStack(alignment: .leading, spacing: 12) {
            TextField(L10n.text("预设名称"), text: $name).textFieldStyle(.roundedBorder)
                .focused($nameFocused).accessibilityIdentifier("preset.name")
            if renaming == nil {
                AdjustmentScopeEditor(
                    scope: $scope,
                    fields: $fields,
                    preview: scopePreview,
                    lookName: model.adjustmentSummaryLookName,
                    errorMessage: { model.adjustmentErrorMessage($0) },
                    identifier: "preset.save",
                    titleKey: "调整范围",
                    allowed: model.adjustmentTransferFields,
                    includeCaptureSharpening: $includeCaptureSharpening,
                    allowsCaptureSharpening: model.canTransferCaptureSharpening
                )
            }
            HStack {
                Spacer()
                Button(L10n.text("保存"), action: save).buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
                    .disabled(AdjustmentPreset.normalizedName(name).isEmpty || renaming == nil && (try? scopePreview.get()) == nil)
                    .accessibilityIdentifier("preset.save.confirm")
            }
        }
    }
    private func save() {
        if let renaming { perform { _ = try model.presetStore.rename(renaming, name: name) }; return }
        do {
            let payload = try model.capturePresetAdjustments(scope: selectedScope)
            do { _ = try model.presetStore.create(name: name, payload: payload); saved() }
            catch AdjustmentPresetError.duplicateName(let existing) {
                if let existing { confirmation = .overwrite(existing, payload) }
                else { message = model.presetErrorMessage(AdjustmentPresetError.duplicateName(nil)) }
            }
        } catch { message = model.presetErrorMessage(error) }
    }
    private func startEditor() {
        name = L10n.text("新预设"); scope = "custom"
        fields = model.settings.isHDREditing ? AdjustmentTransferField.hdrCommon : AdjustmentTransferField.common(analogAvailable: model.adjustmentAnalogAvailable)
        includeCaptureSharpening = false
        renaming = nil; message = nil; editing = true; nameFocused = true
    }
    private func perform(_ action: () throws -> Void) {
        do { try action(); saved() }
        catch {
            message = model.presetErrorMessage(error)
            if error as? AdjustmentPresetError == .changed { editing = false; renaming = nil; reload() }
        }
    }
    private func saved() { editing = false; renaming = nil; message = nil; reload() }
    private func reload() {
        do {
            presets = try model.presetStore.list()
            unreadable = try model.presetStore.listUnreadable()
            libraryError = nil
        }
        catch { presets = []; unreadable = []; libraryError = model.presetErrorMessage(error) }
    }
    private func importXmpPreset() {
        let panel = NSOpenPanel()
        panel.title = L10n.text("导入 XMP 预设")
        panel.allowedContentTypes = [UTType(filenameExtension: "xmp") ?? .xml]
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let url = panel.url else { return }
        do {
            let inspection = try (RawLabCoreBackends.xmpImport?.inspectFile(at: url) ?? XmpImportNative.inspect(fileAt: url))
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
}
