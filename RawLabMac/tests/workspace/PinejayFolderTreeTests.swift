import AppKit
import Foundation
import SwiftUI

/// 松鸦文件夹树：点名字打开并展开、点箭头只展开收起、返回上一级整行可点（Group 82）。
@MainActor
enum PinejayFolderTreeTests {
    static let width: CGFloat = 232, height: CGFloat = 720

    static func runAll(root: URL) async throws {
        let host = "pinejay-folder-tree.test"
        let suite = "pinejay-folder-tree-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try connection.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-tree", photos: 40, starred: 0, albums: 0),
            token: "tok_tree"
        )
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: root.appendingPathComponent("tree-orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("tree-thumb"),
            syncStoreDirectory: root.appendingPathComponent("tree-sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: root.appendingPathComponent("tree-model"))
        controller.attach(to: model)

        final class Log: @unchecked Sendable {
            let lock = NSLock()
            private var _dirs: [String] = []
            private var _photoDirs: [String] = []
            var dirs: [String] { lock.withLock { _dirs } }
            var photoDirs: [String] { lock.withLock { _photoDirs } }
            func child(_ dir: String) { lock.withLock { _dirs.append(dir) } }
            func photo(_ dir: String) { lock.withLock { _photoDirs.append(dir) } }
        }
        let log = Log()
        // 老照片 / 2016 / {01-30, 02-11}，老照片 / 2017（没有子文件夹），老照片 / 坏的（读不出来）
        let tree: [String: [(String, Bool)]] = [
            "": [("2016", true), ("2017", false), ("坏的", true)],
            "2016": [("2016-01-30", false), ("2016-02-11", false)],
        ]
        let gray = try makeSyntheticJPEG(width: 120, height: 80, r: 90, g: 110, b: 140)
        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            let items = URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems ?? []
            let dir = items.first { $0.name == "dir" }?.value ?? ""
            switch url.path {
            case "/api/v1/folders":
                return try jsonResponse(url, object: ["folders": [
                    ["id": 1, "path": "/photos/old", "name": "老照片", "photos": 40, "status": "online"],
                    ["id": 2, "path": "/photos/usb", "name": "外接硬盘", "photos": 10, "status": "offline", "message": "未挂载"],
                ]])
            case "/api/v1/folders/1/children", "/api/v1/folders/2/children":
                log.child(dir)
                if dir == "坏的" {
                    return try jsonResponse(url, status: 500, object: ["error": ["code": "internal", "message": "文件夹暂时读不出来"]])
                }
                let children = (tree[dir] ?? []).map { name, more -> [String: Any] in
                    ["name": name, "dir": dir.isEmpty ? name : "\(dir)/\(name)", "photos": 8, "direct_photos": more ? 0 : 8, "has_children": more]
                }
                return try jsonResponse(url, object: [
                    "folder_id": 1, "dir": dir, "status": "online", "photos": 40,
                    "direct_photos": children.isEmpty ? 8 : 0, "children": children,
                ])
            case "/api/v1/photos":
                log.photo(dir)
                let photos = (1...8).map { i -> [String: Any] in
                    ["id": i, "taken": ["at": "2016-01-30T12:0\(i):00"], "width": 120, "height": 80, "adjusted": false, "edited": false,
                     "starred": false, "available": true, "has_raw": true, "burst": 0, "small_url": "/api/v1/photos/\(i)/small"]
                }
                return try jsonResponse(url, object: ["photos": photos, "next_cursor": NSNull(), "total": 8])
            default:
                guard url.path.hasSuffix("/small") else {
                    return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
                }
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Type": "image/jpeg"])!, gray)
            }
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        func names() -> [String] {
            controller.folderTree.rows(in: controller.folders).map { String(repeating: "·", count: $0.depth) + $0.name }
        }
        func at(_ dir: String) -> PinejayFolderLocation { PinejayFolderLocation(folderID: 1, dir: dir) }

        controller.source = .pinejay
        await controller.loadCategory(.folders)
        try check(log.dirs == [""], "一开始只读最上层，实际 \(log.dirs)")
        try check(names() == ["老照片", "·2016", "·2017", "·坏的", "外接硬盘"], "第一个文件夹要展开：\(names())")
        try check(controller.parentFolderName == nil, "最上层没有上一级")

        // 箭头：展开下一层，正在看的文件夹不变
        await controller.toggleFolder(at("2016"))
        try check(controller.activeFolderLocation == at(""), "点箭头不能换掉正在看的文件夹")
        try check(names() == ["老照片", "·2016", "··2016-01-30", "··2016-02-11", "·2017", "·坏的", "外接硬盘"], "展开 2016：\(names())")
        await controller.toggleFolder(at("2016"))
        await controller.toggleFolder(at("2016"))
        try check(log.dirs == ["", "2016"], "收起再展开不用重新读：\(log.dirs)")

        // 名字：打开并看到照片，兄弟文件夹还在原处，直接点就能换过去
        let old = controller.folders[0]
        await controller.browseFolder(old, dir: "2016/2016-01-30")
        try check(controller.photos.count == 8 && log.photoDirs == ["2016/2016-01-30"], "打开后显示这个文件夹的照片：\(log.photoDirs)")
        try check(names().contains("··2016-02-11") && controller.parentFolderName == "2016", "打开子文件夹后树不能变，上一级是 2016")

        // 界面：在“返回”那一行最右边的空白处点一下也要管用
        let sidebar = PinejayWorkspaceSidebar(pinejay: controller, model: model, foldersOnly: false) { EmptyView() }
            .frame(width: width, height: height)
            .preferredColorScheme(.dark)
        let hosting = NSHostingView(rootView: sidebar)
        hosting.appearance = NSAppearance(named: .darkAqua)
        hosting.frame = NSRect(x: 0, y: 0, width: width, height: height)
        let window = NSWindow(contentRect: hosting.frame, styleMask: [.borderless], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = hosting
        // SwiftUI 的按钮只在窗口上屏后才收点击；放到屏幕外、不抢焦点，不会打扰正在用电脑的人
        window.setFrameOrigin(NSPoint(x: -20_000, y: -20_000))
        window.orderBack(nil)
        defer { window.orderOut(nil); window.contentView = nil; window.close() }
        let shots = ProcessInfo.processInfo.environment["PINEJAY_TREE_SHOTS"].map { URL(fileURLWithPath: $0) }
        func settle(_ name: String) async throws {
            try await Task.sleep(nanoseconds: 350_000_000)
            hosting.layoutSubtreeIfNeeded(); hosting.displayIfNeeded()
            guard let shots, let bitmap = hosting.bitmapImageRepForCachingDisplay(in: hosting.bounds) else { return }
            hosting.cacheDisplay(in: hosting.bounds, to: bitmap)
            try bitmap.representation(using: .png, properties: [:])?.write(to: shots.appendingPathComponent("tree-\(name).png"))
        }
        /// 真的点一下；坐标从左上角量，对照 `PINEJAY_TREE_SHOTS` 的截图。
        func click(x: CGFloat, y: CGFloat) {
            for type in [NSEvent.EventType.leftMouseDown, .leftMouseUp] {
                window.sendEvent(NSEvent.mouseEvent(with: type, location: NSPoint(x: x, y: height - y), modifierFlags: [],
                                                    timestamp: ProcessInfo.processInfo.systemUptime, windowNumber: window.windowNumber,
                                                    context: nil, eventNumber: 1, clickCount: 1, pressure: 1)!)
            }
        }
        try await settle("deep")
        click(x: 215, y: 286)
        try await PinejayRenderTests.eventually("点返回那一行的空白处回到 2016") { controller.activeFolderLocation == at("2016") }
        try await settle("up")
        try check(names().contains("··2016-01-30") && controller.parentFolderName == "老照片", "回到上一级后子文件夹还展开着")
        click(x: 170, y: 196)
        try await PinejayRenderTests.eventually("点名字换到 2017") { controller.activeFolderLocation == at("2017") && controller.photos.count == 8 }
        click(x: 26, y: 116)
        try await PinejayRenderTests.eventually("点箭头收起 2016") { !names().contains("··2016-01-30") }
        try check(controller.activeFolderLocation == at("2017"), "收起别的文件夹不影响正在看的")

        // 刷新：收起的还收着，正在看的不变
        await controller.loadCategory(.folders)
        try check(!names().contains("··2016-01-30") && controller.activeFolderLocation == at("2017"), "刷新后展开状态和位置不变：\(names())")

        // 读不出来：树还在，错误写在照片区
        await controller.browseFolder(old, dir: "坏的")
        try check(names().count == 5 && controller.navError == nil && controller.photosError != nil && controller.photos.isEmpty, "一个文件夹读不出来不能让整棵树消失")
        try await settle("error")

        // 断开后晚到的回复不能写进新的树
        let late = Task { await controller.toggleFolder(PinejayFolderLocation(folderID: 2, dir: "")) }
        await Task.yield()
        controller.folderTree = PinejayFolderTree()
        await late.value
        try check(controller.folderTree.children.isEmpty && controller.folderTree.loading.isEmpty, "旧请求的结果写进了新的树")
        print("PASS: 82. 松鸦文件夹树：点名字打开并展开、点箭头只展开收起、返回整行可点、刷新和出错时树不变")
    }
}
