import AppKit
import Foundation
import RawLabKit

/// fix-rawlab2b.md（Carbon 评审 6 条必须改 + 1 条可以改）专项回归测试（Groups 23–29）。
enum PinejayReviewFixTests {
    @MainActor
    static func runAll(root: URL) async throws {
        let continueOnFail = ProcessInfo.processInfo.environment["PINEJAY_CONTINUE_ON_FAIL"] == "1"
        let tests: [(String, @MainActor (URL) async throws -> Void)] = [
            ("23. 只读打开不清空本机记录、全局锁编辑、切本地/离屏修改绝不写回松鸦", testTrueReadOnlyProtection),
            ("24. 应用松鸦远端版本后清空该照片撤销/重做栈，避免 Cmd+Z 抹掉对方修改", testUndoClearedAfterRemoteSync),
            ("25. 启动预填原图缓存登记表，重启后未点开前编辑也不被松鸦旧版覆盖", testStartupRegistryPrepopulationAndNoClobber),
            ("26. 启动自动补发、断开/换库关旧图、请求绑定 libraryID 防串库、过期点重试开登录", testStartupSyncLibraryBindingAndExpiredRetry),
            ("27. previous 走统一写回队列防超时倒盖新修改、恢复快照切图不串改只读状态", testPreviousUnifiedChannelAndSnapshotSwitchGuard),
            ("28. pullChanges 跳过在途上传指纹、并发拉取合并补拉、乱序旧通知不覆盖新队列", testSingleFingerprintLockRepullAndSeqOrder),
            ("29. PinejayClient 默认配置禁用 URLCache（urlCache == nil）", testDefaultURLConfigurationDisablesURLCache)
        ]
        var failures = 0
        for (title, fn) in tests {
            do {
                try await fn(root)
                print("PASS: \(title)")
            } catch {
                if continueOnFail {
                    failures += 1
                    print("EXPECTED-RED: \(title) -> \(error)")
                } else {
                    throw error
                }
            }
        }
        if failures > 0 {
            try check(false, "\(failures) review fix test(s) failed")
        }
    }

    // MARK: - 23. 评审 #1 / 原则四：真正只读

    @MainActor
    static func testTrueReadOnlyProtection(root: URL) async throws {
        let host = "pinejay-rev23.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 165, g: 125, b: 105, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        final class Server23: @unchecked Sendable {
            let lock = NSLock()
            var readOnlyMode = true
            var putCount = 0
        }
        let srv = Server23()

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/230" {
                return try jsonResponse(url, object: [
                    "id": 230, "available": true, "edits": [],
                    "files": [[
                        "id": 230, "rel_path": "RO230.JPG", "name": "RO230.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/230/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/230/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if url.path == "/api/v1/files/230/edit" {
                return try srv.lock.withLock {
                    if srv.readOnlyMode {
                        return try jsonResponse(url, object: [
                            "epoch": "ep-23", "file_id": 230, "photo_id": 230, "file_name": "RO230.JPG",
                            "fingerprint": fp, "version": 1, "seq": 1, "cleared": false,
                            "state": ["required_features": ["future_v9"], "settings": [:]],
                            "unknown_slices": ["v9": 1], "summary": NSNull(),
                            "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0, "previous": NSNull()
                        ])
                    } else {
                        var adj = Adjustments(); adj.exposure = 0.2
                        let json = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj, filmID: ""))
                        return try jsonResponse(url, object: [
                            "epoch": "ep-23", "file_id": 230, "photo_id": 230, "file_name": "RO230.JPG",
                            "fingerprint": fp, "version": 2, "seq": 2, "cleared": false,
                            "state": PinejayEditCodec.parseJSONObjectDict(json)!,
                            "unknown_slices": [:], "summary": NSNull(),
                            "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0, "previous": NSNull()
                        ])
                    }
                }
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                srv.lock.withLock { srv.putCount += 1 }
                return try jsonResponse(url, object: [
                    "epoch": "ep-23", "fingerprint": fp, "files": [["file_id": 230, "photo_id": 230]],
                    "version": 2, "seq": 2, "cleared": false, "state": [:], "unknown_slices": [:],
                    "summary": NSNull(), "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                ])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, model, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-23", root: root, debounceNs: 40_000_000)
        defer { cleanup() }

        // 先往本机缓存路径和 edits.db 写入一份已有本机记录（模拟旧记录存在）
        let expectedCacheURL = ctrl.originalCache.cacheURL(libraryID: "lib-23", fingerprint: fp, fileName: "RO230.JPG")
        try FileManager.default.createDirectory(at: expectedCacheURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try bytes.write(to: expectedCacheURL)
        var oldAdj = Adjustments(); oldAdj.exposure = 0.42
        try model.editStore!.save(expectedCacheURL, state: PhotoEditState(settings: oldAdj, filmID: ""))

        // 打开只读照片：1) 不得清空本机 edits.db 记录；2) 编辑器能力全锁
        ctrl.openPhoto(PinejayPhotoItem(id: 230, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 230, in: model)
        try check(model.remoteReadOnlyReason != nil, "Photo must open read-only")
        let keptLocal = try model.editStore!.state(for: expectedCacheURL)
        try check(keptLocal != nil && abs((keptLocal?.settings.exposure ?? 0) - 0.42) < 0.001, "Read-only open MUST NOT clear existing local edits.db record, got \(String(describing: keptLocal?.settings.exposure))")
        try check(!model.canAutoExposure, "Read-only must lock canAutoExposure")
        try check(!model.canResetAllAdjustments, "Read-only must lock canResetAllAdjustments")
        try check(!model.canApplyEditSnapshot, "Read-only must lock canApplyEditSnapshot")
        try check(!model.beginGeometryDraft(), "Read-only must lock beginGeometryDraft")

        // 3) 即使程序性改了设置再切到一张本地照片，绝不能把只读照片写回松鸦
        model.settings.exposure = 1.9
        let localPhoto = root.appendingPathComponent("local-switch-23.jpg")
        try bytes.write(to: localPhoto)
        model.open(localPhoto)
        for _ in 0..<80 {
            if model.file?.lastPathComponent == "local-switch-23.jpg" && !model.busy { break }
            try await Task.sleep(nanoseconds: 20_000_000)
        }
        try await Task.sleep(nanoseconds: 120_000_000)
        try check(ctrl.syncStore.pendingCount(for: "lib-23") == 0, "Switching from read-only photo to local photo MUST NOT enqueue write-back")
        try check(srv.lock.withLock { srv.putCount } == 0, "Switching from read-only photo MUST NEVER PUT to Pinejay")

        // 4) 切走后哪怕后台对原缓存路径写入 edits.db（模拟批量粘贴），写回通道也要按持久只读标记拒绝
        var pastedAdj = Adjustments(); pastedAdj.exposure = 2.2
        try model.editStore!.save(expectedCacheURL, state: PhotoEditState(settings: pastedAdj, filmID: ""))
        try await Task.sleep(nanoseconds: 120_000_000)
        try check(ctrl.syncStore.pendingCount(for: "lib-23") == 0, "Off-screen edit on persisted read-only photo MUST NOT enqueue")
        try check(srv.lock.withLock { srv.putCount } == 0, "Off-screen edit on persisted read-only photo MUST NEVER PUT")
    }

    // MARK: - 24. 评审 #2：应用远端版本后清空该照片撤销/重做栈

    @MainActor
    static func testUndoClearedAfterRemoteSync(root: URL) async throws {
        let host = "pinejay-rev24.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 130, g: 170, b: 140, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        func stateObj(_ exp: Double) throws -> [String: Any] {
            var a = Adjustments(); a.exposure = exp
            return PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: a, filmID: "")))!
        }

        final class Server24: @unchecked Sendable {
            let lock = NSLock()
            var version = 1
            var seq = 1
            var state: [String: Any]
            init(state: [String: Any]) { self.state = state }
        }
        let srv = Server24(state: try stateObj(0.5))

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/240" {
                return try jsonResponse(url, object: [
                    "id": 240, "available": true, "edits": [],
                    "files": [[
                        "id": 240, "rel_path": "U240.JPG", "name": "U240.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/240/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/240/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if url.path == "/api/v1/files/240/edit" {
                return try srv.lock.withLock {
                    try jsonResponse(url, object: [
                        "epoch": "ep-24", "file_id": 240, "photo_id": 240, "file_name": "U240.JPG",
                        "fingerprint": fp, "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": srv.state, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0, "previous": NSNull()
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                return try srv.lock.withLock {
                    srv.version += 1; srv.seq += 1
                    if let st = body["state"] as? [String: Any] { srv.state = st }
                    return try jsonResponse(url, object: [
                        "epoch": "ep-24", "fingerprint": fp, "files": [["file_id": 240, "photo_id": 240]],
                        "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": srv.state, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                    ])
                }
            }
            if url.path == "/api/v1/edits/changes" {
                let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
                let after = Int(comps.queryItems?.first(where: { $0.name == "after" })?.value ?? "0") ?? 0
                return try srv.lock.withLock {
                    let list: [[String: Any]] = srv.seq > after ? [[
                        "epoch": "ep-24", "fingerprint": fp, "files": [["file_id": 240, "photo_id": 240]],
                        "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": srv.state, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                    ]] : []
                    return try jsonResponse(url, object: [
                        "epoch": "ep-24", "changes": list, "next_after": srv.seq, "has_more": false, "latest_seq": srv.seq
                    ])
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, model, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-24", root: root, debounceNs: 40_000_000)
        defer { cleanup() }

        ctrl.openPhoto(PinejayPhotoItem(id: 240, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 240, in: model)
        model.settings.exposure = 0.8
        try check(model.saveEdits(), "local edit 0.8")
        for _ in 0..<80 {
            if ctrl.pendingSyncCount == 0 { break }
            try await Task.sleep(nanoseconds: 20_000_000)
        }
        try check(model.canUndoAdjustment, "Before remote update, local edit should have undo entry")

        // 另一台电脑改成 -0.9（v3）
        let remoteV3 = try stateObj(-0.9)
        srv.lock.withLock { srv.version = 3; srv.seq = 3; srv.state = remoteV3 }
        await ctrl.syncCoordinator.syncNow()
        try check(abs(model.settings.exposure - (-0.9)) < 0.001, "Remote -0.9 should be applied")
        try check(!model.canUndoAdjustment, "Undo stack MUST be cleared after adopting remote version so Cmd+Z cannot wipe remote edit")
        try check(!model.canRedoAdjustment, "Redo stack MUST be cleared after adopting remote version")
    }

    // MARK: - 25. 评审 #3 / 原则三：启动预填缓存登记表 + 打开拉取不覆盖本机新改

    @MainActor
    static func testStartupRegistryPrepopulationAndNoClobber(root: URL) async throws {
        let host = "pinejay-rev25.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 120, g: 145, b: 190, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)
        var oldSrvAdj = Adjustments(); oldSrvAdj.exposure = 0.1
        let oldSrvObj = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: oldSrvAdj, filmID: "")))!

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/250" {
                return try jsonResponse(url, object: [
                    "id": 250, "available": true, "edits": [],
                    "files": [[
                        "id": 250, "rel_path": "P250.JPG", "name": "P250.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/250/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/250/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if url.path == "/api/v1/files/250/edit" {
                return try jsonResponse(url, object: [
                    "epoch": "ep-25", "file_id": 250, "photo_id": 250, "file_name": "P250.JPG",
                    "fingerprint": fp, "version": 1, "seq": 1, "cleared": false,
                    "state": oldSrvObj, "unknown_slices": [:], "summary": NSNull(),
                    "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0, "previous": NSNull()
                ])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let sub = root.appendingPathComponent("rev25-\(UUID().uuidString)", isDirectory: true)
        let cacheDir = sub.appendingPathComponent("orig", isDirectory: true)
        let cachedFile = cacheDir.appendingPathComponent("lib-25", isDirectory: true).appendingPathComponent("\(fp).jpg")
        try FileManager.default.createDirectory(at: cachedFile.deletingLastPathComponent(), withIntermediateDirectories: true)
        try bytes.write(to: cachedFile)

        let suite = "pinejay-rev25-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-25", photos: 1, starred: 0, albums: 0),
            token: "tok_25"
        )
        // 模拟应用重启：新建 controller（从未点开过 250），启动时应从原图缓存目录预填 pathRegistry
        let ctrl = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: cacheDir,
            thumbnailCacheDirectory: sub.appendingPathComponent("thumb"),
            syncStoreDirectory: sub.appendingPathComponent("sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: sub.appendingPathComponent("model"))
        ctrl.attach(to: model)

        // 重启后尚未在松鸦列表点开 250，先通过批量粘贴/外部写入改了缓存原图（+1.4）
        var localAdj = Adjustments(); localAdj.exposure = 1.4
        try model.editStore!.save(cachedFile, state: PhotoEditState(settings: localAdj, filmID: ""))
        try check(ctrl.syncStore.hasPendingUpload(libraryID: "lib-25", fingerprint: fp), "Startup-prepopulated registry MUST catch edits to cached Pinejay original before opening it")

        // 再在松鸦列表点开 250：不能被服务端旧版 +0.1 盖掉！
        ctrl.openPhoto(PinejayPhotoItem(id: 250, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 250, in: model)
        try check(abs(model.settings.exposure - 1.4) < 0.001, "Opening photo must keep newer local edit +1.4 instead of clobbering with server +0.1, got \(model.settings.exposure)")
    }

    // MARK: - 26. 评审 #4 / 原则二：启动自动补发、断开/换库关旧图、防串库、过期点重试开登录

    @MainActor
    static func testStartupSyncLibraryBindingAndExpiredRetry(root: URL) async throws {
        let hostA = "pinejay-rev26a.test"
        let hostB = "pinejay-rev26b.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 190, g: 130, b: 130, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        final class Server26: @unchecked Sendable {
            let lock = NSLock()
            var putsA = 0
            var putsB = 0
        }
        let srv = Server26()

        MockPinejayURLProtocol.registerSimple(host: hostA) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/260" {
                return try jsonResponse(url, object: [
                    "id": 260, "available": true, "edits": [],
                    "files": [[
                        "id": 260, "rel_path": "S260.JPG", "name": "S260.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/260/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/260/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if url.path == "/api/v1/files/260/edit" {
                return try jsonResponse(url, object: [
                    "epoch": "ep-26a", "file_id": 260, "photo_id": 260, "file_name": "S260.JPG",
                    "fingerprint": fp, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(),
                    "updated_at": NSNull(), "snapshots": 0, "previous": NSNull()
                ])
            }
            if url.path == "/api/v1/edits/changes" {
                return try jsonResponse(url, object: [
                    "epoch": "ep-26a", "changes": [], "next_after": 0, "has_more": false, "latest_seq": 0
                ])
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                srv.lock.withLock { srv.putsA += 1 }
                return try jsonResponse(url, object: [
                    "epoch": "ep-26a", "fingerprint": fp, "files": [["file_id": 260, "photo_id": 260]],
                    "version": 1, "seq": 1, "cleared": false, "state": body["state"] ?? [:],
                    "unknown_slices": [:], "summary": NSNull(),
                    "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                ])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        MockPinejayURLProtocol.registerSimple(host: hostB) { req in
            let url = req.url!
            if url.path == "/api/v1/session" && req.httpMethod == "GET" {
                return try jsonResponse(url, object: ["mode": "password", "authenticated": false])
            }
            if url.path == "/api/v1/session" && req.httpMethod == "POST" {
                return try jsonResponse(url, object: ["authenticated": true, "token": "tok_26b"])
            }
            if url.path == "/api/v1/library" {
                return try jsonResponse(url, object: ["version": "0.1", "platform": "linux", "library_id": "lib-26b", "photos": 0, "starred": 0, "albums": 0])
            }
            if url.path == "/api/v1/folders" {
                return try jsonResponse(url, object: ["folders": []])
            }
            if url.path == "/api/v1/edits/changes" {
                return try jsonResponse(url, object: ["epoch": "ep-26b", "changes": [], "next_after": 0, "has_more": false, "latest_seq": 0])
            }
            if req.httpMethod == "PUT" {
                srv.lock.withLock { srv.putsB += 1 }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer {
            MockPinejayURLProtocol.unregister(host: hostA)
            MockPinejayURLProtocol.unregister(host: hostB)
        }

        // 26a. 启动后保持默认 source == .local，但已有登录信息与待发队列 -> attach 后自动补发，无需点开松鸦页签
        let sub = root.appendingPathComponent("rev26-\(UUID().uuidString)", isDirectory: true)
        let syncDir = sub.appendingPathComponent("sync", isDirectory: true)
        let seedStore = PinejaySyncStore(directory: syncDir, legacyMirrorDirectory: nil)
        var adj = Adjustments(); adj.exposure = 0.77
        let stateJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj, filmID: ""))
        _ = seedStore.enqueueOutbox(libraryID: "lib-26a", fingerprint: fp, op: .put, stateJSON: stateJSON, unknownSlicesJSON: nil, summary: nil, photoID: 260)

        let suite = "pinejay-rev26-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(hostA):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-26a", photos: 1, starred: 0, albums: 0),
            token: "tok_26a"
        )
        let ctrl = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: sub.appendingPathComponent("orig"),
            thumbnailCacheDirectory: sub.appendingPathComponent("thumb"),
            syncStoreDirectory: syncDir,
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: sub.appendingPathComponent("model"))
        try check(ctrl.source == .local, "Default source must stay .local")
        ctrl.attach(to: model)
        for _ in 0..<80 {
            if ctrl.pendingSyncCount == 0 && srv.lock.withLock({ srv.putsA >= 1 }) { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(srv.lock.withLock { srv.putsA } == 1 && ctrl.pendingSyncCount == 0, "Startup with saved login MUST auto-drain outbox even while on .local tab")

        // 26b. 打开 lib-26a 照片后断开连接 -> 画布上旧图必须关闭
        ctrl.openPhoto(PinejayPhotoItem(id: 260, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 260, in: model)
        try check(model.activeRemotePhoto?.libraryID == "lib-26a", "Photo 260 should be open")
        ctrl.disconnect(clearingRemoteSelectionIn: model)
        try check(model.activeRemotePhoto == nil && model.file == nil, "Disconnect MUST close the open remote photo on canvas")

        // 重连 lib-26a 打开照片，然后直接换连 lib-26b -> 旧库照片必须关闭
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(hostA):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-26a", photos: 1, starred: 0, albums: 0),
            token: "tok_26a"
        )
        ctrl.openPhoto(PinejayPhotoItem(id: 260, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 260, in: model)
        let okB = await ctrl.connect(serverURL: "http://\(hostB):8080", password: "pw")
        try check(okB, "Connect to lib-26b should succeed")
        try check(model.activeRemotePhoto == nil && model.file == nil, "Switching to another library MUST close old library photo on canvas")
        do {
            _ = try await ctrl.client.putEdit(
                fingerprint: fp,
                expectedVersion: 0,
                expectedEpoch: nil,
                stateJSON: stateJSON,
                unknownSlicesJSON: nil,
                summary: nil,
                expectedLibraryID: "lib-26a"
            )
            try check(false, "PUT bound to lib-26a MUST be rejected while connected to lib-26b")
        } catch PinejayAPIError.libraryChanged {
            // expected
        }
        try check(srv.lock.withLock { srv.putsB } == 0, "lib-26a request MUST NEVER reach lib-26b")

        // 26c. 登录过期时在本地页签点重试 -> 自动切去松鸦登录面板
        ctrl.source = .local
        conn.markSessionExpired()
        ctrl.retrySyncNow()
        try check(ctrl.source == .pinejay, "Clicking retry while session expired MUST open Pinejay login panel")
    }

    // MARK: - 27. 评审 #5 / 原则一：previous 统一走队列防超时倒盖 + 恢复快照中途切图不串改

    @MainActor
    static func testPreviousUnifiedChannelAndSnapshotSwitchGuard(root: URL) async throws {
        let host = "pinejay-rev27.test"
        let bytes1 = try makeSyntheticJPEG(width: 120, height: 80, r: 185, g: 140, b: 100, paddingBytes: 25_000)
        let bytes2 = try makeSyntheticJPEG(width: 120, height: 80, r: 100, g: 140, b: 185, paddingBytes: 25_000)
        let fp1 = try fingerprintOf(bytes1, tempDir: root)
        let fp2 = try fingerprintOf(bytes2, tempDir: root)
        var prevAdj = Adjustments(); prevAdj.exposure = 0.65
        let prevObj = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: prevAdj, filmID: "")))!

        final class Server27: @unchecked Sendable {
            let lock = NSLock()
            var failDeleteSlowly = true
            var deleteStarted = false
            var snapshotFetchStarted = false
            var putExposures: [Double] = []
        }
        let srv = Server27()

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/271" {
                return try jsonResponse(url, object: [
                    "id": 271, "available": true, "edits": [],
                    "files": [[
                        "id": 271, "rel_path": "P271.JPG", "name": "P271.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes1.count, "fingerprint": fp1,
                        "download_url": "/api/v1/files/271/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/photos/272" {
                return try jsonResponse(url, object: [
                    "id": 272, "available": true, "edits": [],
                    "files": [[
                        "id": 272, "rel_path": "P272.JPG", "name": "P272.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes2.count, "fingerprint": fp2,
                        "download_url": "/api/v1/files/272/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/271/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes1.count)"])!, bytes1)
            }
            if url.path == "/api/v1/files/272/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes2.count)"])!, bytes2)
            }
            if url.path == "/api/v1/files/271/edit" {
                return try jsonResponse(url, object: [
                    "epoch": "ep-27", "file_id": 271, "photo_id": 271, "file_name": "P271.JPG",
                    "fingerprint": fp1, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(),
                    "updated_at": NSNull(), "snapshots": 1,
                    "previous": ["fingerprint": "oldfp271", "version": 1, "state": prevObj, "unknown_slices": [:], "summary": NSNull(), "updated_at": "2026-01-01T00:00:00Z"]
                ])
            }
            if url.path == "/api/v1/files/272/edit" {
                // 照片 272 是只读照片
                return try jsonResponse(url, object: [
                    "epoch": "ep-27", "file_id": 272, "photo_id": 272, "file_name": "P272.JPG",
                    "fingerprint": fp2, "version": 1, "seq": 1, "cleared": false,
                    "state": ["required_features": ["future_v9"], "settings": [:]],
                    "unknown_slices": [:], "summary": NSNull(),
                    "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0, "previous": NSNull()
                ])
            }
            if url.path == "/api/v1/edits/\(fp1)" && req.httpMethod == "DELETE" {
                srv.lock.withLock { srv.deleteStarted = true }
                Thread.sleep(forTimeInterval: 0.25)
                if srv.lock.withLock({ srv.failDeleteSlowly }) {
                    throw URLError(.timedOut)
                }
                return try jsonResponse(url, object: [
                    "epoch": "ep-27", "fingerprint": fp1, "files": [["file_id": 271, "photo_id": 271]],
                    "version": 1, "seq": 1, "cleared": true, "state": NSNull(), "unknown_slices": NSNull(),
                    "summary": NSNull(), "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                ])
            }
            if url.path == "/api/v1/edits/\(fp1)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                let exp = ((body["state"] as? [String: Any])?["settings"] as? [String: Any])?["exposure"] as? Double ?? 0
                srv.lock.withLock { srv.putExposures.append(exp) }
                return try jsonResponse(url, object: [
                    "epoch": "ep-27", "fingerprint": fp1, "files": [["file_id": 271, "photo_id": 271]],
                    "version": 1, "seq": 1, "cleared": false, "state": body["state"] ?? [:],
                    "unknown_slices": [:], "summary": NSNull(),
                    "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                ])
            }
            if url.path == "/api/v1/edits/\(fp1)/snapshots/77" && req.httpMethod == "GET" {
                srv.lock.withLock { srv.snapshotFetchStarted = true }
                Thread.sleep(forTimeInterval: 0.25)
                return try jsonResponse(url, object: [
                    "id": 77, "version": 0, "fingerprint": fp1,
                    "state": prevObj, "unknown_slices": [:], "summary": NSNull(),
                    "created_at": ISO8601DateFormatter().string(from: Date())
                ])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, model, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-27", root: root, debounceNs: 80_000_000)
        defer { cleanup() }

        // 27a. 点“从原图开始”后 DELETE 慢超时期间，用户立刻修图 +1.2 -> 超时回来绝不能把 +1.2 倒盖成 .delete！
        ctrl.openPhoto(PinejayPhotoItem(id: 271, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 271, in: model)
        try check(ctrl.pendingPreviousPrompt != nil, "Photo 271 must show previous prompt")

        let dismissTask = Task { @MainActor in await ctrl.dismissPendingPreviousEdit() }
        for _ in 0..<40 {
            if srv.lock.withLock({ srv.deleteStarted }) { break }
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        model.settings.exposure = 1.2
        try check(model.saveEdits(), "edit +1.2 while dismiss DELETE is in flight")
        await dismissTask.value
        let entryAfter = ctrl.syncStore.outboxEntry(libraryID: "lib-27", fingerprint: fp1)
        try check(entryAfter == nil || entryAfter?.op == .put, "Slow failed dismiss DELETE MUST NOT overwrite newer +1.2 .put in outbox, got \(String(describing: entryAfter?.op))")

        // 27b. 点恢复快照中途切到只读照片 272 -> 快照返回后绝不能清掉 272 的只读状态！
        let meta = PinejayRemoteSnapshotMeta(id: 77, version: 0, summary: nil, createdAt: nil)
        let restoreTask = Task { @MainActor in await ctrl.restoreRemoteSnapshot(meta, in: model) }
        for _ in 0..<40 {
            if srv.lock.withLock({ srv.snapshotFetchStarted }) { break }
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        ctrl.openPhoto(PinejayPhotoItem(id: 272, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 272, in: model)
        let restored = await restoreTask.value
        try check(!restored, "Snapshot restore must abort when user switched photo mid-fetch")
        try check(model.remoteReadOnlyReason != nil, "Switched-to read-only photo 272 MUST keep its read-only lock")
    }

    // MARK: - 28. 评审 #6 / 原则一：单指纹互斥 + pullChanges 合并补拉 + 通知序号防乱序

    @MainActor
    static func testSingleFingerprintLockRepullAndSeqOrder(root: URL) async throws {
        let host = "pinejay-rev28.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 110, g: 130, b: 170, paddingBytes: 25_000)
        let fp = try fingerprintOf(bytes, tempDir: root)
        var adj1 = Adjustments(); adj1.exposure = 0.5
        let obj1 = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj1, filmID: "")))!
        var adj2 = Adjustments(); adj2.exposure = -0.7
        let obj2 = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj2, filmID: "")))!

        final class Server28: @unchecked Sendable {
            let lock = NSLock()
            var sleepNextPull = false
            var slowPullStarted = false
            var seq = 1
            var state: [String: Any]
            var snapshotPosts = 0
            var putInFlight = false
            init(state: [String: Any]) { self.state = state }
        }
        let srv = Server28(state: obj1)

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/edits/changes" {
                let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
                let after = Int(comps.queryItems?.first(where: { $0.name == "after" })?.value ?? "0") ?? 0
                let shouldSleep = srv.lock.withLock { () -> Bool in
                    if srv.sleepNextPull {
                        srv.sleepNextPull = false
                        srv.slowPullStarted = true
                        return true
                    }
                    return false
                }
                if shouldSleep {
                    Thread.sleep(forTimeInterval: 0.20)
                }
                return try srv.lock.withLock {
                    let list: [[String: Any]] = srv.seq > after ? [[
                        "epoch": "ep-28", "fingerprint": fp, "files": [["file_id": 280, "photo_id": 280]],
                        "version": srv.seq, "seq": srv.seq, "cleared": false,
                        "state": srv.state, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date().addingTimeInterval(600)),
                        "snapshots": 0
                    ]] : []
                    return try jsonResponse(url, object: [
                        "epoch": "ep-28", "changes": list, "next_after": srv.seq, "has_more": false, "latest_seq": srv.seq
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                srv.lock.withLock { srv.putInFlight = true }
                Thread.sleep(forTimeInterval: 0.20)
                srv.lock.withLock { srv.putInFlight = false }
                return try jsonResponse(url, status: 409, object: [
                    "error": [
                        "code": "conflict", "message": "conflict",
                        "details": [
                            "reason": "version_mismatch", "epoch": "ep-28",
                            "current": [
                                "epoch": "ep-28", "fingerprint": fp, "files": [["file_id": 280, "photo_id": 280]],
                                "version": 2, "seq": 2, "cleared": false,
                                "state": obj2, "unknown_slices": [:], "summary": NSNull(),
                                "updated_at": ISO8601DateFormatter().string(from: Date().addingTimeInterval(600)),
                                "snapshots": 0
                            ]
                        ]
                    ]
                ])
            }
            if url.path == "/api/v1/edits/\(fp)/snapshots" && req.httpMethod == "POST" {
                srv.lock.withLock { srv.snapshotPosts += 1 }
                return try jsonResponse(url, status: 201, object: [
                    "id": 1, "version": 0, "summary": NSNull(), "created_at": ISO8601DateFormatter().string(from: Date())
                ])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, _, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-28", root: root, debounceNs: 60_000_000_000)
        defer { cleanup() }

        // 先等 attach 触发的启动同步落稳到 seq=1
        for _ in 0..<40 {
            if ctrl.syncStore.syncCursor(for: "lib-28").cursorSeq == 1 { break }
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        try check(ctrl.syncStore.syncCursor(for: "lib-28").cursorSeq == 1, "Startup sync should settle at seq=1")

        // 28a. pullChanges 进行中又来一次 pullChanges -> 完成后必须自动补拉一次拿到 seq=2
        srv.lock.withLock { srv.sleepNextPull = true }
        let p1 = Task { @MainActor in await ctrl.syncCoordinator.pullChanges(libraryID: "lib-28") }
        for _ in 0..<40 {
            if srv.lock.withLock({ srv.slowPullStarted }) { break }
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        srv.lock.withLock { srv.seq = 2; srv.state = obj2 }
        await ctrl.syncCoordinator.pullChanges(libraryID: "lib-28") // 应该登记补拉而不是直接丢弃
        await p1.value
        try check(ctrl.syncStore.syncCursor(for: "lib-28").cursorSeq == 2, "Coalesced re-pull MUST catch seq=2 committed during first pull, got \(ctrl.syncStore.syncCursor(for: "lib-28").cursorSeq)")

        // 28b. uploadOutboxEntry 在途时，pullChanges 看到同指纹远端新版必须跳过冲突，不并发 POST 两份快照
        var localAdj = Adjustments(); localAdj.exposure = 1.1
        let localJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: localAdj, filmID: ""))
        _ = ctrl.syncStore.enqueueOutbox(libraryID: "lib-28", fingerprint: fp, op: .put, stateJSON: localJSON, unknownSlicesJSON: nil, summary: nil, photoID: 280)
        srv.lock.withLock { srv.seq = 3; srv.state = obj2 }
        let upTask = Task { @MainActor in await ctrl.syncCoordinator.uploadOutboxEntry(libraryID: "lib-28", fingerprint: fp) }
        for _ in 0..<40 {
            if srv.lock.withLock({ srv.putInFlight }) { break }
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        await ctrl.syncCoordinator.pullChanges(libraryID: "lib-28")
        await upTask.value
        let snaps = srv.lock.withLock { srv.snapshotPosts }
        try check(snaps == 1, "Single-fingerprint lock must prevent duplicate conflict snapshots, got \(snaps)")

        // 28c. 通知序号防乱序：较旧的 notificationSeq 绝不能覆盖较新的 outbox 记录
        var newerAdj = Adjustments(); newerAdj.exposure = 1.6
        var olderAdj = Adjustments(); olderAdj.exposure = -0.3
        ctrl.syncCoordinator.enqueueLocalChange(
            libraryID: "lib-28",
            fingerprint: fp,
            state: PhotoEditState(settings: newerAdj, filmID: ""),
            isEdited: true,
            lookDisplayName: nil,
            photoID: 280,
            notificationSeq: 10
        )
        ctrl.syncCoordinator.enqueueLocalChange(
            libraryID: "lib-28",
            fingerprint: fp,
            state: PhotoEditState(settings: olderAdj, filmID: ""),
            isEdited: true,
            lookDisplayName: nil,
            photoID: 280,
            notificationSeq: 9
        )
        if let json = ctrl.syncStore.outboxEntry(libraryID: "lib-28", fingerprint: fp)?.stateJSON,
           case .decoded(let decoded) = PinejayEditCodec.decodeStateJSON(json) {
            try check(abs(decoded.settings.exposure - 1.6) < 0.001, "Older notificationSeq MUST NOT overwrite newer outbox entry, got \(decoded.settings.exposure)")
        } else {
            try check(false, "Outbox entry must remain at newer exposure 1.6")
        }
    }

    // MARK: - 29. 可以改 #1：PinejayClient 默认配置禁用 URLCache

    static func testDefaultURLConfigurationDisablesURLCache(root _: URL) throws {
        let cfg = PinejayClient.makeDefaultConfiguration()
        try check(cfg.urlCache == nil, "PinejayClient.makeDefaultConfiguration() must set urlCache = nil")
    }
}
