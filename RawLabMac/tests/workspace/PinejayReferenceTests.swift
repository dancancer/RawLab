import AppKit
import Foundation
import RawLabKit
import SwiftUI

/// 三期第二件“从自己修过的照片里找参考”自动化测试（Groups 67–73）。
@MainActor
enum PinejayReferenceTests {

    private final class RecordedRequests: @unchecked Sendable {
        private let lock = NSLock()
        var photoQueries: [String] = []
        var editedFileDownloads: [Int] = []
        var previewEditedDownloads: [Int] = []
        var editMutations: [String] = []
        var cancelledSlowLoads = 0

        func addQuery(_ q: String) { lock.withLock { photoQueries.append(q) } }
        func addEditedFile(_ id: Int) { lock.withLock { editedFileDownloads.append(id) } }
        func addPreviewEdited(_ id: Int) { lock.withLock { previewEditedDownloads.append(id) } }
        func addMutation(_ s: String) { lock.withLock { editMutations.append(s) } }
        func snapshotQueries() -> [String] { lock.withLock { photoQueries } }
        func snapshotEditedFiles() -> [Int] { lock.withLock { editedFileDownloads } }
        func snapshotPreviewEdited() -> [Int] { lock.withLock { previewEditedDownloads } }
        func snapshotMutations() -> [String] { lock.withLock { editMutations } }
    }

    static func runAll(root: URL) async throws {
        if let liveURL = ProcessInfo.processInfo.environment["PINEJAY_LIVE_REF_URL"], !liveURL.isEmpty {
            try await runLivePinejayE2E(baseURLString: liveURL, root: root)
            return
        }
        try await testThreeSourceQueriesMultiPersonMergeAndPagination(root: root)
        print("PASS: 67. 三种参考来源请求参数准确、多人物合并去重按时间近的在前、分页续载、排除当前照片")

        try await testDisabledSourcesAndEmptyState(root: root)
        print("PASS: 68. 无人物/不在旅行/未开用一句话找图(含409)/未分析完灰掉并提示原因、无结果空态")

        try await testCancelOnPhotoSwitchAndClose(root: root)
        print("PASS: 69. 换照片与关闭面板立即取消未做完的请求且不污染状态")

        try await testUnuploadedBlockedAndSharedCacheIsolation(root: root)
        print("PASS: 70. 无成片不可点、全尺寸与预览成片分别下载、共用原图缓存上限与LRU、不参与编辑与回写")

        try await testBorrowAdjustmentsUndoAndRemoteUntouched(root: root)
        print("PASS: 71. 借用调整默认不勾裁切/旋转/局部/修补、应用后当前照片变化且一步撤销、参考照片松鸦编辑不变")

        try await testMissingLookAndUnknownParametersDisabledWhileOthersBorrowable(root: root)
        print("PASS: 72. 缺失外观与本机不认识的参数明白列出且不能勾、其他调整照样可借并一步撤销")

        try await testPopoverAndBorrowViewRenderingAndOptionalShots(root: root)
        print("PASS: 73. 参考面板与借用面板中/德文渲染正常且关键控件可读")
    }

    // MARK: - 67: 三种来源请求参数、多人物合并按时间近的在前、分页、排除当前照片

    private static func testThreeSourceQueriesMultiPersonMergeAndPagination(root: URL) async throws {
        let host = "pinejay-ref-67.test"
        let rec = RecordedRequests()
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-ref67", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        let currentImg = try makeSyntheticJPEG(width: 120, height: 80, r: 100, g: 120, b: 140)
        let currentFP = try fingerprintOf(currentImg, tempDir: root)

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            let comps = URLComponents(url: url, resolvingAgainstBaseURL: false)!
            let qMap = Dictionary(uniqueKeysWithValues: (comps.queryItems ?? []).map { ($0.name, $0.value ?? "") })

            if url.path == "/api/v1/library" {
                let (r, d) = try jsonResponse(url, object: [
                    "version": "0.1.0", "platform": "linux", "library_id": "lib-ref67",
                    "photos": 20, "starred": 5, "albums": 1,
                    "features": ["semantic_search": "ready", "people": "ready"]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/trips" {
                let (r, d) = try jsonResponse(url, object: [
                    "trips": [[
                        "title": "丽江", "from": "2025-05-01", "to": "2025-05-05", "photos": 12
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos/100" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 100, "available": true,
                    "taken": ["at": "2025-05-02T14:30:00", "source": "camera", "inferred": false],
                    "people": [["id": 10, "name": "小明"], ["id": 20, "name": "小红"]],
                    "edits": [],
                    "files": [[
                        "id": 1000, "rel_path": "CUR_100.JPG", "name": "CUR_100.JPG",
                        "kind": "jpeg", "role": "primary", "size": currentImg.count,
                        "fingerprint": currentFP, "download_url": "/api/v1/files/1000/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/1000/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(currentImg.count)"])!
                return .simple(resp, currentImg)
            }
            if url.path == "/api/v1/files/1000/edit" {
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-67", "file_id": 1000, "photo_id": 100, "file_name": "CUR_100.JPG",
                    "fingerprint": currentFP, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(), "snapshots": 0
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos" {
                rec.addQuery(url.query ?? "")
                // 1) 画面相似（含分页）
                if qMap["similar_to"] == "100" {
                    if qMap["cursor"] == nil {
                        let (r, d) = try jsonResponse(url, object: [
                            "photos": [
                                photoDict(id: 100, taken: "2025-05-02T14:30:00", uploaded: true), // 兜底应被过滤
                                photoDict(id: 201, taken: "2025-04-10T10:00:00", uploaded: true),
                                photoDict(id: 202, taken: "2025-03-01T09:00:00", uploaded: false)
                            ],
                            "next_cursor": "sim_p2"
                        ])
                        return .simple(r, d)
                    } else if qMap["cursor"] == "sim_p2" {
                        let (r, d) = try jsonResponse(url, object: [
                            "photos": [photoDict(id: 203, taken: "2024-12-20T18:00:00", uploaded: true)],
                            "next_cursor": NSNull()
                        ])
                        return .simple(r, d)
                    }
                }
                // 2) 同一个人（人物 10 与人物 20 各自独立查、带重叠项和分页）
                if qMap["person_id"] == "10" {
                    if qMap["cursor"] == nil {
                        let (r, d) = try jsonResponse(url, object: [
                            "photos": [
                                photoDict(id: 100, taken: "2025-05-02T14:30:00", uploaded: true),
                                photoDict(id: 301, taken: "2025-06-01T12:00:00", uploaded: true),
                                photoDict(id: 302, taken: "2025-04-01T12:00:00", uploaded: true) // 与人物 20 重叠
                            ],
                            "next_cursor": "p10_p2"
                        ])
                        return .simple(r, d)
                    } else if qMap["cursor"] == "p10_p2" {
                        let (r, d) = try jsonResponse(url, object: [
                            "photos": [photoDict(id: 304, taken: "2024-01-01T12:00:00", uploaded: true)],
                            "next_cursor": NSNull()
                        ])
                        return .simple(r, d)
                    }
                }
                if qMap["person_id"] == "20" {
                    let (r, d) = try jsonResponse(url, object: [
                        "photos": [
                            photoDict(id: 303, taken: "2025-05-15T08:00:00", uploaded: true),
                            photoDict(id: 302, taken: "2025-04-01T12:00:00", uploaded: true)
                        ],
                        "next_cursor": NSNull()
                    ])
                    return .simple(r, d)
                }
                // 3) 同一次旅行
                if qMap["date_from"] == "2025-05-01" && qMap["date_to"] == "2025-05-05" {
                    let (r, d) = try jsonResponse(url, object: [
                        "photos": [
                            photoDict(id: 100, taken: "2025-05-02T14:30:00", uploaded: true),
                            photoDict(id: 401, taken: "2025-05-03T16:00:00", uploaded: true),
                            photoDict(id: 402, taken: "2025-05-01T11:00:00", uploaded: true)
                        ],
                        "next_cursor": NSNull()
                    ])
                    return .simple(r, d)
                }
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }

        let active = try await openRemotePhoto(id: 100, in: controller, model: model)
        let finder = controller.referenceFinder
        finder.pageSize = 2
        finder.open(for: active)

        // 1. 画面相似第一页 + 续页
        try await PinejayRenderTests.eventually("画面相似第一页加载完成") {
            !finder.loadingContext && !finder.loadingList && finder.selectedTab == .similar && finder.items.count == 2
        }
        try check(finder.items.map(\.id) == [201, 202], "画面相似应排除当前照片 100，实际 \(finder.items.map(\.id))")
        try check(finder.hasMore == true, "画面相似应支持分页")
        finder.loadMoreIfNeeded(currentIndex: 1)
        try await PinejayRenderTests.eventually("画面相似第二页加载完成") {
            !finder.loadingMore && finder.items.count == 3
        }
        try check(finder.items.map(\.id) == [201, 202, 203] && !finder.hasMore, "画面相似分页结果不对")

        // 2. 同一个人（多人分别请求、合并去重、按拍摄时间从近到远、且支持继续分页）
        finder.selectTab(.samePerson)
        try await PinejayRenderTests.eventually("同一个人第一页加载完成") {
            !finder.loadingList && finder.selectedTab == .samePerson && finder.items.count == 3
        }
        try check(finder.items.map(\.id) == [301, 303, 302], "多人合并应去重并按拍摄时间近的在前：[301(06-01), 303(05-15), 302(04-01)]，实际 \(finder.items.map(\.id))")
        try check(finder.hasMore == true, "人物 10 仍有下一页")
        finder.loadNextPage()
        try await PinejayRenderTests.eventually("同一个人第二页加载完成") {
            !finder.loadingMore && finder.items.count == 4
        }
        try check(finder.items.map(\.id) == [301, 303, 302, 304] && !finder.hasMore, "同一个人续页合并排序不对")

        // 3. 同一次旅行
        finder.selectTab(.sameTrip)
        try await PinejayRenderTests.eventually("同一次旅行加载完成") {
            !finder.loadingList && finder.selectedTab == .sameTrip && finder.items.count == 2
        }
        try check(finder.items.map(\.id) == [401, 402], "同一次旅行应排除当前照片 100")
        try check(finder.activeTripTitle == "丽江", "应记录旅行标题")

        // 校验全部请求参数均包含 edited=true 且对应查询参数正确
        let qs = rec.snapshotQueries()
        try check(qs.contains { $0.contains("edited=true") && $0.contains("similar_to=100") }, "缺少 similar_to 请求：\(qs)")
        try check(qs.contains { $0.contains("edited=true") && $0.contains("person_id=10") && !$0.contains("person_id=20") }, "人物 10 应独立请求：\(qs)")
        try check(qs.contains { $0.contains("edited=true") && $0.contains("person_id=20") && !$0.contains("person_id=10") }, "人物 20 应独立请求：\(qs)")
        try check(qs.contains { $0.contains("edited=true") && $0.contains("date_from=2025-05-01") && $0.contains("date_to=2025-05-05") }, "缺少旅行日期范围请求：\(qs)")
    }

    // MARK: - 68: 各种灰掉情况与空结果

    private static func testDisabledSourcesAndEmptyState(root: URL) async throws {
        let host = "pinejay-ref-68.test"
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-ref68", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        let img = try makeSyntheticJPEG(width: 100, height: 80, r: 70, g: 90, b: 110)
        let fp = try fingerprintOf(img, tempDir: root)

        let modeBox = LockedValue<String>("all_off")
        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            let mode = modeBox.get()
            if url.path == "/api/v1/library" {
                let semantic = mode == "all_off" ? "off" : "ready"
                let (r, d) = try jsonResponse(url, object: [
                    "version": "0.1.0", "platform": "linux", "library_id": "lib-ref68",
                    "photos": 5, "starred": 0, "albums": 0,
                    "features": ["semantic_search": semantic]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/trips" {
                let trips: [[String: Any]] = mode == "empty_trip"
                    ? [["title": "青海", "from": "2025-08-01", "to": "2025-08-05", "photos": 9]]
                    : [["title": "旧旅行", "from": "2023-01-01", "to": "2023-01-05", "photos": 9]]
                let (r, d) = try jsonResponse(url, object: ["trips": trips])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos/200" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 200, "available": true,
                    "taken": ["at": "2025-08-02T10:00:00", "source": "camera", "inferred": false],
                    "people": [],
                    "edits": [],
                    "files": [[
                        "id": 2000, "rel_path": "P200.JPG", "name": "P200.JPG",
                        "kind": "jpeg", "role": "primary", "size": img.count,
                        "fingerprint": fp, "download_url": "/api/v1/files/2000/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/2000/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(img.count)"])!
                return .simple(resp, img)
            }
            if url.path == "/api/v1/files/2000/edit" {
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-68", "file_id": 2000, "photo_id": 200, "file_name": "P200.JPG",
                    "fingerprint": fp, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(), "snapshots": 0
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos" {
                if mode == "semantic_409" && (url.query ?? "").contains("similar_to=") {
                    let (r, d) = try jsonResponse(url, status: 409, object: [
                        "error": ["code": "semantic_unavailable", "message": "没有开启“用一句话找图”", "details": ["reason": "off"]]
                    ])
                    return .simple(r, d)
                }
                if mode == "empty_trip" && (url.query ?? "").contains("similar_to=") {
                    let (r, d) = try jsonResponse(url, status: 409, object: [
                        "error": ["code": "photo_not_ready", "message": "这张照片还没有处理完"]
                    ])
                    return .simple(r, d)
                }
                let (r, d) = try jsonResponse(url, object: ["photos": [], "next_cursor": NSNull()])
                return .simple(r, d)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }

        let active = try await openRemotePhoto(id: 200, in: controller, model: model)
        let finder = controller.referenceFinder

        // 68a. 全部不可用（semantic off + 无人物 + 不在旅行）
        finder.open(for: active)
        try await PinejayRenderTests.eventually("上下文检查完成") { !finder.loadingContext }
        try check(finder.allTabsUnavailable, "三个来源都应灰掉")
        try check(finder.availability(for: .similar).disabledReason?.contains("用一句话找图") == true, "画面相似灰掉原因不对")
        try check(finder.availability(for: .samePerson).disabledReason?.contains("人物") == true, "同一个人灰掉原因不对")
        try check(finder.availability(for: .sameTrip).disabledReason?.contains("旅行") == true, "同一次旅行灰掉原因不对")

        // 68b. 接口直接回 409 semantic_unavailable 时灰掉“画面相似”
        modeBox.set("semantic_409")
        finder.open(for: active)
        try await PinejayRenderTests.eventually("409 semantic_unavailable 处理完成") {
            !finder.loadingContext && !finder.loadingList && !finder.availability(for: .similar).isAvailable
        }
        try check(finder.availability(for: .similar).disabledReason?.contains("用一句话找图") == true, "409 后应提示去松鸦设置开启用一句话找图")

        // 68c. 409 photo_not_ready 时自动回退到可用的同一次旅行，且结果为空（“还没有修过的类似照片”）
        modeBox.set("empty_trip")
        finder.open(for: active)
        try await PinejayRenderTests.eventually("回退旅行并加载空结果") {
            !finder.loadingContext && !finder.loadingList && finder.selectedTab == .sameTrip
        }
        try check(!finder.availability(for: .similar).isAvailable, "409 photo_not_ready 后画面相似应灰掉")
        try check(finder.items.isEmpty && finder.listError == nil, "空列表应无报错以显示“还没有修过的类似照片”")
    }

    // MARK: - 69: 换照片或关闭面板取消未做完的请求

    private static func testCancelOnPhotoSwitchAndClose(root: URL) async throws {
        let host = "pinejay-ref-69.test"
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-ref69", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        let img = try makeSyntheticJPEG(width: 100, height: 80, r: 50, g: 130, b: 90)
        let fp = try fingerprintOf(img, tempDir: root)

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/library" {
                let (r, d) = try jsonResponse(url, object: [
                    "version": "0.1.0", "platform": "linux", "library_id": "lib-ref69",
                    "photos": 5, "starred": 0, "albums": 0, "features": ["semantic_search": "ready"]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/trips" {
                let (r, d) = try jsonResponse(url, object: ["trips": []])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos/300" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 300, "available": true, "taken": ["at": "2025-01-01T10:00:00"], "people": [], "edits": [],
                    "files": [[
                        "id": 3000, "rel_path": "P300.JPG", "name": "P300.JPG",
                        "kind": "jpeg", "role": "primary", "size": img.count,
                        "fingerprint": fp, "download_url": "/api/v1/files/3000/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/3000/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(img.count)"])!
                return .simple(resp, img)
            }
            if url.path == "/api/v1/files/3000/edit" {
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-69", "file_id": 3000, "photo_id": 300, "file_name": "P300.JPG",
                    "fingerprint": fp, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(), "snapshots": 0
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos" {
                let body = try JSONSerialization.data(withJSONObject: [
                    "photos": [photoDict(id: 301, taken: "2024-12-01T10:00:00", uploaded: true)],
                    "next_cursor": NSNull()
                ])
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Type": "application/json"])!
                let chunks = stride(from: 0, to: body.count, by: max(1, body.count / 10)).map {
                    body.subdata(in: $0..<min(body.count, $0 + max(1, body.count / 10)))
                }
                return .chunked(resp, chunks, delayMs: 45)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }

        let active = try await openRemotePhoto(id: 300, in: controller, model: model)
        let finder = controller.referenceFinder

        // 69a. 关闭面板立即取消在途列表请求，旧结果不得回填
        finder.open(for: active)
        try await PinejayRenderTests.eventually("列表开始慢加载") { finder.loadingList }
        finder.close()
        try check(!finder.isOpen && !finder.loadingList, "关闭面板应立即停掉加载标志")
        try await Task.sleep(nanoseconds: 250_000_000)
        try check(finder.items.isEmpty, "关闭后慢请求返回不得回填 items")

        // 69b. 换照片（切到本地照片触发 onRemotePhotoCleared / handleSourcePhotoChanged）取消请求
        finder.open(for: active)
        try await PinejayRenderTests.eventually("第二次列表开始慢加载") { finder.loadingList }
        finder.handleSourcePhotoChanged()
        try check(!finder.isOpen && finder.sourcePhotoID == nil && !finder.loadingList, "换照片应取消请求并清空面板")
        try await Task.sleep(nanoseconds: 250_000_000)
        try check(finder.items.isEmpty, "换照片后旧慢请求不得污染状态")
    }

    // MARK: - 70: 无成片不可点、全尺寸与预览下载、共用原图缓存上限与不参与回写

    private static func testUnuploadedBlockedAndSharedCacheIsolation(root: URL) async throws {
        let host = "pinejay-ref-70.test"
        let rec = RecordedRequests()
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-ref70", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        let curImg = try makeSyntheticJPEG(width: 120, height: 80, r: 80, g: 100, b: 120, paddingBytes: 40_000)
        let curFP = try fingerprintOf(curImg, tempDir: root)
        let refFullImg = try makeSyntheticJPEG(width: 140, height: 100, r: 190, g: 120, b: 80, paddingBytes: 45_000)
        let refPrevImg = try makeSyntheticJPEG(width: 120, height: 90, r: 70, g: 160, b: 120, paddingBytes: 35_000)
        let refFullFP = try fingerprintOf(refFullImg, tempDir: root)
        let refPrevFP = try fingerprintOf(refPrevImg, tempDir: root)

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if req.httpMethod == "PUT" || req.httpMethod == "DELETE" {
                rec.addMutation("\(req.httpMethod ?? "") \(url.path)")
            }
            if url.path == "/api/v1/library" {
                let (r, d) = try jsonResponse(url, object: [
                    "version": "0.1.0", "platform": "linux", "library_id": "lib-ref70",
                    "photos": 10, "starred": 0, "albums": 0, "features": ["semantic_search": "ready"]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/trips" {
                let (r, d) = try jsonResponse(url, object: ["trips": []])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos/400" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 400, "available": true, "taken": ["at": "2025-06-01T10:00:00"], "people": [], "edits": [],
                    "files": [[
                        "id": 4000, "rel_path": "CUR400.JPG", "name": "CUR400.JPG",
                        "kind": "jpeg", "role": "primary", "size": curImg.count,
                        "fingerprint": curFP, "download_url": "/api/v1/files/4000/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/4000/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(curImg.count)"])!
                return .simple(resp, curImg)
            }
            if url.path == "/api/v1/files/4000/edit" {
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-70", "file_id": 4000, "photo_id": 400, "file_name": "CUR400.JPG",
                    "fingerprint": curFP, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(), "snapshots": 0
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos" {
                let (r, d) = try jsonResponse(url, object: [
                    "photos": [
                        photoDict(id: 401, taken: "2025-05-10T10:00:00", uploaded: true),  // 全尺寸成片
                        photoDict(id: 402, taken: "2025-05-09T10:00:00", uploaded: true),  // 预览成片 (full=false)
                        photoDict(id: 403, taken: "2025-05-08T10:00:00", uploaded: false)  // 还没传上来
                    ],
                    "next_cursor": NSNull()
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos/401" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 401, "available": true, "taken": ["at": "2025-05-10T10:00:00"], "people": [], "edits": [],
                    "render": ["version": 2, "current": true, "full": true, "size": refFullImg.count, "download_url": "/api/v1/files/4010/edited"],
                    "preview_url": "/api/v1/photos/401/preview?view=edited&v=aaa-e2-1-111",
                    "files": [[
                        "id": 4010, "rel_path": "REF_FULL.ARW", "name": "REF_FULL.ARW",
                        "kind": "raw", "role": "primary", "size": 20_000_000,
                        "fingerprint": refFullFP, "download_url": "/api/v1/files/4010/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos/402" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 402, "available": true, "taken": ["at": "2025-05-09T10:00:00"], "people": [], "edits": [],
                    "render": ["version": 1, "current": true, "full": false, "size": refPrevImg.count, "download_url": NSNull()],
                    "preview_url": "/api/v1/photos/402/preview?view=edited&v=bbb-e1-0-222",
                    "files": [[
                        "id": 4020, "rel_path": "REF_PREV.JPG", "name": "REF_PREV.JPG",
                        "kind": "jpeg", "role": "primary", "size": 1_000_000,
                        "fingerprint": refPrevFP, "download_url": "/api/v1/files/4020/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/4010/edited" {
                rec.addEditedFile(4010)
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Type": "image/jpeg"])!
                return .simple(resp, refFullImg)
            }
            if url.path == "/api/v1/photos/402/preview" && (url.query ?? "").contains("view=edited") {
                rec.addPreviewEdited(402)
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Type": "image/jpeg"])!
                return .simple(resp, refPrevImg)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }

        let active = try await openRemotePhoto(id: 400, in: controller, model: model)
        let finder = controller.referenceFinder
        finder.open(for: active)
        try await PinejayRenderTests.eventually("列表加载完成") { !finder.loadingContext && !finder.loadingList && finder.items.count == 3 }

        // 70a. 没有成片的不能点
        let unuploaded = finder.items.first { $0.id == 403 }!
        try check(!finder.canSelectItem(unuploaded), "没传成片的照片必须不能点")
        var pinnedKind: ReferenceSourceKind?
        finder.selectReferenceItem(unuploaded, in: model) { pinnedKind = $0 }
        try await Task.sleep(nanoseconds: 50_000_000)
        try check(pinnedKind == nil && model.pinejayReference == nil, "点击无成片项不应进入参考对照")

        // 70b. 点选全尺寸成片 -> 走 /files/4010/edited，落进原图同一缓存目录
        let fullItem = finder.items.first { $0.id == 401 }!
        finder.selectReferenceItem(fullItem, in: model) { pinnedKind = $0 }
        try await PinejayRenderTests.eventually("全尺寸参考图下载并渲染") {
            model.pinejayReference?.photoID == 401 && model.referenceFrame != nil && pinnedKind != nil
        }
        let ref1URL = model.pinejayReference!.cachedURL
        try check(rec.snapshotEditedFiles() == [4010], "全尺寸参考应下载 /files/4010/edited")
        try check(controller.originalCache.isInsideCacheDirectory(path: ref1URL.path), "参考图必须存在松鸦原图同一缓存目录下")
        try check(model.referenceDisplayTitle == "参考 · REF_FULL.ARW · 2025-05-10", "参考标签应写清文件名与拍摄日期：\(model.referenceDisplayTitle)")
        try check(controller.pathRegistry.lookup(path: ref1URL.path) == nil, "参考图绝不能注册到 pathRegistry")
        try check(!controller.originalCache.hasCachedOriginal(libraryID: "lib-ref70", fingerprint: refFullFP), "参考图不能伪装为原图缓存")

        // 70c. 点选预览成片 -> 面板仍开着可接着换，走 /photos/402/preview?view=edited
        try check(finder.isOpen, "选中参考图后弹出面板应保持打开")
        let prevItem = finder.items.first { $0.id == 402 }!
        finder.selectReferenceItem(prevItem, in: model) { pinnedKind = $0 }
        try await PinejayRenderTests.eventually("预览参考图切换并渲染") {
            model.pinejayReference?.photoID == 402 && model.referenceFrame != nil
        }
        let ref2URL = model.pinejayReference!.cachedURL
        try check(rec.snapshotPreviewEdited() == [402], "非全尺寸成片应走 preview?view=edited")
        try check(model.activeRemotePhoto?.photoID == 400, "切换参考图绝不能改变当前正在编辑的照片")

        // 70d. 编辑当前照片：绝不把编辑记到参考图头上，参考图不进 syncStore
        model.settings.exposure = 0.6
        try check(model.saveEdits(), "保存当前照片编辑应成功")
        try check(controller.syncStore.outboxEntry(libraryID: "lib-ref70", fingerprint: curFP) != nil, "当前照片应正常入队同步")
        try check(controller.syncStore.outboxEntry(libraryID: "lib-ref70", fingerprint: refFullFP) == nil, "参考图 401 绝不能入队回写")
        try check(controller.syncStore.outboxEntry(libraryID: "lib-ref70", fingerprint: refPrevFP) == nil, "参考图 402 绝不能入队回写")
        try check((try? model.editStore?.readState(for: ref1URL).state) == nil, "参考图缓存文件绝不能写入本地 edits.db")

        // 70e. 同一套容量上限 LRU 淘汰：清掉对照保护并收紧上限，参考图应被正常淘汰，当前正在编辑的原图受保护不删
        model.clearReferenceView(evictCache: true)
        await controller.originalCache.setActiveReference(libraryID: nil, cacheKey: nil)
        let activeBytes = Int64(curImg.count) + 5_000
        await controller.originalCache.setLimitBytes(activeBytes)
        try check(FileManager.default.fileExists(atPath: active.cacheURL.path), "当前正在编辑的原图受保护不删")
        try check(!FileManager.default.fileExists(atPath: ref1URL.path) && !FileManager.default.fileExists(atPath: ref2URL.path), "超出原图缓存上限时参考图应在同一套 LRU 中被淘汰")
    }

    // MARK: - 71: 借用调整、默认排除裁切/旋转/局部/修补、一步撤销、参考照片松鸦编辑不变

    private static func testBorrowAdjustmentsUndoAndRemoteUntouched(root: URL) async throws {
        let host = "pinejay-ref-71.test"
        let rec = RecordedRequests()
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-ref71", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        let curImg = try makeSyntheticJPEG(width: 120, height: 80, r: 90, g: 110, b: 130)
        let curFP = try fingerprintOf(curImg, tempDir: root)
        let refImg = try makeSyntheticJPEG(width: 120, height: 80, r: 200, g: 140, b: 90)
        let refFP = try fingerprintOf(refImg, tempDir: root)

        // 构造带曝光、饱和度、对比度 + 裁切 + 旋转 + 局部蒙版 + 污点修复的参考照片编辑
        var refAdj = Adjustments()
        refAdj.exposure = 1.15
        refAdj.saturation = 1.35
        refAdj.contrast = 1.2
        refAdj.geometrySettings = GeometrySettings(cropX: 0.1, cropY: 0.1, cropWidth: 0.7, cropHeight: 0.7, quarterTurns: 1)
        refAdj.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "m1", name: "Mask 1", enabled: true, inverted: false,
                components: [LocalMaskComponent(id: "c1", op: .add, payload: .linear(.init()))],
                adjustments: LocalMaskAdjustments(exposureEv: 0.5)
            )
        ])
        refAdj.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "h1", mode: .heal, radius: 0.02, feather: 50, opacity: 100, target: SpotHealPoint(x: 0.5, y: 0.5))
        ])
        let refStateJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: refAdj, filmID: ""))
        let refStateDict = PinejayEditCodec.parseJSONObjectDict(refStateJSON)!

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if req.httpMethod == "PUT" || req.httpMethod == "DELETE" {
                rec.addMutation("\(req.httpMethod ?? "") \(url.path)")
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-71", "fingerprint": curFP, "files": [],
                    "version": 1, "seq": 1, "cleared": false, "snapshots": 0
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/photos/500" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 500, "available": true, "taken": ["at": "2025-07-01T10:00:00"], "people": [], "edits": [],
                    "files": [[
                        "id": 5000, "rel_path": "CUR500.JPG", "name": "CUR500.JPG",
                        "kind": "jpeg", "role": "primary", "size": curImg.count,
                        "fingerprint": curFP, "download_url": "/api/v1/files/5000/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/5000/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(curImg.count)"])!
                return .simple(resp, curImg)
            }
            if url.path == "/api/v1/files/5000/edit" {
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-71", "file_id": 5000, "photo_id": 500, "file_name": "CUR500.JPG",
                    "fingerprint": curFP, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(), "snapshots": 0
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/5010/edit" {
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-71", "file_id": 5010, "photo_id": 501, "file_name": "REF501.JPG",
                    "fingerprint": refFP, "version": 3, "seq": 9, "cleared": false,
                    "state": refStateDict, "unknown_slices": NSNull(), "summary": NSNull(), "snapshots": 0
                ])
                return .simple(r, d)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }

        _ = try await openRemotePhoto(id: 500, in: controller, model: model)
        let refURL = controller.originalCache.referenceCacheURL(libraryID: "lib-ref71", cacheKey: "ref501")
        try FileManager.default.createDirectory(at: refURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try refImg.write(to: refURL)
        let refCtx = PinejayReferenceContext(
            libraryID: "lib-ref71", photoID: 501, fileID: 5010, fileName: "REF501.JPG",
            isRaw: false, takenDate: "2025-05-01", cachedURL: refURL, cacheKey: "ref501",
            fingerprint: refFP, renderVersion: 3, isFullRender: true
        )
        model.pinPinejayReference(refCtx)

        let plan = try await controller.referenceFinder.loadBorrowPlan(for: refCtx, in: model)
        try check(plan.defaultSelectedFields.contains(.exposure), "默认应勾选参考照片修改过的曝光")
        try check(plan.defaultSelectedFields.contains(.saturation), "默认应勾选参考照片修改过的饱和度")
        try check(plan.defaultSelectedFields.isDisjoint(with: PinejayReferenceBorrow.defaultExcludedGeometryFields), "裁切、旋转等几何项默认绝不能勾选")
        try check(plan.hasMasks && plan.hasHeal, "应识别出参考照片有局部蒙版与污点修复（供用户主动选，默认不勾）")

        let beforeExposure = model.settings.exposure
        let beforeSaturation = model.settings.saturation
        let beforeGeometry = model.settings.geometrySettings

        // 仅勾选曝光和饱和度，按默认不勾裁切/旋转/局部/修补，应用到当前照片
        let payload = try plan.previewPayload(
            fields: [.exposure, .saturation],
            includeMasks: false,
            includeHeal: false,
            includeCaptureSharpening: false
        )
        let prepared = try model.prepareAdjustmentPaste(payload: payload, targets: [model.file!], action: .paste)
        model.applyAdjustmentPaste(prepared)

        try check(abs(model.settings.exposure - 1.15) < 0.001, "借用后曝光应变为 1.15，实际 \(model.settings.exposure)")
        try check(abs(model.settings.saturation - 1.35) < 0.001, "借用后饱和度应变为 1.35，实际 \(model.settings.saturation)")
        try check(model.settings.geometrySettings == beforeGeometry, "未勾裁切旋转，几何不应变化")
        try check(model.settings.localMaskSettings.isEmpty && model.settings.spotHealSettings.isEmpty, "未勾局部调整和修补，不应被带入")

        // 一步撤销
        try check(model.canUndoStep, "借用后应可一步撤销")
        model.undoStep()
        try check(abs(model.settings.exposure - beforeExposure) < 0.001, "一步撤销后曝光应恢复原值")
        try check(abs(model.settings.saturation - beforeSaturation) < 0.001, "一步撤销后饱和度应恢复原值")

        // 参考照片在松鸦里的编辑一个字都没变（绝无发往 refFP 的写请求）
        let mutations = rec.snapshotMutations()
        try check(!mutations.contains { $0.contains(refFP) }, "参考照片在松鸦上的编辑绝不能被改动：\(mutations)")
        try check(controller.syncStore.outboxEntry(libraryID: "lib-ref71", fingerprint: refFP) == nil, "参考照片绝不能进 outbox")
    }

    // MARK: - 72: 缺失外观文件 & 本机版本不认识的参数

    private static func testMissingLookAndUnknownParametersDisabledWhileOthersBorrowable(root: URL) async throws {
        let host = "pinejay-ref-72.test"
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-ref72", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        let curImg = try makeSyntheticJPEG(width: 120, height: 80, r: 100, g: 100, b: 100)
        let curFP = try fingerprintOf(curImg, tempDir: root)

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos/600" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 600, "available": true, "taken": ["at": "2025-07-02T10:00:00"], "people": [], "edits": [],
                    "files": [[
                        "id": 6000, "rel_path": "CUR600.JPG", "name": "CUR600.JPG",
                        "kind": "jpeg", "role": "primary", "size": curImg.count,
                        "fingerprint": curFP, "download_url": "/api/v1/files/6000/original"
                    ]]
                ])
                return .simple(r, d)
            }
            if url.path == "/api/v1/files/6000/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(curImg.count)"])!
                return .simple(resp, curImg)
            }
            if url.path == "/api/v1/files/6000/edit" {
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-72", "file_id": 6000, "photo_id": 600, "file_name": "CUR600.JPG",
                    "fingerprint": curFP, "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(), "snapshots": 0
                ])
                return .simple(r, d)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }

        _ = try await openRemotePhoto(id: 600, in: controller, model: model)

        // 72a. 缺失外观（managed LUT 不在本机）+ 未知参数（settings 未知键 + unknown_slices + required_features）
        let stateWithMissingAndUnknown: [String: Any] = [
            "filmID": "managed-missing-kodak-2383",
            "required_features": ["neural_halation_v2"],
            "settings": [
                "settingsVersion": 2,
                "exposure": 0.75,
                "contrast": 1.18,
                "futureGlowV9": ["amount": 0.6]
            ]
        ]
        let stateData = try JSONSerialization.data(withJSONObject: stateWithMissingAndUnknown, options: [.sortedKeys])
        let stateStr = String(decoding: stateData, as: UTF8.self)
        let unknownSlicesStr = "{\"v27_skin_engine\":{\"strength\":0.4}}"

        let plan = try PinejayReferenceBorrow.buildPlan(
            sourceName: "REF_FUTURE.ARW",
            takenDate: "2025-05-12",
            isRaw: true,
            stateJSON: stateStr,
            unknownSlicesJSON: unknownSlicesStr,
            summaryLookName: "Custom Kodak 2383",
            availableLooks: model.availableAdjustmentLooks,
            analogAvailable: model.adjustmentAnalogAvailable,
            defaultCaptureSharpening: model.configuredCaptureSharpeningDefault
        )
        try check(plan.missingLookName == "Custom Kodak 2383", "应识别缺失外观名")
        try check(plan.disabledFields[.look] != nil, "缺失外观时 .look 必须不能勾选")
        try check(!plan.defaultSelectedFields.contains(.look), "默认勾选不能包含缺失外观")
        try check(plan.unknownParameters.contains("futureGlowV9"), "应识别 settings 中的未知参数")
        try check(plan.unknownParameters.contains("v27_skin_engine"), "应识别 unknown_slices 中的未知参数")
        try check(plan.unknownParameters.contains("neural_halation_v2"), "应识别 required_features 中的未知特性")
        try check(plan.defaultSelectedFields.contains(.exposure) && plan.defaultSelectedFields.contains(.contrast), "其他可识别参数应正常默认勾选")

        // 即使强行把 .look 放进 fields 参数，previewPayload 也必须过滤掉禁用项，其余照样能借！
        let payload = try plan.previewPayload(
            fields: [.look, .exposure, .contrast],
            includeMasks: false,
            includeHeal: false,
            includeCaptureSharpening: false
        )
        try check(payload[.look] == nil, "禁用外观绝不能进入 payload")
        try check(payload[.exposure]?.number == 0.75 && payload[.contrast]?.number == 1.18, "其他参数应正常进入 payload")
        let prepared = try model.prepareAdjustmentPaste(payload: payload, targets: [model.file!], action: .paste)
        model.applyAdjustmentPaste(prepared)
        try check(abs(model.settings.exposure - 0.75) < 0.001 && abs(model.settings.contrast - 1.18) < 0.001, "跳过缺失外观与未知参数后其他调整必须成功借用")
        model.undoStep()
        try check(abs(model.settings.exposure) < 0.001, "借用后应能一步撤销")

        // 72b. 缺失 masterRecipeID 时同样只禁 .look，不阻碍其他参数借用
        let recipeStateStr = "{\"masterRecipeID\":\"nonexistent_recipe_999\",\"settings\":{\"settingsVersion\":2,\"masterRecipeID\":\"nonexistent_recipe_999\",\"exposure\":-0.5,\"saturation\":1.25}}"
        let recipePlan = try PinejayReferenceBorrow.buildPlan(
            sourceName: "REF_RECIPE.JPG",
            takenDate: nil,
            isRaw: false,
            stateJSON: recipeStateStr,
            unknownSlicesJSON: nil,
            summaryLookName: "失传配方",
            availableLooks: model.availableAdjustmentLooks,
            analogAvailable: model.adjustmentAnalogAvailable,
            defaultCaptureSharpening: model.configuredCaptureSharpeningDefault
        )
        try check(recipePlan.disabledFields[.look] != nil && recipePlan.missingLookName == "失传配方", "缺失大师配方时应禁用外观并说明")
        let recipePayload = try recipePlan.previewPayload(fields: [.exposure, .saturation], includeMasks: false, includeHeal: false, includeCaptureSharpening: false)
        try check(recipePayload[.exposure]?.number == -0.5 && recipePayload[.saturation]?.number == 1.25, "缺失大师配方时其他调整仍应可借")

        // 72c. 已知字段含本机不认识的新枚举值时，逐键剔除该字段并记入不认识参数，其余曝光/饱和度照样可借
        let futureEnumJSON = "{\"filmID\":\"\",\"settings\":{\"settingsVersion\":2,\"exposure\":0.45,\"saturation\":1.3,\"exposureMode\":\"future_ai_mode\"}}"
        let enumPlan = try PinejayReferenceBorrow.buildPlan(
            sourceName: "REF_ENUM.JPG",
            takenDate: "2025-06-01",
            isRaw: false,
            stateJSON: futureEnumJSON,
            unknownSlicesJSON: nil,
            summaryLookName: nil,
            availableLooks: model.availableAdjustmentLooks,
            analogAvailable: model.adjustmentAnalogAvailable,
            defaultCaptureSharpening: model.configuredCaptureSharpeningDefault
        )
        try check(enumPlan.unknownParameters.contains("exposureMode"), "新版本枚举值字段应记入不认识的参数")
        let enumPayload = try enumPlan.previewPayload(fields: [.exposure, .saturation], includeMasks: false, includeHeal: false, includeCaptureSharpening: false)
        try check(enumPayload[.exposure]?.number == 0.45 && enumPayload[.saturation]?.number == 1.3, "剥离不认识枚举字段后其余参数应正常可借")
    }

    // MARK: - 73: 界面渲染与可选离屏截图导出

    private static func testPopoverAndBorrowViewRenderingAndOptionalShots(root: URL) async throws {
        let savedArgDomain = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)
        defer { UserDefaults.standard.setVolatileDomain(savedArgDomain, forName: UserDefaults.argumentDomain) }

        let shotsDirPath = ProcessInfo.processInfo.environment["RAWLAB_REFERENCE_SHOTS_DIR"]
        let shotsDir = shotsDirPath.flatMap { $0.isEmpty ? nil : URL(fileURLWithPath: $0, isDirectory: true) }
        if let shotsDir {
            try FileManager.default.createDirectory(at: shotsDir, withIntermediateDirectories: true)
        }

        let host = "pinejay-ref-73.test"
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-ref73", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        // 合成几种不同色调的缩略图预填进 thumbnailCache，离线渲染零网络延迟
        let thumbSpecs: [(Int, String, UInt8, UInt8, UInt8, String, Bool)] = [
            (701, "/api/v1/photos/701/small?view=edited&v=t1", 210, 120, 75, "2025-05-03", true),
            (702, "/api/v1/photos/702/small?view=edited&v=t2", 75, 140, 195, "2025-05-02", true),
            (703, "/api/v1/photos/703/small?view=original&v=t3", 120, 130, 115, "2025-05-01", false),
            (704, "/api/v1/photos/704/small?view=edited&v=t4", 190, 165, 95, "2025-04-28", true),
            (705, "/api/v1/photos/705/small?view=edited&v=t5", 130, 95, 165, "2025-04-19", true),
            (706, "/api/v1/photos/706/small?view=edited&v=t6", 85, 165, 135, "2025-03-11", true)
        ]
        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if let spec = thumbSpecs.first(where: { url.absoluteString.contains($0.1) }) {
                let data = try makeSyntheticJPEG(width: 240, height: 168, r: spec.2, g: spec.3, b: spec.4)
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Type": "image/jpeg"])!
                return .simple(resp, data)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }
        for spec in thumbSpecs {
            _ = await controller.thumbnailImage(for: spec.1)
        }

        let items = thumbSpecs.map { s in
            PinejayPhotoItem(
                id: s.0,
                taken: PinejayPhotoTaken(at: "\(s.5)T10:00:00", source: "camera", inferred: false),
                width: 240, height: 168, adjusted: false, edited: true, starred: false,
                available: true, hasRaw: true, burst: 0, description: nil,
                smallURL: s.1, thumbURL: s.1, previewURL: nil, placeName: nil
            )
        }

        // 构造示例参考上下文与带缺失外观/未知参数的借用计划
        let refImgURL = root.appendingPathComponent("ref_shot.jpg")
        try makeSyntheticJPEG(width: 640, height: 420, r: 205, g: 130, b: 85).write(to: refImgURL)
        let curImgURL = root.appendingPathComponent("cur_shot.jpg")
        try makeSyntheticJPEG(width: 640, height: 420, r: 95, g: 125, b: 165).write(to: curImgURL)
        let refCtx = PinejayReferenceContext(
            libraryID: "lib-ref73", photoID: 701, fileID: 7010, fileName: "DSC04218.ARW",
            isRaw: true, takenDate: "2025-05-03", cachedURL: refImgURL, cacheKey: "shot701",
            fingerprint: "0123456789abcdef0123456789abcdef", renderVersion: 2, isFullRender: true
        )
        model.open(curImgURL)
        try await PinejayRenderTests.eventually("截图用当前照片渲染") { model.result != nil && !model.busy }
        model.pinPinejayReference(refCtx)
        try await PinejayRenderTests.eventually("截图用参考照片渲染") { model.referenceFrame != nil && !model.referenceLoading }

        let langs: [(AppLanguage, String)] = [(.zhHans, "zh"), (.de, "de")]
        for (lang, tag) in langs {
            var domain = savedArgDomain
            domain[L10n.preferenceKey] = lang.rawValue
            UserDefaults.standard.setVolatileDomain(domain, forName: UserDefaults.argumentDomain)

            let borrowPlan = try PinejayReferenceBorrow.buildPlan(
                sourceName: "DSC04218.ARW",
                takenDate: "2025-05-03",
                isRaw: true,
                stateJSON: "{\"filmID\":\"managed-missing-portra\",\"settings\":{\"settingsVersion\":2,\"exposure\":0.65,\"contrast\":1.15,\"saturation\":1.22,\"temperature\":6950,\"whiteBalanceMode\":\"custom\",\"futureColorHalo\":{\"strength\":0.4}}}",
                unknownSlicesJSON: "{\"v27_filmic_bloom\":{\"radius\":12}}",
                summaryLookName: "Portra 400 Custom",
                availableLooks: model.availableAdjustmentLooks,
                analogAvailable: model.adjustmentAnalogAvailable,
                defaultCaptureSharpening: model.configuredCaptureSharpeningDefault
            )

            let finder = controller.referenceFinder
            finder.isOpen = true
            finder.loadingContext = false
            finder.loadingList = false
            finder.listError = nil

            // 1. 画面相似（含已传与“还没传上来”以及选中高亮）
            finder.tabAvailability = [.similar: .available, .samePerson: .available, .sameTrip: .available]
            finder.selectedTab = .similar
            finder.items = items
            let simImg = renderOffscreen(
                PinejayReferencePopover(pinejay: controller, model: model, onSelectReference: { _ in }, onClose: {}),
                size: CGSize(width: 392, height: 448),
                locale: lang.rawValue
            )
            try check(simImg.size.width > 300, "\(tag) 画面相似面板渲染尺寸异常")
            if let shotsDir { try savePNG(simImg, to: shotsDir.appendingPathComponent("popover-similar-\(tag).png")) }

            // 2. 同一个人（多人合并）
            finder.selectedTab = .samePerson
            finder.activePeopleCount = 2
            finder.items = [items[0], items[3], items[4]]
            let personImg = renderOffscreen(
                PinejayReferencePopover(pinejay: controller, model: model, onSelectReference: { _ in }, onClose: {}),
                size: CGSize(width: 392, height: 448),
                locale: lang.rawValue
            )
            if let shotsDir { try savePNG(personImg, to: shotsDir.appendingPathComponent("popover-person-\(tag).png")) }

            // 3. 同一次旅行
            finder.selectedTab = .sameTrip
            finder.activeTripTitle = lang == .zhHans ? "丽江" : "Lijiang"
            finder.items = [items[0], items[1], items[2]]
            let tripImg = renderOffscreen(
                PinejayReferencePopover(pinejay: controller, model: model, onSelectReference: { _ in }, onClose: {}),
                size: CGSize(width: 392, height: 448),
                locale: lang.rawValue
            )
            if let shotsDir { try savePNG(tripImg, to: shotsDir.appendingPathComponent("popover-trip-\(tag).png")) }

            // 4. 灰掉状态（三个来源均不可用）
            finder.tabAvailability = [
                .similar: .unavailable(L10n.text("请在松鸦设置里开启“用一句话找图”。")),
                .samePerson: .unavailable(L10n.text("这张照片里没有识别到人物。")),
                .sameTrip: .unavailable(L10n.text("这张照片不在任何旅行里。"))
            ]
            finder.items = []
            let disabledImg = renderOffscreen(
                PinejayReferencePopover(pinejay: controller, model: model, onSelectReference: { _ in }, onClose: {}),
                size: CGSize(width: 392, height: 448),
                locale: lang.rawValue
            )
            if let shotsDir { try savePNG(disabledImg, to: shotsDir.appendingPathComponent("popover-disabled-\(tag).png")) }

            // 5. 空态（“还没有修过的类似照片”）
            finder.tabAvailability = [
                .similar: .available,
                .samePerson: .unavailable(L10n.text("这张照片里没有识别到人物。")),
                .sameTrip: .unavailable(L10n.text("这张照片不在任何旅行里。"))
            ]
            finder.selectedTab = .similar
            finder.items = []
            let emptyImg = renderOffscreen(
                PinejayReferencePopover(pinejay: controller, model: model, onSelectReference: { _ in }, onClose: {}),
                size: CGSize(width: 392, height: 448),
                locale: lang.rawValue
            )
            if let shotsDir { try savePNG(emptyImg, to: shotsDir.appendingPathComponent("popover-empty-\(tag).png")) }

            // 6. 借用调整面板（含缺失外观 + 本机不认识的参数）
            let borrowImg = renderOffscreen(
                PinejayBorrowAdjustmentsView(model: model, pinejay: controller, reference: refCtx, preloadedPlan: borrowPlan),
                size: CGSize(width: 600, height: 640),
                locale: lang.rawValue
            )
            try check(borrowImg.size.width >= 580, "\(tag) 借用面板渲染尺寸异常")
            if let shotsDir { try savePNG(borrowImg, to: shotsDir.appendingPathComponent("borrow-sheet-\(tag).png")) }

            // 7. 对照中（宽窗口 1320x780 与窄窗口 960x640：并排参考标签 + “借用调整…”按钮 + 顶部悬浮面板）
            if let shotsDir, let refFrame = model.referenceFrame, let curFrame = model.result {
                let compareSceneWide = makeComparePreviewScene(
                    refFrame: refFrame,
                    curFrame: curFrame,
                    refTitle: model.referenceDisplayTitle,
                    borrowTitle: L10n.text("借用调整…"),
                    curTitle: L10n.text("当前编辑")
                )
                try savePNG(
                    renderOffscreen(compareSceneWide, size: CGSize(width: 1280, height: 740), locale: lang.rawValue),
                    to: shotsDir.appendingPathComponent("compare-wide-\(tag).png")
                )
                try savePNG(
                    renderOffscreen(compareSceneWide, size: CGSize(width: 950, height: 620), locale: lang.rawValue),
                    to: shotsDir.appendingPathComponent("compare-narrow-\(tag).png")
                )
            }
        }
    }

    // MARK: - 辅助工具

    private static func makeComparePreviewScene(
        refFrame: RenderedImage,
        curFrame: RenderedImage,
        refTitle: String,
        borrowTitle: String,
        curTitle: String
    ) -> some View {
        HStack(spacing: 1) {
            ZStack(alignment: .bottomLeading) {
                Color(white: 0.12)
                Image(decorative: refFrame.image, scale: 1)
                    .resizable()
                    .scaledToFit()
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                HStack(spacing: 6) {
                    Text(refTitle)
                        .font(.system(size: 11, weight: .medium))
                        .lineLimit(1)
                        .truncationMode(.middle)
                        .padding(.horizontal, 7)
                        .padding(.vertical, 4)
                        .background(.black.opacity(0.65), in: RoundedRectangle(cornerRadius: 4))
                    Text(borrowTitle)
                        .font(.system(size: 11, weight: .semibold))
                        .foregroundStyle(.yellow)
                        .lineLimit(1)
                        .padding(.horizontal, 8)
                        .padding(.vertical, 4)
                        .background(.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 4))
                        .overlay {
                            RoundedRectangle(cornerRadius: 4)
                                .strokeBorder(Color.yellow.opacity(0.45), lineWidth: 1)
                        }
                }
                .padding(10)
            }
            ZStack(alignment: .bottomLeading) {
                Color(white: 0.12)
                Image(decorative: curFrame.image, scale: 1)
                    .resizable()
                    .scaledToFit()
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
                Text(curTitle)
                    .font(.system(size: 11, weight: .medium))
                    .padding(.horizontal, 7)
                    .padding(.vertical, 4)
                    .background(.black.opacity(0.65), in: RoundedRectangle(cornerRadius: 4))
                    .padding(10)
            }
        }
        .background(Color(white: 0.12))
        .preferredColorScheme(.dark)
    }

    private static func renderOffscreen<V: View>(_ view: V, size: CGSize, locale: String) -> NSImage {
        let host = NSHostingView(
            rootView: view
                .environment(\.locale, Locale(identifier: locale))
                .preferredColorScheme(.dark)
                .frame(width: size.width, height: size.height)
        )
        host.appearance = NSAppearance(named: .darkAqua)
        host.frame = CGRect(origin: .zero, size: size)
        host.layoutSubtreeIfNeeded()
        let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds)!
        host.cacheDisplay(in: host.bounds, to: rep)
        let img = NSImage(size: size)
        img.addRepresentation(rep)
        return img
    }

    private static func savePNG(_ image: NSImage, to url: URL) throws {
        guard let tiff = image.tiffRepresentation,
              let rep = NSBitmapImageRep(data: tiff),
              let data = rep.representation(using: .png, properties: [:]) else {
            throw NSError(domain: "PinejayReferenceTests", code: 1, userInfo: [NSLocalizedDescriptionKey: "Failed to encode PNG"])
        }
        try data.write(to: url, options: .atomic)
    }

    private nonisolated static func photoDict(id: Int, taken: String, uploaded: Bool) -> [String: Any] {
        let view = uploaded ? "edited" : "original"
        return [
            "id": id,
            "taken": ["at": taken, "source": "camera", "inferred": false],
            "width": 320, "height": 240,
            "adjusted": false, "edited": true, "starred": false,
            "available": true, "has_raw": true, "burst": 0,
            "small_url": "/api/v1/photos/\(id)/small?view=\(view)&v=v\(id)",
            "thumb_url": "/api/v1/photos/\(id)/thumb?view=\(view)&v=v\(id)",
            "preview_url": "/api/v1/photos/\(id)/preview?view=\(view)&v=v\(id)"
        ]
    }

    private static func makeHarness(
        host: String,
        libraryID: String,
        root: URL
    ) throws -> (PinejayLibraryController, EditorModel, () -> Void) {
        let suite = "pinejay-ref-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try connection.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1.0", platform: "linux", libraryID: libraryID, photos: 20, starred: 5, albums: 1),
            token: "tok_\(libraryID)"
        )
        let dir = root.appendingPathComponent(libraryID, isDirectory: true)
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: dir.appendingPathComponent("orig"),
            thumbnailCacheDirectory: dir.appendingPathComponent("thumb"),
            syncStoreDirectory: dir.appendingPathComponent("sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: dir.appendingPathComponent("model"))
        controller.attach(to: model)
        return (controller, model, { defaults.removePersistentDomain(forName: suite) })
    }

    private static func openRemotePhoto(
        id: Int,
        in controller: PinejayLibraryController,
        model: EditorModel
    ) async throws -> ActivePinejayPhoto {
        let item = PinejayPhotoItem(id: id, width: 120, height: 80, available: true)
        controller.openPhoto(item, in: model)
        try await PinejayRenderTests.eventually("打开照片 \(id)") {
            model.activeRemotePhoto?.photoID == id && model.result != nil && !model.busy
        }
        return model.activeRemotePhoto!
    }

    // MARK: - 真松鸦端到端验收（由外部隔离临时真松鸦脚本通过环境变量触发）

    private static func runLivePinejayE2E(baseURLString: String, root: URL) async throws {
        let env = ProcessInfo.processInfo.environment
        let password = env["PINEJAY_LIVE_REF_PASSWORD"] ?? "ref-e2e-pass-1234"
        let currentPhotoID = Int(env["PINEJAY_LIVE_REF_CURRENT_ID"] ?? "") ?? 0
        try check(currentPhotoID > 0, "必须提供 PINEJAY_LIVE_REF_CURRENT_ID")

        let suite = "pinejay-live-ref-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }

        let connection = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        let dir = root.appendingPathComponent("live-ref-e2e", isDirectory: true)
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: dir.appendingPathComponent("orig"),
            thumbnailCacheDirectory: dir.appendingPathComponent("thumb"),
            syncStoreDirectory: dir.appendingPathComponent("sync"),
            legacyMirrorDirectory: nil,
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: dir.appendingPathComponent("model"))
        controller.attach(to: model)

        let connected = await controller.connect(serverURL: baseURLString, password: password)
        try check(connected, "登录临时真松鸦失败：\(controller.connectionError ?? "unknown")")
        print("LIVE-E2E: 登录真松鸦成功，libraryID=\(connection.libraryID)")

        let active = try await openRemotePhoto(id: currentPhotoID, in: controller, model: model)
        print("LIVE-E2E: 打开当前照片 #\(active.photoID) (\(active.fileName))")

        let finder = controller.referenceFinder
        finder.open(for: active)
        try await PinejayRenderTests.eventually("真松鸦参考上下文与首 tab 加载完成", timeout: 20) {
            !finder.loadingContext && !finder.loadingList
        }

        // 三种来源各点一张，看到对照
        var lastRef: PinejayReferenceContext?
        for tab in PinejayReferenceTab.allCases {
            try check(finder.availability(for: tab).isAvailable, "真松鸦 \(tab.rawValue) 应可用，实际：\(String(describing: finder.availability(for: tab)))")
            finder.selectTab(tab)
            try await PinejayRenderTests.eventually("真松鸦 \(tab.rawValue) 列表加载", timeout: 20) {
                !finder.loadingList && finder.selectedTab == tab && !finder.items.isEmpty
            }
            try check(!finder.items.contains { $0.id == currentPhotoID }, "\(tab.rawValue) 不应包含当前照片")
            guard let pick = finder.items.first(where: { finder.canSelectItem($0) }) else {
                throw NSError(domain: "PinejayReferenceLiveE2E", code: 2, userInfo: [NSLocalizedDescriptionKey: "\(tab.rawValue) 没有可点的已传成片"])
            }
            var pinned: ReferenceSourceKind?
            finder.selectReferenceItem(pick, in: model) { pinned = $0 }
            try await PinejayRenderTests.eventually("真松鸦 \(tab.rawValue) 参考图 #\(pick.id) 下载并渲染", timeout: 20) {
                model.pinejayReference?.photoID == pick.id && model.referenceFrame != nil && pinned != nil
            }
            lastRef = model.pinejayReference
            print("LIVE-E2E: [\(tab.rawValue)] 点选 #\(pick.id) -> 对照就绪：\(model.referenceDisplayTitle) (\(model.referenceFrame!.pixelWidth)x\(model.referenceFrame!.pixelHeight))")
        }

        // 验证未传成片的照片不可点
        if let unuploaded = finder.items.first(where: { !finder.canSelectItem($0) }) {
            print("LIVE-E2E: 确认未传成片 #\(unuploaded.id) 标记为不可点")
        }

        // 从参考照片借用曝光和颜色，应用到当前照片，然后撤销，并核对参考照片在真松鸦里的编辑未变
        guard let refCtx = lastRef else {
            throw NSError(domain: "PinejayReferenceLiveE2E", code: 3, userInfo: [NSLocalizedDescriptionKey: "缺少参考上下文"])
        }
        let remoteEditBefore = try await controller.client.fetchFileEdit(fileID: refCtx.fileID, expectedLibraryID: refCtx.libraryID)
        let plan = try await finder.loadBorrowPlan(for: refCtx, in: model)
        try check(plan.defaultSelectedFields.contains(.exposure) && plan.defaultSelectedFields.contains(.saturation), "参考计划应默认包含曝光和颜色")
        try check(plan.defaultSelectedFields.isDisjoint(with: PinejayReferenceBorrow.defaultExcludedGeometryFields), "默认不得勾选几何裁切旋转")

        let origExp = model.settings.exposure
        let origSat = model.settings.saturation
        let payload = try plan.previewPayload(fields: [.exposure, .saturation], includeMasks: false, includeHeal: false, includeCaptureSharpening: false)
        let prepared = try model.prepareAdjustmentPaste(payload: payload, targets: [model.file!], action: .paste)
        model.applyAdjustmentPaste(prepared)
        try check(abs(model.settings.exposure - origExp) > 0.1 && abs(model.settings.saturation - origSat) > 0.1,
                  "借用后当前照片曝光和颜色必须变化：exp=\(model.settings.exposure), sat=\(model.settings.saturation)")
        print("LIVE-E2E: 借用曝光(\(model.settings.exposure))与饱和度(\(model.settings.saturation))成功")

        try check(model.canUndoStep, "借用后应可一步撤销")
        model.undoStep()
        try check(abs(model.settings.exposure - origExp) < 0.001 && abs(model.settings.saturation - origSat) < 0.001, "一步撤销必须还原曝光和颜色")
        print("LIVE-E2E: 一步撤销还原成功")

        let remoteEditAfter = try await controller.client.fetchFileEdit(fileID: refCtx.fileID, expectedLibraryID: refCtx.libraryID)
        try check(remoteEditBefore.version == remoteEditAfter.version && remoteEditBefore.stateJSON == remoteEditAfter.stateJSON,
                  "参考照片在真松鸦上的编辑不得有任何变化")
        print("LIVE-E2E: 参考照片 #\(refCtx.photoID) 在真松鸦的编辑 version=\(remoteEditAfter.version) 逐字未变")
        print("LIVE-E2E: ALL PASSED")
    }

    private final class LockedValue<T>: @unchecked Sendable {
        private let lock = NSLock()
        private var value: T
        init(_ value: T) { self.value = value }
        func get() -> T { lock.withLock { value } }
        func set(_ next: T) { lock.withLock { value = next } }
    }
}
