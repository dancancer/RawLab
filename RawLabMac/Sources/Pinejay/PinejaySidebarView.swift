import AppKit
import RawLabKit
import SwiftUI

/// 左侧栏顶部切换容器（本地文件 | 松鸦），保持原有本地文件树原封不动。
struct PinejayWorkspaceSidebar<LocalContent: View>: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    let foldersOnly: Bool
    var onPhotoOpened: () -> Void = {}
    @ViewBuilder let localContent: () -> LocalContent

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 0) {
            // 和工具栏“编辑 / 选片 / 纯预览”同一种按钮，按文字自然宽度靠左；放不下时去掉图标只留文字，不截断。
            ViewThatFits(in: .horizontal) {
                sourceButtons(showsIcons: true)
                sourceButtons(showsIcons: false)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, 8)
            .padding(.vertical, 5)
            .background(Color(nsColor: .windowBackgroundColor))
            .accessibilityElement(children: .contain)
            .accessibilityIdentifier("workspace.library.sourcePicker")
            Divider()
            if pinejay.source == .local {
                localContent()
            } else {
                PinejaySidebarView(
                    pinejay: pinejay,
                    model: model,
                    foldersOnly: foldersOnly,
                    onPhotoOpened: onPhotoOpened
                )
            }
        }
    }

    private func sourceButtons(showsIcons: Bool) -> some View {
        HStack(spacing: 2) {
            ForEach(WorkspaceSource.allCases) { source in
                let active = pinejay.source == source
                Button { pinejay.source = source } label: {
                    WorkspacePillLabel(title: source.shortTitle, symbol: showsIcons ? source.symbol : nil, active: active)
                }
                .buttonStyle(.plain)
                .help(source.title)
                .accessibilityLabel(source.title)
                .accessibilityIdentifier("workspace.library.source.\(source.rawValue)")
                .accessibilityAddTraits(active ? .isSelected : [])
            }
        }
    }
}

/// 侧栏：松鸦图库浏览视图
struct PinejaySidebarView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    let foldersOnly: Bool
    var onPhotoOpened: () -> Void = {}

    @State private var urlInput = ""
    @State private var passwordInput = ""
    @State private var confirmingDisconnect = false

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 0) {
            if !pinejay.connection.isConnected {
                connectPanel
            } else {
                if pinejay.localImport.showHint {
                    HStack {
                        Text(L10n.text("可以在设置的松鸦图库里导入这台 Mac 上以前修过的照片。"))
                            .font(.callout).fixedSize(horizontal: false, vertical: true)
                        Button { pinejay.localImport.showHint = false } label: {
                            Image(systemName: "xmark")
                        }
                        .buttonStyle(.plain)
                        .accessibilityLabel(L10n.text("关闭"))
                    }
                    .padding(8)
                }
                connectedBody
            }
            Divider()
            syncFooterBar
        }
        .background(Color(nsColor: .windowBackgroundColor))
        .onAppear {
            if urlInput.isEmpty { urlInput = pinejay.connection.serverURLString }
            pinejay.ensureLoadedIfConnected()
        }
        .alert(L10n.text("还有修改未同步"), isPresented: $confirmingDisconnect) {
            Button(L10n.text("仍然断开"), role: .destructive) {
                pinejay.disconnect(clearingRemoteSelectionIn: model)
                passwordInput = ""
            }
            Button(L10n.text("取消"), role: .cancel) {}
        } message: {
            Text(L10n.format(
                "还有 %@ 张照片的修改还没同步到松鸦，断开后会留在这台 Mac 上，下次重连同一个松鸦时会继续发送。",
                String(pinejay.pendingSyncCount)
            ))
        }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("workspace.pinejay")
    }

    /// 状态行固定一行高，同步、传图、拒收、下载切换时上面的列表不动。
    static let footerHeight: CGFloat = 24

    @ViewBuilder
    private var syncFooterBar: some View {
        HStack(spacing: 5) {
            if let download = pinejay.visibleDownload {
                downloadFooter(download)
            } else {
                syncFooterContent
            }
        }
        .font(.system(size: 10))
        .lineLimit(1)
        .frame(maxWidth: .infinity, alignment: .leading)
        .frame(height: Self.footerHeight)
        .padding(.horizontal, 10)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.syncFooter")
    }

    private func downloadFooter(_ download: PinejayDownloadProgress) -> some View {
        HStack(spacing: 5) {
            Text(L10n.text("正在下载"))
                .foregroundStyle(.secondary)
                .fixedSize()
            Text(download.fileName)
                .truncationMode(.middle)
                .frame(maxWidth: .infinity, alignment: .leading)
            Text(download.fraction.map { "\(Int(($0 * 100).rounded(.down)))%" } ?? "")
                .monospacedDigit()
                .foregroundStyle(.secondary)
                .frame(width: 30, alignment: .trailing)
            Button { pinejay.cancelActiveDownload() } label: {
                Image(systemName: "xmark")
                    .font(.system(size: 9, weight: .semibold))
                    .frame(width: 16, height: 16)
                    .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .foregroundStyle(.secondary)
            .help(L10n.text("取消"))
            .accessibilityLabel(L10n.text("取消"))
            .accessibilityIdentifier("pinejay.download.cancel")
        }
        .help(download.totalBytes > 0
              ? "\(L10n.format("正在下载 %@", download.fileName))  \(Self.formatBytes(download.receivedBytes)) / \(Self.formatBytes(download.totalBytes))"
              : L10n.format("正在下载 %@", download.fileName))
    }

    @ViewBuilder
    private var syncFooterContent: some View {
        switch pinejay.syncFooterState {
        case .empty:
            EmptyView()
        case .synced:
            Image(systemName: "checkmark.circle")
                .foregroundStyle(.secondary)
            Text(L10n.text("已同步"))
                .foregroundStyle(.secondary)
        case .pending(let count):
            Image(systemName: "arrow.triangle.2.circlepath")
                .foregroundStyle(.yellow)
            Text(L10n.format("%@ 张等待同步", String(count)))
                .foregroundStyle(.secondary)
        case .sendingRenders(let count):
            Image(systemName: "arrow.up.circle")
                .foregroundStyle(.yellow)
            Text(L10n.format("正在传修好的图，还剩 %@ 张", String(count)))
                .foregroundStyle(.secondary)
        case .renderRefused(let message):
            Image(systemName: "exclamationmark.circle")
                .foregroundStyle(.yellow)
            Text(message)
                .foregroundStyle(.secondary)
                .truncationMode(.tail)
                .help(message)
        case .failed(_, _):
            Button {
                pinejay.retrySyncNow()
            } label: {
                HStack(spacing: 4) {
                    Image(systemName: "exclamationmark.triangle.fill")
                    Text(L10n.text("同步失败，点这里重试"))
                }
                .foregroundStyle(.yellow)
            }
            .buttonStyle(.plain)
            .accessibilityIdentifier("pinejay.sync.retry")
        }
    }

    private var connectPanel: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                HStack(spacing: 6) {
                    Image(systemName: "photo.on.rectangle.angled")
                        .foregroundStyle(.yellow)
                    Text(L10n.text(pinejay.connection.sessionExpired ? "松鸦登录已失效" : "连接松鸦图库"))
                        .font(.system(size: 13, weight: .semibold))
                }
                Text(L10n.text(pinejay.connection.sessionExpired
                     ? "令牌已过期或被撤销，请重新输入密码连接。本机已缓存的编辑不会丢失。"
                     : "输入局域网或本机松鸦地址和密码（支持 http:// 与 https://）。"))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)

                VStack(alignment: .leading, spacing: 4) {
                    Text(L10n.text("服务地址")).font(.caption).foregroundStyle(.secondary)
                    TextField("http://192.168.1.10:8080", text: $urlInput)
                        .textFieldStyle(.roundedBorder)
                        .font(.system(size: 12))
                        .accessibilityIdentifier("pinejay.connect.url")
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text(L10n.text("密码")).font(.caption).foregroundStyle(.secondary)
                    SecureField(L10n.text("松鸦访问密码"), text: $passwordInput)
                        .textFieldStyle(.roundedBorder)
                        .font(.system(size: 12))
                        .onSubmit { submitConnect() }
                        .accessibilityIdentifier("pinejay.connect.password")
                }

                if let error = pinejay.connectionError {
                    Text(error)
                        .font(.caption)
                        .foregroundStyle(.red)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("pinejay.connect.error")
                }

                Button {
                    submitConnect()
                } label: {
                    HStack(spacing: 6) {
                        if pinejay.connecting { ProgressView().controlSize(.mini) }
                        Text(L10n.text(pinejay.connecting ? "正在连接…" : "连接"))
                    }
                    .frame(maxWidth: .infinity)
                }
                .buttonStyle(.borderedProminent)
                .tint(.yellow)
                .disabled(pinejay.connecting || urlInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                .accessibilityIdentifier("pinejay.connect.submit")

                if pinejay.connection.hasSavedConnection {
                    Button(L10n.text("断开此连接"), role: .destructive) {
                        if pinejay.pendingSyncCount > 0 {
                            confirmingDisconnect = true
                        } else {
                            pinejay.disconnect(clearingRemoteSelectionIn: model)
                            passwordInput = ""
                        }
                    }
                    .buttonStyle(.borderless)
                    .font(.caption)
                }

                Divider()
                PinejayRedoOldSidebarRow(pinejay: pinejay)
            }
            .padding(12)
        }
        .frame(maxWidth: .infinity, maxHeight: .infinity)
    }

    private func submitConnect() {
        let pwd = passwordInput
        passwordInput = ""
        Task {
            _ = await pinejay.connect(serverURL: urlInput, password: pwd)
        }
    }

    private var connectedBody: some View {
        GeometryReader { area in
            VStack(spacing: 0) {
                if pinejay.linkedPhotos.count > 1 {
                    Button { pinejay.selectCategory(.linked) } label: {
                        Label(L10n.format("从松鸦选的 %@ 张", String(pinejay.linkedPhotos.count)), systemImage: "photo.stack")
                            .font(.system(size: 12, weight: pinejay.category == .linked ? .semibold : .regular))
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(8)
                            .contentShape(Rectangle())
                    }
                    .buttonStyle(.plain)
                    .accessibilityIdentifier("pinejay.linked")
                    Divider()
                }
                if let album = pinejay.todo.album {
                    PinejayTodoRow(pinejay: pinejay, album: album)
                    Divider()
                }
                PinejayRedoOldSidebarRow(pinejay: pinejay)
                Divider()
                PinejayCategoryBar(pinejay: pinejay)
                Divider()
                if pinejay.category.hasNavigation {
                    navigationSection
                        .frame(height: foldersOnly ? nil : min(area.size.height * 0.34, 220))
                }
                if !foldersOnly {
                    if pinejay.category.hasNavigation { Divider() }
                    photosHeader
                    PinejayPhotoGridView(
                        pinejay: pinejay,
                        model: model,
                        adaptive: false,
                        onOpen: { item in
                            pinejay.openPhoto(item, in: model)
                            onPhotoOpened()
                        }
                    )
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .top)
            .overlay(alignment: .bottom) {
                if let message = pinejay.openError {
                    PinejayOpenErrorToast(message: message) { pinejay.openError = nil }
                }
            }
        }
    }

}

/// 松鸦侧栏的“文件夹 / 相册 / 旅行 / 星标”分类行：放得下全显文字，放不下自动切为图标加当前选中项文字，始终单行、34pt 高。
struct PinejayCategoryBar: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController

    var body: some View {
        let _ = localizationLocale
        HStack(spacing: 0) {
            ViewThatFits(in: .horizontal) {
                buttons(compact: false)
                buttons(compact: true)
            }
            Spacer(minLength: 4)
            Button {
                pinejay.refreshCurrentView()
            } label: {
                Image(systemName: "arrow.clockwise")
                    .font(.system(size: 11))
            }
            .buttonStyle(.borderless)
            .fixedSize()
            .layoutPriority(1)
            .help(L10n.text("刷新松鸦图库"))
            .accessibilityIdentifier("pinejay.refresh")
        }
        .padding(.horizontal, 8)
        .frame(minHeight: 34)
    }

    func buttons(compact: Bool) -> some View {
        HStack(spacing: compact ? 2 : 4) {
            ForEach(PinejayBrowseCategory.allCases) { item in
                let active = pinejay.category == item
                Button {
                    pinejay.selectCategory(item)
                } label: {
                    HStack(spacing: 3) {
                        if compact {
                            Image(systemName: item.symbol)
                        }
                        if !compact || active {
                            Text(item.title)
                                .lineLimit(1)
                                .fixedSize()
                        }
                    }
                    .font(.system(size: 11, weight: active ? .semibold : .regular))
                    .foregroundStyle(active ? Color.yellow : Color.primary)
                    .padding(.horizontal, compact ? (active ? 5 : 3.5) : 6)
                    .padding(.vertical, 4)
                    .background(active ? Color.yellow.opacity(0.12) : .clear, in: RoundedRectangle(cornerRadius: 4))
                    .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .fixedSize()
                .help(item.title)
                .accessibilityLabel(item.title)
                .accessibilityAddTraits(active ? .isSelected : [])
                .accessibilityIdentifier("pinejay.category.\(item.rawValue)")
            }
        }
        .fixedSize()
    }
}

extension PinejaySidebarView {

    @ViewBuilder
    private var navigationSection: some View {
        if pinejay.loadingNav {
            ProgressView().controlSize(.small)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
        } else if let err = pinejay.navError {
            VStack(alignment: .leading, spacing: 6) {
                Label(err, systemImage: "exclamationmark.triangle")
                    .font(.caption).foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
                Button(L10n.text("重试")) { pinejay.refreshCurrentView() }
                    .controlSize(.small)
            }
            .padding(10)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        } else {
            switch pinejay.category {
            case .folders: foldersList
            case .albums: albumsList
            case .trips: tripsList
            case .starred, .todo, .linked: EmptyView()
            }
        }
    }

    private var foldersList: some View {
        VStack(spacing: 0) {
            if let folder = pinejay.activeFolder {
                HStack(spacing: 6) {
                    if pinejay.canGoUpFolder {
                        Button {
                            Task { await pinejay.goUpFolder() }
                        } label: {
                            Image(systemName: "chevron.left")
                                .font(.system(size: 10, weight: .semibold))
                        }
                        .buttonStyle(.borderless)
                        .help(L10n.text("上一级"))
                        .accessibilityIdentifier("pinejay.folder.up")
                    }
                    Text(pinejay.activeDir.isEmpty ? folder.name : "\(folder.name) / \(pinejay.activeDir)")
                        .font(.system(size: 11, weight: .medium))
                        .lineLimit(1)
                        .truncationMode(.middle)
                    Spacer(minLength: 0)
                    if pinejay.folderStatusOffline {
                        Text(L10n.text("未连接"))
                            .font(.system(size: 10))
                            .foregroundStyle(.yellow)
                            .padding(.horizontal, 5)
                            .padding(.vertical, 1)
                            .background(Color.yellow.opacity(0.14), in: RoundedRectangle(cornerRadius: 3))
                    }
                }
                .padding(.horizontal, 10)
                .padding(.vertical, 5)
                Divider()
            }

            ScrollView {
                LazyVStack(spacing: 1) {
                    if let folder = pinejay.activeFolder {
                        if pinejay.folderChildren.isEmpty {
                            Text(L10n.text(pinejay.photos.isEmpty ? "无子文件夹" : "没有更深层子文件夹"))
                                .font(.caption)
                                .foregroundStyle(.secondary)
                                .frame(maxWidth: .infinity, alignment: .leading)
                                .padding(.horizontal, 10)
                                .padding(.vertical, 6)
                        } else {
                            ForEach(pinejay.folderChildren) { child in
                                Button {
                                    Task { await pinejay.openFolder(folder, dir: child.dir) }
                                } label: {
                                    HStack(spacing: 6) {
                                        Image(systemName: "folder").foregroundStyle(.secondary)
                                        Text(child.name).lineLimit(1).truncationMode(.middle)
                                        Spacer(minLength: 0)
                                        Text("\(child.photos)")
                                            .font(.caption2.monospacedDigit())
                                            .foregroundStyle(.secondary)
                                    }
                                    .font(.system(size: 12))
                                    .padding(.horizontal, 8)
                                    .frame(height: 26)
                                    .contentShape(Rectangle())
                                }
                                .buttonStyle(.plain)
                            }
                        }
                    } else if pinejay.folders.isEmpty {
                        Text(L10n.text("松鸦中暂无照片文件夹"))
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .padding(10)
                    } else {
                        ForEach(pinejay.folders) { folder in
                            Button {
                                Task { await pinejay.openFolder(folder, dir: "") }
                            } label: {
                                HStack(spacing: 6) {
                                    Image(systemName: folder.isOffline ? "externaldrive.badge.xmark" : "folder")
                                        .foregroundStyle(folder.isOffline ? Color.yellow : Color.secondary)
                                    Text(folder.name).lineLimit(1).truncationMode(.middle)
                                    Spacer(minLength: 0)
                                    if folder.isOffline {
                                        Text(L10n.text("未连接"))
                                            .font(.system(size: 10))
                                            .foregroundStyle(.yellow)
                                    }
                                    Text("\(folder.photos)")
                                        .font(.caption2.monospacedDigit())
                                        .foregroundStyle(.secondary)
                                }
                                .font(.system(size: 12))
                                .padding(.horizontal, 8)
                                .frame(height: 27)
                                .contentShape(Rectangle())
                            }
                            .buttonStyle(.plain)
                        }
                    }
                }
                .padding(.vertical, 4)
            }
        }
    }

    private var albumsList: some View {
        ScrollView {
            LazyVStack(spacing: 1) {
                if pinejay.albums.isEmpty {
                    Text(L10n.text("暂无相册"))
                        .font(.caption).foregroundStyle(.secondary).padding(10)
                } else {
                    ForEach(pinejay.albums) { album in
                        let active = pinejay.activeAlbum?.id == album.id
                        let targetID = "album:\(album.id)"
                        HStack(spacing: 4) {
                            Button {
                                Task { await pinejay.openAlbum(album) }
                            } label: {
                                HStack(spacing: 6) {
                                    Image(systemName: album.isAuto ? "sparkles.rectangle.stack" : "rectangle.stack")
                                        .foregroundStyle(active ? Color.yellow : Color.secondary)
                                    Text(album.title).lineLimit(1).truncationMode(.middle)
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
                        .contextMenu {
                            Button(L10n.text("导出成片…")) {
                                pinejay.openAlbumExport(for: album)
                            }
                            .disabled(!pinejay.connection.isConnected)
                        }
                        .accessibilityIdentifier("pinejay.album.\(album.id)")
                    }
                }
            }
            .padding(.horizontal, 6)
            .padding(.vertical, 4)
        }
    }

    private var tripsList: some View {
        ScrollView {
            LazyVStack(spacing: 1) {
                if pinejay.trips.isEmpty {
                    Text(L10n.text("暂无旅行记录"))
                        .font(.caption).foregroundStyle(.secondary).padding(10)
                } else {
                    ForEach(pinejay.trips) { trip in
                        let active = pinejay.activeTrip?.id == trip.id
                        let targetID = "trip:\(trip.from)..\(trip.to)"
                        HStack(spacing: 4) {
                            Button {
                                Task { await pinejay.openTrip(trip) }
                            } label: {
                                HStack(spacing: 6) {
                                    Image(systemName: "airplane")
                                        .foregroundStyle(active ? Color.yellow : Color.secondary)
                                    VStack(alignment: .leading, spacing: 1) {
                                        Text(trip.title).lineLimit(1).truncationMode(.middle)
                                        Text("\(trip.from) – \(trip.to)")
                                            .font(.system(size: 10).monospacedDigit())
                                            .foregroundStyle(.secondary)
                                    }
                                    Spacer(minLength: 0)
                                    if pinejay.albumExport.sidebarProgressText(for: targetID) == nil {
                                        Text("\(trip.photos)")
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
                        .padding(.vertical, 4)
                        .background(active ? Color.yellow.opacity(0.10) : .clear, in: RoundedRectangle(cornerRadius: 4))
                        .contextMenu {
                            Button(L10n.text("导出成片…")) {
                                pinejay.openAlbumExport(for: trip)
                            }
                            .disabled(!pinejay.connection.isConnected)
                        }
                        .accessibilityIdentifier("pinejay.trip.\(trip.id)")
                    }
                }
            }
            .padding(.horizontal, 6)
            .padding(.vertical, 4)
        }
    }

    private var photosHeader: some View {
        HStack(spacing: 6) {
            Text(currentPhotosHeading)
                .font(.system(size: 12, weight: .semibold))
                .lineLimit(1)
                .truncationMode(.middle)
            Spacer(minLength: 0)
            if let total = pinejay.totalPhotos, !pinejay.loadingPhotos {
                Text(L10n.format("%@ 张", String(total)))
                    .font(.caption.monospacedDigit())
                    .foregroundStyle(.secondary)
            }
            if pinejay.currentExportableTarget != nil {
                Button {
                    pinejay.openCurrentTargetExport()
                } label: {
                    ViewThatFits(in: .horizontal) {
                        Label(L10n.text("导出成片…"), systemImage: "square.and.arrow.up")
                            .font(.system(size: 11))
                            .fixedSize()
                        Image(systemName: "square.and.arrow.up")
                            .font(.system(size: 11))
                    }
                }
                .buttonStyle(.borderless)
                .disabled(!pinejay.connection.isConnected)
                .help(pinejay.connection.isConnected
                      ? L10n.text("导出成片…")
                      : L10n.text("未连接松鸦，请先连接后再导出。"))
                .accessibilityLabel(L10n.text("导出成片…"))
                .accessibilityIdentifier("pinejay.grid.exportAlbum")
            }
        }
        .padding(.horizontal, 10)
        .padding(.vertical, 6)
    }

    private var currentPhotosHeading: String {
        switch pinejay.category {
        case .folders:
            if let folder = pinejay.activeFolder {
                return pinejay.activeDir.isEmpty ? folder.name : (pinejay.activeDir.split(separator: "/").last.map(String.init) ?? folder.name)
            }
            return L10n.text("照片")
        case .albums:
            return pinejay.activeAlbum?.title ?? L10n.text("请选择相册")
        case .trips:
            return pinejay.activeTrip?.title ?? L10n.text("请选择旅行")
        case .starred:
            return L10n.text("星标照片")
        case .todo, .linked:
            return pinejay.category.title
        }
    }

    static func formatBytes(_ bytes: Int64) -> String {
        if bytes < 1024 * 1024 {
            return String(format: "%.0f KB", Double(bytes) / 1024.0)
        }
        if bytes < 1024 * 1024 * 1024 {
            return String(format: "%.1f MB", Double(bytes) / 1_048_576.0)
        }
        return String(format: "%.2f GB", Double(bytes) / 1_073_741_824.0)
    }
}
