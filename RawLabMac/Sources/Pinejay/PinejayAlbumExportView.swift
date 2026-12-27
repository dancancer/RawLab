import AppKit
import RawLabKit
import SwiftUI

/// 在 `EditorView` 上挂载相册批量导出面板与“已有任务运行中”互斥提示。
struct PinejayAlbumExportHostModifier: ViewModifier {
    @Bindable var pinejay: PinejayLibraryController

    func body(content: Content) -> some View {
        content
            .sheet(isPresented: Binding(
                get: { pinejay.albumExport.isSheetPresented },
                set: { pinejay.albumExport.isSheetPresented = $0 }
            )) {
                PinejayAlbumExportView(pinejay: pinejay)
            }
            .alert(
                L10n.text(pinejay.albumExport.busyAlertIsExternalTask ? "已有批量任务正在运行" : "正在导出其他相册"),
                isPresented: Binding(
                    get: { pinejay.albumExport.busyAlertMessage != nil },
                    set: { if !$0 { pinejay.albumExport.busyAlertMessage = nil } }
                )
            ) {
                Button(L10n.text(pinejay.albumExport.busyAlertIsExternalTask ? "查看当前任务" : "查看当前导出")) {
                    if pinejay.albumExport.busyAlertIsExternalTask {
                        pinejay.albumExport.busyAlertMessage = nil
                        pinejay.albumExport.onOpenConflictingTask()
                    } else {
                        pinejay.albumExport.reopenSheet()
                    }
                }
                Button(L10n.text("好"), role: .cancel) {
                    pinejay.albumExport.busyAlertMessage = nil
                }
            } message: {
                Text(pinejay.albumExport.busyAlertMessage ?? "")
            }
    }
}

/// 侧栏相册/待修/旅行行右侧的导出进度标记（无圆环，仅用黄色细进度条和等宽计数；点一下回到面板）。
struct PinejayAlbumExportSidebarBadge: View {
    @Environment(\.locale) private var localizationLocale
    let progressText: String
    let fraction: Double
    let isPaused: Bool
    var helpText: String? = nil
    var accessibilityID: String = "pinejay.albumExport.sidebarProgress"
    let onTap: () -> Void

    var body: some View {
        let _ = localizationLocale
        Button(action: onTap) {
            VStack(alignment: .trailing, spacing: 2) {
                HStack(spacing: 3) {
                    if isPaused {
                        Image(systemName: "exclamationmark.triangle.fill")
                            .font(.system(size: 8))
                            .foregroundStyle(.yellow)
                    }
                    Text(progressText)
                        .font(.system(size: 10, weight: .medium).monospacedDigit())
                        .foregroundStyle(.yellow)
                }
                GeometryReader { geo in
                    ZStack(alignment: .leading) {
                        Capsule().fill(Color.white.opacity(0.16))
                        Capsule()
                            .fill(Color.yellow)
                            .frame(width: max(2, geo.size.width * min(1, max(0, fraction))))
                    }
                }
                .frame(width: 34, height: 2.5)
            }
            .padding(.horizontal, 5)
            .padding(.vertical, 2)
            .background(Color.yellow.opacity(0.12), in: RoundedRectangle(cornerRadius: 4))
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .help(helpText ?? L10n.text("查看相册导出进度"))
        .accessibilityLabel(L10n.format("导出进度 %@", progressText))
        .accessibilityIdentifier(accessibilityID)
    }
}

/// 按松鸦相册/旅行批量导出成片面板。
struct PinejayAlbumExportView: View {
    @Environment(\.locale) private var localizationLocale
    @Bindable var pinejay: PinejayLibraryController

    private var exporter: PinejayAlbumExportController { pinejay.albumExport }

    var body: some View {
        let _ = localizationLocale
        VStack(spacing: 0) {
            headerSection
            statusBannerSection
            Divider()
            HStack(spacing: 0) {
                itemListSection
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                Divider()
                ScrollView {
                    optionsSection
                        .padding(14)
                }
                .frame(width: 344)
            }
            Divider()
            footerSection
        }
        .frame(minWidth: 880, idealWidth: 940, minHeight: 620, idealHeight: 680)
        .background(Color(nsColor: .windowBackgroundColor))
        .preferredColorScheme(.dark)
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("pinejay.albumExport.sheet")
    }

    // MARK: - 顶部标题与总进度

    private var headerSection: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                VStack(alignment: .leading, spacing: 4) {
                    Text(headerTitle)
                        .font(.title2.weight(.semibold))
                        .lineLimit(1)
                        .truncationMode(.tail)
                    Text(headerSubtitle)
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .monospacedDigit()
                }
                Spacer(minLength: 12)
                if exporter.isRunning {
                    Text("\(exporter.finishedCount) / \(exporter.totalWorkCount)")
                        .font(.headline.monospacedDigit())
                        .foregroundStyle(.primary)
                }
            }
            if exporter.phase != .configuring && !exporter.items.isEmpty {
                ProgressView(value: exporter.progressFraction, total: 1.0)
                    .tint(.yellow)
                    .accessibilityIdentifier("pinejay.albumExport.progress")
            }
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 16)
    }

    private var headerTitle: String {
        let name = exporter.target?.title ?? L10n.text("相册")
        switch exporter.phase {
        case .configuring:
            return L10n.format("导出“%@”", name)
        case .running:
            return L10n.format("正在导出“%@”", name)
        case .stopping:
            return L10n.format("正在停止“%@”…", name)
        case .pausedAuthRequired:
            return L10n.format("已暂停“%@”", name)
        case .stoppedDiskFull:
            return L10n.format("磁盘空间不够 · “%@”", name)
        case .stopped:
            return L10n.format("已停止“%@”", name)
        case .completed:
            return L10n.format("导出完成 · “%@”", name)
        }
    }

    private var headerSubtitle: String {
        if exporter.phase == .configuring {
            if exporter.loadingCatalog {
                return L10n.format("正在读取全部照片（约 %@ 张）…", String(exporter.target?.totalHint ?? 0))
            }
            if exporter.catalogVideoCount > 0 {
                return L10n.format("共 %@ 项 · 照片 %@ 张（已修 %@ 张）· 视频 %@ 段",
                                   String(exporter.catalogTotalCount),
                                   String(exporter.catalogPhotoCount),
                                   String(exporter.catalogEditedPhotoCount),
                                   String(exporter.catalogVideoCount))
            }
            return L10n.format("共 %@ 张照片 · 已修 %@ 张 · 未修 %@ 张",
                               String(exporter.catalogPhotoCount),
                               String(exporter.catalogEditedPhotoCount),
                               String(exporter.catalogUneditedPhotoCount))
        }
        var parts = [
            L10n.format("完成 %@ 张", String(exporter.succeededCount)),
            L10n.format("失败 %@ 张", String(exporter.failedCount))
        ]
        if exporter.skippedVideoCount > 0 {
            parts.append(L10n.format("跳过视频 %@ 段", String(exporter.skippedVideoCount)))
        }
        if exporter.notDoneCount > 0 {
            parts.append(L10n.format("未做 %@ 张", String(exporter.notDoneCount)))
        }
        return parts.joined(separator: " · ")
    }

    // MARK: - 异常横幅

    @ViewBuilder
    private var statusBannerSection: some View {
        if let err = exporter.catalogError {
            bannerRow(symbol: "exclamationmark.triangle", text: err, isError: true) {
                Button(L10n.text("重试")) { exporter.reloadCatalog() }
                    .controlSize(.small)
            }
        } else if case .pausedAuthRequired(let reason, let canResume) = exporter.phase {
            bannerRow(symbol: "person.crop.circle.badge.exclamationmark", text: reason, isError: false) {
                if canResume {
                    Button(L10n.text("继续导出")) { _ = exporter.resumeRemaining() }
                        .buttonStyle(.borderedProminent).tint(.yellow).controlSize(.small)
                } else {
                    Button(L10n.text("重新登录")) { exporter.onRequestLogin() }
                        .buttonStyle(.borderedProminent).tint(.yellow).controlSize(.small)
                }
            }
        } else if case .stoppedDiskFull(let reason) = exporter.phase {
            bannerRow(symbol: "externaldrive.badge.exclamationmark", text: reason, isError: true) {
                EmptyView()
            }
        }
    }

    private func bannerRow<Action: View>(
        symbol: String,
        text: String,
        isError: Bool,
        @ViewBuilder action: () -> Action
    ) -> some View {
        HStack(spacing: 10) {
            Image(systemName: symbol)
                .foregroundStyle(isError ? Color.red : Color.yellow)
            Text(text)
                .font(.callout)
                .foregroundStyle(.primary)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 8)
            action()
        }
        .padding(.horizontal, 16)
        .padding(.vertical, 10)
        .background(Color(nsColor: .controlBackgroundColor))
    }

    // MARK: - 左侧照片清单

    private var itemListSection: some View {
        Group {
            if exporter.phase == .configuring && exporter.loadingCatalog {
                VStack(spacing: 10) {
                    ProgressView().controlSize(.small)
                    Text(L10n.text("正在读取相册照片…"))
                        .font(.callout)
                        .foregroundStyle(.secondary)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else if exporter.activeItemsForDisplay.isEmpty {
                VStack(spacing: 10) {
                    Image(systemName: "photo.on.rectangle")
                        .font(.system(size: 28))
                        .foregroundStyle(.secondary)
                    Text(emptyListMessage)
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .multilineTextAlignment(.center)
                        .frame(maxWidth: 320)
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .padding(24)
            } else {
                ScrollView {
                    LazyVStack(spacing: 0) {
                        ForEach(exporter.activeItemsForDisplay) { item in
                            PinejayAlbumExportRow(
                                pinejay: pinejay,
                                item: item,
                                onReveal: { url in exporter.revealOutputFile(url) }
                            )
                            .padding(.horizontal, 16)
                            .padding(.vertical, 9)
                            Divider()
                                .padding(.leading, 86)
                        }
                    }
                }
                .background(Color(nsColor: NSColor(white: 0.13, alpha: 1)))
            }
        }
    }

    private var emptyListMessage: String {
        if exporter.phase == .configuring && exporter.options.editedOnly && exporter.catalogPhotoCount > 0 {
            return L10n.text("这本相册里还没有修过的照片。关掉右侧“只导修过的”可以按 RawLab 默认效果导出全部照片。")
        }
        return L10n.text("这本相册里没有照片。")
    }

    // MARK: - 右侧选项面板

    private var optionsSection: some View {
        let locked = exporter.phase != .configuring
        return VStack(alignment: .leading, spacing: 11) {
            VStack(alignment: .leading, spacing: 6) {
                Text(L10n.text("导出范围")).font(.headline)
                Toggle(isOn: Binding(
                    get: { exporter.options.editedOnly },
                    set: { exporter.options.editedOnly = $0 }
                )) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(L10n.text("只导修过的"))
                            .font(.subheadline)
                        Text(L10n.format("已修 %@ 张 · 全部照片 %@ 张",
                                         String(exporter.catalogEditedPhotoCount),
                                         String(exporter.catalogPhotoCount)))
                            .font(.caption)
                            .foregroundStyle(.secondary)
                            .monospacedDigit()
                    }
                }
                .toggleStyle(.checkbox)
                .disabled(locked)
                .accessibilityIdentifier("pinejay.albumExport.editedOnly")

                if !exporter.options.editedOnly {
                    Text(L10n.text("没修过的照片将按 RawLab 默认效果导出。"))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if exporter.catalogVideoCount > 0 {
                    Text(L10n.format("包含 %@ 段视频，导出时会自动跳过。", String(exporter.catalogVideoCount)))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }

            Divider()

            BatchOutputOptionsSection(
                format: Binding(
                    get: { exporter.options.format },
                    set: { next in
                        exporter.options.format = next
                        if next == .renderedDNG {
                            exporter.options.outputSharpening = .off
                            exporter.options.exportColorSpace = .sRGB
                            exporter.options.includeLocation = false
                            exporter.options.includeSerialNumbers = false
                        }
                    }
                ),
                adaptiveJPEG: Binding(
                    get: { exporter.options.adaptiveJPEG },
                    set: { exporter.options.adaptiveJPEG = $0 }
                ),
                availableFormats: ExportFormat.allCases,
                isHDRSource: exporter.options.format.requiresHDR,
                longEdge: Binding(get: { exporter.options.longEdge }, set: { exporter.options.longEdge = $0 }),
                jpegQuality: Binding(get: { exporter.options.jpegQuality }, set: { exporter.options.jpegQuality = ExportJPEGQuality.clamped($0) }),
                outputSharpening: Binding(get: { exporter.options.outputSharpening }, set: { exporter.options.outputSharpening = $0 }),
                tiffCompression: Binding(get: { exporter.options.tiffCompression }, set: { exporter.options.tiffCompression = $0 }),
                exportColorSpace: Binding(get: { exporter.options.exportColorSpace }, set: { exporter.options.exportColorSpace = $0 }),
                includeLocation: Binding(get: { exporter.options.includeLocation }, set: { exporter.options.includeLocation = $0 }),
                includeSerialNumbers: Binding(get: { exporter.options.includeSerialNumbers }, set: { exporter.options.includeSerialNumbers = $0 }),
                outputDirectory: exporter.options.outputDirectory,
                chooseDirectory: { exporter.chooseOutputDirectory() },
                optionsDisabled: locked,
                directoryDisabled: exporter.isRunning,
                formatAccessibilityID: "pinejay.albumExport.format"
            )
        }
    }

    // MARK: - 底部操作栏

    private var footerSection: some View {
        HStack(spacing: 10) {
            Text(footerNote)
                .font(.caption)
                .foregroundStyle(.secondary)
                .lineLimit(2)
            Spacer(minLength: 12)
            footerButtons
        }
        .controlSize(.large)
        .padding(.horizontal, 20)
        .padding(.vertical, 14)
    }

    private var footerNote: String {
        if exporter.isRunning {
            return L10n.text("关闭此面板后会在后台继续导出，点侧栏进度可随时回来查看。")
        }
        let fmtTitle = exporter.options.adaptiveJPEG ? L10n.text("自适应 JPEG / HDR") : exporter.options.format.title
        let sizeTitle = exporter.options.longEdge.map { L10n.format("长边 %@ px", String($0)) } ?? L10n.text("原始尺寸")
        return "\(fmtTitle) · \(sizeTitle)"
    }

    @ViewBuilder
    private var footerButtons: some View {
        switch exporter.phase {
        case .configuring:
            Button(L10n.text("取消")) { exporter.dismissSheet() }
                .keyboardShortcut(.cancelAction)
            Button(L10n.format("导出 %@ 张", String(exporter.plannedExportPhotoCount))) {
                _ = exporter.startExport()
            }
            .buttonStyle(.borderedProminent)
            .tint(.yellow)
            .disabled(!exporter.canStart)
            .accessibilityIdentifier("pinejay.albumExport.start")

        case .running, .stopping:
            Button(L10n.text("后台继续")) { exporter.dismissSheet() }
                .accessibilityIdentifier("pinejay.albumExport.background")
            Button(exporter.phase == .stopping ? L10n.text("正在停止…") : L10n.text("停止")) {
                exporter.stopExport()
            }
            .disabled(exporter.phase == .stopping)
            .accessibilityIdentifier("pinejay.albumExport.stop")

        case .pausedAuthRequired(_, let canResume):
            Button(L10n.text("关闭")) { exporter.dismissSheet() }
            if exporter.hasSucceededOutputs {
                Button(L10n.text("在访达中显示")) { exporter.revealOutputDirectory() }
                    .accessibilityIdentifier("pinejay.albumExport.reveal")
            }
            if canResume {
                Button(L10n.text("继续导出")) { _ = exporter.resumeRemaining() }
                    .buttonStyle(.borderedProminent)
                    .tint(.yellow)
                    .accessibilityIdentifier("pinejay.albumExport.resume")
            } else {
                Button(L10n.text("重新登录")) { exporter.onRequestLogin() }
                    .buttonStyle(.borderedProminent)
                    .tint(.yellow)
            }

        case .stopped, .stoppedDiskFull, .completed:
            Button(L10n.text("关闭")) { exporter.dismissSheet() }
                .keyboardShortcut(.cancelAction)
            if exporter.hasSucceededOutputs {
                Button(L10n.text("在访达中显示")) { exporter.revealOutputDirectory() }
                    .accessibilityIdentifier("pinejay.albumExport.reveal")
            }
            if exporter.failedCount > 0 {
                Button(L10n.format("只重试失败的 %@ 张", String(exporter.failedCount))) {
                    _ = exporter.retryFailed()
                }
                .buttonStyle(.borderedProminent)
                .tint(.yellow)
                .accessibilityIdentifier("pinejay.albumExport.retryFailed")
            } else if exporter.notDoneCount > 0 {
                Button(L10n.format("继续未做的 %@ 张", String(exporter.notDoneCount))) {
                    _ = exporter.resumeRemaining()
                }
                .buttonStyle(.borderedProminent)
                .tint(.yellow)
                .accessibilityIdentifier("pinejay.albumExport.resume")
            }
        }
    }
}

private struct PinejayAlbumExportRow: View {
    let pinejay: PinejayLibraryController
    let item: PinejayAlbumExportItem
    let onReveal: (URL) -> Void
    @State private var thumb: NSImage?

    var body: some View {
        HStack(spacing: 12) {
            ZStack {
                Color(nsColor: .controlBackgroundColor)
                if let thumb {
                    Image(nsImage: thumb).resizable().scaledToFill()
                } else {
                    Image(systemName: item.isVideo ? "film" : "photo")
                        .foregroundStyle(.secondary)
                }
            }
            .frame(width: 58, height: 46)
            .clipped()
            .clipShape(RoundedRectangle(cornerRadius: 3))

            VStack(alignment: .leading, spacing: 3) {
                Text(item.displayName)
                    .font(.system(size: 12, weight: .medium))
                    .lineLimit(1)
                    .truncationMode(.middle)
                statusLabel
            }
            .frame(maxWidth: .infinity, alignment: .leading)

            if case .succeeded(let url, _) = item.status {
                Button { onReveal(url) } label: {
                    Image(systemName: "folder")
                        .foregroundStyle(.secondary)
                }
                .buttonStyle(.plain)
                .help(L10n.text("在访达中显示"))
                .accessibilityLabel(L10n.format("显示 %@", url.lastPathComponent))
            }
        }
        .task(id: item.photo.gridThumbURL ?? "") {
            guard let url = item.photo.gridThumbURL, !url.isEmpty else { return }
            if let cached = pinejay.thumbnailCache.cachedImage(libraryID: pinejay.connection.libraryID, thumbURL: url) {
                thumb = cached
                return
            }
            let loaded = await pinejay.thumbnailImage(for: url)
            if !Task.isCancelled { thumb = loaded }
        }
    }

    @ViewBuilder
    private var statusLabel: some View {
        switch item.status {
        case .waiting:
            Label(item.status.title, systemImage: "clock")
                .font(.caption)
                .foregroundStyle(.secondary)
        case .downloading:
            Label(item.status.title, systemImage: "arrow.down.circle")
                .font(.caption.monospacedDigit())
                .foregroundStyle(.secondary)
        case .exporting:
            Label(item.status.title, systemImage: "arrow.triangle.2.circlepath")
                .font(.caption)
                .foregroundStyle(.primary)
        case .succeeded(_, let notice):
            VStack(alignment: .leading, spacing: 2) {
                Label(item.status.title, systemImage: "checkmark.circle")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                if let notice, !notice.isEmpty {
                    Text(notice)
                        .font(.caption2)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        case .skippedVideo:
            Label(item.status.title, systemImage: "film")
                .font(.caption)
                .foregroundStyle(.secondary)
        case .failed(let reason):
            VStack(alignment: .leading, spacing: 2) {
                Label(item.status.title, systemImage: "exclamationmark.circle")
                    .font(.caption)
                    .foregroundStyle(.red)
                Text(reason)
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
        case .notDone:
            Label(item.status.title, systemImage: "minus.circle")
                .font(.caption)
                .foregroundStyle(.secondary)
        }
    }
}
