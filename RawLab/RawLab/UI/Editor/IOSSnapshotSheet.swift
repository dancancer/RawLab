import RawLabKit
import SwiftUI

struct IOSSnapshotSheet: View {
    @Bindable var viewModel: RawEditorViewModel
    @Bindable var coordinator: EditorCoordinator
    @Binding var settings: RawSettings
    @Environment(\.dismiss) private var dismiss

    @State private var newName = ""
    @State private var renamingSnapshot: EditSnapshotEntry?
    @State private var renameText = ""
    @State private var deletingSnapshot: EditSnapshotEntry?
    @State private var deletingQuarantined: QuarantinedEditSnapshot?

    private var activeRendition: EditSnapshotRendition {
        viewModel.snapshotRendition(for: settings)
    }

    var body: some View {
        NavigationStack {
            List {
                Section {
                    HStack(spacing: 8) {
                        TextField(L10n.text("快照名称"), text: $newName)
                            .textInputAutocapitalization(.never)
                            .autocorrectionDisabled()
                            .accessibilityIdentifier("snapshot.nameField")
                        Button(L10n.text("保存快照")) {
                            createSnapshot()
                        }
                        .buttonStyle(.borderedProminent)
                        .disabled(!canCreate)
                        .accessibilityIdentifier("snapshot.create")
                    }
                } header: {
                    HStack {
                        Text(L10n.text("调色快照"))
                        Spacer()
                        Text(activeRendition.rawValue.uppercased())
                            .font(.caption2.weight(.semibold))
                            .padding(.horizontal, 6)
                            .padding(.vertical, 2)
                            .background(Color.secondary.opacity(0.18), in: Capsule())
                            .accessibilityIdentifier("snapshot.renditionBadge")
                    }
                }

                if let error = viewModel.snapshotActionError ?? viewModel.snapshotLoadError {
                    Section {
                        Text(error)
                            .font(.footnote)
                            .foregroundStyle(.red)
                            .accessibilityIdentifier("snapshot.error")
                    }
                }

                Section {
                    if viewModel.editSnapshots.isEmpty {
                        VStack(alignment: .leading, spacing: 4) {
                            Text(L10n.text("暂无快照"))
                                .font(.subheadline.weight(.medium))
                            Text(L10n.text("将当前调整保存为快照，随时切换或对比。"))
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        .padding(.vertical, 4)
                        .accessibilityIdentifier("snapshot.empty")
                    } else {
                        ForEach(viewModel.editSnapshots) { snapshot in
                            snapshotRow(snapshot)
                        }
                    }
                }

                if !viewModel.quarantinedEditSnapshots.isEmpty {
                    Section {
                        Text(L10n.format("发现 %@ 个损坏快照，已隔离", "\(viewModel.quarantinedEditSnapshots.count)"))
                            .font(.caption)
                            .foregroundStyle(.orange)
                            .accessibilityIdentifier("snapshot.quarantineBanner")

                        ForEach(viewModel.quarantinedEditSnapshots) { item in
                            HStack {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(item.name.isEmpty ? L10n.text("损坏的快照") : item.name)
                                        .font(.subheadline)
                                    Text(item.reason)
                                        .font(.caption2)
                                        .foregroundStyle(.secondary)
                                        .lineLimit(2)
                                }
                                Spacer()
                                Button(L10n.text("删除"), role: .destructive) {
                                    deletingQuarantined = item
                                }
                                .buttonStyle(.borderless)
                                .accessibilityIdentifier("snapshot.quarantine.delete.\(item.snapshotID)")
                            }
                        }
                    } header: {
                        Text(L10n.text("损坏的快照"))
                    }
                }
            }
            .navigationTitle(L10n.text("调色快照"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(L10n.text("关闭")) { dismiss() }
                        .accessibilityIdentifier("snapshot.close")
                }
            }
            .onAppear {
                viewModel.snapshotActionError = nil
                viewModel.reloadEditSnapshots(isHDREditing: settings.isHDREditing)
            }
            .alert(L10n.text("重命名"), isPresented: Binding(
                get: { renamingSnapshot != nil },
                set: { if !$0 { renamingSnapshot = nil } }
            )) {
                TextField(L10n.text("快照名称"), text: $renameText)
                Button(L10n.text("取消"), role: .cancel) { renamingSnapshot = nil }
                Button(L10n.text("保存")) {
                    if let target = renamingSnapshot {
                        let trimmed = renameText.trimmingCharacters(in: .whitespacesAndNewlines)
                        _ = viewModel.renameEditSnapshot(target, to: trimmed, isHDREditing: settings.isHDREditing)
                    }
                    renamingSnapshot = nil
                }
            }
            .confirmationDialog(
                L10n.text("删除"),
                isPresented: Binding(
                    get: { deletingSnapshot != nil || deletingQuarantined != nil },
                    set: {
                        if !$0 {
                            deletingSnapshot = nil
                            deletingQuarantined = nil
                        }
                    }
                ),
                titleVisibility: .visible
            ) {
                Button(L10n.text("删除"), role: .destructive) {
                    if let target = deletingSnapshot {
                        _ = viewModel.deleteEditSnapshot(target, isHDREditing: settings.isHDREditing)
                        deletingSnapshot = nil
                    } else if let quarantined = deletingQuarantined {
                        _ = viewModel.deleteQuarantinedEditSnapshot(quarantined, isHDREditing: settings.isHDREditing)
                        deletingQuarantined = nil
                    }
                }
                Button(L10n.text("取消"), role: .cancel) {
                    deletingSnapshot = nil
                    deletingQuarantined = nil
                }
            }
        }
        .tint(.yellow)
    }

    private var canCreate: Bool {
        viewModel.canCreateEditSnapshot(settings: settings)
            && !newName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
    }

    @ViewBuilder
    private func snapshotRow(_ snapshot: EditSnapshotEntry) -> some View {
        let isPinned = isSnapshotPinned(snapshot)
        VStack(alignment: .leading, spacing: 8) {
            HStack(spacing: 8) {
                Text(snapshot.name)
                    .font(.body.weight(.medium))
                Text(snapshot.rendition.rawValue.uppercased())
                    .font(.caption2.weight(.semibold))
                    .foregroundStyle(.secondary)
                    .padding(.horizontal, 5)
                    .padding(.vertical, 2)
                    .background(Color.secondary.opacity(0.14), in: Capsule())
                if isPinned {
                    Text(L10n.text("参考"))
                        .font(.caption2.weight(.semibold))
                        .foregroundStyle(.yellow)
                        .padding(.horizontal, 6)
                        .padding(.vertical, 2)
                        .background(Color.yellow.opacity(0.16), in: Capsule())
                }
                Spacer()
                Text(Date(timeIntervalSince1970: Double(snapshot.updatedAtMs) / 1000.0), style: .date)
                    .font(.caption2)
                    .foregroundStyle(.secondary)
            }

            HStack(spacing: 10) {
                Button(L10n.text("应用")) {
                    applySnapshot(snapshot)
                }
                .buttonStyle(.borderedProminent)
                .controlSize(.small)
                .disabled(!viewModel.canApplyEditSnapshot)
                .accessibilityIdentifier("snapshot.apply.\(snapshot.snapshotID)")

                Button(L10n.text("在参考视图中对比")) {
                    compareSnapshot(snapshot)
                }
                .buttonStyle(.bordered)
                .controlSize(.small)
                .disabled(!viewModel.hasImage || viewModel.hasAdjustmentDraft)
                .accessibilityIdentifier("snapshot.compare.\(snapshot.snapshotID)")

                Spacer()

                Menu {
                    Button(L10n.text("重命名")) {
                        renameText = snapshot.name
                        renamingSnapshot = snapshot
                    }
                    Button(L10n.text("删除"), role: .destructive) {
                        deletingSnapshot = snapshot
                    }
                } label: {
                    Image(systemName: "ellipsis.circle")
                        .font(.body)
                }
                .accessibilityIdentifier("snapshot.more.\(snapshot.snapshotID)")
            }
        }
        .padding(.vertical, 4)
        .accessibilityElement(children: .contain)
    }

    private func isSnapshotPinned(_ snapshot: EditSnapshotEntry) -> Bool {
        if case .snapshot(let id, _) = viewModel.referenceSource {
            return id == snapshot.snapshotID
        }
        return false
    }

    private func createSnapshot() {
        let trimmed = newName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else {
            viewModel.snapshotActionError = L10n.text("请输入快照名称。")
            return
        }
        if viewModel.createEditSnapshot(name: trimmed, settings: settings) != nil {
            newName = ""
        }
    }

    private func applySnapshot(_ snapshot: EditSnapshotEntry) {
        guard viewModel.applyEditSnapshot(snapshot, settings: settings) else { return }
        if let restored = viewModel.adjustmentRestoredSettings {
            settings = restored
        }
        dismiss()
    }

    private func compareSnapshot(_ snapshot: EditSnapshotEntry) {
        viewModel.pinSnapshotReference(snapshot)
        let kind = ReferenceSourceKind.snapshot(id: snapshot.snapshotID, name: snapshot.name)
        coordinator.referenceView.pin(kind)
        let mode: PhotoComparisonMode = coordinator.referenceView.layoutMode == .wipe ? .wipe : .sideBySide
        if !coordinator.photoViewing.enabled || coordinator.photoViewing.preferredMode != mode {
            coordinator.photoViewing.selectMode(mode)
        }
        dismiss()
    }
}

struct IOSReferenceRecentPhotoSheet: View {
    @Bindable var viewModel: RawEditorViewModel
    @Bindable var coordinator: EditorCoordinator
    let photoPreviews: IOSPhotoPreviewLibrary
    @Environment(\.dismiss) private var dismiss

    private var candidates: [RecentPhoto] {
        viewModel.activeReferenceCandidates(recentPhotos: photoPreviews.photos)
    }

    var body: some View {
        NavigationStack {
            List {
                Section(L10n.text("打开外部参考图…")) {
                    Button {
                        dismiss()
                        coordinator.photoPickerKind = .referencePhoto
                        coordinator.showingPhotoImporter = true
                    } label: {
                        Label(L10n.text("从照片图库导入"), systemImage: "photo.on.rectangle")
                    }
                    .accessibilityIdentifier("reference.importPhotos")

                    Button {
                        dismiss()
                        coordinator.documentImportKind = .referencePhoto
                        coordinator.showingDocumentImporter = true
                    } label: {
                        Label(L10n.text("从文件导入"), systemImage: "folder")
                    }
                    .accessibilityIdentifier("reference.importFiles")
                }

                Section(L10n.text("对比当前文件夹照片")) {
                    if candidates.isEmpty {
                        Text(L10n.text("当前文件夹没有其他照片"))
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                            .accessibilityIdentifier("reference.recentEmpty")
                    } else {
                        ForEach(candidates) { photo in
                            Button {
                                selectRecentPhoto(photo)
                            } label: {
                                HStack(spacing: 12) {
                                    Image(systemName: "photo")
                                        .foregroundStyle(.secondary)
                                    VStack(alignment: .leading, spacing: 2) {
                                        Text(photo.displayName)
                                            .font(.body)
                                            .foregroundStyle(.primary)
                                            .lineLimit(1)
                                    }
                                    Spacer()
                                }
                            }
                            .accessibilityIdentifier("reference.recent.\(photo.id)")
                        }
                    }
                }
            }
            .navigationTitle(L10n.text("对比与参考视图"))
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button(L10n.text("关闭")) { dismiss() }
                        .accessibilityIdentifier("reference.picker.close")
                }
            }
            .task {
                if photoPreviews.photos.isEmpty {
                    await photoPreviews.reload(editDirectory: viewModel.editPersistence?.directory)
                }
            }
        }
        .tint(.yellow)
    }

    private func selectRecentPhoto(_ photo: RecentPhoto) {
        let displayURL = URL(fileURLWithPath: photo.displayName)
        let kind = ReferenceSourceKind.folderPhoto(displayURL)
        viewModel.pinRecentReferencePhoto(photo, library: photoPreviews)
        coordinator.referenceView.pin(kind)
        let mode: PhotoComparisonMode = coordinator.referenceView.layoutMode == .wipe ? .wipe : .sideBySide
        if !coordinator.photoViewing.enabled || coordinator.photoViewing.preferredMode != mode {
            coordinator.photoViewing.selectMode(mode)
        }
        dismiss()
    }
}
