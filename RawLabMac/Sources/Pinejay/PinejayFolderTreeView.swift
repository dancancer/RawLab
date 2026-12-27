import RawLabKit
import SwiftUI

/// 松鸦文件夹树，操作和“本地文件”的文件夹树一致：点名字打开，点箭头展开或收起。
struct PinejayFolderTreeView: View {
    @Environment(\.locale) private var localizationLocale
    let pinejay: PinejayLibraryController
    static let rowHeight: CGFloat = 27

    var body: some View {
        let _ = localizationLocale
        let rows = pinejay.folderTree.rows(in: pinejay.folders)
        if rows.isEmpty {
            Text(L10n.text("松鸦中暂无照片文件夹"))
                .font(.caption)
                .foregroundStyle(.secondary)
                .padding(10)
                .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        } else {
            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(spacing: 0) {
                        ForEach(rows) { row in
                            folderRow(row)
                                .padding(.leading, CGFloat(min(row.depth, 8)) * 9)
                                .id(row.id)
                        }
                    }
                    .padding(.horizontal, 6)
                    .padding(.vertical, 4)
                }
                .accessibilityIdentifier("pinejay.folders.scroll")
                .onChange(of: pinejay.activeFolderLocation) { _, location in
                    // 不指定位置：已经看得见就不滚，从别处返回上一级时才滚过去
                    if let location { proxy.scrollTo(location) }
                }
            }
        }
    }

    private func folderRow(_ row: PinejayFolderTree.Row) -> some View {
        let active = row.id == pinejay.activeFolderLocation
        let offline = row.folder.isOffline
        return HStack(spacing: 2) {
            if row.canExpand {
                Button {
                    Task { await pinejay.toggleFolder(row.id) }
                } label: {
                    Image(systemName: row.isExpanded ? "chevron.down" : "chevron.right")
                        .font(.system(size: 8, weight: .semibold))
                        .foregroundStyle(.secondary)
                        .frame(width: 22, height: Self.rowHeight)
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityLabel(row.name)
                .accessibilityValue(L10n.text(row.isExpanded ? "已展开" : "已收起"))
                .accessibilityIdentifier("pinejay.folder.disclosure.\(row.id.folderID)/\(row.id.dir)")
            } else {
                Color.clear.frame(width: 22, height: Self.rowHeight).accessibilityHidden(true)
            }
            Button {
                Task { await pinejay.browseFolder(row.folder, dir: row.id.dir) }
            } label: {
                HStack(spacing: 6) {
                    Image(systemName: offline && row.depth == 0 ? "externaldrive.badge.xmark" : "folder")
                        .foregroundStyle(active || (offline && row.depth == 0) ? Color.yellow : Color.secondary)
                    Text(row.name).lineLimit(1).truncationMode(.middle)
                    Spacer(minLength: 0)
                    if row.isLoading {
                        ProgressView().controlSize(.mini)
                    } else if offline && row.depth == 0 {
                        Text(L10n.text("未连接"))
                            .font(.system(size: 10))
                            .foregroundStyle(.yellow)
                    }
                    Text("\(row.photos)")
                        .font(.caption2.monospacedDigit())
                        .foregroundStyle(.secondary)
                }
                .font(.system(size: 12, weight: active ? .semibold : .regular))
                .padding(.horizontal, 4)
                .frame(height: Self.rowHeight)
                .background(active ? Color.yellow.opacity(0.10) : .clear, in: RoundedRectangle(cornerRadius: 4))
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .help(row.id.dir.isEmpty ? row.folder.path : "\(row.folder.name)/\(row.id.dir)")
            .accessibilityLabel(row.name)
            .accessibilityAddTraits(active ? .isSelected : [])
            .accessibilityIdentifier("pinejay.folder.\(row.id.folderID)/\(row.id.dir)")
        }
    }
}

/// 照片区标题上方的“返回上一级”：写着上级的名字，整行都能点。
struct PinejayFolderUpButton: View {
    let pinejay: PinejayLibraryController
    let parentName: String

    var body: some View {
        Button {
            Task { await pinejay.goUpFolder() }
        } label: {
            HStack(spacing: 4) {
                Image(systemName: "chevron.left").font(.system(size: 9, weight: .semibold))
                Text(parentName).font(.system(size: 11)).lineLimit(1).truncationMode(.middle)
                Spacer(minLength: 0)
            }
            .foregroundStyle(.secondary)
            .frame(height: 22)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help(L10n.text("上一级"))
        .accessibilityLabel(L10n.text("上一级"))
        .accessibilityValue(parentName)
        .accessibilityIdentifier("pinejay.folder.up")
    }
}
