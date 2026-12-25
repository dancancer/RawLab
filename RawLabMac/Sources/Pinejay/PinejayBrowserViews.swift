import AppKit
import RawLabKit
import SwiftUI

// MARK: - 侧栏：松鸦图库浏览视图

struct PinejaySidebarView: View {
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    let foldersOnly: Bool
    var onPhotoOpened: () -> Void = {}

    @State private var urlInput = ""
    @State private var passwordInput = ""

    var body: some View {
        VStack(spacing: 0) {
            if !pinejay.connection.isConnected {
                connectPanel
            } else {
                connectedBody
            }
            Divider()
            HStack(spacing: 5) {
                Image(systemName: "desktopcomputer")
                    .font(.system(size: 10))
                Text("修改暂时只保存在这台 Mac 上")
                    .font(.system(size: 10))
                    .lineLimit(1)
                    .truncationMode(.tail)
            }
            .foregroundStyle(.secondary)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            .accessibilityIdentifier("pinejay.localOnlyNotice")
        }
        .background(Color(nsColor: .windowBackgroundColor))
        .onAppear {
            if urlInput.isEmpty { urlInput = pinejay.connection.serverURLString }
            pinejay.ensureLoadedIfConnected()
        }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("workspace.pinejay")
    }

    private var connectPanel: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                HStack(spacing: 6) {
                    Image(systemName: "photo.on.rectangle.angled")
                        .foregroundStyle(.yellow)
                    Text(pinejay.connection.sessionExpired ? "松鸦登录已失效" : "连接松鸦图库")
                        .font(.system(size: 13, weight: .semibold))
                }
                Text(pinejay.connection.sessionExpired
                     ? "令牌已过期或被撤销，请重新输入密码连接。本机已缓存的编辑不会丢失。"
                     : "输入局域网或本机松鸦地址和密码（支持 http:// 与 https://）。")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)

                VStack(alignment: .leading, spacing: 4) {
                    Text("服务地址").font(.caption).foregroundStyle(.secondary)
                    TextField("http://192.168.1.10:8080", text: $urlInput)
                        .textFieldStyle(.roundedBorder)
                        .font(.system(size: 12))
                        .accessibilityIdentifier("pinejay.connect.url")
                }

                VStack(alignment: .leading, spacing: 4) {
                    Text("密码").font(.caption).foregroundStyle(.secondary)
                    SecureField("松鸦访问密码", text: $passwordInput)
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
                        Text(pinejay.connecting ? "正在连接…" : "连接")
                    }
                    .frame(maxWidth: .infinity)
                }
                .buttonStyle(.borderedProminent)
                .tint(.yellow)
                .disabled(pinejay.connecting || urlInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                .accessibilityIdentifier("pinejay.connect.submit")

                if pinejay.connection.hasSavedConnection {
                    Button("断开此连接", role: .destructive) {
                        pinejay.disconnect(clearingRemoteSelectionIn: model)
                        passwordInput = ""
                    }
                    .buttonStyle(.borderless)
                    .font(.caption)
                }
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
                categoryBar
                Divider()
                if pinejay.category != .starred {
                    navigationSection
                        .frame(height: foldersOnly ? nil : min(area.size.height * 0.34, 220))
                }
                if !foldersOnly {
                    if pinejay.category != .starred { Divider() }
                    downloadAndErrorBanner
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
        }
    }

    private var categoryBar: some View {
        HStack(spacing: 4) {
            ForEach(PinejayBrowseCategory.allCases) { item in
                let active = pinejay.category == item
                Button {
                    pinejay.selectCategory(item)
                } label: {
                    Text(item.title)
                        .font(.system(size: 11, weight: active ? .semibold : .regular))
                        .foregroundStyle(active ? Color.yellow : Color.primary)
                        .padding(.horizontal, 6)
                        .padding(.vertical, 4)
                        .background(active ? Color.yellow.opacity(0.12) : .clear, in: RoundedRectangle(cornerRadius: 4))
                        .contentShape(Rectangle())
                }
                .buttonStyle(.plain)
                .accessibilityIdentifier("pinejay.category.\(item.rawValue)")
            }
            Spacer(minLength: 0)
            Button {
                pinejay.refreshCurrentView()
            } label: {
                Image(systemName: "arrow.clockwise")
                    .font(.system(size: 11))
            }
            .buttonStyle(.borderless)
            .help("刷新松鸦图库")
            .accessibilityIdentifier("pinejay.refresh")
        }
        .padding(.horizontal, 8)
        .frame(minHeight: 32)
    }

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
                Button("重试") { pinejay.refreshCurrentView() }
                    .controlSize(.small)
            }
            .padding(10)
            .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        } else {
            switch pinejay.category {
            case .folders:
                foldersList
            case .albums:
                albumsList
            case .trips:
                tripsList
            case .starred:
                EmptyView()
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
                        .help("上一级")
                        .accessibilityIdentifier("pinejay.folder.up")
                    }
                    Text(pinejay.activeDir.isEmpty ? folder.name : "\(folder.name) / \(pinejay.activeDir)")
                        .font(.system(size: 11, weight: .medium))
                        .lineLimit(1)
                        .truncationMode(.middle)
                    Spacer(minLength: 0)
                    if pinejay.folderStatusOffline {
                        Text("未连接")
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
                            Text(pinejay.photos.isEmpty ? "无子文件夹" : "没有更深层子文件夹")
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
                                        Image(systemName: "folder")
                                            .foregroundStyle(.secondary)
                                        Text(child.name)
                                            .lineLimit(1)
                                            .truncationMode(.middle)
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
                    } else {
                        if pinejay.folders.isEmpty {
                            Text("松鸦中暂无照片文件夹")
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
                                        Text(folder.name)
                                            .lineLimit(1)
                                            .truncationMode(.middle)
                                        Spacer(minLength: 0)
                                        if folder.isOffline {
                                            Text("未连接")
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
                }
                .padding(.vertical, 4)
            }
        }
    }

    private var albumsList: some View {
        ScrollView {
            LazyVStack(spacing: 1) {
                if pinejay.albums.isEmpty {
                    Text("暂无相册")
                        .font(.caption).foregroundStyle(.secondary).padding(10)
                } else {
                    ForEach(pinejay.albums) { album in
                        let active = pinejay.activeAlbum?.id == album.id
                        Button {
                            Task { await pinejay.openAlbum(album) }
                        } label: {
                            HStack(spacing: 6) {
                                Image(systemName: "rectangle.stack")
                                    .foregroundStyle(active ? Color.yellow : Color.secondary)
                                Text(album.title).lineLimit(1).truncationMode(.middle)
                                Spacer(minLength: 0)
                                Text("\(album.photos)")
                                    .font(.caption2.monospacedDigit())
                                    .foregroundStyle(.secondary)
                            }
                            .font(.system(size: 12, weight: active ? .semibold : .regular))
                            .padding(.horizontal, 8)
                            .frame(height: 27)
                            .background(active ? Color.yellow.opacity(0.10) : .clear, in: RoundedRectangle(cornerRadius: 4))
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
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
                    Text("暂无旅行记录")
                        .font(.caption).foregroundStyle(.secondary).padding(10)
                } else {
                    ForEach(pinejay.trips) { trip in
                        let active = pinejay.activeTrip?.id == trip.id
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
                                Text("\(trip.photos)")
                                    .font(.caption2.monospacedDigit())
                                    .foregroundStyle(.secondary)
                            }
                            .font(.system(size: 12, weight: active ? .semibold : .regular))
                            .padding(.horizontal, 8)
                            .padding(.vertical, 4)
                            .background(active ? Color.yellow.opacity(0.10) : .clear, in: RoundedRectangle(cornerRadius: 4))
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                    }
                }
            }
            .padding(.horizontal, 6)
            .padding(.vertical, 4)
        }
    }

    @ViewBuilder
    private var downloadAndErrorBanner: some View {
        if let dl = pinejay.downloading {
            VStack(alignment: .leading, spacing: 4) {
                HStack(spacing: 6) {
                    Text("正在下载 \(dl.fileName)")
                        .font(.system(size: 11, weight: .medium))
                        .lineLimit(1)
                        .truncationMode(.middle)
                    Spacer(minLength: 0)
                    Button("取消") {
                        pinejay.cancelActiveDownload()
                    }
                    .buttonStyle(.borderless)
                    .font(.system(size: 11))
                    .foregroundStyle(.yellow)
                    .accessibilityIdentifier("pinejay.download.cancel")
                }
                if let fraction = dl.fraction {
                    ProgressView(value: fraction)
                        .tint(.yellow)
                        .controlSize(.small)
                } else {
                    ProgressView()
                        .controlSize(.small)
                }
                if dl.totalBytes > 0 {
                    Text("\(Self.formatBytes(dl.receivedBytes)) / \(Self.formatBytes(dl.totalBytes))")
                        .font(.system(size: 10).monospacedDigit())
                        .foregroundStyle(.secondary)
                }
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 7)
            .background(Color(nsColor: .controlBackgroundColor).opacity(0.75))
            Divider()
        }
        if let err = pinejay.openError {
            HStack(alignment: .top, spacing: 6) {
                Image(systemName: "exclamationmark.triangle.fill")
                    .font(.caption)
                    .foregroundStyle(.yellow)
                Text(err)
                    .font(.caption)
                    .foregroundStyle(.primary)
                    .fixedSize(horizontal: false, vertical: true)
                Spacer(minLength: 0)
                Button {
                    pinejay.openError = nil
                } label: {
                    Image(systemName: "xmark")
                        .font(.system(size: 10))
                }
                .buttonStyle(.borderless)
            }
            .padding(.horizontal, 10)
            .padding(.vertical, 6)
            .background(Color.yellow.opacity(0.10))
            Divider()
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
                Text("\(total) 张")
                    .font(.caption.monospacedDigit())
                    .foregroundStyle(.secondary)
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
            return "照片"
        case .albums:
            return pinejay.activeAlbum?.title ?? "请选择相册"
        case .trips:
            return pinejay.activeTrip?.title ?? "请选择旅行"
        case .starred:
            return "星标照片"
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

// MARK: - 松鸦照片网格（侧栏 2 列 & 选片模式自适应网格共用）

struct PinejaySelectionView: View {
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    var onPhotoOpened: () -> Void = {}

    var body: some View {
        VStack(spacing: 0) {
            if !pinejay.connection.isConnected {
                VStack(spacing: 10) {
                    Image(systemName: "photo.on.rectangle.angled")
                        .font(.largeTitle)
                        .foregroundStyle(.secondary)
                    Text("请在左侧连接松鸦图库后浏览照片")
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

private struct PinejayPhotoGridView: View {
    @Bindable var pinejay: PinejayLibraryController
    @Bindable var model: EditorModel
    let adaptive: Bool
    let onOpen: (PinejayPhotoItem) -> Void

    var body: some View {
        Group {
            if pinejay.loadingPhotos && pinejay.photos.isEmpty {
                ProgressView().controlSize(.small)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else if let err = pinejay.photosError, pinejay.photos.isEmpty {
                VStack(alignment: .leading, spacing: 6) {
                    Label(err, systemImage: "exclamationmark.triangle")
                        .font(.caption).foregroundStyle(.secondary)
                    Button("重试") { pinejay.refreshCurrentView() }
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
                            PinejayPhotoTile(
                                pinejay: pinejay,
                                item: item,
                                active: model.activeRemotePhoto?.photoID == item.id,
                                downloading: pinejay.downloading?.photoID == item.id,
                                grid: adaptive,
                                onOpen: { onOpen(item) }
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
            return "请选择左侧文件夹"
        }
        if pinejay.category == .albums && pinejay.activeAlbum == nil {
            return "请选择上方相册"
        }
        if pinejay.category == .trips && pinejay.activeTrip == nil {
            return "请选择上方旅行"
        }
        return "无照片"
    }
}

private struct PinejayPhotoTile: View {
    let pinejay: PinejayLibraryController
    let item: PinejayPhotoItem
    let active: Bool
    let downloading: Bool
    let grid: Bool
    let onOpen: () -> Void
    @State private var image: NSImage?

    var body: some View {
        Button(action: onOpen) {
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
                    .overlay(alignment: .topLeading) {
                        if !item.available {
                            Text("未连接")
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
                    .overlay(alignment: .bottomTrailing) {
                        if item.edited || pinejay.hasLocalEdit(for: item.id) {
                            Image(systemName: "pencil")
                                .font(.system(size: 10, weight: .semibold))
                                .foregroundStyle(.white)
                                .padding(4)
                                .background(.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 3))
                                .padding(4)
                        }
                    }
                    .overlay {
                        if downloading {
                            Color.black.opacity(0.45)
                                .overlay { ProgressView().controlSize(.small) }
                                .clipShape(RoundedRectangle(cornerRadius: 3))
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
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .contextMenu {
            Button("打开照片", action: onOpen)
                .disabled(active)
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

// MARK: - 设置页：松鸦图库连接与原图缓存

struct MacPinejaySettingsTab: View {
    @Bindable var pinejay: PinejayLibraryController
    weak var model: EditorModel?

    @State private var urlInput = ""
    @State private var passwordInput = ""

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                VStack(alignment: .leading, spacing: 12) {
                    HStack {
                        Text("松鸦图库")
                            .font(.headline)
                        Spacer()
                        statusBadge
                    }

                    if pinejay.connection.isConnected {
                        VStack(alignment: .leading, spacing: 6) {
                            HStack {
                                Text("服务地址").foregroundStyle(.secondary)
                                Spacer()
                                Text(pinejay.connection.serverURLString)
                                    .font(.callout.monospacedDigit())
                                    .textSelection(.enabled)
                            }
                            HStack {
                                Text("图库编号").foregroundStyle(.secondary)
                                Spacer()
                                Text(String(pinejay.connection.libraryID.prefix(12)))
                                    .font(.callout.monospacedDigit())
                            }
                            if pinejay.connection.lastPhotoCount > 0 {
                                HStack {
                                    Text("照片数").foregroundStyle(.secondary)
                                    Spacer()
                                    Text("\(pinejay.connection.lastPhotoCount) 张")
                                        .font(.callout.monospacedDigit())
                                }
                            }
                        }
                        .font(.callout)

                        Divider()

                        HStack {
                            Text("访问令牌已保存在本机钥匙串中，不保存密码。")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                            Spacer()
                            Button("断开连接", role: .destructive) {
                                pinejay.disconnect(clearingRemoteSelectionIn: model)
                                passwordInput = ""
                            }
                            .accessibilityIdentifier("settings.pinejay.disconnect")
                        }
                    } else {
                        Text("连接局域网或本机松鸦服务（支持 http:// 与 https://）。桌面版松鸦暂不支持。")
                            .font(.callout)
                            .foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)

                        Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 10) {
                            GridRow {
                                Text("地址")
                                    .foregroundStyle(.secondary)
                                TextField("http://192.168.1.10:8080", text: $urlInput)
                                    .textFieldStyle(.roundedBorder)
                                    .accessibilityIdentifier("settings.pinejay.url")
                            }
                            GridRow {
                                Text("密码")
                                    .foregroundStyle(.secondary)
                                SecureField("请输入松鸦密码", text: $passwordInput)
                                    .textFieldStyle(.roundedBorder)
                                    .onSubmit { connect() }
                                    .accessibilityIdentifier("settings.pinejay.password")
                            }
                        }

                        if let err = pinejay.connectionError {
                            Text(err)
                                .font(.callout)
                                .foregroundStyle(.red)
                                .fixedSize(horizontal: false, vertical: true)
                                .accessibilityIdentifier("settings.pinejay.error")
                        }

                        HStack {
                            Text("令牌将存放在 macOS 钥匙串，密码不落盘。")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                            Spacer()
                            Button {
                                connect()
                            } label: {
                                HStack(spacing: 6) {
                                    if pinejay.connecting { ProgressView().controlSize(.mini) }
                                    Text(pinejay.connecting ? "正在连接…" : "连接")
                                }
                            }
                            .buttonStyle(.borderedProminent)
                            .tint(.yellow)
                            .disabled(pinejay.connecting || urlInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty)
                            .accessibilityIdentifier("settings.pinejay.connect")
                        }
                    }
                }
                .padding(16)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 8))
                .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(Color(nsColor: .separatorColor), lineWidth: 1) }

                MacPinejayCacheSettingsCard(pinejay: pinejay)
            }
            .padding(20)
        }
        .onAppear {
            if urlInput.isEmpty { urlInput = pinejay.connection.serverURLString }
            Task { await pinejay.refreshCacheStats() }
        }
    }

    @ViewBuilder
    private var statusBadge: some View {
        if pinejay.connection.isConnected {
            Text("已连接")
                .font(.caption.weight(.medium))
                .foregroundStyle(.yellow)
                .padding(.horizontal, 8)
                .padding(.vertical, 2)
                .background(Color.yellow.opacity(0.14), in: RoundedRectangle(cornerRadius: 4))
        } else if pinejay.connection.sessionExpired {
            Text("登录已失效")
                .font(.caption.weight(.medium))
                .foregroundStyle(.red)
                .padding(.horizontal, 8)
                .padding(.vertical, 2)
                .background(Color.red.opacity(0.14), in: RoundedRectangle(cornerRadius: 4))
        } else {
            Text("未连接")
                .font(.caption)
                .foregroundStyle(.secondary)
        }
    }

    private func connect() {
        let pwd = passwordInput
        passwordInput = ""
        Task { _ = await pinejay.connect(serverURL: urlInput, password: pwd) }
    }
}

struct MacPinejayCacheSettingsCard: View {
    @Bindable var pinejay: PinejayLibraryController
    @State private var clearing = false
    @State private var clearedCount: Int?

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                VStack(alignment: .leading, spacing: 4) {
                    Text("松鸦原图缓存")
                        .font(.headline)
                    Text("\(PinejaySidebarView.formatBytes(pinejay.cacheStats.totalBytes)) · \(pinejay.cacheStats.fileCount) 张（受保护 \(pinejay.cacheStats.protectedCount) 张）")
                        .font(.callout.monospacedDigit())
                        .foregroundStyle(.secondary)
                        .accessibilityIdentifier("settings.pinejay.cache.stats")
                }
                Spacer()
                Button("清理可回收缓存") {
                    clearing = true
                    Task {
                        clearedCount = await pinejay.clearEvictableCache()
                        clearing = false
                    }
                }
                .disabled(clearing)
                .accessibilityIdentifier("settings.pinejay.cache.clear")
            }

            Picker("缓存容量上限", selection: Binding(
                get: { pinejay.connection.cacheLimitGB },
                set: { pinejay.updateCacheLimit($0) }
            )) {
                ForEach(PinejayCacheLimitGB.allCases) { option in
                    Text(option.label).tag(option)
                }
            }
            .pickerStyle(.segmented)
            .accessibilityIdentifier("settings.pinejay.cache.limit")

            if let clearedCount {
                Text("已清理 \(clearedCount) 张未编辑原图缓存。")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }

            Text("达到上限时优先清理最久未访问的原图；正在查看以及本机已有编辑的原图不会被删除。即使系统清空缓存，重新下载后也会按指纹接回本机编辑。")
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(16)
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color(nsColor: .controlBackgroundColor), in: RoundedRectangle(cornerRadius: 8))
        .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(Color(nsColor: .separatorColor), lineWidth: 1) }
        .onAppear {
            Task { await pinejay.refreshCacheStats() }
        }
    }
}
