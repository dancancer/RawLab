import AppKit
import Foundation
import RawLabKit
import SwiftUI

/// 侧栏下载、出错时照片列表和状态行一个点都不动（Groups 54–56）。
/// 离屏渲染真侧栏（不显示窗口），用很慢的假服务下载，按像素量第一张缩略图左上角和底部状态行高度。
@MainActor
enum PinejaySidebarLayoutTests {
    struct Probe: Equatable, CustomStringConvertible {
        let tile: CGPoint
        let footer: CGFloat
        var description: String { "第一张(\(tile.x), \(tile.y)) 状态行高 \(footer)" }
    }

    static let width: CGFloat = 232, height: CGFloat = 640

    static func runAll(root: URL) async throws {
        let host = "pinejay-layout.test"
        // 200 是量位置用的第一张（品红小图，从不打开）；201 青色，用来看下载时盖的那层。
        let slowIDs: Set<Int> = [201, 202, 205]
        var originals: [Int: Data] = [:]
        for id in [200, 201, 202, 203, 204, 205] {
            let shade = UInt8(40 + id - 200)
            originals[id] = try makeSyntheticJPEG(width: 120, height: 80, r: shade, g: shade, b: shade,
                                                  paddingBytes: slowIDs.contains(id) ? 900_000 : 4_000)
        }
        let thumbs: [Int: Data] = [
            200: try makeSyntheticJPEG(width: 120, height: 80, r: 235, g: 20, b: 235),
            201: try makeSyntheticJPEG(width: 120, height: 80, r: 20, g: 225, b: 225),
        ]
        let gray = try makeSyntheticJPEG(width: 120, height: 80, r: 70, g: 70, b: 70)
        var fingerprints: [Int: String] = [:]
        for (id, data) in originals { fingerprints[id] = try fingerprintOf(data, tempDir: root) }
        let files = originals, fps = fingerprints

        let suite = "pinejay-layout-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try connection.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-layout", photos: 6, starred: 6, albums: 0),
            token: "tok_layout"
        )
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: root.appendingPathComponent("layout-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("layout-thumb"),
            syncStoreDirectory: root.appendingPathComponent("layout-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: root.appendingPathComponent("layout-model"))
        controller.attach(to: model)

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos" {
                let items = files.keys.sorted().map { id -> [String: Any] in
                    ["id": id, "taken": ["at": "2024-05-0\(id - 199)T10:00:00"], "width": 120, "height": 80,
                     "adjusted": false, "edited": false, "starred": true, "available": true, "has_raw": false,
                     "burst": 0, "small_url": "/api/v1/photos/\(id)/small"]
                }
                let (r, d) = try jsonResponse(url, object: ["photos": items, "next_cursor": NSNull(), "total": items.count])
                return .simple(r, d)
            }
            for (id, data) in files {
                if url.path == "/api/v1/photos/\(id)/small" {
                    let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Type": "image/jpeg"])!
                    return .simple(resp, thumbs[id] ?? gray)
                }
                if url.path == "/api/v1/photos/\(id)" {
                    if id == 203 {
                        let (r, d) = try jsonResponse(url, status: 500, object: ["error": ["code": "internal", "message": "照片暂时读不出来"]])
                        return .simple(r, d)
                    }
                    let name = "DSC_\(id)_A_RATHER_LONG_FILE_NAME.JPG"
                    let (r, d) = try jsonResponse(url, object: [
                        "id": id, "available": true, "edits": [],
                        "files": [["id": id, "rel_path": name, "name": name, "kind": "jpeg", "role": "primary",
                                   "size": data.count, "fingerprint": fps[id]!, "download_url": "/api/v1/files/\(id)/original"]]
                    ])
                    return .simple(r, d)
                }
                if url.path == "/api/v1/files/\(id)/original" {
                    let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(data.count)"])!
                    guard slowIDs.contains(id) else { return .chunked(resp, [data], delayMs: 0) }
                    let chunks = stride(from: 0, to: data.count, by: 32_768).map { data.subdata(in: $0..<min(data.count, $0 + 32_768)) }
                    return .chunked(resp, chunks, delayMs: 70)
                }
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        controller.source = .pinejay
        await controller.loadCategory(.starred)
        try check(controller.photos.map(\.id) == [200, 201, 202, 203, 204, 205], "照片顺序：\(controller.photos.map(\.id))")
        let item = { (id: Int) in controller.photos.first { $0.id == id }! }

        let sidebar = PinejayWorkspaceSidebar(pinejay: controller, model: model, foldersOnly: false) { EmptyView() }
            .frame(width: width, height: height)
            .preferredColorScheme(.dark)
        let hosting = NSHostingView(rootView: sidebar)
        hosting.appearance = NSAppearance(named: .darkAqua)
        hosting.frame = NSRect(x: 0, y: 0, width: width, height: height)
        // 只在内存里排版和截图，窗口从不显示，不会跳到用户屏幕前面。
        let window = NSWindow(contentRect: hosting.frame, styleMask: [.borderless], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = hosting
        defer { window.contentView = nil; window.close() }
        let shots = ProcessInfo.processInfo.environment["PINEJAY_LAYOUT_SHOTS"].map { URL(fileURLWithPath: $0) }

        func render(_ name: String) async throws -> NSBitmapImageRep {
            try await Task.sleep(nanoseconds: 60_000_000)
            hosting.layoutSubtreeIfNeeded()
            hosting.displayIfNeeded()
            guard let bitmap = hosting.bitmapImageRepForCachingDisplay(in: hosting.bounds) else { throw RenderError.failed("侧栏截图失败") }
            hosting.cacheDisplay(in: hosting.bounds, to: bitmap)
            if let shots { try? bitmap.representation(using: .png, properties: [:])?.write(to: shots.appendingPathComponent("layout-\(name).png")) }
            return bitmap
        }
        func probe(_ bitmap: NSBitmapImageRep, _ name: String) throws -> Probe {
            guard let tile = region(in: bitmap, matching: isMagenta)?.origin else { throw RenderError.failed("\(name)：找不到第一张缩略图") }
            return Probe(tile: tile, footer: footerHeight(in: bitmap))
        }
        func probe(_ name: String) async throws -> Probe { try probe(try await render(name), name) }
        func cyanBrightness(_ bitmap: NSBitmapImageRep) -> CGFloat { region(in: bitmap, matching: isCyan)?.brightness ?? 0 }

        try await PinejayRenderTests.eventually("小图加载") {
            hosting.layoutSubtreeIfNeeded(); hosting.displayIfNeeded()
            guard let bitmap = hosting.bitmapImageRepForCachingDisplay(in: hosting.bounds) else { return false }
            hosting.cacheDisplay(in: hosting.bounds, to: bitmap)
            return region(in: bitmap, matching: isMagenta) != nil && region(in: bitmap, matching: isCyan) != nil
        }
        let beforeBitmap = try await render("before")
        let before = try probe(beforeBitmap, "before")
        let plainCyan = cyanBrightness(beforeBitmap)

        // 1. 慢下载：0.2 秒时什么都不出现；过了 0.4 秒才盖层、换状态行；完成后复原。
        let start = Date()
        controller.openPhoto(item(201), in: model)
        try check(controller.downloading == nil || controller.downloading?.photoID == 201, "开始下载")
        try await Task.sleep(nanoseconds: 140_000_000)
        let earlyBitmap = try await render("0.2s")
        let earlyAt = Date().timeIntervalSince(start)
        try check(earlyAt < 0.38, "0.2 秒那一帧截得太晚（\(earlyAt) 秒），测不准")
        try check(controller.downloading?.photoID == 201, "0.2 秒时应已在下载（成品图上传要立刻让路）")
        try check(controller.visibleDownload == nil, "0.2 秒时不该出现下载提示")
        let early = try probe(earlyBitmap, "0.2s")
        try check(abs(cyanBrightness(earlyBitmap) - plainCyan) < 0.05, "0.2 秒时缩略图不该盖层：\(plainCyan) → \(cyanBrightness(earlyBitmap))")
        try await PinejayRenderTests.eventually("0.4 秒后出现下载提示") { controller.visibleDownload != nil }
        try check(Date().timeIntervalSince(start) >= 0.4, "提示出现得太早：\(Date().timeIntervalSince(start))")
        try check(controller.downloading != nil, "下载应仍在进行")
        let duringBitmap = try await render("downloading")
        let during = try probe(duringBitmap, "downloading")
        let shadedCyan = cyanBrightness(duringBitmap)
        try check(shadedCyan < plainCyan - 0.15, "下载中的缩略图应盖半透明黑：\(plainCyan) → \(shadedCyan)")
        try await PinejayRenderTests.eventually("下载完成并打开", timeout: 30) {
            model.activeRemotePhoto?.photoID == 201 && model.file != nil && !model.busy
        }
        let finished = try await probe("finished")
        try check(controller.visibleDownload == nil, "完成后提示应消失")

        // 2. 取消
        controller.openPhoto(item(202), in: model)
        try await PinejayRenderTests.eventually("第二张出现下载提示") { controller.visibleDownload?.photoID == 202 }
        controller.cancelActiveDownload()
        let cancelled = try await probe("cancelled")
        try check(controller.downloading == nil && controller.visibleDownload == nil, "取消后提示应消失")

        // 3. 出错
        controller.openPhoto(item(203), in: model)
        try await PinejayRenderTests.eventually("打开出错") { controller.openError != nil }
        let failed = try await probe("error")

        let moments = [("0.2 秒", early), ("下载中", during), ("完成", finished), ("取消", cancelled), ("出错", failed)]
        for (name, value) in moments {
            try check(value == before, "\(name)时布局移动了：下载前 \(before)，\(name) \(value)")
        }
        print("PASS: 54. 下载前、0.2 秒、下载中、完成、取消、出错六个时刻，第一张缩略图和状态行完全不动", before)

        // 4. 0.4 秒内下完的：三处都没出现过。
        controller.openError = nil
        var sawHint = false
        controller.openPhoto(item(204), in: model)
        let fastStart = Date()
        while !(model.activeRemotePhoto?.photoID == 204 && model.file != nil) {
            sawHint = sawHint || controller.visibleDownload != nil
            try check(Date().timeIntervalSince(fastStart) < 30, "快速下载的照片没打开")
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        try check(!sawHint, "0.4 秒内下完的不该出现下载提示")
        try check(controller.openError == nil, "打开下一张时出错提示应自动消失")

        // 5. 连续快速翻页每张重新计时。
        controller.openPhoto(item(202), in: model)
        try await Task.sleep(nanoseconds: 300_000_000)
        controller.openPhoto(item(205), in: model)
        let second = Date()
        try await Task.sleep(nanoseconds: 250_000_000)
        try check(controller.visibleDownload == nil, "换了一张要重新计时")
        try await PinejayRenderTests.eventually("第二张的提示") { controller.visibleDownload?.photoID == 205 }
        try check(Date().timeIntervalSince(second) >= 0.4, "第二张提示出现得太早")
        controller.cancelActiveDownload()
        print("PASS: 55. 0.4 秒内下完的不出现提示；连续翻页每张重新计时；打开下一张清掉出错提示")

        // 6. 状态行任何状态都一行、同一高度。
        let long = String(repeating: "成品图太大，松鸦拒收了，请在设置里关掉全尺寸成品图。", count: 3)
        let footers: [PinejaySyncFooterState] = [.empty, .synced, .pending(3), .sendingRenders(12), .renderRefused(long), .failed(500, long)]
        for state in footers {
            controller.syncFooterState = state
            let value = try await probe("footer")
            try check(value == before, "状态行 \(state) 时高度或列表变了：\(value)，原来 \(before)")
        }
        print("PASS: 56. 状态行空、同步、等待、传图、拒收长文、失败都是一行同一高度")

        try testCategoryBarAcrossLocales(controller: controller)
        try await testDisconnectedFooterState(root: root)
    }

    // MARK: - 分类栏六语 × 三宽度 × 首尾选中

    static func testCategoryBarAcrossLocales(controller: PinejayLibraryController) throws {
        let savedArgDomain = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)
        defer { UserDefaults.standard.setVolatileDomain(savedArgDomain, forName: UserDefaults.argumentDomain) }

        let languages: [(AppLanguage, String)] = [
            (.zhHans, "文件夹"), (.en, "Folders"), (.de, "Ordner"),
            (.fr, "Dossiers"), (.ja, "フォルダ"), (.es, "Carpetas")
        ]
        let widths: [CGFloat] = [200, 232, 288]
        let categories: [PinejayBrowseCategory] = [.folders, .starred]

        for (lang, expectedFolders) in languages {
            var domain = savedArgDomain
            domain[L10n.preferenceKey] = lang.rawValue
            UserDefaults.standard.setVolatileDomain(domain, forName: UserDefaults.argumentDomain)
            try check(L10n.text("文件夹") == expectedFolders,
                      "\(lang.rawValue) 本地化未加载：期望 \(expectedFolders)，实际 \(L10n.text("文件夹"))")

            for category in categories {
                controller.category = category
                let bar = PinejayCategoryBar(pinejay: controller)
                let locale = Locale(identifier: lang.rawValue)
                let fullSize = fittingSize(of: bar.buttons(compact: false), locale: locale)
                let compactSize = fittingSize(of: bar.buttons(compact: true), locale: locale)
                let refreshWidth = fittingSize(of: Image(systemName: "arrow.clockwise").font(.system(size: 11)).fixedSize(), locale: locale).width

                try check(compactSize.height <= 34, "\(lang.rawValue)/\(category.rawValue) 紧凑形态高度超限：\(compactSize)")
                // 200 点宽下：图标+当前项文字+刷新按钮必须放得下（不截断）
                let minCompactTotal = compactSize.width + 4 + refreshWidth + 16
                try check(minCompactTotal <= 200,
                          "\(lang.rawValue)/\(category.rawValue) 紧凑形态 200pt 放不下：需 \(minCompactTotal)pt（按钮 \(compactSize.width)）")
                if lang == .zhHans {
                    let fullTotal = fullSize.width + 4 + refreshWidth + 16
                    try check(fullTotal <= 200, "中文全文字 200pt 必须仍放得下：需 \(fullTotal)pt")
                }

                for w in widths {
                    let barHost = NSHostingView(rootView: bar.frame(width: w).environment(\.locale, locale).preferredColorScheme(.dark))
                    barHost.appearance = NSAppearance(named: .darkAqua)
                    barHost.layoutSubtreeIfNeeded()
                    let rendered = barHost.fittingSize
                    try check(abs(rendered.height - 34) < 0.5,
                              "\(lang.rawValue)/\(category.rawValue) @\(Int(w))pt 分类行换行或变高：\(rendered)")
                    try check(rendered.width <= w + 0.5,
                              "\(lang.rawValue)/\(category.rawValue) @\(Int(w))pt 分类行超宽溢出：\(rendered)")
                }
            }
        }
        print("PASS: 57. 六语 × 200/232/288 × 首尾选中分类栏均单行 34pt、无截断无溢出")
    }

    private static func fittingSize<V: View>(of view: V, locale: Locale) -> CGSize {
        let host = NSHostingView(rootView: view.environment(\.locale, locale).preferredColorScheme(.dark))
        host.appearance = NSAppearance(named: .darkAqua)
        host.layoutSubtreeIfNeeded()
        return host.fittingSize
    }

    // MARK: - 未连接时的底部状态行（Group 58）

    static func testDisconnectedFooterState(root: URL) async throws {
        let suite = "pinejay-disconn-footer-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }

        let connection = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: root.appendingPathComponent("disconn-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("disconn-thumb"),
            syncStoreDirectory: root.appendingPathComponent("disconn-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: root.appendingPathComponent("disconn-model"))
        controller.source = .pinejay

        // 1. 从未连接、也没有待同步编辑：状态行应空着但保持原高度
        try check(controller.syncFooterState == .empty, "未连接无待同步时不应显示已同步，实际 \(controller.syncFooterState)")

        let sidebar = PinejayWorkspaceSidebar(pinejay: controller, model: model, foldersOnly: false) { EmptyView() }
            .frame(width: width, height: height)
            .preferredColorScheme(.dark)
        let hosting = NSHostingView(rootView: sidebar)
        hosting.appearance = NSAppearance(named: .darkAqua)
        hosting.frame = NSRect(x: 0, y: 0, width: width, height: height)
        let window = NSWindow(contentRect: hosting.frame, styleMask: [.borderless], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = hosting
        defer { window.contentView = nil; window.close() }

        func renderFooter() async throws -> NSBitmapImageRep {
            try await Task.sleep(nanoseconds: 50_000_000)
            hosting.layoutSubtreeIfNeeded()
            hosting.displayIfNeeded()
            guard let bitmap = hosting.bitmapImageRepForCachingDisplay(in: hosting.bounds) else {
                throw RenderError.failed("未连接侧栏截图失败")
            }
            hosting.cacheDisplay(in: hosting.bounds, to: bitmap)
            return bitmap
        }

        func footerInkPixelCount(in bitmap: NSBitmapImageRep) -> Int {
            let scale = CGFloat(bitmap.pixelsWide) / width
            let footerPixels = Int((PinejaySidebarView.footerHeight * scale).rounded())
            let yStart = max(0, bitmap.pixelsHigh - footerPixels + 2)
            let (br, bg, bb) = rgb(bitmap, bitmap.pixelsWide - 2, bitmap.pixelsHigh - 2)
            var count = 0
            for y in yStart..<(bitmap.pixelsHigh - 1) {
                for x in 2..<(bitmap.pixelsWide - 2) {
                    let (r, g, b) = rgb(bitmap, x, y)
                    if abs(r - br) + abs(g - bg) + abs(b - bb) > 0.08 { count += 1 }
                }
            }
            return count
        }

        let emptyBitmap = try await renderFooter()
        let emptyHeight = footerHeight(in: emptyBitmap)
        try check(abs(emptyHeight - PinejaySidebarView.footerHeight) <= 1.5, "未连接空状态行高度变化：\(emptyHeight)")
        try check(footerInkPixelCount(in: emptyBitmap) == 0, "未连接无待同步时状态行里不应画出文字或图标")

        // 2. 连上后变成 .synced；令牌失效且无待同步 -> 变回 .empty
        try connection.saveConnectedSession(
            baseURL: URL(string: "http://127.0.0.1:18080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-disconn", photos: 2, starred: 0, albums: 0),
            token: "tok_disconn"
        )
        controller.refreshSyncFooter()
        try check(controller.syncFooterState == .synced, "已连接无待同步应为 .synced，实际 \(controller.syncFooterState)")

        connection.markSessionExpired()
        try check(controller.syncFooterState == .empty, "令牌失效且无待同步应为 .empty，实际 \(controller.syncFooterState)")

        // 3. 写入 2 条待同步编辑后，令牌失效或彻底断开连接都应照旧写出张数（.pending(2)）且高度不变
        var adj = Adjustments(); adj.exposure = 0.4
        let stateJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj, filmID: ""))
        _ = controller.syncStore.enqueueOutbox(libraryID: "lib-disconn", fingerprint: String(repeating: "a", count: 32), op: .put, stateJSON: stateJSON, unknownSlicesJSON: nil, summary: nil, photoID: 1)
        _ = controller.syncStore.enqueueOutbox(libraryID: "lib-disconn", fingerprint: String(repeating: "b", count: 32), op: .put, stateJSON: stateJSON, unknownSlicesJSON: nil, summary: nil, photoID: 2)
        controller.refreshSyncFooter()
        try check(controller.syncFooterState == .pending(2), "令牌失效有 2 条待同步应为 .pending(2)，实际 \(controller.syncFooterState)")

        controller.disconnect(clearingRemoteSelectionIn: model)
        try check(!connection.isConnected && connection.libraryID.isEmpty, "断开后应为未连接")
        try check(controller.syncFooterState == .pending(2), "断开后仍有 2 条待同步应继续显示张数，实际 \(controller.syncFooterState)")
        let pendingBitmap = try await renderFooter()
        let pendingHeight = footerHeight(in: pendingBitmap)
        try check(abs(pendingHeight - emptyHeight) <= 1.0, "待同步状态行高度变化：\(pendingHeight) vs \(emptyHeight)")
        try check(footerInkPixelCount(in: pendingBitmap) > 20, "待同步状态行应显示张数文字与图标")

        // 4. 清空待同步后，未连接状态重新回到 .empty
        controller.syncStore.removeOutboxIfUnchanged(libraryID: "lib-disconn", fingerprint: String(repeating: "a", count: 32), expectedGeneration: 1)
        controller.syncStore.removeOutboxIfUnchanged(libraryID: "lib-disconn", fingerprint: String(repeating: "b", count: 32), expectedGeneration: 1)
        controller.refreshSyncFooter()
        try check(controller.syncFooterState == .empty, "清完待同步后未连接应回到 .empty，实际 \(controller.syncFooterState)")
        print("PASS: 58. 未连接且无待同步时状态行空着且高度不变；有待同步时照旧写出张数")
    }

    // MARK: - 像素

    struct Region { let origin: CGPoint; let brightness: CGFloat }

    static func isMagenta(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat) -> Bool {
        r > 0.25 && b > 0.25 && g < 0.45 * min(r, b) && abs(r - b) < 0.2 * max(r, b)
    }

    static func isCyan(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat) -> Bool {
        g > 0.25 && b > 0.25 && r < 0.45 * min(g, b) && abs(g - b) < 0.2 * max(g, b)
    }

    /// 读一个像素的 0…1 RGB；直接取样本，比 colorAt 快得多，免得截图分析拖慢计时。
    static func rgb(_ bitmap: NSBitmapImageRep, _ x: Int, _ y: Int) -> (CGFloat, CGFloat, CGFloat) {
        var p = [Int](repeating: 0, count: max(4, bitmap.samplesPerPixel))
        bitmap.getPixel(&p, atX: x, y: y)
        let maxValue = CGFloat((1 << bitmap.bitsPerSample) - 1)
        let offset = bitmap.bitmapFormat.contains(.alphaFirst) && bitmap.hasAlpha ? 1 : 0
        return (CGFloat(p[offset]) / maxValue, CGFloat(p[offset + 1]) / maxValue, CGFloat(p[offset + 2]) / maxValue)
    }

    /// 符合颜色的像素块左上角（点）和平均亮度。
    static func region(in bitmap: NSBitmapImageRep, matching test: (CGFloat, CGFloat, CGFloat) -> Bool) -> Region? {
        let scale = CGFloat(bitmap.pixelsWide) / width
        var minX = Int.max, minY = Int.max, total: CGFloat = 0, count = 0
        for y in 0..<bitmap.pixelsHigh {
            for x in 0..<bitmap.pixelsWide {
                let (r, g, b) = rgb(bitmap, x, y)
                guard test(r, g, b) else { continue }
                minX = min(minX, x); minY = min(minY, y)
                total += max(r, g, b); count += 1
            }
        }
        guard count > 40 else { return nil }
        return Region(origin: CGPoint(x: CGFloat(minX) / scale, y: CGFloat(minY) / scale), brightness: total / CGFloat(count))
    }

    /// 从底边往上找状态行上方的分隔线，沿右边缘取样（那里没有文字）。
    static func footerHeight(in bitmap: NSBitmapImageRep) -> CGFloat {
        let scale = CGFloat(bitmap.pixelsWide) / width
        let x = bitmap.pixelsWide - 2
        func luminance(_ y: Int) -> CGFloat {
            let (r, g, b) = rgb(bitmap, x, y)
            return 0.3 * r + 0.59 * g + 0.11 * b
        }
        let base = luminance(bitmap.pixelsHigh - 1)
        for y in stride(from: bitmap.pixelsHigh - 1, through: 0, by: -1) where abs(luminance(y) - base) > 0.02 {
            return CGFloat(bitmap.pixelsHigh - y) / scale
        }
        return 0
    }
}
