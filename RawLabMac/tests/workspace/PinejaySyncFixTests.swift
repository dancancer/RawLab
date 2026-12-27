import AppKit
import Foundation
import RawLabKit

/// fix-rawlab2.md 五项实测问题与两项持久化加固的专项回归测试（Groups 17–22）。
enum PinejaySyncFixTests {
    @MainActor
    static func runAll(root: URL) async throws {
        let continueOnFail = ProcessInfo.processInfo.environment["PINEJAY_CONTINUE_ON_FAIL"] == "1"
        let tests: [(String, @MainActor (URL) async throws -> Void)] = [
            ("17. 拖动滑块期间拉到远端新版：松手写回必须走 409 冲突并保留远端旧版本", testDraftDoesNotSilentlyOverwriteRemoteEdit),
            ("18. 写回成功但回包丢失：409 重发与增量拉取均按解析内容判等，不造假冲突/重复快照", testDroppedResponseDoesNotCreateFalseConflict),
            ("19. 仅登记路径写回：本地照片既不写回也不记诊断，缓存目录未登记路径只记诊断不写回", testUnrecognizedAndLocalEditsNeverWriteBackToPinejay),
            ("20. 备份恢复 epoch 变化后先写回再拉增量：不能跳过新 epoch 小序号改动", testEpochChangeDuringWriteStillPullsFromZero),
            ("21. 2000 条已修照片性能：首同步 <2s、UI卡顿 <50ms、改动落盘 <2ms、100 格角标 <2ms", testTwoThousandEditsPerformance),
            ("22. 队列落盘失败在底栏显错并记诊断，损坏同步文件改名保留再从头开始", testPersistFailureAndCorruptFileQuarantine)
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
            try check(false, "\(failures) fix test(s) failed")
        }
    }

    // MARK: - 17. Bug 1: 拖滑块期间收到远端更新，松手写回不能无声覆盖对方修改

    @MainActor
    static func testDraftDoesNotSilentlyOverwriteRemoteEdit(root: URL) async throws {
        let host = "pinejay-fix17.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 175, g: 130, b: 95, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        func makeStateObj(exposure: Double) throws -> [String: Any] {
            var adj = Adjustments(); adj.exposure = exposure
            let json = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj, filmID: ""))
            return PinejayEditCodec.parseJSONObjectDict(json)!
        }

        final class Server17: @unchecked Sendable {
            let lock = NSLock()
            var version = 1
            var seq = 1
            var stateObj: [String: Any]
            var snapshots: [[String: Any]] = []
            var putExpectedVersions: [Int] = []
            init(stateObj: [String: Any]) { self.stateObj = stateObj }
        }
        let srv = Server17(stateObj: try makeStateObj(exposure: 0.7))

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/170" {
                return try jsonResponse(url, object: [
                    "id": 170, "available": true, "edits": [],
                    "files": [[
                        "id": 170, "rel_path": "F170.JPG", "name": "F170.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/170/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/170/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if url.path == "/api/v1/files/170/edit" {
                return try srv.lock.withLock {
                    try jsonResponse(url, object: [
                        "epoch": "ep-17", "file_id": 170, "photo_id": 170, "file_name": "F170.JPG",
                        "fingerprint": fp, "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": srv.stateObj, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": srv.snapshots.count,
                        "previous": NSNull()
                    ])
                }
            }
            if url.path == "/api/v1/edits/changes" {
                let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
                let after = Int(comps.queryItems?.first(where: { $0.name == "after" })?.value ?? "0") ?? 0
                return try srv.lock.withLock {
                    let changes: [[String: Any]] = srv.seq > after ? [[
                        "epoch": "ep-17", "fingerprint": fp,
                        "files": [["file_id": 170, "photo_id": 170]],
                        "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": srv.stateObj, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()),
                        "snapshots": srv.snapshots.count
                    ]] : []
                    return try jsonResponse(url, object: [
                        "epoch": "ep-17", "changes": changes,
                        "next_after": srv.seq, "has_more": false, "latest_seq": srv.seq
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                let expVer = body["expected_version"] as? Int ?? -1
                let saveSnap = body["save_snapshot"] as? Bool ?? false
                return try srv.lock.withLock {
                    srv.putExpectedVersions.append(expVer)
                    if expVer != srv.version {
                        return try jsonResponse(url, status: 409, object: [
                            "error": [
                                "code": "conflict", "message": "版本冲突",
                                "details": [
                                    "reason": "version_mismatch", "epoch": "ep-17",
                                    "current": [
                                        "epoch": "ep-17", "fingerprint": fp,
                                        "files": [["file_id": 170, "photo_id": 170]],
                                        "version": srv.version, "seq": srv.seq, "cleared": false,
                                        "state": srv.stateObj, "unknown_slices": [:], "summary": NSNull(),
                                        "updated_at": ISO8601DateFormatter().string(from: Date()),
                                        "snapshots": srv.snapshots.count
                                    ]
                                ]
                            ]
                        ])
                    }
                    if saveSnap {
                        srv.snapshots.append(srv.stateObj)
                    }
                    srv.version += 1
                    srv.seq += 1
                    if let st = body["state"] as? [String: Any] { srv.stateObj = st }
                    return try jsonResponse(url, object: [
                        "epoch": "ep-17", "fingerprint": fp,
                        "files": [["file_id": 170, "photo_id": 170]],
                        "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": srv.stateObj, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()),
                        "snapshots": srv.snapshots.count
                    ])
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, model, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-17", root: root, debounceNs: 50_000_000)
        defer { cleanup() }

        // 甲打开照片（版本 1，曝光 0.7）
        ctrl.openPhoto(PinejayPhotoItem(id: 170, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 170, in: model)
        try check(abs(model.settings.exposure - 0.7) < 0.001, "Open should load v1 (+0.7)")

        // 乙把服务端改成版本 2（曝光 -1.0）
        let bState = try makeStateObj(exposure: -1.0)
        srv.lock.withLock {
            srv.version = 2
            srv.seq = 2
            srv.stateObj = bState
        }

        // 甲开始拖滑块（hasUnsavedManualDraft == true），期间同步拉到了乙的版本 2
        model.beginAdjustmentInteraction()
        model.setInteracting(true)
        model.settings.exposure = 1.1
        try check(model.hasUnsavedManualDraft, "Active slider edit must report hasUnsavedManualDraft")
        await ctrl.syncCoordinator.syncNow()
        try check(abs(model.settings.exposure - 1.1) < 0.001, "Pull during draft must NOT clobber active slider")

        // 甲松手落盘 -> 写回起点必须是自己依据的版本 1，触发 409 并把乙的 -1.0 存进旧版本
        model.setInteracting(false)
        model.finishAdjustmentInteraction()
        try check(model.saveEdits(), "saveEdits must succeed")
        for _ in 0..<80 {
            if ctrl.pendingSyncCount == 0 && srv.lock.withLock({ srv.version >= 3 }) { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        let finalVer = srv.lock.withLock { srv.version }
        let snapCount = srv.lock.withLock { srv.snapshots.count }
        let firstExpected = srv.lock.withLock { srv.putExpectedVersions.first }
        try check(firstExpected == 1, "First PUT must use applied base version 1 (not heard-about v2), got \(String(describing: firstExpected))")
        try check(finalVer == 3, "Server should reach version 3, got \(finalVer)")
        try check(snapCount == 1, "Remote edit (-1.0) MUST be preserved in snapshots, got \(snapCount)")
        if let snapObj = srv.lock.withLock({ srv.snapshots.first }),
           let snapJSON = PinejayEditCodec.parseJSONObjectString(snapObj),
           case .decoded(let snapState) = PinejayEditCodec.decodeStateJSON(snapJSON) {
            try check(abs(snapState.settings.exposure - (-1.0)) < 0.001, "Snapshot must contain B's -1.0, got \(snapState.settings.exposure)")
        } else {
            try check(false, "Snapshot must decode cleanly")
        }

        // 无草稿时拉到远端版本 4（+0.25）应照旧直接换上，并推进依据版本到 4
        let v4State = try makeStateObj(exposure: 0.25)
        srv.lock.withLock { srv.version = 4; srv.seq = 4; srv.stateObj = v4State }
        try check(!model.hasUnsavedManualDraft, "Model must have no draft after save")
        await ctrl.syncCoordinator.syncNow()
        try check(abs(model.settings.exposure - 0.25) < 0.001, "Without draft, remote v4 (+0.25) must apply directly, got \(model.settings.exposure)")
    }

    // MARK: - 18. Bug 2: 回包丢失重发 409 或增量拉到自己已提交内容，按解析内容判等不造假冲突

    @MainActor
    static func testDroppedResponseDoesNotCreateFalseConflict(root: URL) async throws {
        let host = "pinejay-fix18.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 110, g: 155, b: 190, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)

        final class Server18: @unchecked Sendable {
            let lock = NSLock()
            var version = 0
            var seq = 0
            var stateObj: [String: Any]?
            var unknownObj: [String: Any] = ["extra_slice": ["v": 7]]
            var dropNextPutResponse = false
            var saveSnapshotPuts = 0
            var snapshotPosts = 0
        }
        let srv = Server18()

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/180" {
                return try jsonResponse(url, object: [
                    "id": 180, "available": true, "edits": [],
                    "files": [[
                        "id": 180, "rel_path": "F180.JPG", "name": "F180.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/180/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/180/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if url.path == "/api/v1/files/180/edit" {
                return try srv.lock.withLock {
                    try jsonResponse(url, object: [
                        "epoch": "ep-18", "file_id": 180, "photo_id": 180, "file_name": "F180.JPG",
                        "fingerprint": fp, "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": (srv.stateObj as Any?) ?? NSNull(),
                        "unknown_slices": srv.unknownObj, "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()),
                        "snapshots": 0, "previous": NSNull()
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                let expVer = body["expected_version"] as? Int ?? -1
                let saveSnap = body["save_snapshot"] as? Bool ?? false
                return try srv.lock.withLock {
                    if saveSnap { srv.saveSnapshotPuts += 1 }
                    if expVer != srv.version {
                        // 返回非排序/带空格 JSON（由 jsonResponse 序列化）检验解析后结构比对
                        return try jsonResponse(url, status: 409, object: [
                            "error": [
                                "code": "conflict", "message": "版本冲突",
                                "details": [
                                    "reason": "version_mismatch", "epoch": "ep-18",
                                    "current": [
                                        "epoch": "ep-18", "fingerprint": fp,
                                        "files": [["file_id": 180, "photo_id": 180]],
                                        "version": srv.version, "seq": srv.seq, "cleared": false,
                                        "state": (srv.stateObj as Any?) ?? NSNull(),
                                        "unknown_slices": srv.unknownObj, "summary": NSNull(),
                                        "updated_at": ISO8601DateFormatter().string(from: Date()),
                                        "snapshots": 0
                                    ]
                                ]
                            ]
                        ])
                    }
                    srv.version += 1
                    srv.seq += 1
                    srv.stateObj = body["state"] as? [String: Any]
                    if let unk = body["unknown_slices"] as? [String: Any] { srv.unknownObj = unk }
                    if srv.dropNextPutResponse {
                        srv.dropNextPutResponse = false
                        throw URLError(.networkConnectionLost)
                    }
                    return try jsonResponse(url, object: [
                        "epoch": "ep-18", "fingerprint": fp,
                        "files": [["file_id": 180, "photo_id": 180]],
                        "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": (srv.stateObj as Any?) ?? NSNull(),
                        "unknown_slices": srv.unknownObj, "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()),
                        "snapshots": 0
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fp)/snapshots" && req.httpMethod == "POST" {
                srv.lock.withLock { srv.snapshotPosts += 1 }
                return try jsonResponse(url, status: 201, object: ["id": 1, "version": 0, "summary": NSNull(), "created_at": ISO8601DateFormatter().string(from: Date())])
            }
            if url.path == "/api/v1/edits/changes" {
                let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
                let after = Int(comps.queryItems?.first(where: { $0.name == "after" })?.value ?? "0") ?? 0
                return try srv.lock.withLock {
                    let items: [[String: Any]] = srv.seq > after ? [[
                        "epoch": "ep-18", "fingerprint": fp,
                        "files": [["file_id": 180, "photo_id": 180]],
                        "version": srv.version, "seq": srv.seq, "cleared": false,
                        "state": (srv.stateObj as Any?) ?? NSNull(),
                        "unknown_slices": srv.unknownObj, "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()),
                        "snapshots": 0
                    ]] : []
                    return try jsonResponse(url, object: [
                        "epoch": "ep-18", "changes": items,
                        "next_after": srv.seq, "has_more": false, "latest_seq": srv.seq
                    ])
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, model, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-18", root: root, debounceNs: 40_000_000)
        defer { cleanup() }

        ctrl.openPhoto(PinejayPhotoItem(id: 180, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 180, in: model)

        // 18a. 写回 0.3，服务端提交成 v1 但回包丢失；直接重发得 409 -> 内容一致，应直接算成功
        srv.lock.withLock { srv.dropNextPutResponse = true }
        model.settings.exposure = 0.3
        try check(model.saveEdits(), "save 0.3")
        for _ in 0..<80 {
            if case .failed = ctrl.syncFooterState { break }
            try await Task.sleep(nanoseconds: 20_000_000)
        }
        try check(ctrl.pendingSyncCount == 1, "Outbox must retain 0.3 after dropped response")
        ctrl.noticeBanner = nil
        await ctrl.syncCoordinator.uploadOutboxEntry(libraryID: "lib-18", fingerprint: fp)
        try check(ctrl.pendingSyncCount == 0, "409 with identical content must complete outbox cleanly")
        try check(srv.lock.withLock { srv.saveSnapshotPuts == 0 && srv.snapshotPosts == 0 }, "Dropped response 409 must NOT save duplicate snapshot")
        try check(ctrl.noticeBanner == nil, "Dropped response 409 must NOT show conflict banner, got \(ctrl.noticeBanner?.message ?? "")")

        // 18b. 写回 0.5，服务端提交成 v2 但回包丢失；随后 pullChanges 拉到 v2 -> 内容一致，直接算成功
        srv.lock.withLock { srv.dropNextPutResponse = true }
        model.settings.exposure = 0.5
        try check(model.saveEdits(), "save 0.5")
        for _ in 0..<80 {
            if case .failed = ctrl.syncFooterState { break }
            try await Task.sleep(nanoseconds: 20_000_000)
        }
        try check(ctrl.pendingSyncCount == 1, "Outbox must retain 0.5 after dropped response")
        ctrl.noticeBanner = nil
        await ctrl.syncCoordinator.syncNow()
        try check(ctrl.pendingSyncCount == 0, "Pulling own committed edit must complete outbox cleanly")
        try check(srv.lock.withLock { srv.saveSnapshotPuts == 0 && srv.snapshotPosts == 0 }, "Pulling own committed edit must NOT save duplicate snapshot")
        try check(ctrl.noticeBanner == nil, "Pulling own committed edit must NOT show conflict banner")
    }

    // MARK: - 19. Bug 3: 普通本地照片不写回不记诊断；缓存目录未登记路径只记诊断绝不写回

    @MainActor
    static func testUnrecognizedAndLocalEditsNeverWriteBackToPinejay(root: URL) async throws {
        let host = "pinejay-fix19.test"
        let bytes = try makeSyntheticJPEG(width: 120, height: 80, r: 140, g: 160, b: 120, paddingBytes: 30_000)
        let fp = try fingerprintOf(bytes, tempDir: root)
        var initAdj = Adjustments(); initAdj.exposure = 0.4
        let initJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: initAdj, filmID: ""))
        let initObj = PinejayEditCodec.parseJSONObjectDict(initJSON)!

        final class Server19: @unchecked Sendable {
            let lock = NSLock()
            var putCount = 0
        }
        let srv = Server19()

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/190" {
                return try jsonResponse(url, object: [
                    "id": 190, "available": true, "edits": [],
                    "files": [[
                        "id": 190, "rel_path": "F190.JPG", "name": "F190.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytes.count, "fingerprint": fp,
                        "download_url": "/api/v1/files/190/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/190/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytes.count)"])!, bytes)
            }
            if url.path == "/api/v1/files/190/edit" {
                return try jsonResponse(url, object: [
                    "epoch": "ep-19", "file_id": 190, "photo_id": 190, "file_name": "F190.JPG",
                    "fingerprint": fp, "version": 1, "seq": 1, "cleared": false,
                    "state": initObj, "unknown_slices": [:], "summary": NSNull(),
                    "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0, "previous": NSNull()
                ])
            }
            if url.path == "/api/v1/edits/\(fp)" && req.httpMethod == "PUT" {
                srv.lock.withLock { srv.putCount += 1 }
                return try jsonResponse(url, object: [
                    "epoch": "ep-19", "fingerprint": fp, "files": [["file_id": 190, "photo_id": 190]],
                    "version": 2, "seq": 2, "cleared": false,
                    "state": initObj, "unknown_slices": [:], "summary": NSNull(),
                    "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                ])
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, model, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-19", root: root, debounceNs: 40_000_000)
        defer { cleanup() }

        ctrl.openPhoto(PinejayPhotoItem(id: 190, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 190, in: model)

        // 19a. 给同一编辑库里的普通本地照片保存曝光 3.0 -> 既不能写回到松鸦，也不能记未识别诊断
        let localPhoto = root.appendingPathComponent("local-photo-19.jpg")
        try bytes.write(to: localPhoto)
        var localAdj = Adjustments(); localAdj.exposure = 3.0
        let diagBeforeLocal = ctrl.unrecognizedEditNotificationCount
        try model.editStore!.save(localPhoto, state: PhotoEditState(settings: localAdj, filmID: ""))
        try await Task.sleep(nanoseconds: 150_000_000)
        try check(ctrl.pendingSyncCount == 0, "Local photo edit must NOT enqueue Pinejay outbox")
        try check(srv.lock.withLock { srv.putCount } == 0, "Local photo edit must NEVER PUT to Pinejay")
        try check(ctrl.unrecognizedEditNotificationCount == diagBeforeLocal, "Normal local photo edit must NOT record unrecognized diagnostic")

        // 19b. 松鸦原图缓存目录下出现未登记文件路径的编辑 -> 记诊断，但绝不写回当前松鸦照片
        let rogueInsideCache = ctrl.originalCache.rootDirectory
            .appendingPathComponent("lib-19", isDirectory: true)
            .appendingPathComponent("unregistered-rogue.jpg")
        try FileManager.default.createDirectory(at: rogueInsideCache.deletingLastPathComponent(), withIntermediateDirectories: true)
        try bytes.write(to: rogueInsideCache)
        var rogueAdj = Adjustments(); rogueAdj.exposure = 2.5
        let diagBeforeRogue = ctrl.unrecognizedEditNotificationCount
        try model.editStore!.save(rogueInsideCache, state: PhotoEditState(settings: rogueAdj, filmID: ""))
        try await Task.sleep(nanoseconds: 150_000_000)
        try check(ctrl.pendingSyncCount == 0, "Unregistered path inside cache dir must NOT enqueue write-back to active photo")
        try check(srv.lock.withLock { srv.putCount } == 0, "Unregistered path inside cache dir must NEVER PUT to active Pinejay photo")
        try check(ctrl.unrecognizedEditNotificationCount == diagBeforeRogue + 1, "Unregistered path inside cache dir MUST record diagnostic")
    }

    // MARK: - 20. Bug 4: 备份恢复后先写回再拉增量，epoch 与 cursorSeq 不能脱节导致漏掉小序号改动

    @MainActor
    static func testEpochChangeDuringWriteStillPullsFromZero(root: URL) async throws {
        let host = "pinejay-fix20.test"
        let bytesA = try makeSyntheticJPEG(width: 120, height: 80, r: 160, g: 110, b: 140, paddingBytes: 30_000)
        let bytesB = try makeSyntheticJPEG(width: 120, height: 80, r: 110, g: 160, b: 140, paddingBytes: 30_000)
        let fpA = try fingerprintOf(bytesA, tempDir: root)
        let fpB = try fingerprintOf(bytesB, tempDir: root)

        func makeStateObj(exposure: Double) throws -> [String: Any] {
            var adj = Adjustments(); adj.exposure = exposure
            let json = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj, filmID: ""))
            return PinejayEditCodec.parseJSONObjectDict(json)!
        }

        final class Server20: @unchecked Sendable {
            let lock = NSLock()
            var epoch = "ep-20-old"
            var seq = 50
            var verA = 1
            var stateA: [String: Any]
            var verB = 4
            var seqB = 50
            var stateB: [String: Any]
            var seqA = 10
            init(stateA: [String: Any], stateB: [String: Any]) {
                self.stateA = stateA; self.stateB = stateB
            }
        }
        let srv = Server20(stateA: try makeStateObj(exposure: 0.4), stateB: try makeStateObj(exposure: 0.35))

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/200" {
                return try jsonResponse(url, object: [
                    "id": 200, "available": true, "edits": [],
                    "files": [[
                        "id": 200, "rel_path": "A200.JPG", "name": "A200.JPG", "kind": "jpeg",
                        "role": "primary", "size": bytesA.count, "fingerprint": fpA,
                        "download_url": "/api/v1/files/200/original"
                    ]]
                ])
            }
            if url.path == "/api/v1/files/200/original" {
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(bytesA.count)"])!, bytesA)
            }
            if url.path == "/api/v1/files/200/edit" {
                return try srv.lock.withLock {
                    try jsonResponse(url, object: [
                        "epoch": srv.epoch, "file_id": 200, "photo_id": 200, "file_name": "A200.JPG",
                        "fingerprint": fpA, "version": srv.verA, "seq": srv.seqA, "cleared": false,
                        "state": srv.stateA, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0, "previous": NSNull()
                    ])
                }
            }
            if url.path == "/api/v1/edits/\(fpA)" && req.httpMethod == "PUT" {
                let body = (try? JSONSerialization.jsonObject(with: requestBodyData(req)) as? [String: Any]) ?? [:]
                let expEpoch = body["expected_epoch"] as? String
                let expVer = body["expected_version"] as? Int ?? -1
                return try srv.lock.withLock {
                    if let expEpoch, expEpoch != srv.epoch {
                        return try jsonResponse(url, status: 409, object: [
                            "error": [
                                "code": "conflict", "message": "epoch changed",
                                "details": [
                                    "reason": "epoch_changed", "epoch": srv.epoch,
                                    "current": [
                                        "epoch": srv.epoch, "fingerprint": fpA, "files": [["file_id": 200, "photo_id": 200]],
                                        "version": srv.verA, "seq": srv.seqA, "cleared": false,
                                        "state": srv.stateA, "unknown_slices": [:], "summary": NSNull(),
                                        "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                                    ]
                                ]
                            ]
                        ])
                    }
                    if expVer != srv.verA {
                        return try jsonResponse(url, status: 409, object: [
                            "error": ["code": "conflict", "message": "ver", "details": ["reason": "version_mismatch", "epoch": srv.epoch, "current": [
                                "epoch": srv.epoch, "fingerprint": fpA, "files": [["file_id": 200, "photo_id": 200]],
                                "version": srv.verA, "seq": srv.seqA, "cleared": false,
                                "state": srv.stateA, "unknown_slices": [:], "summary": NSNull(),
                                "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                            ]]]
                        ])
                    }
                    srv.verA += 1
                    srv.seq += 1
                    srv.seqA = srv.seq
                    if let st = body["state"] as? [String: Any] { srv.stateA = st }
                    return try jsonResponse(url, object: [
                        "epoch": srv.epoch, "fingerprint": fpA, "files": [["file_id": 200, "photo_id": 200]],
                        "version": srv.verA, "seq": srv.seqA, "cleared": false,
                        "state": srv.stateA, "unknown_slices": [:], "summary": NSNull(),
                        "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                    ])
                }
            }
            if url.path == "/api/v1/edits/changes" {
                let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
                let after = Int(comps.queryItems?.first(where: { $0.name == "after" })?.value ?? "0") ?? 0
                return try srv.lock.withLock {
                    var list: [[String: Any]] = []
                    if srv.seqA > after {
                        list.append([
                            "epoch": srv.epoch, "fingerprint": fpA, "files": [["file_id": 200, "photo_id": 200]],
                            "version": srv.verA, "seq": srv.seqA, "cleared": false,
                            "state": srv.stateA, "unknown_slices": [:], "summary": NSNull(),
                            "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                        ])
                    }
                    if srv.seqB > after {
                        list.append([
                            "epoch": srv.epoch, "fingerprint": fpB, "files": [["file_id": 201, "photo_id": 201]],
                            "version": srv.verB, "seq": srv.seqB, "cleared": false,
                            "state": srv.stateB, "unknown_slices": [:], "summary": NSNull(),
                            "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                        ])
                    }
                    let nextAfter = list.isEmpty ? after : srv.seq
                    return try jsonResponse(url, object: [
                        "epoch": srv.epoch, "changes": list,
                        "next_after": nextAfter, "has_more": false, "latest_seq": srv.seq
                    ])
                }
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, model, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-20", root: root, debounceNs: 40_000_000)
        defer { cleanup() }

        ctrl.openPhoto(PinejayPhotoItem(id: 200, width: 120, height: 80, available: true), in: model)
        try await PinejaySyncTests.waitUntilOpen(photoID: 200, in: model)
        await ctrl.syncCoordinator.syncNow()
        let curBefore = ctrl.syncStore.syncCursor(for: "lib-20")
        try check(curBefore.epoch == "ep-20-old" && curBefore.cursorSeq == 50, "Cursor should be ep-20-old@50, got \(curBefore)")

        // 松鸦从备份恢复：epoch 变成 ep-20-new，seq 回到很小的值 1
        let restoredB = try makeStateObj(exposure: 0.9)
        srv.lock.withLock {
            srv.epoch = "ep-20-new"
            srv.seq = 1
            srv.verA = 1
            srv.seqA = 1
            srv.verB = 1
            srv.seqB = 0
        }

        // 本机先写回一次 A=0.55（触发 409 epoch_changed 后重试成功，seq=2）
        model.settings.exposure = 0.55
        try check(model.saveEdits(), "save A=0.55")
        for _ in 0..<80 {
            if ctrl.pendingSyncCount == 0 { break }
            try await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(ctrl.pendingSyncCount == 0, "A=0.55 write after backup restore must succeed")

        // 另一台电脑把 B 改成 0.9（seq=3，远小于旧 cursorSeq=50）
        srv.lock.withLock {
            srv.verB = 2
            srv.seq = 3
            srv.seqB = 3
            srv.stateB = restoredB
        }

        // 本机拉增量 -> 绝不能用旧 cursorSeq=50 跳过 seq=3！
        await ctrl.syncCoordinator.syncNow()
        let curAfter = ctrl.syncStore.syncCursor(for: "lib-20")
        try check(curAfter.epoch == "ep-20-new" && curAfter.cursorSeq == 3, "Cursor after backup restore must reset and reach ep-20-new@3, got \(curAfter)")
        let gotB = ctrl.syncStore.remoteEdit(libraryID: "lib-20", fingerprint: fpB)
        try check(gotB?.version == 2, "Must receive photo B's seq=3 update after backup restore, got \(String(describing: gotB?.version))")
        if let json = gotB?.stateJSON, case .decoded(let st) = PinejayEditCodec.decodeStateJSON(json) {
            try check(abs(st.settings.exposure - 0.9) < 0.001, "Photo B must be 0.9, got \(st.settings.exposure)")
        } else {
            try check(false, "Photo B state should be visible right after sync")
        }
    }

    // MARK: - 21. Bug 5: 2000 条已修照片性能（首同步 <2s，UI卡顿 <50ms，改动落盘 <2ms，100格角标 <2ms）

    @MainActor
    static func testTwoThousandEditsPerformance(root: URL) async throws {
        let host = "pinejay-fix21.test"
        var sampleAdj = Adjustments(); sampleAdj.exposure = 0.6; sampleAdj.contrast = 0.2
        let sampleState = PhotoEditState(settings: sampleAdj, filmID: "")
        let sampleJSON = try PinejayEditCodec.encodeStateJSON(sampleState)
        let sampleObj = PinejayEditCodec.parseJSONObjectDict(sampleJSON)!

        // 预先构造 10 页 × 200 条 = 2000 条 mock 响应字节，避免测试端生成 JSON 影响计时
        var pagesData: [Int: Data] = [:]
        let total = 2000
        let pageSize = 200
        let nowISO = ISO8601DateFormatter().string(from: Date())
        for start in stride(from: 0, to: total, by: pageSize) {
            var changes: [[String: Any]] = []
            changes.reserveCapacity(pageSize)
            for idx in (start + 1)...min(start + pageSize, total) {
                let fp = String(format: "%032x", idx)
                changes.append([
                    "epoch": "ep-21",
                    "fingerprint": fp,
                    "files": [["file_id": idx, "photo_id": idx]],
                    "version": 1,
                    "seq": idx,
                    "cleared": (idx == 500),
                    "state": (idx == 500) ? NSNull() : sampleObj,
                    "unknown_slices": [:],
                    "summary": ["look": "Classic", "monochrome": false, "hdr": false, "local_adjustments": false],
                    "updated_at": nowISO,
                    "snapshots": 0
                ])
            }
            let nextAfter = min(start + pageSize, total)
            let obj: [String: Any] = [
                "epoch": "ep-21",
                "changes": changes,
                "next_after": nextAfter,
                "has_more": nextAfter < total,
                "latest_seq": total
            ]
            pagesData[start] = try JSONSerialization.data(withJSONObject: obj)
        }
        let immutablePages = pagesData

        MockPinejayURLProtocol.registerSimple(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/edits/changes" {
                let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
                let after = Int(comps.queryItems?.first(where: { $0.name == "after" })?.value ?? "0") ?? 0
                let data: Data
                if let cachedPage = immutablePages[after] {
                    data = cachedPage
                } else {
                    data = try JSONSerialization.data(withJSONObject: [
                        "epoch": "ep-21", "changes": [], "next_after": after, "has_more": false, "latest_seq": total
                    ])
                }
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Type": "application/json"])!
                return (resp, data)
            }
            return try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (ctrl, _, cleanup) = try PinejaySyncTests.makeSyncHarness(host: host, libraryID: "lib-21", root: root, debounceNs: 60_000_000_000)
        defer { cleanup() }

        // 21a. 2000 条首同步耗时 < 2.0s 且主线程卡顿 < 50ms
        var worstStallMs = 0.0
        let heartbeat = Task { @MainActor in
            while !Task.isCancelled {
                let t = Date()
                try? await Task.sleep(nanoseconds: 5_000_000)
                let elapsedMs = Date().timeIntervalSince(t) * 1000.0
                worstStallMs = max(worstStallMs, elapsedMs)
            }
        }
        let t0 = Date()
        await ctrl.syncCoordinator.pullChanges(libraryID: "lib-21")
        let syncElapsedSec = Date().timeIntervalSince(t0)
        heartbeat.cancel()

        try check(ctrl.syncStore.syncCursor(for: "lib-21").cursorSeq == total, "Must sync all 2000 items")
        try check(syncElapsedSec < 2.0, String(format: "Initial sync of 2000 edits must finish < 2.0s, took %.2fs", syncElapsedSec))
        try check(worstStallMs < 50.0, String(format: "MainActor worst stall during 2000-edit sync must be < 50ms, got %.1fms", worstStallMs))

        // 21b. 单次改动主线程落盘 < 2ms
        let t1 = Date()
        ctrl.syncCoordinator.enqueueLocalChange(
            libraryID: "lib-21",
            fingerprint: String(repeating: "a", count: 32),
            state: sampleState,
            isEdited: true,
            lookDisplayName: nil,
            photoID: 1
        )
        let enqueueMs = Date().timeIntervalSince(t1) * 1000.0
        try check(enqueueMs < 2.0, String(format: "Single edit main-thread persist must be < 2ms, got %.2fms", enqueueMs))

        // 21c. 一屏 100 格角标查询 < 2ms 且结果准确
        let t2 = Date()
        var editedHits = 0
        for pid in 1...100 {
            if ctrl.syncStore.effectiveEditedState(libraryID: "lib-21", photoID: pid, serverItemEdited: false) {
                editedHits += 1
            }
        }
        let badgeMs = Date().timeIntervalSince(t2) * 1000.0
        try check(editedHits == 100, "All 1..100 photos must report edited")
        try check(!ctrl.syncStore.effectiveEditedState(libraryID: "lib-21", photoID: 500, serverItemEdited: true), "Cleared photo 500 must report not edited")
        try check(!ctrl.syncStore.effectiveEditedState(libraryID: "lib-21", photoID: 999_999, serverItemEdited: false), "Unknown photo must fall back to serverItemEdited")
        try check(badgeMs < 2.0, String(format: "100-cell badge lookup must be < 2ms, got %.2fms", badgeMs))
    }

    // MARK: - 22. 持久化加固：队列落盘失败在底栏显错 + 损坏文件改名保留不覆写

    @MainActor
    static func testPersistFailureAndCorruptFileQuarantine(root: URL) async throws {
        let host = "pinejay-fix22.test"

        // 22a. 队列目录被普通文件占用导致无法落盘 -> 底栏必须报 failed 且不静默吞错
        let blockedSyncDir = root.appendingPathComponent("blocked-sync-22", isDirectory: true)
        try FileManager.default.createDirectory(at: blockedSyncDir, withIntermediateDirectories: true)
        // 用普通文件占据 <syncDir>/lib-22，导致写入 outbox.json 时 createDirectory/write 必然失败
        try Data("not-a-dir".utf8).write(to: blockedSyncDir.appendingPathComponent("lib-22"))

        let suite = "pinejay-fix22-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: "lib-22", photos: 1, starred: 0, albums: 0),
            token: "tok_22"
        )
        let ctrl = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: root.appendingPathComponent("orig-22"),
            thumbnailCacheDirectory: root.appendingPathComponent("thumb-22"),
            syncStoreDirectory: blockedSyncDir,
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        var adj = Adjustments(); adj.exposure = 0.8
        ctrl.syncCoordinator.enqueueLocalChange(
            libraryID: "lib-22",
            fingerprint: String(repeating: "c", count: 32),
            state: PhotoEditState(settings: adj, filmID: ""),
            isEdited: true,
            lookDisplayName: nil,
            photoID: 22
        )
        if case .failed = ctrl.syncFooterState {
            // expected
        } else {
            try check(false, "Outbox persist failure MUST show failed footer state, got \(ctrl.syncFooterState)")
        }

        // 22b. 损坏的同步文件 -> 必须先改名留着（含原坏内容），再从头开始，不能被新内容静默盖掉
        let corruptRoot = root.appendingPathComponent("corrupt-sync-22", isDirectory: true)
        let corruptLibDir = corruptRoot.appendingPathComponent("lib-bad", isDirectory: true)
        try FileManager.default.createDirectory(at: corruptLibDir, withIntermediateDirectories: true)
        let garbage = "{ not valid json !!!"
        let badOutbox = corruptLibDir.appendingPathComponent("outbox.json")
        let badKnown = corruptLibDir.appendingPathComponent("known-edits.json")
        try Data(garbage.utf8).write(to: badOutbox)
        try Data(garbage.utf8).write(to: badKnown)

        let store = PinejaySyncStore(directory: corruptRoot, legacyMirrorDirectory: nil)
        try check(store.pendingCount(for: "lib-bad") == 0, "Corrupt store should start cleanly with 0 pending")
        let filesAfter = try FileManager.default.contentsOfDirectory(at: corruptLibDir, includingPropertiesForKeys: nil)
        let outboxBackups = filesAfter.filter { $0.lastPathComponent.hasPrefix("outbox.json.corrupt.") }
        let knownBackups = filesAfter.filter { $0.lastPathComponent.hasPrefix("known-edits.json.corrupt.") }
        try check(outboxBackups.count == 1, "Corrupt outbox.json must be quarantined by rename, found \(filesAfter.map(\.lastPathComponent))")
        try check(knownBackups.count == 1, "Corrupt known-edits.json must be quarantined by rename, found \(filesAfter.map(\.lastPathComponent))")
        try check(String(data: try Data(contentsOf: outboxBackups[0]), encoding: .utf8) == garbage, "Quarantined outbox backup must preserve original corrupt bytes")
        try check(String(data: try Data(contentsOf: knownBackups[0]), encoding: .utf8) == garbage, "Quarantined known-edits backup must preserve original corrupt bytes")
    }
}
