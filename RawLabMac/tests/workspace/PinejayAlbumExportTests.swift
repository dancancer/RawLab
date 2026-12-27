import AppKit
import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import SwiftUI
import UniformTypeIdentifiers

/// 按松鸦相册批量出成片自动化测试（Groups 74–81）与离屏中/德文截图生成。
@MainActor
enum PinejayAlbumExportTests {

    static func runAll(root: URL) async throws {
        try await testGroup74PagingCountsEditedOnlyVideoAndOptions(root: root)
        print("PASS: 74. 相册分页取全去重、只导修过计数、视频跳过与选项记忆")

        try await testGroup75LocalUnsyncedEditPriorityAndHumanErrors(root: root)
        print("PASS: 75. 本机未传编辑优先与各类失败人话原因（缺失外观名/新版编辑/权限/离线）")

        try await testGroup76TinyCacheLimitStreamingAndProtection(root: root)
        print("PASS: 76. 极小缓存上限整本导完、保护在用与未传原图、不一次全下")

        try await testGroup77StopNoTempLeftDiskFullAndSingleTaskGuard(root: root)
        print("PASS: 77. 停止后无半张图、剩余标没做、磁盘不够整批停与单任务互斥")

        try await testGroup78RetryFailedOnlyAndTransientNetworkRecovery(root: root)
        print("PASS: 78. 只重试失败项与网络断一次自动恢复")

        try await testGroup79SessionExpiredAndLibrarySwitchResume(root: root)
        print("PASS: 79. 会话过期与换库暂停、重登原图库后接着做剩下的")

        try await testGroup80TakenTimeLosslessWriteInferredAndGPSAndDuplicates(root: root)
        print("PASS: 80. 校正拍摄时间无损写入（像素/ICC/HDR增益图不变）、推测时间与地点不写、TIFF降级说明与重名规则")

        try await testGroup81YieldToSliderUploaderQueueAndOffscreenScreenshots(root: root)
        print("PASS: 81. 拖滑块让路、回传成品图排在导出后面与中/德文离屏截图")
    }

    // MARK: - Group 74: 分页取全去重、只导修过的数量、视频跳过与选项持久化

    private static func testGroup74PagingCountsEditedOnlyVideoAndOptions(root: URL) async throws {
        let host = "pinejay-ae74.local"
        let server = AlbumExportFakeServer(host: host, libraryID: "lib-ae74", root: root)
        defer { server.close() }

        let p1 = try server.addPhoto(1, name: "IMG_001.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 80), edited: true)
        let p2 = try server.addPhoto(2, name: "IMG_002.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 110), edited: false)
        let p3 = try server.addPhoto(3, name: "IMG_003.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 140), edited: true)
        let p4 = try server.addPhoto(4, name: "VID_004.MP4", bytes: Data(repeating: 0x2A, count: 128), edited: false, isVideo: true)
        let p5 = try server.addPhoto(5, name: "IMG_005.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 170), edited: false)
        try server.setEdit(p1, exposure: 0.6)
        try server.setEdit(p3, exposure: -0.4)
        // 故意在分页里重复塞入 p1，验证同一张照片不会导两份
        server.setAlbum(10, title: "京都秋日", photoIDs: [p1.id, p2.id, p3.id, p1.id, p4.id, p5.id])

        let harness = try makeHarness(host: host, libraryID: "lib-ae74", root: root.appendingPathComponent("g74"))
        defer { harness.cleanup() }
        let exporter = harness.controller.albumExport
        exporter.pageSize = 2 // 强制多页拉取
        exporter.foregroundQuietDelay = 0.01

        // p5 在松鸦上未修，但本机 outbox 有未上传的编辑 -> 计数里必须算入“已修”
        var adj5 = Adjustments()
        adj5.exposure = 1.1
        let state5 = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj5, filmID: ""))
        _ = harness.controller.syncStore.enqueueOutbox(
            libraryID: "lib-ae74", fingerprint: p5.fingerprint, op: .put,
            stateJSON: state5, unknownSlicesJSON: nil, summary: nil, photoID: p5.id
        )

        exporter.open(for: .album(id: 10, title: "京都秋日", totalHint: 6, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()

        try check(exporter.catalogTotalCount == 5, "去重后应共 5 项（含 1 段视频），实际 \(exporter.catalogTotalCount)")
        try check(exporter.catalogPhotoCount == 4, "去重后应有 4 张照片，实际 \(exporter.catalogPhotoCount)")
        try check(exporter.catalogVideoCount == 1, "应有 1 段视频，实际 \(exporter.catalogVideoCount)")
        try check(exporter.catalogEditedPhotoCount == 3, "已修应为 3 张（含本机未传的 p5），实际 \(exporter.catalogEditedPhotoCount)")
        try check(exporter.catalogUneditedPhotoCount == 1, "未修应为 1 张（p2），实际 \(exporter.catalogUneditedPhotoCount)")
        try check(exporter.options.editedOnly == true, "只导修过的默认应开启")
        try check(exporter.plannedExportPhotoCount == 3, "开启只导修过的应计划导出 3 张")

        let outDir = root.appendingPathComponent("g74-out", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)
        exporter.options.outputDirectory = outDir
        exporter.options.longEdge = 1600
        exporter.options.jpegQuality = 88
        exporter.options.includeLocation = true

        // 验证选项持久化（新建控制器读同一套 defaults 应记住上次选的）
        let reloaded = PinejayAlbumExportOptions.load(from: harness.defaults)
        try check(reloaded.outputDirectory?.path == outDir.path, "应记住上次选的输出文件夹")
        try check(reloaded.longEdge == 1600 && reloaded.jpegQuality == 88 && reloaded.includeLocation, "应记住尺寸/质量/位置选项")

        try check(exporter.startExport(), "应成功开始导出")
        await exporter.waitForCompletion()

        try check(exporter.phase == .completed, "应正常完成，实际 \(exporter.phase)")
        try check(exporter.succeededCount == 3, "只导修过的应成功 3 张，实际 \(exporter.succeededCount)")
        try check(exporter.skippedVideoCount == 1, "视频应跳过 1 段，实际 \(exporter.skippedVideoCount)")
        try check(exporter.failedCount == 0, "不应有失败，实际 \(exporter.failedCount)")
        let videoItem = exporter.items.first { $0.id == p4.id }
        try check(videoItem?.status == .skippedVideo && videoItem?.status.title == L10n.text("视频，已跳过"), "视频应单记一行“视频，已跳过”")

        // 关掉“只导修过的”再导出到新目录：4 张照片全部按各自编辑/默认效果导出
        let outDirAll = root.appendingPathComponent("g74-out-all", isDirectory: true)
        try FileManager.default.createDirectory(at: outDirAll, withIntermediateDirectories: true)
        exporter.open(for: .album(id: 10, title: "京都秋日", totalHint: 6, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.editedOnly = false
        exporter.options.outputDirectory = outDirAll
        try check(exporter.plannedExportPhotoCount == 4, "关掉只导修过的应计划导出全部 4 张照片")
        try check(exporter.startExport(), "应成功开始全部导出")
        await exporter.waitForCompletion()
        try check(exporter.succeededCount == 4 && exporter.skippedVideoCount == 1, "全部导出应完成 4 张照片 + 跳过 1 段视频")
    }

    // MARK: - Group 75: 本机未传编辑优先 + 缺失外观名 / 新版编辑 / 403 / 503 人话原因

    private static func testGroup75LocalUnsyncedEditPriorityAndHumanErrors(root: URL) async throws {
        let host = "pinejay-ae75.local"
        let server = AlbumExportFakeServer(host: host, libraryID: "lib-ae75", root: root)
        defer { server.close() }

        let pLocal = try server.addPhoto(11, name: "LOCAL_NEW.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 80), edited: true)
        let pMissingLook = try server.addPhoto(12, name: "NO_LOOK.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 105), edited: true)
        let pNewer = try server.addPhoto(13, name: "FUTURE.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 130), edited: true)
        let pForbidden = try server.addPhoto(14, name: "PRIVATE.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 155), edited: true)
        let pOffline = try server.addPhoto(15, name: "OFFLINE.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 180), edited: true, available: false)

        // 松鸦上是旧版（曝光 -2.0），本机 outbox 是新版（曝光 +2.0）
        try server.setEdit(pLocal, exposure: -2.0)
        // 缺失外观文件
        try server.setEdit(pMissingLook, exposure: 0.2, filmID: "custom:KodakPortra800.cube")
        // 来自更新版本 RawLab 的必需特性
        try server.setEdit(pNewer, exposure: 0.0, requiredFeatures: ["future_hdr_v99"])
        server.setForbidden(photoID: pForbidden.id)
        server.setAlbum(20, title: "排错相册", photoIDs: [pLocal.id, pMissingLook.id, pNewer.id, pForbidden.id, pOffline.id])

        let harness = try makeHarness(host: host, libraryID: "lib-ae75", root: root.appendingPathComponent("g75"))
        defer { harness.cleanup() }
        let exporter = harness.controller.albumExport
        exporter.foregroundQuietDelay = 0.01

        // 写入本机未上传的新编辑（曝光 +2.0）
        var localAdj = Adjustments()
        localAdj.exposure = 2.0
        let localJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: localAdj, filmID: ""))
        _ = harness.controller.syncStore.enqueueOutbox(
            libraryID: "lib-ae75", fingerprint: pLocal.fingerprint, op: .put,
            stateJSON: localJSON, unknownSlicesJSON: nil, summary: nil, photoID: pLocal.id
        )

        let seenExposureBox = TestSyncBox<Double?>(nil)
        let defaultRender = exporter.renderOperation
        exporter.renderOperation = { req, token in
            if req.original.lastPathComponent.contains(pLocal.fingerprint) {
                seenExposureBox.set(req.usesDefaultSettings ? nil : req.state.settings.exposure)
            }
            return try defaultRender(req, token)
        }

        let outDir = root.appendingPathComponent("g75-out", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)
        exporter.open(for: .album(id: 20, title: "排错相册", totalHint: 5, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.outputDirectory = outDir
        try check(exporter.startExport(), "应开始导出")
        await exporter.waitForCompletion()

        let seenExposureForLocal = seenExposureBox.get()
        try check(seenExposureForLocal != nil && abs(seenExposureForLocal! - 2.0) < 0.001,
                  "必须优先使用本机未传的编辑（+2.0），实际 \(String(describing: seenExposureForLocal))")

        func failReason(_ id: Int) -> String? {
            if case .failed(let r) = exporter.items.first(where: { $0.id == id })?.status { return r }
            return nil
        }
        let lookReason = failReason(pMissingLook.id) ?? ""
        try check(lookReason.contains("KodakPortra800.cube"), "缺失外观必须写出外观文件名，实际：\(lookReason)")
        let newerReason = failReason(pNewer.id) ?? ""
        try check(newerReason.contains("更新版本"), "新版编辑原因应说清楚，实际：\(newerReason)")
        let forbReason = failReason(pForbidden.id) ?? ""
        try check(forbReason.contains("权限"), "403 应报没有权限，实际：\(forbReason)")
        let offReason = failReason(pOffline.id) ?? ""
        try check(offReason.contains("硬盘"), "离线文件夹应报硬盘没接上，实际：\(offReason)")
    }

    // MARK: - Group 76: 极小缓存上限整本导完 + 保护未传原图 + 不一次全下

    private static func testGroup76TinyCacheLimitStreamingAndProtection(root: URL) async throws {
        let host = "pinejay-ae76.local"
        let server = AlbumExportFakeServer(host: host, libraryID: "lib-ae76", root: root)
        defer { server.close() }

        // 每张图大于 10 KB，缓存上限仅设 18 KB（只够装 1 张，装不下 2 张），共 5 张
        var ids: [Int] = []
        var photos: [AlbumExportFakeServer.Photo] = []
        for i in 1...5 {
            let jpg = try makeTaggedJPEG(width: 240, height: 180, shade: UInt8(40 + i * 35))
            let p = try server.addPhoto(i, name: "STREAM_\(i).JPG", bytes: jpg, edited: true)
            try server.setEdit(p, exposure: 0.25)
            ids.append(p.id)
            photos.append(p)
        }
        server.setAlbum(30, title: "大相册小缓存", photoIDs: ids)

        let harness = try makeHarness(host: host, libraryID: "lib-ae76", root: root.appendingPathComponent("g76"))
        defer { harness.cleanup() }
        // 把第一张标记为有本机未上传编辑，它的原图绝不能被后续淘汰掉
        var keepAdj = Adjustments(); keepAdj.exposure = 0.5
        let keepJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: keepAdj, filmID: ""))
        _ = harness.controller.syncStore.enqueueOutbox(
            libraryID: "lib-ae76", fingerprint: photos[0].fingerprint, op: .put,
            stateJSON: keepJSON, unknownSlicesJSON: nil, summary: nil, photoID: photos[0].id
        )

        // 缓存上限设为刚好 ~1.5 张图的大小
        let oneSize = Int64(photos[0].bytes.count)
        let tinyLimit = oneSize + oneSize / 2
        await harness.controller.originalCache.setLimitBytes(tinyLimit)

        let exporter = harness.controller.albumExport
        exporter.foregroundQuietDelay = 0.01
        let outDir = root.appendingPathComponent("g76-out", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

        // 核对导出过程中缓存目录里同时存在的文件数从未把 5 张一次下完
        let maxFilesBox = TestSyncBox<Int>(0)
        let defaultRender = exporter.renderOperation
        let cacheRoot = harness.controller.originalCache.rootDirectory
        exporter.renderOperation = { req, token in
            let libDir = cacheRoot.appendingPathComponent("lib-ae76", isDirectory: true)
            let count = ((try? FileManager.default.contentsOfDirectory(atPath: libDir.path)) ?? [])
                .filter { !$0.hasSuffix(".part") && !$0.hasSuffix(".etag") }.count
            maxFilesBox.update { if count > $0 { $0 = count } }
            return try defaultRender(req, token)
        }

        exporter.open(for: .album(id: 30, title: "大相册小缓存", totalHint: 5, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.outputDirectory = outDir
        try check(exporter.startExport(), "小缓存下应能开始导出")
        await exporter.waitForCompletion()

        try check(exporter.phase == .completed && exporter.succeededCount == 5,
                  "极小缓存上限也应整本导完 5 张，实际 phase=\(exporter.phase), ok=\(exporter.succeededCount)")
        let maxFilesInCache = maxFilesBox.get()
        try check(maxFilesInCache <= 3, "不能一次把整本 5 张全下完，实际同时缓存最多 \(maxFilesInCache) 张")
        let protectedStillThere = harness.controller.originalCache.hasCachedOriginal(
            libraryID: "lib-ae76", fingerprint: photos[0].fingerprint
        )
        try check(protectedStillThere, "本机未传编辑对应的原图绝不能被淘汰")
    }

    // MARK: - Group 77: 停止后无半张图 + 磁盘不够整批停 + 单任务互斥

    private static func testGroup77StopNoTempLeftDiskFullAndSingleTaskGuard(root: URL) async throws {
        let host = "pinejay-ae77.local"
        let server = AlbumExportFakeServer(host: host, libraryID: "lib-ae77", root: root)
        defer { server.close() }

        var ids: [Int] = []
        var photos: [AlbumExportFakeServer.Photo] = []
        for i in 1...4 {
            let p = try server.addPhoto(i, name: "STOP_\(i).JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: UInt8(60 + i * 30)), edited: true)
            try server.setEdit(p, exposure: 0.1)
            ids.append(p.id)
            photos.append(p)
        }
        server.setAlbum(40, title: "测试停止", photoIDs: ids)
        server.setAlbum(41, title: "另一本相册", photoIDs: [ids[0]])

        let harness = try makeHarness(host: host, libraryID: "lib-ae77", root: root.appendingPathComponent("g77"))
        defer { harness.cleanup() }
        let exporter = harness.controller.albumExport
        exporter.foregroundQuietDelay = 0.01

        let outDir = root.appendingPathComponent("g77-out", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

        let defaultRender = exporter.renderOperation
        let renderedCountBox = TestSyncBox<Int>(0)
        exporter.renderOperation = { req, token in
            let current = renderedCountBox.modify { $0 += 1; return $0 }
            if current == 2 {
                // 写入半截数据后停住，等外部点停止
                try Data(repeating: 0xAB, count: 64).write(to: req.output)
                Task { @MainActor in
                    // 趁正在导出时尝试打开第二本相册 -> 必须拦截并提示先等前一个
                    exporter.open(for: .album(id: 41, title: "另一本相册", totalHint: 1, isTodo: false, isAuto: false))
                    exporter.stopExport()
                }
                for _ in 0..<100 where !token.isCancelled {
                    Thread.sleep(forTimeInterval: 0.01)
                }
                throw RenderError.cancelled
            }
            return try defaultRender(req, token)
        }

        exporter.open(for: .album(id: 40, title: "测试停止", totalHint: 4, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.outputDirectory = outDir
        try check(exporter.startExport(), "应开始导出")
        await exporter.waitForCompletion()

        try check(exporter.phase == .stopped, "停止后应为 .stopped，实际 \(exporter.phase)")
        try check(exporter.succeededCount == 1, "已完成的 1 张应保留，实际 \(exporter.succeededCount)")
        try check(exporter.notDoneCount == 3, "剩下的 3 张应标没做，实际 \(exporter.notDoneCount)")
        try check(exporter.busyAlertMessage?.contains("测试停止") == true, "进行中打开第二本相册应提示先等前一个")
        let files = try FileManager.default.contentsOfDirectory(atPath: outDir.path)
        try check(!files.contains(where: { $0.hasPrefix(".rawlab-album-") }), "停止后绝不能留下半截临时文件：\(files)")
        try check(files.count == 1, "目录里应只有已完成的那 1 张成片，实际：\(files)")

        // 接着做剩下的 3 张：渲染第一张时下一张原图应已提前下好；上次退出留下的旧临时文件顺手清掉，刚写的不动
        let stale = outDir.appendingPathComponent(".rawlab-album-old.jpg"), fresh = outDir.appendingPathComponent(".rawlab-album-new.jpg")
        for file in [stale, fresh] { try Data([1]).write(to: file) }
        try FileManager.default.setAttributes([.modificationDate: Date(timeIntervalSinceNow: -7200)], ofItemAtPath: stale.path)
        _ = await harness.controller.originalCache.clearEvictable()
        let nextOriginal = harness.controller.originalCache.cacheURL(libraryID: "lib-ae77", fingerprint: photos[2].fingerprint, fileName: photos[2].name)
        let prefetchedBox = TestSyncBox<[Bool]>([])
        exporter.renderOperation = { req, token in
            if prefetchedBox.get().isEmpty {
                for _ in 0..<200 where !FileManager.default.fileExists(atPath: nextOriginal.path) { Thread.sleep(forTimeInterval: 0.01) }
            }
            prefetchedBox.update { $0.append(FileManager.default.fileExists(atPath: nextOriginal.path)) }
            return try defaultRender(req, token)
        }
        try check(exporter.resumeRemaining(), "停止后应能接着做剩下的")
        await exporter.waitForCompletion()
        try check(exporter.phase == .completed && exporter.succeededCount == 4, "接着做应把剩下的都导完，实际 \(exporter.succeededCount)")
        try check(prefetchedBox.get().first == true, "渲染当前这张时应已提前下好下一张")
        try check(!FileManager.default.fileExists(atPath: stale.path) && FileManager.default.fileExists(atPath: fresh.path), "只清掉一小时以前的临时文件")

        // 磁盘空间不够：整批立即停下来，不是一张张都报失败
        let outDirDisk = root.appendingPathComponent("g77-disk", isDirectory: true)
        try FileManager.default.createDirectory(at: outDirDisk, withIntermediateDirectories: true)
        exporter.renderOperation = defaultRender
        exporter.diskSpaceProvider = { _ in 1024 } // 仅剩 1 KB
        exporter.open(for: .album(id: 40, title: "测试停止", totalHint: 4, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.outputDirectory = outDirDisk
        _ = exporter.startExport()
        await exporter.waitForCompletion()
        if case .stoppedDiskFull(let reason) = exporter.phase {
            try check(reason.contains("磁盘空间不够"), "磁盘不够应说清楚，实际 \(reason)")
        } else {
            throw NSError(domain: "PinejayAlbumExportTests", code: 77, userInfo: [NSLocalizedDescriptionKey: "应进入 stoppedDiskFull，实际 \(exporter.phase)"])
        }
        try check(exporter.failedCount == 0, "磁盘不够不能一张张都报失败，实际 failed=\(exporter.failedCount)")
    }

    // MARK: - Group 78: 只重试失败项 + 网络断一次自动恢复

    private static func testGroup78RetryFailedOnlyAndTransientNetworkRecovery(root: URL) async throws {
        let host = "pinejay-ae78.local"
        let server = AlbumExportFakeServer(host: host, libraryID: "lib-ae78", root: root)
        defer { server.close() }

        let p1 = try server.addPhoto(1, name: "NET_1.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 90), edited: true)
        let p2 = try server.addPhoto(2, name: "NET_2.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 120), edited: true)
        let p3 = try server.addPhoto(3, name: "NET_3.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 150), edited: true)
        try server.setEdit(p1, exposure: 0.2)
        try server.setEdit(p2, exposure: 0.2)
        try server.setEdit(p3, exposure: 0.2)
        server.setAlbum(50, title: "网络测试", photoIDs: [p1.id, p2.id, p3.id])

        // p1 下载原图断网 1 次 -> 自动重试 1 次后恢复成功
        server.setTransientNetworkFailures(forPath: "/files/1/original", count: 1)
        // p2 下载原图首轮持续断网 -> 重试一次后仍不行记失败，接着做 p3
        server.setAlwaysNetworkFail(forPath: "/files/2/original", enabled: true)

        let harness = try makeHarness(host: host, libraryID: "lib-ae78", root: root.appendingPathComponent("g78"))
        defer { harness.cleanup() }
        let exporter = harness.controller.albumExport
        exporter.foregroundQuietDelay = 0.01
        exporter.networkRetryDelayNanoseconds = 30_000_000

        let outDir = root.appendingPathComponent("g78-out", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

        let renderedNamesBox = TestSyncBox<[String]>([])
        let defaultRender = exporter.renderOperation
        exporter.renderOperation = { req, token in
            renderedNamesBox.update { $0.append(req.original.lastPathComponent) }
            return try defaultRender(req, token)
        }

        exporter.open(for: .album(id: 50, title: "网络测试", totalHint: 3, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.outputDirectory = outDir
        try check(exporter.startExport(), "应开始导出")
        await exporter.waitForCompletion()

        try check(exporter.succeededCount == 2, "p1 自动恢复 + p3 正常应成功 2 张，实际 \(exporter.succeededCount)")
        try check(exporter.failedCount == 1, "p2 连续断两次应失败 1 张，实际 \(exporter.failedCount)")
        if case .failed(let r) = exporter.items.first(where: { $0.id == p2.id })?.status {
            try check(r.contains("网络"), "p2 失败原因应提及网络，实际 \(r)")
        } else {
            throw NSError(domain: "PinejayAlbumExportTests", code: 78, userInfo: [NSLocalizedDescriptionKey: "p2 应为失败状态"])
        }

        // 恢复 p2 网络，只重试失败的：只渲染 p2，绝不重导 p1/p3
        server.setAlwaysNetworkFail(forPath: "/files/2/original", enabled: false)
        renderedNamesBox.set([])
        try check(exporter.retryFailed(), "应允许只重试失败项")
        await exporter.waitForCompletion()

        try check(exporter.succeededCount == 3 && exporter.failedCount == 0, "重试后应全部 3 张完成")
        let retriedCount = renderedNamesBox.get().count
        try check(retriedCount == 1, "只重试失败的应只渲染 1 张，实际渲染了 \(retriedCount) 张")
    }

    // MARK: - Group 79: 会话过期与换库暂停、重登原图库后接着做剩下的

    private static func testGroup79SessionExpiredAndLibrarySwitchResume(root: URL) async throws {
        let host = "pinejay-ae79.local"
        let server = AlbumExportFakeServer(host: host, libraryID: "lib-ae79", root: root)
        defer { server.close() }

        let p1 = try server.addPhoto(1, name: "AUTH_1.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 90), edited: true)
        let p2 = try server.addPhoto(2, name: "AUTH_2.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 120), edited: true)
        let p3 = try server.addPhoto(3, name: "AUTH_3.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 150), edited: true)
        try server.setEdit(p1, exposure: 0.1)
        try server.setEdit(p2, exposure: 0.2)
        try server.setEdit(p3, exposure: 0.3)
        server.setAlbum(60, title: "重登继续", photoIDs: [p1.id, p2.id, p3.id])

        let harness = try makeHarness(host: host, libraryID: "lib-ae79", root: root.appendingPathComponent("g79"))
        defer { harness.cleanup() }
        // 第 1 张开始渲染后再让第 2 张遇到令牌过期 401，确保第 1 张落盘保留、第 2/3 张停下待重登
        let exporter = harness.controller.albumExport
        exporter.foregroundQuietDelay = 0.01
        let defaultRender = exporter.renderOperation
        let firstDoneBox = TestSyncBox<Bool>(false)
        exporter.renderOperation = { req, token in
            let out = try defaultRender(req, token)
            if firstDoneBox.modify({ let prev = $0; $0 = true; return !prev }) {
                server.setUnauthorizedOnce(forPath: "/photos/2")
                server.setUnauthorizedOnce(forPath: "/files/2/edit")
            }
            return out
        }

        let outDir = root.appendingPathComponent("g79-out", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

        exporter.open(for: .album(id: 60, title: "重登继续", totalHint: 3, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.outputDirectory = outDir
        try check(exporter.startExport(), "应开始导出")
        await exporter.waitForCompletion()

        if case .pausedAuthRequired(_, let canResume) = exporter.phase {
            try check(!canResume, "未重登前不可继续")
        } else {
            throw NSError(domain: "PinejayAlbumExportTests", code: 79, userInfo: [NSLocalizedDescriptionKey: "会话过期后应暂停，实际 \(exporter.phase)"])
        }
        try check(exporter.succeededCount == 1, "第 1 张完成后保留")
        try check(exporter.failedCount == 0, "会话过期不应记成单张失败")

        // 先尝试连接另一个图库 -> 不能接着做
        exporter.handleReconnected(libraryID: "lib-other")
        if case .pausedAuthRequired(_, let canResumeOther) = exporter.phase {
            try check(!canResumeOther, "换了另一个图库不应允许继续原相册")
        }

        // 重新登录回原图库 -> 可以接着做剩下的 2 张
        let reconnected = await harness.controller.connect(serverURL: "http://\(host):8080", password: "secret")
        try check(reconnected, "重新登录原图库应成功")
        if case .pausedAuthRequired(_, let canResumeSame) = exporter.phase {
            try check(canResumeSame, "重登原图库后应允许继续导出")
        } else {
            throw NSError(domain: "PinejayAlbumExportTests", code: 79, userInfo: [NSLocalizedDescriptionKey: "重登后应仍停在待续态等待点击继续"])
        }

        try check(exporter.resumeRemaining(), "应成功继续剩余导出")
        await exporter.waitForCompletion()
        try check(exporter.phase == .completed && exporter.succeededCount == 3,
                  "续导后应全部 3 张完成，实际 phase=\(exporter.phase), ok=\(exporter.succeededCount)")
    }

    // MARK: - Group 80: 校正时间无损写入、推测时间不写、推测地点不写、TIFF降级与重名

    private static func testGroup80TakenTimeLosslessWriteInferredAndGPSAndDuplicates(root: URL) async throws {
        let host = "pinejay-ae80.local"
        let server = AlbumExportFakeServer(host: host, libraryID: "lib-ae80", root: root)
        defer { server.close() }

        // 构造带原图 EXIF 时间（含不匹配 +08:00 时区偏移）与原图 GPS 的 JPEG，每张独立内容确保指纹唯一
        let jpgCorrected = try makeJPEGWithExifAndOffset(
            width: 96, height: 64, shade: 90,
            dto: "2024:01:02 03:04:05", offset: "+08:00", withGPS: true
        )
        let jpgInferred = try makeJPEGWithExifAndOffset(
            width: 96, height: 64, shade: 115,
            dto: "2024:01:02 03:04:05", offset: "+08:00", withGPS: true
        )
        let jpgNoGPS1 = try makeJPEGWithExifAndOffset(
            width: 96, height: 64, shade: 140,
            dto: "2024:01:02 03:04:05", offset: "+08:00", withGPS: false
        )
        let jpgNoGPS2 = try makeJPEGWithExifAndOffset(
            width: 96, height: 64, shade: 165,
            dto: "2024:01:02 03:04:05", offset: "+08:00", withGPS: false
        )

        // 1. manual, inferred=false -> 应写入新拍摄时间，去掉不匹配的 +08:00
        let pCorrected = try server.addPhoto(
            1, name: "TIME_FIX.JPG", bytes: jpgCorrected, edited: true,
            taken: PinejayPhotoTaken(at: "2025-07-20T18:45:10", source: "manual", inferred: false)
        )
        // 2. clock, inferred=true -> 不写，保持相机原时间 2024:01:02 03:04:05
        let pInferred = try server.addPhoto(
            2, name: "TIME_INF.JPG", bytes: jpgInferred, edited: true,
            taken: PinejayPhotoTaken(at: "2025-07-20T22:00:00", source: "clock", inferred: true)
        )
        // 3. 松鸦有推测地点（place_name + place.inferred=true），但原图没 GPS -> 绝不写 GPS！
        let pInferredPlace = try server.addPhoto(
            3, name: "NO_GPS.JPG", bytes: jpgNoGPS1, edited: true,
            taken: PinejayPhotoTaken(at: "2024-01-02T03:04:05", source: "camera", inferred: false),
            placeName: "东京"
        )
        // 4. 与 pCorrected 同文件名，验证重名自动添加序号 -1
        let pDupName = try server.addPhoto(
            4, name: "TIME_FIX.JPG", bytes: jpgNoGPS2, edited: true,
            taken: PinejayPhotoTaken(at: "2025-07-20T19:00:00", source: "manual", inferred: false)
        )
        try server.setEdit(pCorrected, exposure: 0.2)
        try server.setEdit(pInferred, exposure: 0.2)
        try server.setEdit(pInferredPlace, exposure: 0.2)
        try server.setEdit(pDupName, exposure: 0.2)
        server.setAlbum(70, title: "时间与地点", photoIDs: [pCorrected.id, pInferred.id, pInferredPlace.id, pDupName.id])

        let harness = try makeHarness(host: host, libraryID: "lib-ae80", root: root.appendingPathComponent("g80"))
        defer { harness.cleanup() }
        let exporter = harness.controller.albumExport
        exporter.foregroundQuietDelay = 0.01

        // 80a. 开“包含位置”导出 JPEG
        let outDirLocOn = root.appendingPathComponent("g80-loc-on", isDirectory: true)
        try FileManager.default.createDirectory(at: outDirLocOn, withIntermediateDirectories: true)
        exporter.open(for: .album(id: 70, title: "时间与地点", totalHint: 4, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.format = .jpeg
        exporter.options.adaptiveJPEG = false
        exporter.options.includeLocation = true
        exporter.options.outputDirectory = outDirLocOn
        try check(exporter.startExport(), "应开始导出 JPEG")
        await exporter.waitForCompletion()
        try check(exporter.succeededCount == 4, "4 张均应成功，实际 \(exporter.succeededCount)")

        func outputURL(for id: Int) throws -> URL {
            if case .succeeded(let url, _) = exporter.items.first(where: { $0.id == id })?.status { return url }
            throw NSError(domain: "PinejayAlbumExportTests", code: 80, userInfo: [NSLocalizedDescriptionKey: "未找到 \(id) 的输出"])
        }

        // 核对 pCorrected：写入了校正时间，去掉了不匹配时区偏移，原图 GPS 保留
        let props1 = readImageProperties(try outputURL(for: pCorrected.id))
        let exif1 = props1[kCGImagePropertyExifDictionary] as? [CFString: Any] ?? [:]
        try check((exif1[kCGImagePropertyExifDateTimeOriginal] as? String) == "2025:07:20 18:45:10",
                  "校正时间应写入 DateTimeOriginal，实际 \(String(describing: exif1[kCGImagePropertyExifDateTimeOriginal]))")
        try check((exif1[kCGImagePropertyExifDateTimeDigitized] as? String) == "2025:07:20 18:45:10",
                  "校正时间应写入 DateTimeDigitized，实际 \(String(describing: exif1[kCGImagePropertyExifDateTimeDigitized]))")
        try check(exif1[kCGImagePropertyExifOffsetTimeOriginal] == nil,
                  "对不上的 OffsetTimeOriginal 应去掉，实际 \(String(describing: exif1[kCGImagePropertyExifOffsetTimeOriginal]))")
        try check(exif1[kCGImagePropertyExifOffsetTimeDigitized] == nil,
                  "对不上的 OffsetTimeDigitized 应去掉，实际 \(String(describing: exif1[kCGImagePropertyExifOffsetTimeDigitized]))")
        try check(props1[kCGImagePropertyGPSDictionary] != nil, "开位置开关时原图自带 GPS 应保留")

        // 核对 pInferred：inferred=true 不写，保持原时间
        let props2 = readImageProperties(try outputURL(for: pInferred.id))
        let exif2 = props2[kCGImagePropertyExifDictionary] as? [CFString: Any] ?? [:]
        try check((exif2[kCGImagePropertyExifDateTimeOriginal] as? String) == "2024:01:02 03:04:05",
                  "inferred=true 不应改写拍摄时间，实际 \(String(describing: exif2[kCGImagePropertyExifDateTimeOriginal]))")

        // 核对 pInferredPlace：原图无 GPS、松鸦有推测地点 -> 绝不能写入 GPS
        let props3 = readImageProperties(try outputURL(for: pInferredPlace.id))
        try check(props3[kCGImagePropertyGPSDictionary] == nil, "松鸦推测地点绝不能写入成片 GPS")

        // 核对重名规则：pDupName 应自动加 -1
        let url1 = try outputURL(for: pCorrected.id)
        let url4 = try outputURL(for: pDupName.id)
        try check(url1.lastPathComponent != url4.lastPathComponent && url4.lastPathComponent.contains("-1."),
                  "重名文件应自动添加序号 -1：\(url1.lastPathComponent) vs \(url4.lastPathComponent)")

        // 80b. 关“包含位置”开关 -> 原图 GPS 也必须移除
        let outDirLocOff = root.appendingPathComponent("g80-loc-off", isDirectory: true)
        try FileManager.default.createDirectory(at: outDirLocOff, withIntermediateDirectories: true)
        exporter.open(for: .album(id: 70, title: "时间与地点", totalHint: 4, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.includeLocation = false
        exporter.options.outputDirectory = outDirLocOff
        try check(exporter.startExport(), "应开始关位置导出")
        await exporter.waitForCompletion()
        let props1NoLoc = readImageProperties(try outputURL(for: pCorrected.id))
        try check(props1NoLoc[kCGImagePropertyGPSDictionary] == nil, "关位置开关时不得写入任何 GPS")

        // 80c. 16-bit TIFF 格式不支持无损时间写入 -> 不硬写，并在结果说明“拍摄时间没有校正”
        let outDirTiff = root.appendingPathComponent("g80-tiff", isDirectory: true)
        try FileManager.default.createDirectory(at: outDirTiff, withIntermediateDirectories: true)
        exporter.open(for: .album(id: 70, title: "时间与地点", totalHint: 4, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.format = .tiff
        exporter.options.outputDirectory = outDirTiff
        try check(exporter.startExport(), "应开始 TIFF 导出")
        await exporter.waitForCompletion()
        if case .succeeded(_, let notice) = exporter.items.first(where: { $0.id == pCorrected.id })?.status {
            try check(notice == L10n.text("拍摄时间没有校正"), "TIFF 无法无损写时间时应记录说明，实际 \(String(describing: notice))")
        } else {
            throw NSError(domain: "PinejayAlbumExportTests", code: 80, userInfo: [NSLocalizedDescriptionKey: "TIFF 应导出成功并附说明"])
        }

        // 80d. 单独验证 PinejayExifTimeWriter 对 JPEG（无重压缩 entropy 流一致 + ICC 一致 + HDR 增益图一致）
        let hdrSampleURL = root.appendingPathComponent("g80-hdr-gain.jpg")
        try writeSyntheticHDRGainMapJPEG(to: hdrSampleURL)
        let beforeData = try Data(contentsOf: hdrSampleURL)
        let beforeEntropy = extractJPEGEntropyPayload(beforeData)
        let beforeSrc = CGImageSourceCreateWithURL(hdrSampleURL as CFURL, nil)!
        let beforeGain = (CGImageSourceCopyAuxiliaryDataInfoAtIndex(beforeSrc, 0, kCGImageAuxiliaryDataTypeHDRGainMap) as? [CFString: Any])?[kCGImageAuxiliaryDataInfoData] as? Data
        let beforeICC = CGImageSourceCreateImageAtIndex(beforeSrc, 0, nil)?.colorSpace?.copyICCData() as Data?

        let outcome = PinejayExifTimeWriter.applyCorrectedTakenTime("2026:03:15 09:10:11", to: hdrSampleURL)
        try check(outcome == .applied, "HDR JPEG 应成功无损写入校正时间")
        let afterData = try Data(contentsOf: hdrSampleURL)
        let afterEntropy = extractJPEGEntropyPayload(afterData)
        let afterSrc = CGImageSourceCreateWithURL(hdrSampleURL as CFURL, nil)!
        let afterGain = (CGImageSourceCopyAuxiliaryDataInfoAtIndex(afterSrc, 0, kCGImageAuxiliaryDataTypeHDRGainMap) as? [CFString: Any])?[kCGImageAuxiliaryDataInfoData] as? Data
        let afterICC = CGImageSourceCreateImageAtIndex(afterSrc, 0, nil)?.colorSpace?.copyICCData() as Data?
        try check(beforeEntropy != nil && beforeEntropy == afterEntropy, "JPEG 压缩位流必须逐字节一致（未重新压缩）")
        try check(beforeGain != nil && beforeGain == afterGain, "HDR 增益图必须逐字节保留")
        try check(beforeICC != nil && beforeICC == afterICC, "ICC 色彩配置必须逐字节保留")
    }

    // MARK: - Group 81: 拖滑块让路 + 回传成品图排队 + 中/德文离屏截图

    private static func testGroup81YieldToSliderUploaderQueueAndOffscreenScreenshots(root: URL) async throws {
        let host = "pinejay-ae81.local"
        let server = AlbumExportFakeServer(host: host, libraryID: "lib-ae81", root: root)
        defer { server.close() }

        let p1 = try server.addPhoto(1, name: "YIELD_1.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 100), edited: true)
        try server.setEdit(p1, exposure: 0.4)
        server.setAlbum(80, title: "让路测试", photoIDs: [p1.id])

        let harness = try makeHarness(host: host, libraryID: "lib-ae81", root: root.appendingPathComponent("g81"))
        defer { harness.cleanup() }
        let exporter = harness.controller.albumExport
        exporter.foregroundQuietDelay = 0.05

        let outDir = root.appendingPathComponent("g81-out", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

        // 模拟第 1 次渲染开始时用户拖滑块 -> 触发让路取消，滑块停手后自动重做成功；期间 renderUploader 必须排队让位
        let attemptsBox = TestSyncBox<Int>(0)
        var uploaderBlockedDuringExport = false
        let defaultRender = exporter.renderOperation
        exporter.renderOperation = { req, token in
            let n = attemptsBox.modify { $0 += 1; return $0 }
            if n == 1 {
                Task { @MainActor in
                    uploaderBlockedDuringExport = harness.controller.renderUploader.isAlbumExportActive()
                    harness.model.setInteracting(true)
                    harness.controller.yieldRenderToForeground()
                    try? await Task.sleep(nanoseconds: 40_000_000)
                    harness.model.setInteracting(false)
                }
                for _ in 0..<100 where !token.isCancelled {
                    Thread.sleep(forTimeInterval: 0.01)
                }
                throw RenderError.cancelled
            }
            return try defaultRender(req, token)
        }

        exporter.open(for: .album(id: 80, title: "让路测试", totalHint: 1, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        exporter.options.outputDirectory = outDir
        try check(exporter.startExport(), "应开始让路测试导出")
        await exporter.waitForCompletion()

        let finalAttempts = attemptsBox.get()
        try check(finalAttempts == 2, "让路后应自动重做并共渲染 2 次，实际 \(finalAttempts)")
        try check(exporter.phase == .completed && exporter.succeededCount == 1, "让路后应顺利完成，不记失败")
        try check(uploaderBlockedDuringExport, "导出期间回传成品图必须感知并排在导出后面")
        try check(!harness.controller.renderUploader.isAlbumExportActive(), "导出结束后应解除回传成品图阻塞")

        // 一直拖滑块：同一张最多让 3 次，第 4 次做到底
        attemptsBox.set(0)
        exporter.renderOperation = { req, token in
            attemptsBox.update { $0 += 1 }
            Task { @MainActor in harness.controller.yieldRenderToForeground() }
            for _ in 0..<30 where !token.isCancelled { Thread.sleep(forTimeInterval: 0.01) }
            if token.isCancelled { throw RenderError.cancelled }
            return try defaultRender(req, token)
        }
        exporter.open(for: .album(id: 80, title: "让路测试", totalHint: 1, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        try check(exporter.startExport(), "应开始第二次让路测试")
        await exporter.waitForCompletion()
        try check(attemptsBox.get() == 4 && exporter.succeededCount == 1, "一直拖滑块也应在第 4 次做完，实际渲染 \(attemptsBox.get()) 次")
        exporter.renderOperation = defaultRender

        // 生成离屏截图（中文与德语）：选项、进行中、有失败、全部完成、侧栏进度
        let shotsDir = ProcessInfo.processInfo.environment["PINEJAY_ALBUM_EXPORT_SHOTS_DIR"]
            .flatMap { $0.isEmpty ? nil : URL(fileURLWithPath: $0, isDirectory: true) }
        if let shotsDir {
            try FileManager.default.createDirectory(at: shotsDir, withIntermediateDirectories: true)
        }
        try renderAllAlbumExportScreenshots(harness: harness, shotsDir: shotsDir, root: root)
    }

    private static func renderAllAlbumExportScreenshots(
        harness: Harness,
        shotsDir: URL?,
        root: URL
    ) throws {
        let controller = harness.controller
        let exporter = controller.albumExport
        let sampleOut = root.appendingPathComponent("ExportedPhotos", isDirectory: true)
        try? FileManager.default.createDirectory(at: sampleOut, withIntermediateDirectories: true)

        let baseItems: [PinejayAlbumExportItem] = [
            .init(id: 101, photo: PinejayPhotoItem(id: 101, edited: true), fileName: "DSC01842.ARW", isVideo: false, isEdited: true, status: .waiting),
            .init(id: 102, photo: PinejayPhotoItem(id: 102, edited: true), fileName: "DSC01845.ARW", isVideo: false, isEdited: true, status: .waiting),
            .init(id: 103, photo: PinejayPhotoItem(id: 103, edited: true), fileName: "DSC01849.ARW", isVideo: false, isEdited: true, status: .waiting),
            .init(id: 104, photo: PinejayPhotoItem(id: 104, edited: false), fileName: "DSC01851.JPG", isVideo: false, isEdited: false, status: .waiting),
            .init(id: 105, photo: PinejayPhotoItem(id: 105, edited: false, isVideo: true), fileName: "C0012.MP4", isVideo: true, isEdited: false, status: .skippedVideo)
        ]

        let savedLang = UserDefaults.standard.string(forKey: L10n.preferenceKey)
        defer {
            if let savedLang { UserDefaults.standard.set(savedLang, forKey: L10n.preferenceKey) }
            else { UserDefaults.standard.removeObject(forKey: L10n.preferenceKey) }
        }

        for lang in [AppLanguage.zhHans, AppLanguage.de] {
            UserDefaults.standard.set(lang.rawValue, forKey: L10n.preferenceKey)
            let tag = lang == .zhHans ? "zh" : "de"
            let albumTitle = lang == .zhHans ? "川西秋色" : "Herbstreise"
            let target = PinejayAlbumExportTarget.album(id: 99, title: albumTitle, totalHint: 5, isTodo: false, isAuto: false)

            var opts = PinejayAlbumExportOptions()
            opts.format = .jpeg
            opts.longEdge = 4096
            opts.jpegQuality = 95
            opts.editedOnly = true
            opts.includeLocation = true
            opts.outputDirectory = sampleOut

            // 1. 选项配置面板
            exporter.seedPreviewState(target: target, phase: .configuring, catalogItems: baseItems, items: [], options: opts)
            let optImg = renderOffscreen(PinejayAlbumExportView(pinejay: controller), size: CGSize(width: 940, height: 680), locale: lang.rawValue)
            try check(optImg.size.width >= 900, "\(tag) 选项面板尺寸异常")
            if let shotsDir { try savePNG(optImg, to: shotsDir.appendingPathComponent("options-\(tag).png")) }

            // 2. 进行中
            var runningItems = baseItems.filter { $0.isEdited || $0.isVideo }
            runningItems[0].status = .succeeded(outputURL: sampleOut.appendingPathComponent("DSC01842-ClassicChrome.jpg"), notice: nil)
            runningItems[1].status = .exporting
            runningItems[2].status = .downloading(received: 18_400_000, total: 36_800_000)
            runningItems[3].status = .skippedVideo
            exporter.seedPreviewState(target: target, phase: .running, catalogItems: baseItems, items: runningItems, options: opts)
            let runImg = renderOffscreen(PinejayAlbumExportView(pinejay: controller), size: CGSize(width: 940, height: 680), locale: lang.rawValue)
            if let shotsDir { try savePNG(runImg, to: shotsDir.appendingPathComponent("running-\(tag).png")) }

            // 3. 侧栏进度（含自动相册、普通相册进行中进度、网格顶导出按钮与示例照片格子）
            controller.category = .albums
            let albumActive = PinejayAlbum(id: 99, title: albumTitle, photos: 5, isAuto: false)
            let albumAuto = PinejayAlbum(id: 100, title: lang == .zhHans ? "高分风景" : "Beste Landschaften", photos: 28, isAuto: true)
            controller.albums = [albumActive, albumAuto]
            controller.activeAlbum = albumActive
            controller.todo.album = PinejayAlbum(id: 101, title: L10n.text("待修"), photos: 4, isAuto: false)
            controller.photos = baseItems.prefix(4).map {
                PinejayPhotoItem(id: $0.id, taken: PinejayPhotoTaken(at: "2026-10-1\(($0.id % 5) + 1)T10:00:00", source: "camera", inferred: false),
                                 width: 320, height: 213, edited: $0.isEdited, available: true, hasRaw: $0.fileName.hasSuffix(".ARW"))
            }
            controller.totalPhotos = 5
            let sidebarImg = renderOffscreen(
                PinejaySidebarView(pinejay: controller, model: harness.model, foldersOnly: false),
                size: CGSize(width: 248, height: 680),
                locale: lang.rawValue
            )
            try check(sidebarImg.size.width >= 240, "\(tag) 侧栏尺寸异常")
            if let shotsDir { try savePNG(sidebarImg, to: shotsDir.appendingPathComponent("sidebar-progress-\(tag).png")) }

            // 4. 有失败（含缺失外观名、硬盘未接、视频跳过、时间未校正提示）
            var failedItems = baseItems.filter { $0.isEdited || $0.isVideo }
            failedItems[0].status = .succeeded(outputURL: sampleOut.appendingPathComponent("DSC01842-ClassicChrome.tif"), notice: L10n.text("拍摄时间没有校正"))
            failedItems[1].status = .failed(reason: L10n.format("本机没有外观文件“%@”。", "Portra400.cube"))
            failedItems[2].status = .failed(reason: L10n.text("原图所在的硬盘没有接上。"))
            failedItems[3].status = .skippedVideo
            exporter.seedPreviewState(target: target, phase: .completed, catalogItems: baseItems, items: failedItems, options: opts)
            let failImg = renderOffscreen(PinejayAlbumExportView(pinejay: controller), size: CGSize(width: 940, height: 680), locale: lang.rawValue)
            if let shotsDir { try savePNG(failImg, to: shotsDir.appendingPathComponent("failed-\(tag).png")) }

            // 5. 全部完成
            var doneItems = baseItems.filter { $0.isEdited || $0.isVideo }
            doneItems[0].status = .succeeded(outputURL: sampleOut.appendingPathComponent("DSC01842-ClassicChrome.jpg"), notice: nil)
            doneItems[1].status = .succeeded(outputURL: sampleOut.appendingPathComponent("DSC01845-PROVIA.jpg"), notice: nil)
            doneItems[2].status = .succeeded(outputURL: sampleOut.appendingPathComponent("DSC01849-Velvia.jpg"), notice: nil)
            doneItems[3].status = .skippedVideo
            exporter.seedPreviewState(target: target, phase: .completed, catalogItems: baseItems, items: doneItems, options: opts)
            let doneImg = renderOffscreen(PinejayAlbumExportView(pinejay: controller), size: CGSize(width: 940, height: 680), locale: lang.rawValue)
            if let shotsDir { try savePNG(doneImg, to: shotsDir.appendingPathComponent("completed-\(tag).png")) }
        }
    }

    // MARK: - 测试夹具与图像辅助

    private struct Harness {
        let controller: PinejayLibraryController
        let model: EditorModel
        let defaults: UserDefaults
        let suiteName: String
        func cleanup() {
            defaults.removePersistentDomain(forName: suiteName)
        }
    }

    private static func makeHarness(host: String, libraryID: String, root: URL) throws -> Harness {
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let suite = "pinejay-ae-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.2", platform: "linux", libraryID: libraryID, photos: 10, starred: 0, albums: 1),
            token: "tok_\(libraryID)"
        )
        let controller = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: root.appendingPathComponent("orig-cache", isDirectory: true),
            thumbnailCacheDirectory: root.appendingPathComponent("thumb-cache", isDirectory: true),
            syncStoreDirectory: root.appendingPathComponent("sync", isDirectory: true),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: root.appendingPathComponent("editor", isDirectory: true))
        controller.attach(to: model)
        return Harness(controller: controller, model: model, defaults: defaults, suiteName: suite)
    }

    private static func makeJPEGWithExifAndOffset(
        width: Int, height: Int, shade: UInt8,
        dto: String, offset: String, withGPS: Bool
    ) throws -> Data {
        let plain = try makeSyntheticJPEG(width: width, height: height, r: shade, g: 130, b: 95)
        guard let src = CGImageSourceCreateWithData(plain as CFData, nil),
              let img = CGImageSourceCreateImageAtIndex(src, 0, nil) else {
            throw CocoaError(.fileReadCorruptFile)
        }
        let data = NSMutableData()
        let dest = CGImageDestinationCreateWithData(data, UTType.jpeg.identifier as CFString, 1, nil)!
        var props: [CFString: Any] = [
            kCGImagePropertyExifDictionary: [
                kCGImagePropertyExifDateTimeOriginal: dto,
                kCGImagePropertyExifDateTimeDigitized: dto,
                kCGImagePropertyExifOffsetTimeOriginal: offset,
                kCGImagePropertyExifOffsetTimeDigitized: offset,
                kCGImagePropertyExifISOSpeedRatings: [400]
            ] as [CFString: Any]
        ]
        if withGPS {
            props[kCGImagePropertyGPSDictionary] = [
                kCGImagePropertyGPSLatitude: 31.23,
                kCGImagePropertyGPSLatitudeRef: "N",
                kCGImagePropertyGPSLongitude: 121.47,
                kCGImagePropertyGPSLongitudeRef: "E"
            ] as [CFString: Any]
        }
        CGImageDestinationAddImage(dest, img, props as CFDictionary)
        guard CGImageDestinationFinalize(dest) else { throw CocoaError(.fileWriteUnknown) }
        return data as Data
    }

    private static func writeSyntheticHDRGainMapJPEG(to url: URL) throws {
        let w = 64, h = 48
        var pixels = [UInt8](repeating: 0, count: w * h * 4)
        for y in 0..<h {
            for x in 0..<w {
                let i = (y * w + x) * 4
                pixels[i] = UInt8((x * 4) & 0xFF)
                pixels[i + 1] = UInt8((y * 5) & 0xFF)
                pixels[i + 2] = 128
                pixels[i + 3] = 255
            }
        }
        let p3 = CGColorSpace(name: CGColorSpace.displayP3)!
        let provider = CGDataProvider(data: Data(pixels) as CFData)!
        let img = CGImage(
            width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: w * 4,
            space: p3, bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
            provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent
        )!
        let dest = CGImageDestinationCreateWithURL(url as CFURL, UTType.jpeg.identifier as CFString, 1, nil)!
        CGImageDestinationAddImage(dest, img, [
            kCGImagePropertyExifDictionary: [
                kCGImagePropertyExifDateTimeOriginal: "2024:01:02 03:04:05",
                kCGImagePropertyExifDateTimeDigitized: "2024:01:02 03:04:05",
                kCGImagePropertyExifOffsetTimeOriginal: "+08:00",
                kCGImagePropertyExifOffsetTimeDigitized: "+08:00"
            ]
        ] as CFDictionary)
        let gainBytes = Data([UInt8](repeating: 192, count: 32 * 24))
        let gainAux: [CFString: Any] = [
            kCGImageAuxiliaryDataInfoData: gainBytes,
            kCGImageAuxiliaryDataInfoDataDescription: [
                kCGImagePropertyWidth: 32,
                kCGImagePropertyHeight: 24,
                kCGImagePropertyBytesPerRow: 32,
                kCGImagePropertyPixelFormat: kCVPixelFormatType_OneComponent8
            ] as [CFString: Any]
        ]
        CGImageDestinationAddAuxiliaryDataInfo(dest, kCGImageAuxiliaryDataTypeHDRGainMap, gainAux as CFDictionary)
        guard CGImageDestinationFinalize(dest) else { throw CocoaError(.fileWriteUnknown) }
    }

    private static func extractJPEGEntropyPayload(_ data: Data) -> Data? {
        let b = [UInt8](data)
        var i = 2
        while i + 1 < b.count {
            if b[i] != 0xFF { i += 1; continue }
            while i < b.count && b[i] == 0xFF { i += 1 }
            guard i < b.count else { break }
            let m = b[i]; i += 1
            if m == 0xDA { return data.subdata(in: i..<b.count) }
            if m == 0xD9 || m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7) { continue }
            guard i + 2 <= b.count else { break }
            let len = (Int(b[i]) << 8) | Int(b[i + 1])
            i += len
        }
        return nil
    }

    private static func readImageProperties(_ url: URL) -> [CFString: Any] {
        guard let src = CGImageSourceCreateWithURL(url as CFURL, nil),
              let props = CGImageSourceCopyPropertiesAtIndex(src, 0, nil) as? [CFString: Any] else {
            return [:]
        }
        return props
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
            throw NSError(domain: "PinejayAlbumExportTests", code: 1, userInfo: [NSLocalizedDescriptionKey: "PNG 编码失败"])
        }
        try data.write(to: url, options: .atomic)
    }
}

/// 专用于相册批量导出测试的假松鸦服务：支持分页、视频、taken/source/inferred、推测地点、403、503、可控断网次数和 401 过期。
private final class AlbumExportFakeServer: @unchecked Sendable {
    struct Photo {
        let id: Int
        let name: String
        let bytes: Data
        let fingerprint: String
        let edited: Bool
        let isVideo: Bool
        let available: Bool
        let taken: PinejayPhotoTaken?
        let placeName: String?
    }

    struct Edit {
        let version: Int
        let state: [String: Any]
    }

    let host: String
    let libraryID: String
    let root: URL
    private let lock = NSLock()
    private var photos: [Int: Photo] = [:]
    private var edits: [String: Edit] = [:]
    private var albums: [Int: (title: String, photoIDs: [Int])] = [:]
    private var forbiddenPhotoIDs: Set<Int> = []
    private var transientFailures: [String: Int] = [:]
    private var alwaysFailPaths: Set<String> = []
    private var unauthorizedOncePaths: Set<String> = []

    init(host: String, libraryID: String, root: URL) {
        self.host = host
        self.libraryID = libraryID
        self.root = root
        MockPinejayURLProtocol.registerSimple(host: host) { [weak self] request in
            guard let self else { throw URLError(.cannotConnectToHost) }
            return try self.respond(request)
        }
    }

    func close() { MockPinejayURLProtocol.unregister(host: host) }

    @discardableResult
    func addPhoto(
        _ id: Int, name: String, bytes: Data, edited: Bool,
        isVideo: Bool = false, available: Bool = true,
        taken: PinejayPhotoTaken? = nil, placeName: String? = nil
    ) throws -> Photo {
        let fp = try fingerprintOf(bytes, tempDir: root)
        let photo = Photo(id: id, name: name, bytes: bytes, fingerprint: fp, edited: edited,
                          isVideo: isVideo, available: available, taken: taken, placeName: placeName)
        lock.withLock { photos[id] = photo }
        return photo
    }

    func setEdit(_ photo: Photo, exposure: Double, filmID: String = "", requiredFeatures: [String] = []) throws {
        var adj = Adjustments()
        adj.exposure = exposure
        var dict = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj, filmID: filmID)))!
        if !requiredFeatures.isEmpty { dict["required_features"] = requiredFeatures }
        lock.withLock {
            let next = (edits[photo.fingerprint]?.version ?? 0) + 1
            edits[photo.fingerprint] = Edit(version: next, state: dict)
        }
    }

    func setAlbum(_ id: Int, title: String, photoIDs: [Int]) {
        lock.withLock { albums[id] = (title, photoIDs) }
    }

    func setForbidden(photoID: Int) {
        lock.withLock { _ = forbiddenPhotoIDs.insert(photoID) }
    }

    func setTransientNetworkFailures(forPath path: String, count: Int) {
        lock.withLock { transientFailures[path] = count }
    }

    func setAlwaysNetworkFail(forPath path: String, enabled: Bool) {
        lock.withLock {
            if enabled { alwaysFailPaths.insert(path) }
            else { alwaysFailPaths.remove(path) }
        }
    }

    func setUnauthorizedOnce(forPath path: String) {
        lock.withLock { _ = unauthorizedOncePaths.insert(path) }
    }

    private func respond(_ request: URLRequest) throws -> (HTTPURLResponse, Data) {
        let url = request.url!
        let method = request.httpMethod ?? "GET"
        let path = String(url.path.dropFirst("/api/v1".count))
        let query = Dictionary(uniqueKeysWithValues: (URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems ?? []).map { ($0.name, $0.value ?? "") })

        let shouldDropNet: Bool = lock.withLock {
            if alwaysFailPaths.contains(path) { return true }
            if let remain = transientFailures[path], remain > 0 {
                transientFailures[path] = remain - 1
                return true
            }
            return false
        }
        if shouldDropNet { throw URLError(.networkConnectionLost) }

        let should401: Bool = lock.withLock { unauthorizedOncePaths.remove(path) != nil }
        if should401 {
            return try jsonResponse(url, status: 401, object: ["error": ["code": "not_authenticated", "message": "登录已过期"]])
        }

        let parts = path.split(separator: "/").map(String.init)
        return try lock.withLock {
            func reply(_ obj: Any, _ status: Int = 200) throws -> (HTTPURLResponse, Data) {
                try jsonResponse(url, status: status, object: obj)
            }
            switch (method, parts.first, parts.count) {
            case ("GET", "session", 1):
                return try reply(["authenticated": false, "mode": "password"])
            case ("POST", "session", 1):
                return try reply(["authenticated": true, "token": "tok_renewed_\(libraryID)"])
            case ("GET", "library", 1):
                return try reply(["version": "0.2", "platform": "linux", "library_id": libraryID,
                                  "photos": photos.count, "starred": 0, "albums": albums.count])
            case ("GET", "edits", 2) where parts[1] == "changes":
                return try reply(["epoch": "ep-ae", "changes": [], "next_after": 0, "has_more": false, "latest_seq": 0])
            case ("GET", "folders", 1):
                return try reply(["folders": []])
            case ("GET", "albums", 1):
                let list = albums.map { ["id": $0.key, "title": $0.value.title, "photos": $0.value.photoIDs.count] as [String: Any] }
                return try reply(["albums": list])
            case ("GET", "photos", 1):
                let ids = Int(query["album_id"] ?? "").flatMap { albums[$0]?.photoIDs } ?? photos.keys.sorted()
                let start = Int(query["cursor"] ?? "0") ?? 0
                let limit = Int(query["limit"] ?? "100") ?? 100
                let end = min(ids.count, start + limit)
                let slice = ids[min(start, end)..<end].compactMap { photos[$0] }
                let list: [[String: Any]] = slice.map { p in
                    var d: [String: Any] = [
                        "id": p.id, "width": 96, "height": 64, "adjusted": false, "edited": p.edited,
                        "starred": false, "available": p.available, "has_raw": false, "burst": 0
                    ]
                    if p.isVideo { d["video"] = ["status": "ready", "duration": 5.0] }
                    if let t = p.taken {
                        d["taken"] = ["at": t.at as Any, "source": t.source as Any, "inferred": t.inferred as Any]
                    }
                    if let place = p.placeName {
                        d["place_name"] = place
                        d["place_inferred"] = true
                    }
                    return d
                }
                return try reply(["photos": list, "total": ids.count,
                                  "next_cursor": end < ids.count ? String(end) as Any : NSNull()])
            case ("GET", "photos", 2):
                guard let id = Int(parts[1]), let p = photos[id] else { break }
                if forbiddenPhotoIDs.contains(id) {
                    return try reply(["error": ["code": "forbidden", "message": "没有权限"]], 403)
                }
                var detail: [String: Any] = [
                    "id": p.id, "available": p.available,
                    "files": [[
                        "id": p.id, "rel_path": p.name, "name": p.name, "kind": p.isVideo ? "video" : "jpeg",
                        "role": "primary", "size": p.bytes.count, "fingerprint": p.fingerprint,
                        "download_url": "/api/v1/files/\(p.id)/original"
                    ]],
                    "edits": edits[p.fingerprint].map { [[
                        "file_id": p.id, "file_name": p.name, "version": $0.version, "seq": $0.version, "fingerprint": p.fingerprint
                    ]] } ?? [],
                    "render": NSNull()
                ]
                if p.isVideo { detail["video"] = ["status": "ready", "duration": 5.0] }
                if let t = p.taken {
                    detail["taken"] = ["at": t.at as Any, "source": t.source as Any, "inferred": t.inferred as Any]
                }
                if let place = p.placeName {
                    detail["place"] = ["source": "model", "inferred": true, "lat": 35.68, "lon": 139.76, "city": place]
                }
                return try reply(detail)
            case ("GET", "files", 3) where parts[2] == "original":
                guard let id = Int(parts[1]), let p = photos[id] else { break }
                if forbiddenPhotoIDs.contains(id) {
                    return try reply(["error": ["code": "forbidden", "message": "没有权限"]], 403)
                }
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1",
                                        headerFields: ["Content-Length": "\(p.bytes.count)"])!, p.bytes)
            case ("GET", "files", 3) where parts[2] == "edit":
                guard let id = Int(parts[1]), let p = photos[id] else { break }
                let e = edits[p.fingerprint]
                return try reply([
                    "epoch": "ep-ae", "file_id": p.id, "photo_id": p.id, "file_name": p.name,
                    "fingerprint": p.fingerprint, "version": e?.version ?? 0, "seq": e?.version ?? 0,
                    "cleared": false, "state": (e?.state as Any?) ?? NSNull(), "unknown_slices": NSNull(),
                    "summary": NSNull(), "updated_at": ISO8601DateFormatter().string(from: Date()),
                    "snapshots": 0, "previous": NSNull(), "auto_recipe": NSNull()
                ])
            default: break
            }
            return try reply(["error": ["code": "not_found", "message": "没有这个地址"]], 404)
        }
    }
}

private final class TestSyncBox<T>: @unchecked Sendable {
    private let lock = NSLock()
    private var value: T
    init(_ value: T) { self.value = value }
    func get() -> T { lock.withLock { value } }
    func set(_ next: T) { lock.withLock { value = next } }
    func update(_ body: (inout T) -> Void) { lock.withLock { body(&value) } }
    func modify<R>(_ body: (inout T) -> R) -> R { lock.withLock { body(&value) } }
}
