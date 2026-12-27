import RawLabKit
import SwiftUI

struct SnapshotLibraryPopover: View {
    @Bindable var model: EditorModel
    var pinejay: PinejayLibraryController? = nil
    let onCompareSnapshot: (EditSnapshotEntry) -> Void
    @Environment(\.dismiss) private var dismiss
    @Environment(\.locale) private var localizationLocale
    @State private var newName = ""
    @State private var renamingID: String?
    @State private var renameText = ""

    var body: some View {
        let _ = localizationLocale
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 8) {
                Text(L10n.text("调色快照"))
                    .font(.headline)
                Text(model.snapshotRendition.badgeTitle)
                    .font(.caption2.weight(.semibold))
                    .padding(.horizontal, 6)
                    .padding(.vertical, 2)
                    .background(Color.yellow.opacity(0.18), in: Capsule())
                    .foregroundStyle(.yellow)
                    .accessibilityIdentifier("snapshots.renditionBadge")
                Spacer()
                Button(L10n.text("关闭")) {
                    dismiss()
                }
                .buttonStyle(.borderless)
                .accessibilityIdentifier("snapshots.close")
            }

            HStack(spacing: 8) {
                TextField(L10n.text("快照名称"), text: $newName)
                    .textFieldStyle(.roundedBorder)
                    .onSubmit { createSnapshot() }
                    .accessibilityIdentifier("snapshots.create.name")
                Button(L10n.text("保存快照")) {
                    createSnapshot()
                }
                .buttonStyle(.borderedProminent)
                .tint(.yellow)
                .disabled(!model.canCreateEditSnapshot || newName.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                .accessibilityIdentifier("snapshots.create.confirm")
            }

            if let error = model.snapshotActionError ?? model.snapshotLoadError {
                Text(error)
                    .font(.caption)
                    .foregroundStyle(.yellow)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("snapshots.error")
            }

            if !model.quarantinedEditSnapshots.isEmpty {
                VStack(alignment: .leading, spacing: 6) {
                    HStack(spacing: 6) {
                        Image(systemName: "exclamationmark.triangle.fill")
                            .foregroundStyle(.yellow)
                        Text(L10n.format("发现 %@ 个损坏快照，已隔离", String(model.quarantinedEditSnapshots.count)))
                            .font(.caption.weight(.semibold))
                    }
                    ForEach(model.quarantinedEditSnapshots) { item in
                        HStack(spacing: 8) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text(item.name.isEmpty ? L10n.text("损坏的快照") : item.name)
                                    .font(.caption)
                                    .lineLimit(1)
                                Text(L10n.text("无法读取此快照，已跳过应用"))
                                    .font(.caption2)
                                    .foregroundStyle(.secondary)
                            }
                            Spacer(minLength: 4)
                            Button(L10n.text("删除"), role: .destructive) {
                                _ = model.deleteQuarantinedEditSnapshot(item)
                            }
                            .buttonStyle(.bordered)
                            .controlSize(.small)
                            .accessibilityIdentifier("snapshots.quarantined.delete.\(item.id)")
                        }
                    }
                }
                .padding(8)
                .background(Color.yellow.opacity(0.08), in: RoundedRectangle(cornerRadius: 6))
                .overlay(RoundedRectangle(cornerRadius: 6).stroke(Color.yellow.opacity(0.3), lineWidth: 1))
                .accessibilityIdentifier("snapshots.quarantined.banner")
            }

            Divider()

            if model.editSnapshots.isEmpty {
                VStack(alignment: .leading, spacing: 4) {
                    Text(L10n.text("暂无快照"))
                        .font(.subheadline.weight(.medium))
                    Text(L10n.text("将当前调整保存为快照，随时切换或对比。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .padding(.vertical, 12)
                .accessibilityIdentifier("snapshots.empty")
            } else {
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 8) {
                        ForEach(model.editSnapshots) { entry in
                            snapshotRow(entry)
                            Divider()
                        }
                    }
                }
                .frame(maxHeight: 280)
            }

            if let pinejay, model.activeRemotePhoto != nil {
                Divider()
                PinejayRemoteSnapshotsSection(pinejay: pinejay, model: model) {
                    dismiss()
                }
            }
        }
        .padding(14)
        .frame(width: 380)
        .onAppear {
            model.snapshotActionError = nil
            model.reloadEditSnapshots()
        }
    }

    @ViewBuilder
    private func snapshotRow(_ entry: EditSnapshotEntry) -> some View {
        if renamingID == entry.id {
            HStack(spacing: 6) {
                TextField(L10n.text("快照名称"), text: $renameText)
                    .textFieldStyle(.roundedBorder)
                    .onSubmit { commitRename(entry) }
                    .accessibilityIdentifier("snapshots.rename.field.\(entry.id)")
                Button(L10n.text("保存")) {
                    commitRename(entry)
                }
                .buttonStyle(.borderedProminent)
                .controlSize(.small)
                .disabled(renameText.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                .accessibilityIdentifier("snapshots.rename.confirm.\(entry.id)")
                Button(L10n.text("取消")) {
                    renamingID = nil
                    renameText = ""
                }
                .buttonStyle(.bordered)
                .controlSize(.small)
            }
        } else {
            VStack(alignment: .leading, spacing: 6) {
                HStack(spacing: 8) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(entry.name)
                            .font(.subheadline.weight(.medium))
                            .lineLimit(1)
                            .truncationMode(.middle)
                        Text(formattedDate(ms: entry.updatedAtMs))
                            .font(.caption2)
                            .foregroundStyle(.secondary)
                    }
                    Spacer(minLength: 4)
                    Button(L10n.text("应用")) {
                        if model.applyEditSnapshot(entry) {
                            dismiss()
                        }
                    }
                    .buttonStyle(.borderedProminent)
                    .tint(.yellow)
                    .controlSize(.small)
                    .disabled(!model.canApplyEditSnapshot)
                    .accessibilityIdentifier("snapshots.apply.\(entry.id)")

                    Button {
                        onCompareSnapshot(entry)
                        dismiss()
                    } label: {
                        Image(systemName: "rectangle.split.2x1")
                    }
                    .buttonStyle(.bordered)
                    .controlSize(.small)
                    .help(L10n.text("在参考视图中对比"))
                    .accessibilityLabel(L10n.text("在参考视图中对比"))
                    .disabled(model.geometryDraft != nil || model.result == nil)
                    .accessibilityIdentifier("snapshots.compare.\(entry.id)")

                    Menu {
                        Button(L10n.text("在参考视图中对比")) {
                            onCompareSnapshot(entry)
                            dismiss()
                        }
                        .disabled(model.geometryDraft != nil || model.result == nil)
                        Button(L10n.text("重命名")) {
                            renamingID = entry.id
                            renameText = entry.name
                        }
                        Divider()
                        Button(L10n.text("删除"), role: .destructive) {
                            _ = model.deleteEditSnapshot(entry)
                        }
                    } label: {
                        Image(systemName: "ellipsis")
                    }
                    .menuStyle(.borderlessButton)
                    .fixedSize()
                    .accessibilityIdentifier("snapshots.manage.\(entry.id)")
                }
            }
            .accessibilityIdentifier("snapshots.row.\(entry.id)")
        }
    }

    private func createSnapshot() {
        let trimmed = newName.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return }
        if model.createEditSnapshot(name: trimmed) != nil {
            newName = ""
        }
    }

    private func commitRename(_ entry: EditSnapshotEntry) {
        let trimmed = renameText.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty else { return }
        if model.renameEditSnapshot(entry, to: trimmed) != nil {
            renamingID = nil
            renameText = ""
        }
    }

    private func formattedDate(ms: Int64) -> String {
        let date = Date(timeIntervalSince1970: TimeInterval(ms) / 1000.0)
        return DateFormatter.localizedString(from: date, dateStyle: .short, timeStyle: .short)
    }
}
