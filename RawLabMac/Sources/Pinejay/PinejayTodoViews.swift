import RawLabKit
import SwiftUI

/// 松鸦侧栏最上方的“待修”和张数。
struct PinejayTodoRow: View {
    @Bindable var pinejay: PinejayLibraryController
    let album: PinejayAlbum

    var body: some View {
        let active = pinejay.category == .todo
        let targetID = "album:\(album.id)"
        HStack(spacing: 4) {
            Button {
                pinejay.selectCategory(.todo)
            } label: {
                HStack(spacing: 6) {
                    Image(systemName: "checklist")
                        .foregroundStyle(active ? Color.yellow : Color.secondary)
                    Text(PinejayBrowseCategory.todo.title)
                    Spacer(minLength: 0)
                    if pinejay.albumExport.sidebarProgressText(for: targetID) == nil {
                        Text("\(album.photos)")
                            .font(.caption2.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                }
                .font(.system(size: 12, weight: active ? .semibold : .regular))
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            if let progressText = pinejay.albumExport.sidebarProgressText(for: targetID) {
                let isPaused: Bool = {
                    if case .pausedAuthRequired = pinejay.albumExport.phase { return true }
                    return false
                }()
                PinejayAlbumExportSidebarBadge(
                    progressText: progressText,
                    fraction: pinejay.albumExport.progressFraction,
                    isPaused: isPaused,
                    onTap: { pinejay.albumExport.reopenSheet() }
                )
            }
        }
        .padding(.horizontal, 8)
        .frame(height: 27)
        .background(active ? Color.yellow.opacity(0.10) : .clear, in: RoundedRectangle(cornerRadius: 4))
        .padding(.horizontal, 6)
        .padding(.vertical, 3)
        .contextMenu {
            Button(L10n.text("导出成片…")) {
                pinejay.openAlbumExport(for: album, isTodo: true)
            }
            .disabled(!pinejay.connection.isConnected)
        }
        .accessibilityIdentifier("pinejay.todo")
    }
}

/// 画布顶部的待修操作条：完成并下一张、撤回、出错说明。
struct PinejayTodoBar: View {
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel

    var body: some View {
        HStack(spacing: 10) {
            Image(systemName: pinejay.todo.message == nil ? "checklist" : "exclamationmark.triangle.fill")
                .foregroundStyle(.yellow)
            Text(pinejay.todo.message ?? countText)
                .font(.callout)
                .foregroundStyle(.primary)
                .lineLimit(2)
            if pinejay.isTodoPhoto(model.activeRemotePhoto) {
                Button {
                    Task { await pinejay.finishTodoPhoto(in: model) }
                } label: {
                    Text(L10n.text("完成并下一张"))
                        .font(.caption.weight(.semibold))
                        .foregroundStyle(.black)
                        .padding(.horizontal, 10)
                        .padding(.vertical, 4)
                        .background(Color.yellow, in: RoundedRectangle(cornerRadius: 5))
                }
                .buttonStyle(.plain)
                .disabled(!pinejay.canFinishTodoPhoto(in: model))
                .accessibilityIdentifier("pinejay.todo.finish")
            }
            if pinejay.todo.undo != nil {
                Button(L10n.text("撤回")) {
                    Task { await pinejay.undoTodoRemoval() }
                }
                .buttonStyle(.bordered)
                .controlSize(.small)
                .disabled(pinejay.todo.working)
                .help(L10n.text("把刚才那张放回待修里原来的位置"))
                .accessibilityIdentifier("pinejay.todo.undo")
            }
        }
        .padding(.horizontal, 12)
        .padding(.vertical, 8)
        .background(Color.black.opacity(0.84), in: RoundedRectangle(cornerRadius: 8))
        .overlay {
            RoundedRectangle(cornerRadius: 8)
                .strokeBorder(Color.yellow.opacity(0.45), lineWidth: 1)
        }
        .padding(.horizontal, 12)
        .padding(.top, 6)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.todo.bar")
    }

    private var countText: String {
        let count = pinejay.todo.album?.photos ?? 0
        return count == 0 ? L10n.text("待修的都修完了") : L10n.format("待修还剩 %@ 张", String(count))
    }
}
