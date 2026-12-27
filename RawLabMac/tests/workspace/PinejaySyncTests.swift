import AppKit
import Foundation
import RawLabKit

/// 第二步（编辑写回、离线队列、冲突、epoch 变化、换图库、previous、未知字段与旧镜像迁移）专项测试。
enum PinejaySyncTests {
    @MainActor
    static func runAll(root: URL) async throws {
        try await testWriteBackClearUnknownSlicesReadOnlyAndSelfEcho(root: root)
        print("PASS: 11. 写回 PUT、清除 DELETE、unknown_slices 透传、只读保护与自身写回不覆盖")

        try await testOfflineQueueRestartResumeAndMidFlightReEdit(root: root)
        print("PASS: 12. 断网排队、退出重开续发与发送中再改自动续发")

        try await testBothConflictsAndRemoteSnapshotRestore(root: root)
        print("PASS: 13. 两种冲突（服务端较新/本机2分钟内优先、快照失败不丢数据）与冲突快照恢复")

        try await testEpochChangeAndMultiLibraryIsolation(root: root)
        print("PASS: 14. epoch 变化重置游标冲突处理与多图库队列隔离")

        try await testPreviousPromptBothButtons(root: root)
        print("PASS: 15. 原文件被改过 previous 提示（沿用 & 从原图开始）")

        try testLegacyMirrorMigration(root: root)
        print("PASS: 16. 第一步遗留 local-edits 镜像自动迁移到同步队列")

        try await PinejaySyncFixTests.runAll(root: root)
        try await PinejayReviewFixTests.runAll(root: root)
    }

    // MARK: - 11. PUT 写回、DELETE 清除、unknown_slices 透传、只读保护与自身回声不覆盖

    @MainActor
    static func testWriteBackClearUnknownSlicesReadOnlyAndSelfEcho(root: URL) async throws {
        let host = "pinejay-sync11.test"
        let bytes1 = try makeSyntheticJPEG(width: 120, height: 80, r: 190, g: 120, b: 80, paddingBytes: 30_000)
        let bytes2 = try makeSyntheticJPEG(width: 120, height: 80, r: 80, g: 120, b: 190, paddingBytes: 30_000)
        let fp1 = try fingerprintOf(bytes1, tempDir: root)
        let fp2 = try fingerprintOf(bytes2, tempDir: root)

        var initAdj = Adjustments()
        initAdj.exposure = 0.25
        let initStateJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: initAdj, filmID: ""))
        let initStateObj = PinejayEditCodec.parseJSONObjectDict(initStateJSON)!

        final class Server11: @unchecked Sendable {
            let lock = NSLock()
            var version = 1
            var seq = 1
            var cleared = false
            var stateObj: [String: Any]?
            var unknownObj: [String: Any] = ["future_slice": ["k": 42]]
            var summaryObj: [String: Any]?
            var putCount = 0
            var deleteCount = 0
            var lastPutUnknown: [String: Any]?
            var lastPutSummary: [String: Any]?
            init(stateObj: [String: Any]) { self.stateObj = stateObj }
        }
        let srv = Server11(stateObj: initStateObj)

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/11" {
                return try jsonResponse(url, object: [
                    "id": 11, "available": true, "edits": [],
                    "files": [[
                        "id": 11, "rel_path": "S11.JPG", "name": "S11.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes1.count, "fingerprint": fp1,
                        "download_url": "/api/v1/files/11/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/photos/12" {
                return try jsonResponse(url, object: [
                    "id": 12, "available": true, "edits": [],
                    "files": [[
                        "id": 12, "rel_path": "RO12.JPG", "name": "RO12.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes2.count, "fingerprint": fp2,
                        "download_url": "/api/v1/files/12/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/11/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes1.count)"])!, bytes1)
            }
            if url.path == "/api/v1/files/12/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes2.count)"])!, bytes2)
            }
            if url.path == "/api/v1/files/11/edit" {
                return try srv.lock.withLock {
                    try jsonResponse(url, object: [
                        "epoch": "ep-11", "file_id": 11, "photo_id": 11, "file_name": "S11.JPG",
                        "fingerprint": fp1, "version": srv.version, "seq": srv.seq, "cleared": srv.cleared,
                        "state": srv.cleared ? NSNull() : ((srv.stateObj as Any?) ?? NSNull()),
                        "unknown_slices": srv.cleared ? NSNull() : srv.unknownObj,
                        "summary": srv.summaryObj ?? NSNull(),
                        "updated_at": "2026-01-01T10:00:00+08:00", "snapshots": 0, "previous": NSNull()
                    ])
                }
            }
            if url.path == "/api/v1/files/12/edit" {
                // 含未识别的必需特性，必须只读打开且不覆盖
                return try jsonResponse(url, object: [
                    "epoch": "ep-11", "file_id": 12, "photo_id": 12, "file_name": "RO12.JPG",
                    "fingerprint": fp2, "version": 1, "seq": 9, "cleared": false,
                    "state": ["required_features": ["future_ml_relight_v9"], "settings": [:]],
                    "unknown_slices": ["relight": 1], "summary": NSNull(),
                    "updated_at": "2026-01-01T10:00:00+08:00", "snapshots": 0, "previous": NSNull()
                ])
            }
            if url.path == "/api/v1/edits/\(fp1)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                return try srv.lock.withLock {
                    srv.putCount += 1
                    srv.version += 1
                    srv.seq += 1
                    srv.cleared = false
                    srv.stateObj = body["state"] as? [String: Any]
                    srv.lastPutUnknown = body["unknown_slices"] as? [String: Any]
                    srv.lastPutSummary = body["summary"] as? [String: Any]
                    return try jsonResponse(url, object: [
                        "epoch": "ep-11", "fingerprint": fp1,
                        "files": [["file_id": 11, "photo_id": 11]],
                        "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": srv.stateObj ?? [:],
                        "unknown_slices": srv.lastPutUnknown ?? [:],
                        "summary": (srv.lastPutSummary as Any?) ?? NSNull(),
                        "updated_at": "2026-01-01T10:01:00+08:00", "snapshots": 0
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp1)" && req.httpMethod == "DELETE" {
                return try srv.lock.withLock {
                    srv.deleteCount += 1
                    srv.version += 1
                    srv.seq += 1
                    srv.cleared = true
                    srv.stateObj = nil
                    return try jsonResponse(url, object: [
                        "epoch": "ep-11", "fingerprint": fp1,
                        "files": [["file_id": 11, "photo_id": 11]],
                        "version": srv.version, "seq": srv.seq, "cleared": true,
                        "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(),
                        "updated_at": "2026-01-01T10:02:00+08:00", "snapshots": 0
                    ])
                }
            }
            if url.path == "/api/v1/edits/changes" {
                return try srv.lock.withLock {
                    let item: [String: Any] = [
                        "epoch": "ep-11", "fingerprint": fp1,
                        "files": [["file_id": 11, "photo_id": 11]],
                        "version": srv.version, "seq": srv.seq, "cleared": srv.cleared,
                        "state": srv.cleared ? NSNull() : ((srv.stateObj as Any?) ?? NSNull()),
                        "unknown_slices": srv.cleared ? NSNull() : (srv.lastPutUnknown ?? srv.unknownObj),
                        "summary": (srv.lastPutSummary as Any?) ?? NSNull(),
                        "updated_at": "2026-01-01T10:01:00+08:00", "snapshots": 0
                    ]
                    return try jsonResponse(url, object: [
                        "epoch": "ep-11", "changes": [item],
                        "next_after": srv.seq, "has_more": false, "latest_seq": srv.seq
                    ])
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (controller, model, cleanup) = try makeSyncHarness(host: host, libraryID: "lib-11", root: root, debounceNs: 80_000_000)
        defer { cleanup() }

        // 打开照片应自动拉取松鸦上的 +0.25 曝光
        controller.openPhoto(PinejayPhotoItem(id: 11, width: 120, height: 80, available: true), in: model)
        try await waitUntilOpen(photoID: 11, in: model)
        try check(abs(model.settings.exposure - 0.25) < 0.001, "Open must load latest edit from Pinejay (+0.25), got \(model.settings.exposure)")

        // 修改曝光到 +1.25 并等待防抖写回
        model.settings.exposure = 1.25
        try check(model.saveEdits(), "saveEdits must succeed")
        for _ in 0..<80 {
            if srv.lock.withLock({ srv.putCount >= 1 }) && controller.pendingSyncCount == 0 { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(srv.lock.withLock { srv.putCount } == 1, "PUT /edits/{fp} must be sent after debounce")
        let unkSlice = srv.lock.withLock { srv.lastPutUnknown?["future_slice"] as? [String: Any] }
        try check((unkSlice?["k"] as? Int) == 42, "unknown_slices must round-trip verbatim in PUT")
        try check(srv.lock.withLock { srv.lastPutSummary } != nil, "summary must be included in PUT")
        try check(controller.syncFooterState == .synced, "Footer must show synced")

        // 自身刚写回的编辑出现在 GET /edits/changes 时，绝不能覆盖正在拖动的草稿
        model.beginAdjustmentInteraction()
        model.settings.exposure = 1.75 // 模拟未落盘拖动中
        let revBeforeEcho = model.editRevision
        await controller.syncCoordinator.pullChanges(libraryID: "lib-11")
        try check(abs(model.settings.exposure - 1.75) < 0.001, "Self echo in edits/changes must NOT overwrite active drag")
        try check(model.editRevision == revBeforeEcho, "Self echo must not disrupt editRevision")
        model.cancelAdjustmentInteraction()

        // 恢复成未修改（走真实重置流程）-> 触发 DELETE
        if case .prepared(let prep) = model.prepareReset(scope: .all) {
            try check(model.commitReset(prep), "commitReset(.all) must succeed")
            try check(model.saveEdits(), "saveEdits after reset must succeed")
        } else {
            try check(false, "prepareReset(.all) must be prepared")
        }
        for _ in 0..<80 {
            if srv.lock.withLock({ srv.deleteCount >= 1 }) && controller.pendingSyncCount == 0 { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(srv.lock.withLock { srv.deleteCount } == 1, "Reset to unmodified must send DELETE /edits/{fp}")
        try check(!controller.isPhotoEdited(PinejayPhotoItem(id: 11, edited: true)), "Cleared photo must no longer show edited badge")

        // 打开含无法识别必需特性的照片 -> 只读打开、不覆盖松鸦
        controller.openPhoto(PinejayPhotoItem(id: 12, width: 120, height: 80, available: true), in: model)
        try await waitUntilOpen(photoID: 12, in: model)
        try check(model.remoteReadOnlyReason != nil, "Unsupported required feature must open read-only")
        try check(controller.noticeBanner?.kind == .readOnlyUnsupported, "Read-only banner must be shown")
    }

    // MARK: - 12. 断网排队、退出重开继续发、发送中用户又改续发

    @MainActor
    static func testOfflineQueueRestartResumeAndMidFlightReEdit(root: URL) async throws {
        let host = "pinejay-sync12.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 100, g: 180, b: 140, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        final class Server12: @unchecked Sendable {
            let lock = NSLock()
            var offline = false
            var putDelayMs = 0
            var putInFlight = false
            var version = 0
            var seq = 0
            var putExposures: [Double] = []
        }
        let srv = Server12()

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/120" {
                return try jsonResponse(url, object: [
                    "id": 120, "available": true, "edits": [],
                    "files": [[
                        "id": 120, "rel_path": "Q120.JPG", "name": "Q120.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/120/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/120/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if srv.lock.withLock({ srv.offline }) {
                throw URLError(.notConnectedToInternet)
            }
            if url.path == "/api/v1/files/120/edit" {
                return try srv.lock.withLock {
                    try jsonResponse(url, object: [
                        "epoch": "ep-12", "file_id": 120, "photo_id": 120, "file_name": "Q120.JPG",
                        "fingerprint": fp, "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(),
                        "updated_at": NSNull(), "snapshots": 0, "previous": NSNull()
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                let settings = (body["state"] as? [String: Any])?["settings"] as? [String: Any]
                let exp = settings?["exposure"] as? Double ?? 0
                let delay = srv.lock.withLock { () -> Int in
                    srv.putInFlight = true
                    return srv.putDelayMs
                }
                if delay > 0 { Thread.sleep(forTimeInterval: Double(delay) / 1000.0) }
                return try srv.lock.withLock {
                    srv.putInFlight = false
                    srv.version += 1
                    srv.seq += 1
                    srv.putExposures.append(exp)
                    return try jsonResponse(url, object: [
                        "epoch": "ep-12", "fingerprint": fp, "files": [["file_id": 120, "photo_id": 120]],
                        "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": body["state"] ?? [:], "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": "2026-01-01T12:00:00+08:00", "snapshots": 0
                    ])
                }
            }
            if url.path == "/api/v1/edits/changes" {
                return try srv.lock.withLock {
                    try jsonResponse(url, object: [
                        "epoch": "ep-12", "changes": [], "next_after": srv.seq, "has_more": false, "latest_seq": srv.seq
                    ])
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let sharedSyncDir = root.appendingPathComponent("sync12-store")
        let sharedCacheDir = root.appendingPathComponent("sync12-cache")
        let suite = "pinejay-sync12-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let secretStore = InMemoryAgentSecretStore()
        let conn1 = PinejayConnectionStore(defaults: defaults, secretStore: secretStore)
        try conn1.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-12", photos: 1, starred: 0, albums: 0),
            token: "tok_12"
        )
        var ctrl1: PinejayLibraryController? = PinejayLibraryController(
            connection: conn1,
            originalCacheDirectory: sharedCacheDir,
            thumbnailCacheDirectory: root.appendingPathComponent("sync12-thumb"),
            syncStoreDirectory: sharedSyncDir,
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: root.appendingPathComponent("sync12-model"))
        ctrl1!.attach(to: model)
        ctrl1!.openPhoto(PinejayPhotoItem(id: 120, width: 120, height: 80, available: true), in: model)
        try await waitUntilOpen(photoID: 120, in: model)

        // 12a. 断网状态下连续改 3 次 -> 队列合并只留最新一份（+0.9），原图不被清理
        srv.lock.withLock { srv.offline = true }
        model.settings.exposure = 0.3; try check(model.saveEdits(), "save 1")
        model.settings.exposure = 0.6; try check(model.saveEdits(), "save 2")
        model.settings.exposure = 0.9; try check(model.saveEdits(), "save 3")
        for _ in 0..<40 {
            if case .failed = ctrl1!.syncFooterState { break }
            try await Task.sleep(nanoseconds: 30_000_000)
        }
        try check(ctrl1!.pendingSyncCount == 1, "Multiple offline edits to same fingerprint must coalesce to 1 outbox entry")
        if case .failed(let n, _) = ctrl1!.syncFooterState {
            try check(n == 1, "Footer must report failed with 1 pending")
        } else {
            try check(false, "Expected failed footer state while offline, got \(ctrl1!.syncFooterState)")
        }

        // 12b. 模拟退出重开（释放旧 controller 并新建 controller 读取同一 sync-state.json），网络恢复后自动补发
        ctrl1!.syncCoordinator.cancelDebounceTimers()
        ctrl1 = nil
        let conn2 = PinejayConnectionStore(defaults: defaults, secretStore: secretStore)
        let ctrl2 = PinejayLibraryController(
            connection: conn2,
            originalCacheDirectory: sharedCacheDir,
            thumbnailCacheDirectory: root.appendingPathComponent("sync12-thumb"),
            syncStoreDirectory: sharedSyncDir,
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000,
            enableNetworkMonitor: false
        )
        try check(ctrl2.pendingSyncCount == 1, "Restarted controller must reload persisted outbox")
        srv.lock.withLock { srv.offline = false }
        await ctrl2.syncCoordinator.syncNow()
        try check(ctrl2.pendingSyncCount == 0, "Reconnect/restart sync must drain outbox")
        try check(srv.lock.withLock { srv.putExposures } == [0.9], "Only coalesced latest exposure 0.9 should upload, got \(srv.lock.withLock { srv.putExposures })")

        // 12c. 发送过程中用户又改：PUT(1.2) 在途时改成 1.8，发完必须自动续发 1.8
        ctrl2.attach(to: model)
        ctrl2.openPhoto(PinejayPhotoItem(id: 120, width: 120, height: 80, available: true), in: model)
        try await waitUntilOpen(photoID: 120, in: model)
        srv.lock.withLock { srv.putDelayMs = 160 }
        model.settings.exposure = 1.2
        try check(model.saveEdits(), "save mid-flight 1")
        for _ in 0..<80 {
            if srv.lock.withLock({ srv.putInFlight }) { break }
            try await Task.sleep(nanoseconds: 15_000_000)
        }
        try check(srv.lock.withLock { srv.putInFlight }, "First PUT must be in-flight")
        // 趁 PUT 在途再次修改！
        model.settings.exposure = 1.8
        try check(model.saveEdits(), "save mid-flight 2")
        for _ in 0..<120 {
            if ctrl2.pendingSyncCount == 0 && srv.lock.withLock({ srv.putExposures.count >= 3 }) { break }
            try await Task.sleep(nanoseconds: 30_000_000)
        }
        let exps = srv.lock.withLock { srv.putExposures }
        try check(exps == [0.9, 1.2, 1.8], "Mid-flight edit must follow up with 1.8, got \(exps)")
        try check(ctrl2.pendingSyncCount == 0, "Outbox must drain cleanly after follow-up PUT")
    }

    // MARK: - 13. 两种冲突（服务端较新 + 快照失败不丢数据；本机2分钟内优先 + save_snapshot）与冲突快照恢复

    @MainActor
    static func testBothConflictsAndRemoteSnapshotRestore(root: URL) async throws {
        let host = "pinejay-sync13.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 150, g: 90, b: 170, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        var remoteAdj = Adjustments(); remoteAdj.exposure = -0.95
        let remoteStateJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: remoteAdj, filmID: ""))
        let remoteStateObj = PinejayEditCodec.parseJSONObjectDict(remoteStateJSON)!

        var snapAdj = Adjustments(); snapAdj.exposure = 0.55
        let snapStateJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: snapAdj, filmID: ""))
        let snapStateObj = PinejayEditCodec.parseJSONObjectDict(snapStateJSON)!

        final class Server13: @unchecked Sendable {
            let lock = NSLock()
            var mode = "server_newer" // "server_newer" | "local_within_2m"
            var failSnapshotPost = true
            var snapshotPosts = 0
            var saveSnapshotTruePuts = 0
            var serverVersion = 2
            var serverStateObj: [String: Any]
            var snapshots: [[String: Any]] = []
            init(state: [String: Any]) { self.serverStateObj = state }
        }
        let srv = Server13(state: remoteStateObj)

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/130" {
                return try jsonResponse(url, object: [
                    "id": 130, "available": true, "edits": [],
                    "files": [[
                        "id": 130, "rel_path": "C130.JPG", "name": "C130.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/130/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/130/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if url.path == "/api/v1/files/130/edit" {
                return try jsonResponse(url, object: [
                    "epoch": "ep-13", "file_id": 130, "photo_id": 130, "file_name": "C130.JPG",
                    "fingerprint": fp, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(),
                    "updated_at": NSNull(), "snapshots": 0, "previous": NSNull()
                ])
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                let expVer = body["expected_version"] as? Int ?? -1
                let saveSnap = body["save_snapshot"] as? Bool ?? false
                return try srv.lock.withLock {
                    if expVer != srv.serverVersion {
                        let offsetSec: TimeInterval = (srv.mode == "server_newer") ? 600 : 60 // +10m vs +1m (2分钟内以本机为准)
                        let serverTime = ISO8601DateFormatter().string(from: Date().addingTimeInterval(offsetSec))
                        return try jsonResponse(url, status: 409, object: [
                            "error": [
                                "code": "conflict", "message": "版本冲突",
                                "details": [
                                    "reason": "version_mismatch", "epoch": "ep-13",
                                    "current": [
                                        "epoch": "ep-13", "fingerprint": fp, "files": [["file_id": 130, "photo_id": 130]],
                                        "version": srv.serverVersion, "seq": 10, "cleared": false,
                                        "state": srv.serverStateObj, "unknown_slices": [:], "summary": NSNull(),
                                        "updated_at": serverTime, "snapshots": srv.snapshots.count
                                    ]
                                ]
                            ]
                        ])
                    }
                    if saveSnap { srv.saveSnapshotTruePuts += 1 }
                    srv.serverVersion += 1
                    srv.serverStateObj = (body["state"] as? [String: Any]) ?? srv.serverStateObj
                    return try jsonResponse(url, object: [
                        "epoch": "ep-13", "fingerprint": fp, "files": [["file_id": 130, "photo_id": 130]],
                        "version": srv.serverVersion, "seq": 11, "cleared": false,
                        "state": srv.serverStateObj, "unknown_slices": body["unknown_slices"] ?? [:],
                        "summary": NSNull(), "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 1
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp)/snapshots" && req.httpMethod == "POST" {
                return try srv.lock.withLock {
                    if srv.failSnapshotPost {
                        return try jsonResponse(url, status: 500, object: ["error": ["code": "internal_error", "message": "snap fail"]])
                    }
                    srv.snapshotPosts += 1
                    let meta: [String: Any] = ["id": 91, "version": 0, "summary": ["look": "Classic"], "created_at": ISO8601DateFormatter().string(from: Date())]
                    srv.snapshots.append(meta)
                    return try jsonResponse(url, status: 201, object: meta)
                }
            }
            if url.path == "/api/v1/edits/\(fp)/snapshots" && req.httpMethod == "GET" {
                return try srv.lock.withLock { try jsonResponse(url, object: ["snapshots": srv.snapshots]) }
            }
            if url.path == "/api/v1/edits/\(fp)/snapshots/91" && req.httpMethod == "GET" {
                return try jsonResponse(url, object: [
                    "id": 91, "version": 0, "fingerprint": fp,
                    "state": snapStateObj, "unknown_slices": ["from_snap": true],
                    "summary": ["look": "Classic"], "created_at": ISO8601DateFormatter().string(from: Date())
                ])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (controller, model, cleanup) = try makeSyncHarness(host: host, libraryID: "lib-13", root: root, debounceNs: 50_000_000)
        defer { cleanup() }

        controller.openPhoto(PinejayPhotoItem(id: 130, width: 120, height: 80, available: true), in: model)
        try await waitUntilOpen(photoID: 130, in: model)

        // 13a. 服务端比本机新 10 分钟，但 POST /snapshots 先失败 -> 绝不能丢掉本机队列或覆盖画面
        model.settings.exposure = 1.4
        try check(model.saveEdits(), "save local before conflict")
        for _ in 0..<50 {
            if case .failed = controller.syncFooterState { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(controller.pendingSyncCount == 1, "Snapshot failure MUST preserve local outbox without losing data")
        try check(abs(model.settings.exposure - 1.4) < 0.001, "Canvas must stay at local +1.4 when snapshot save failed")

        // 13b. 允许快照保存成功 -> 先 POST /snapshots 成功，再切到松鸦版本 (-0.95) 并弹出冲突提示条
        srv.lock.withLock { srv.failSnapshotPost = false }
        await controller.syncCoordinator.flushPendingOutbox(libraryID: "lib-13")
        try check(srv.lock.withLock { srv.snapshotPosts } == 1, "Local edit must be saved as snapshot before adopting remote")
        try check(controller.pendingSyncCount == 0, "Outbox clears after adopting remote")
        try check(abs(model.settings.exposure - (-0.95)) < 0.001, "Canvas must adopt newer server exposure -0.95, got \(model.settings.exposure)")
        try check(controller.noticeBanner?.kind == .conflictAdoptedRemote, "Must show conflictAdoptedRemote banner")

        // 13c. 冲突快照列表与恢复（保留 unknown_slices）
        await controller.reloadRemoteSnapshots(for: model)
        try check(controller.remoteSnapshots.count == 1 && controller.remoteSnapshots[0].id == 91, "Should list remote conflict snapshot")
        let restoredOK = await controller.restoreRemoteSnapshot(controller.remoteSnapshots[0], in: model)
        try check(restoredOK, "Restoring remote snapshot must succeed")
        try check(abs(model.settings.exposure - 0.55) < 0.001, "Restored snapshot must apply +0.55 to canvas")

        // 13d. 本机较新 / 时钟差在 2 分钟以内（服务端时间 +60s）-> 以本机为准，带 save_snapshot: true 写回
        srv.lock.withLock {
            srv.mode = "local_within_2m"
            srv.serverVersion = 5 // 制造 409 version_mismatch
        }
        model.settings.exposure = 1.65
        try check(model.saveEdits(), "save local for 2-min bias conflict")
        for _ in 0..<80 {
            if srv.lock.withLock({ srv.saveSnapshotTruePuts >= 1 }) && controller.pendingSyncCount == 0 { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(srv.lock.withLock { srv.saveSnapshotTruePuts } == 1, "Within-2-min conflict must retry PUT with save_snapshot: true")
        try check(controller.noticeBanner?.kind == .conflictKeptLocal, "Must show conflictKeptLocal banner")
    }

    // MARK: - 14. epoch 变化重置游标处理冲突 + 多图库队列隔离

    @MainActor
    static func testEpochChangeAndMultiLibraryIsolation(root: URL) async throws {
        let hostA = "pinejay-liba.test"
        let hostB = "pinejay-libb.test"
        let bytes = try makeSyntheticJPEG(width: 100, height: 80, r: 90, g: 130, b: 170, paddingBytes: 20_000)
        let fpA = try fingerprintOf(bytes, tempDir: root)

        var adjA = Adjustments(); adjA.exposure = 0.8
        let jsonA = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adjA, filmID: ""))

        final class ServerAB: @unchecked Sendable {
            let lock = NSLock()
            var seenAfterValues: [Int] = []
            var libAPuts = 0
            var libBPuts = 0
            var epochA = "epoch-old"
        }
        let srv = ServerAB()

        MockPinejayURLProtocol.registerSimple(host: hostA) { req in
            let url = req.url!
            let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
            let q = Dictionary(uniqueKeysWithValues: (comps.queryItems ?? []).map { ($0.name, $0.value ?? "") })
            if url.path == "/api/v1/edits/changes" {
                let after = Int(q["after"] ?? "0") ?? 0
                return try srv.lock.withLock {
                    srv.seenAfterValues.append(after)
                    return try jsonResponse(url, object: [
                        "epoch": srv.epochA, "changes": [], "next_after": 10, "has_more": false, "latest_seq": 10
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fpA)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                return try srv.lock.withLock {
                    srv.libAPuts += 1
                    return try jsonResponse(url, object: [
                        "epoch": srv.epochA, "fingerprint": fpA, "files": [],
                        "version": 1, "seq": 11, "cleared": false,
                        "state": body["state"] ?? [:], "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": "2026-01-01T10:00:00+08:00", "snapshots": 0
                    ])
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        MockPinejayURLProtocol.registerSimple(host: hostB) { req in
            let url = req.url!
            if url.path == "/api/v1/edits/changes" {
                return try jsonResponse(url, object: [
                    "epoch": "epoch-B", "changes": [], "next_after": 0, "has_more": false, "latest_seq": 0
                ])
            }
            if req.httpMethod == "PUT" {
                srv.lock.withLock { srv.libBPuts += 1 }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer {
            MockPinejayURLProtocol.unregister(host: hostA)
            MockPinejayURLProtocol.unregister(host: hostB)
        }

        let (controller, _, cleanup) = try makeSyncHarness(host: hostA, libraryID: "lib-A", root: root, debounceNs: 60_000_000_000)
        defer { cleanup() }

        // 先记录旧 epoch 与游标 10，再放一条未发队列
        await controller.syncCoordinator.pullChanges(libraryID: "lib-A")
        try check(controller.syncStore.syncCursor(for: "lib-A") == ("epoch-old", 10), "Initial cursor should be 10")
        _ = controller.syncStore.enqueueOutbox(libraryID: "lib-A", fingerprint: fpA, op: .put, stateJSON: jsonA, unknownSlicesJSON: nil, summary: nil, photoID: 1)

        // 切换到另一个图库 lib-B：绝不能把 lib-A 的队列发到 lib-B！
        try controller.connection.saveConnectedSession(
            baseURL: URL(string: "http://\(hostB):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-B", photos: 0, starred: 0, albums: 0),
            token: "tok_B"
        )
        try check(controller.pendingSyncCount == 0, "lib-B must have 0 pending items (isolated from lib-A)")
        await controller.syncCoordinator.syncNow()
        try check(srv.lock.withLock { srv.libBPuts } == 0, "lib-A outbox MUST NEVER be sent to lib-B")
        try check(controller.syncStore.pendingCount(for: "lib-A") == 1, "lib-A outbox must stay intact")

        // 切回 lib-A，并模拟 lib-A 服务端从备份恢复换了 epoch
        try controller.connection.saveConnectedSession(
            baseURL: URL(string: "http://\(hostA):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-A", photos: 1, starred: 0, albums: 0),
            token: "tok_A"
        )
        srv.lock.withLock { srv.epochA = "epoch-restored-2" }
        await controller.syncCoordinator.pullChanges(libraryID: "lib-A")
        let afters = srv.lock.withLock { srv.seenAfterValues }
        try check(afters.suffix(2) == [10, 0], "Epoch change must reset cursor to after=0, saw \(afters)")
        try check(srv.lock.withLock { srv.libAPuts } == 1, "Outbox entry must resolve & upload against new epoch")
        try check(controller.syncStore.pendingCount(for: "lib-A") == 0, "lib-A outbox must drain after epoch conflict resolution")
    }

    // MARK: - 15. 原文件被改过 previous 提示（沿用 & 从原图开始）

    @MainActor
    static func testPreviousPromptBothButtons(root: URL) async throws {
        let host = "pinejay-prev15.test"
        let bytes1 = try makeSyntheticJPEG(width: 120, height: 80, r: 210, g: 150, b: 90, paddingBytes: 20_000)
        let bytes2 = try makeSyntheticJPEG(width: 120, height: 80, r: 90, g: 150, b: 210, paddingBytes: 20_000)
        let fp1 = try fingerprintOf(bytes1, tempDir: root)
        let fp2 = try fingerprintOf(bytes2, tempDir: root)

        var prevAdj = Adjustments(); prevAdj.exposure = 0.95
        let prevJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: prevAdj, filmID: ""))
        let prevObj = PinejayEditCodec.parseJSONObjectDict(prevJSON)!

        final class PrevSrv: @unchecked Sendable {
            let lock = NSLock()
            var putFP1 = false
            var putFP1Unknown: [String: Any]?
            var deleteFP2 = false
        }
        let srv = PrevSrv()

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            let pairs: [(Int, String, String, Data)] = [(151, "P151.JPG", fp1, bytes1), (152, "P152.JPG", fp2, bytes2)]
            for (id, name, fp, data) in pairs {
                if url.path == "/api/v1/photos/\(id)" {
                    return try jsonResponse(url, object: [
                        "id": id, "available": true, "edits": [],
                        "files": [["id": id, "rel_path": name, "name": name, "kind": "jpeg", "role": "primary", "size": data.count, "fingerprint": fp, "download_url": "/api/v1/files/\(id)/original"]]
                    ])
                }
                if url.path == "/api/v1/files/\(id)/original" {
                    return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(data.count)"])!, data)
                }
                if url.path == "/api/v1/files/\(id)/edit" {
                    return try jsonResponse(url, object: [
                        "epoch": "ep-15", "file_id": id, "photo_id": id, "file_name": name,
                        "fingerprint": fp, "version": 0, "seq": 0, "cleared": false,
                        "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(),
                        "updated_at": NSNull(), "snapshots": 0,
                        "previous": [
                            "fingerprint": "00000000000000000000000000000001", "version": 3,
                            "state": prevObj, "unknown_slices": ["prev_keep": 7],
                            "summary": ["look": "Warm"], "updated_at": "2026-01-01T08:00:00+08:00"
                        ]
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp1)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                srv.lock.withLock {
                    srv.putFP1 = (body["expected_version"] as? Int) == 0
                    srv.putFP1Unknown = body["unknown_slices"] as? [String: Any]
                }
                return try jsonResponse(url, object: [
                    "epoch": "ep-15", "fingerprint": fp1, "files": [["file_id": 151, "photo_id": 151]],
                    "version": 1, "seq": 1, "cleared": false,
                    "state": body["state"] ?? [:], "unknown_slices": body["unknown_slices"] ?? [:],
                    "summary": NSNull(), "updated_at": "2026-01-01T09:00:00+08:00", "snapshots": 0
                ])
            }
            if url.path == "/api/v1/edits/\(fp2)" && req.httpMethod == "DELETE" {
                let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
                let expVer = comps.queryItems?.first(where: { $0.name == "expected_version" })?.value
                srv.lock.withLock { srv.deleteFP2 = (expVer == "0") }
                return try jsonResponse(url, object: [
                    "epoch": "ep-15", "fingerprint": fp2, "files": [["file_id": 152, "photo_id": 152]],
                    "version": 1, "seq": 2, "cleared": true,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(),
                    "updated_at": "2026-01-01T09:01:00+08:00", "snapshots": 0
                ])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (controller, model, cleanup) = try makeSyncHarness(host: host, libraryID: "lib-15", root: root, debounceNs: 60_000_000_000)
        defer { cleanup() }

        // 15a. 点「沿用」
        controller.openPhoto(PinejayPhotoItem(id: 151, width: 120, height: 80, available: true), in: model)
        try await waitUntilOpen(photoID: 151, in: model)
        try check(controller.pendingPreviousPrompt?.fingerprint == fp1, "previous prompt must appear for photo 151")
        await controller.acceptPendingPreviousEdit(in: model)
        try check(controller.pendingPreviousPrompt == nil, "Prompt clears after accepting")
        try check(abs(model.settings.exposure - 0.95) < 0.001, "Accepting previous must apply +0.95 on canvas")
        try check(srv.lock.withLock { srv.putFP1 }, "Accepting previous must send PUT expected_version=0")
        try check((srv.lock.withLock { srv.putFP1Unknown?["prev_keep"] as? Int }) == 7, "Accepting previous must preserve unknown_slices")

        // 15b. 点「从原图开始」
        controller.openPhoto(PinejayPhotoItem(id: 152, width: 120, height: 80, available: true), in: model)
        try await waitUntilOpen(photoID: 152, in: model)
        try check(controller.pendingPreviousPrompt?.fingerprint == fp2, "previous prompt must appear for photo 152")
        await controller.dismissPendingPreviousEdit()
        try check(controller.pendingPreviousPrompt == nil, "Prompt clears after dismissing")
        try check(srv.lock.withLock { srv.deleteFP2 }, "Dismissing previous must send DELETE expected_version=0")
        try check(abs(model.settings.exposure) < 0.001, "Dismissing previous must keep photo unmodified")
    }

    // MARK: - 16. 第一步遗留 local-edits 镜像迁移到 PinejaySyncStore 队列

    static func testLegacyMirrorMigration(root: URL) throws {
        let legacyDir = root.appendingPathComponent("legacy-local-edits", isDirectory: true)
        let libDir = legacyDir.appendingPathComponent("lib-mig", isDirectory: true)
        try FileManager.default.createDirectory(at: libDir, withIntermediateDirectories: true)
        let fp = "0123456789abcdef0123456789abcdef"
        var adj = Adjustments(); adj.exposure = 0.66
        let state = PhotoEditState(settings: adj, filmID: "")
        let data = try JSONEncoder().encode(state)
        let legacyFile = libDir.appendingPathComponent("\(fp).json")
        try data.write(to: legacyFile)

        let store = PinejaySyncStore(
            directory: root.appendingPathComponent("migrated-sync", isDirectory: true),
            legacyMirrorDirectory: legacyDir
        )
        let entry = store.outboxEntry(libraryID: "lib-mig", fingerprint: fp)
        try check(entry != nil && entry?.op == .put, "Legacy mirror file must migrate into outbox")
        if let json = entry?.stateJSON, case .decoded(let decoded) = PinejayEditCodec.decodeStateJSON(json) {
            try check(abs(decoded.settings.exposure - 0.66) < 0.001, "Migrated exposure must be 0.66")
        } else {
            try check(false, "Migrated stateJSON must decode cleanly")
        }
        try check(!FileManager.default.fileExists(atPath: legacyFile.path), "Legacy mirror file must be cleaned up after migration")
    }

    // MARK: - Helpers

    @MainActor
    static func makeSyncHarness(
        host: String,
        libraryID: String,
        root: URL,
        debounceNs: UInt64
    ) throws -> (PinejayLibraryController, EditorModel, () -> Void) {
        let suite = "pinejay-sync-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: libraryID, photos: 2, starred: 0, albums: 0),
            token: "tok_\(libraryID)"
        )
        let sub = root.appendingPathComponent("harness-\(UUID().uuidString)", isDirectory: true)
        let controller = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: sub.appendingPathComponent("orig"),
            thumbnailCacheDirectory: sub.appendingPathComponent("thumb"),
            syncStoreDirectory: sub.appendingPathComponent("sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: debounceNs,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: sub.appendingPathComponent("model"))
        controller.attach(to: model)
        return (controller, model, { defaults.removePersistentDomain(forName: suite) })
    }

    @MainActor
    static func waitUntilOpen(photoID: Int, in model: EditorModel) async throws {
        for _ in 0..<100 {
            if model.activeRemotePhoto?.photoID == photoID && model.file != nil && !model.busy { return }
            try await Task.sleep(nanoseconds: 30_000_000)
        }
        throw NSError(domain: "PinejaySyncTests", code: 2, userInfo: [NSLocalizedDescriptionKey: "Timed out waiting for photo \(photoID) to open"])
    }
}
