import AppKit
import RawLabKit
import SwiftUI

/// 选片模式下的松鸦自适应照片网格容器。
struct PinejaySelectionView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    var onPhotoOpened: () -> Void = {}
    var onAddToCollection: ([URL]) -> Void = { _ in }

    private var canAddToCollection: Bool {
        !model.exporting && !model.importing && pinejay.connection.isConnected
    }

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 0) {
            if let exportTarget = pinejay.currentExportableTarget {
                HStack(spacing: 10) {
                    Text(exportTarget.title)
                        .font(.system(size: 13, weight: .semibold))
                        .lineLimit(1)
                        .truncationMode(.tail)
                    if let total = pinejay.totalPhotos, !pinejay.loadingPhotos {
                        Text(L10n.format("%@ 张", String(total)))
                            .font(.caption.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                    Spacer(minLength: 8)
                    Button {
                        pinejay.openCurrentTargetExport()
                    } label: {
                        Label(L10n.text("导出成片…"), systemImage: "square.and.arrow.up")
                            .font(.system(size: 12, weight: .medium))
                    }
                    .buttonStyle(.bordered)
                    .controlSize(.small)
                    .disabled(!pinejay.connection.isConnected)
                    .help(pinejay.connection.isConnected
                          ? L10n.text("导出成片…")
                          : L10n.text("未连接松鸦，请先连接后再导出。"))
                    .accessibilityIdentifier("pinejay.selection.exportAlbum")
                }
                .padding(.horizontal, 14)
                .padding(.vertical, 8)
                .background(Color(nsColor: .windowBackgroundColor))
                Divider()
            }
            if !pinejay.connection.isConnected {
                VStack(spacing: 10) {
                    Image(systemName: "photo.on.rectangle.angled")
                        .font(.largeTitle)
                        .foregroundStyle(.secondary)
                    Text(L10n.text("请在左侧连接松鸦图库后浏览照片"))
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                PinejayPhotoGridView(
                    pinejay: pinejay,
                    model: model,
                    adaptive: true,
                    onOpen: { item in
                        pinejay.openPhoto(item, in: model)
                        onPhotoOpened()
                    },
                    onAddToCollection: onAddToCollection
                )
                .overlay(alignment: .bottom) {
                    if let message = pinejay.openError {
                        PinejayOpenErrorToast(message: message) { pinejay.openError = nil }
                    }
                }
            }
            if let progress = pinejay.batchPreparation {
                PinejayBatchPreparationBar(progress: progress, onCancel: pinejay.cancelBatchPreparation)
            }
            if pinejay.selectedPhotoCount > 0 {
                WorkspaceSelectionBar(
                    count: pinejay.selectedPhotoCount,
                    canAdd: canAddToCollection,
                    onClear: pinejay.clearPhotoSelection,
                    onAdd: {
                        pinejay.runBatchAction(.addToCollection, on: pinejay.selectedPhotoItems, in: model) { urls, _ in
                            onAddToCollection(urls)
                        }
                    }
                )
            }
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .background(Color(nsColor: NSColor(white: 0.12, alpha: 1)))
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("workspace.pinejay.selection")
    }
}

/// 松鸦照片网格（侧栏 2 列 & 选片模式自适应网格共用）。
struct PinejayPhotoGridView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    let adaptive: Bool
    let onOpen: (PinejayPhotoItem) -> Void
    var onAddToCollection: ([URL]) -> Void = { _ in }

    private var canCopySettings: Bool {
        model.file != nil && !model.exporting && !model.missingFilm && !model.missingMasterRecipe
    }

    private var canPasteSettings: Bool {
        model.adjustmentClipboard != nil && !model.exporting
    }

    private var canAddToCollection: Bool {
        !model.exporting && !model.importing
    }

    var body: some View {
        let _ = localizationLocale
        Group {
            if pinejay.loadingPhotos && pinejay.photos.isEmpty {
                ProgressView().controlSize(.small)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else if let err = pinejay.photosError, pinejay.photos.isEmpty {
                VStack(alignment: .leading, spacing: 6) {
                    Label(err, systemImage: "exclamationmark.triangle")
                        .font(.caption).foregroundStyle(.secondary)
                    Button(L10n.text("重试")) { pinejay.refreshCurrentView() }
                        .controlSize(.small)
                }
                .padding(10)
                .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            } else if pinejay.photos.isEmpty {
                Text(emptyHint)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .padding(10)
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
            } else {
                let columns = adaptive
                    ? [GridItem(.adaptive(minimum: 132, maximum: 208), spacing: 8)]
                    : Array(repeating: GridItem(.flexible(minimum: 0), spacing: 6), count: 2)
                ScrollView {
                    LazyVGrid(columns: columns, spacing: adaptive ? 9 : 6) {
                        ForEach(Array(pinejay.photos.enumerated()), id: \.element.id) { index, item in
                            let activePhotoID = model.activeRemotePhoto?.photoID
                            PinejayPhotoTile(
                                pinejay: pinejay,
                                item: item,
                                active: activePhotoID == item.id,
                                activePhotoID: activePhotoID,
                                checked: adaptive && pinejay.isPhotoSelected(item.id),
                                download: pinejay.visibleDownload.flatMap { $0.photoID == item.id ? $0 : nil },
                                grid: adaptive,
                                canCopySettings: canCopySettings,
                                canPasteSettings: canPasteSettings,
                                canApplySettings: model.canApplySettings,
                                canAddToCollection: canAddToCollection,
                                onOpen: { onOpen(item) },
                                onCopySettings: { model.requestAdjustmentSheet(.copy) },
                                onPasteSettings: { targets in
                                    pinejay.runBatchAction(.paste, on: targets, in: model)
                                },
                                onApplySettings: { targets in
                                    pinejay.runBatchAction(.applyCurrentSettings, on: targets, in: model)
                                },
                                onAddToCollection: { targets in
                                    pinejay.runBatchAction(.addToCollection, on: targets, in: model) { urls, _ in
                                        onAddToCollection(urls)
                                    }
                                }
                            )
                            .onAppear {
                                pinejay.loadMorePhotosIfNeeded(currentIndex: index)
                            }
                        }
                    }
                    .padding(adaptive ? 12 : 7)

                    if pinejay.loadingMorePhotos {
                        ProgressView().controlSize(.small)
                            .padding(.vertical, 10)
                    }
                }
            }
        }
    }

    private var emptyHint: String {
        if pinejay.category == .folders && pinejay.activeFolder == nil {
            return L10n.text("请选择左侧文件夹")
        }
        if pinejay.category == .albums && pinejay.activeAlbum == nil {
            return L10n.text("请选择上方相册")
        }
        if pinejay.category == .trips && pinejay.activeTrip == nil {
            return L10n.text("请选择上方旅行")
        }
        if pinejay.category == .todo { return L10n.text("待修的都修完了") }
        return L10n.text("无照片")
    }
}

private struct PinejayPhotoTile: View {
    let pinejay: PinejayLibraryController
    let item: PinejayPhotoItem
    let active: Bool
    let activePhotoID: Int?
    let checked: Bool
    /// 等过 0.4 秒仍在下载的这一张；只盖一层，不改变缩略图尺寸。
    let download: PinejayDownloadProgress?
    let grid: Bool
    let canCopySettings: Bool
    let canPasteSettings: Bool
    let canApplySettings: Bool
    let canAddToCollection: Bool
    let onOpen: () -> Void
    let onCopySettings: () -> Void
    let onPasteSettings: ([PinejayPhotoItem]) -> Void
    let onApplySettings: ([PinejayPhotoItem]) -> Void
    let onAddToCollection: ([PinejayPhotoItem]) -> Void
    @State private var image: NSImage?

    private var mouseClick: NSEvent? {
        guard let event = NSApp.currentEvent, event.type == .leftMouseUp || event.type == .leftMouseDown else { return nil }
        return event
    }

    var body: some View {
        Button {
            if grid {
                let event = mouseClick
                let extending = (event?.modifierFlags ?? NSEvent.modifierFlags).contains(.shift)
                guard pinejay.activatePhotoSelection(item, extending: extending, mouseClickCount: event?.clickCount) else { return }
            }
            onOpen()
        } label: {
            VStack(spacing: 4) {
                Color.black.opacity(0.35)
                    .aspectRatio(1.55, contentMode: .fit)
                    .overlay {
                        if let image {
                            Image(nsImage: image)
                                .resizable()
                                .scaledToFill()
                        } else {
                            Image(systemName: "photo")
                                .foregroundStyle(.secondary)
                        }
                    }
                    .clipped()
                    .opacity(item.available ? 1.0 : 0.65)
                    .clipShape(RoundedRectangle(cornerRadius: 3))
                    .overlay {
                        RoundedRectangle(cornerRadius: 3)
                            .strokeBorder(active ? Color.yellow : .clear, lineWidth: 2)
                    }
                    .overlay(alignment: .topTrailing) {
                        if checked {
                            Image(systemName: "checkmark").font(.caption2.weight(.bold)).foregroundStyle(.black)
                                .padding(4).background(.yellow, in: RoundedRectangle(cornerRadius: 3)).padding(4)
                        }
                    }
                    .overlay(alignment: .topLeading) {
                        if !item.available {
                            Text(L10n.text("未连接"))
                                .font(.system(size: 9, weight: .medium))
                                .foregroundStyle(.yellow)
                                .padding(.horizontal, 4)
                                .padding(.vertical, 2)
                                .background(.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 3))
                                .padding(4)
                        } else if item.hasRaw {
                            Text("RAW")
                                .font(.system(size: 9, weight: .semibold))
                                .foregroundStyle(.white.opacity(0.9))
                                .padding(.horizontal, 4)
                                .padding(.vertical, 1.5)
                                .background(.black.opacity(0.62), in: RoundedRectangle(cornerRadius: 3))
                                .padding(4)
                        }
                    }
                    .overlay(alignment: .bottomLeading) {
                        if grid && active {
                            Text(L10n.text("当前照片")).font(.caption2)
                                .padding(4).background(.black.opacity(0.7), in: RoundedRectangle(cornerRadius: 3)).padding(4)
                        }
                    }
                    .overlay(alignment: .bottomTrailing) {
                        if pinejay.isPhotoEdited(item) {
                            Image(systemName: "pencil")
                                .font(.system(size: 10, weight: .semibold))
                                .foregroundStyle(.white)
                                .padding(4)
                                .background(.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 3))
                                .padding(4)
                        }
                    }
                    .overlay(alignment: .bottom) {
                        if let download {
                            Color.black.opacity(0.45)
                                .overlay(alignment: .bottom) { PinejayDownloadBar(fraction: download.fraction) }
                                .clipShape(RoundedRectangle(cornerRadius: 3))
                                .allowsHitTesting(false)
                        }
                    }

                Text(tileLabel)
                    .font(.system(size: grid ? 11 : 10).monospacedDigit())
                    .foregroundStyle(active ? Color.yellow : .secondary)
                    .lineLimit(1)
                    .truncationMode(.middle)
            }
            .padding(2)
            .frame(maxWidth: .infinity)
            .background(checked ? Color.yellow.opacity(0.10) : .clear, in: RoundedRectangle(cornerRadius: 4))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(checked || active ? .isSelected : [])
        .accessibilityIdentifier("pinejay.photo.\(item.id)")
        .contextMenu {
            let batchTargets = pinejay.batchTargets(for: item, inGrid: grid)
            if grid {
                Button(L10n.text("单张微调"), action: onOpen)
            } else {
                Button(L10n.text("打开照片"), action: onOpen)
                    .disabled(active)
            }
            Divider()
            Button(L10n.text("复制调整…"), action: onCopySettings)
                .disabled(!active || !canCopySettings)
            Button(L10n.text("粘贴调整…")) { onPasteSettings(batchTargets) }
                .disabled(!canPasteSettings)
            let hasOtherTargets = batchTargets.contains { $0.id != activePhotoID }
            Button(L10n.text("应用当前设置")) { onApplySettings(batchTargets) }
                .disabled(!canApplySettings || !hasOtherTargets)
            Divider()
            Button(L10n.text("加入选片集合")) { onAddToCollection(batchTargets) }
                .disabled(!canAddToCollection)
        }
        .task(id: item.gridThumbURL ?? "") {
            guard let url = item.gridThumbURL, !url.isEmpty else {
                image = nil
                return
            }
            if let cached = pinejay.thumbnailCache.cachedImage(libraryID: pinejay.connection.libraryID, thumbURL: url) {
                image = cached
                return
            }
            let loaded = await pinejay.thumbnailImage(for: url)
            if !Task.isCancelled {
                image = loaded
            }
        }
    }

    private var tileLabel: String {
        if let taken = item.taken?.at, taken.count >= 10 {
            return String(taken.prefix(10))
        }
        return "#\(item.id)"
    }
}
