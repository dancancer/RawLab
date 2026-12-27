import AppKit
import Foundation
import RawLabKit
import RawLabNative
import SwiftUI

/// 松鸦照片多选、复制粘贴调整、应用当前设置、加入选片集合与批量导出测试（`PINEJAY_ONLY_TESTS=multi-select`）。
@MainActor
enum PinejayMultiSelectTests {
    static func runAll(root: URL) async throws {
        try await testSelectionClickShiftDoubleClickAndContextScope(root: root)
        print("PASS: multi-select 1. 单击 / Shift / 双击 / 跨目录保留 / 断开清空 / 右键作用范围")

        try await testDownloadPasteSyncSummaryAndNoDuplicateDownload(root: root)
        print("PASS: multi-select 2. 本机无缓存先下载再粘贴、带外观名回传松鸦、小铅笔与待传成片、已缓存不重复下载")

        try await testPreserveRemoteEditsLocalOutboxAndOpenPhotoDraft(root: root)
        print("PASS: multi-select 3. 保留松鸦已有编辑、不丢本机未上传编辑、正在打开的照片不重备不丢未保存修改")

        try await testSkipReadOnlyOfflineVideoDiskFullAndReadOnlyInCollection(root: root)
        print("PASS: multi-select 4. 只读/离线/视频跳过并说明、全失败不弹面板、磁盘不足不下载、集合内只读拦写")

        try await testCancelYieldToOpenAndSwitchLibraryInvalidation(root: root)
        print("PASS: multi-select 5. 取消后无修改、点开单张让路、中途换松鸦/断开作废")

        try await testCacheProtectionIndependentAndCollectionExportNamesAndOpen(root: root)
        print("PASS: multi-select 6. 集合与批量任务缓存保护独立不互盖、原文件名与重名导出、从集合打开仍是松鸦照片")
    }

    // MARK: - 夹具

    private static func makeControllerAndModel(
        root: URL,
        host: String,
        libraryID: String = "lib-ms",
        token: String = "tok_ms",
        debounceMs: UInt64 = 30
    ) throws -> (PinejayLibraryController, EditorModel, UserDefaults, String) {
        let suite = "pinejay-ms-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try connection.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.2", platform: "linux", libraryID: libraryID, photos: 20, starred: 0, albums: 0),
            token: token
        )
        let controller = PinejayLibraryController(
            connection: connection,
            originalCacheDirectory: root.appendingPathComponent("orig"),
            thumbnailCacheDirectory: root.appendingPathComponent("thumb"),
            syncStoreDirectory: root.appendingPathComponent("sync"),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: makeIsolatedConfig(),
            syncDebounceNanoseconds: debounceMs * 1_000_000,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: root.appendingPathComponent("model"))
        controller.attach(to: model)
        return (controller, model, defaults, suite)
    }

    private static func checkEventually(
        timeoutSeconds: TimeInterval = 5.0,
        _ message: String,
        file: StaticString = #filePath,
        line: UInt = #line,
        _ condition: @escaping () -> Bool
    ) async throws {
        let deadline = Date().addingTimeInterval(timeoutSeconds)
        while Date() < deadline {
            if condition() { return }
            try? await Task.sleep(nanoseconds: 25_000_000)
        }
        try check(condition(), message, file: file, line: line)
    }

    // MARK: - 1. 单击 / Shift / 双击 / 跨目录保留 / 断开清空 / 右键作用范围

    private static func testSelectionClickShiftDoubleClickAndContextScope(root: URL) async throws {
        let sub = root.appendingPathComponent("ms-1")
        let host = "pinejay-ms-1.test"
        let (controller, _, defaults, suite) = try makeControllerAndModel(root: sub, host: host)
        defer { defaults.removePersistentDomain(forName: suite) }

        let folderA = (1...5).map { PinejayPhotoItem(id: $0, available: true) }
        let folderB = (10...12).map { PinejayPhotoItem(id: $0, available: true) }
        controller.photos = folderA

        // 单击选中 / 再点取消
        try check(!controller.activatePhotoSelection(folderA[1], extending: false, mouseClickCount: 1), "单击不应直接打开")
        try check(controller.selectedPhotoItems.map(\.id) == [2], "单击选中 #2")
        try check(!controller.activatePhotoSelection(folderA[1], extending: false, mouseClickCount: 1), "再单击取消选中")
        try check(controller.selectedPhotoCount == 0, "再点应取消选中")

        // Shift 选一段（#2 到 #4）
        _ = controller.activatePhotoSelection(folderA[1], extending: false, mouseClickCount: 1)
        _ = controller.activatePhotoSelection(folderA[3], extending: true, mouseClickCount: 1)
        try check(controller.selectedPhotoItems.map(\.id) == [2, 3, 4], "Shift 应选中 2,3,4，实际 \(controller.selectedPhotoItems.map(\.id))")

        // 右键作用范围
        let targetsOnChecked = controller.batchTargets(for: folderA[2], inGrid: true)
        try check(targetsOnChecked.map(\.id) == [2, 3, 4], "选片网格右键点已选中照片应作用于全部选中的")
        let targetsOnUnchecked = controller.batchTargets(for: folderA[0], inGrid: true)
        try check(targetsOnUnchecked.map(\.id) == [1], "选片网格右键点未选中照片应只作用于这一张")
        let targetsInSidebar = controller.batchTargets(for: folderA[2], inGrid: false)
        try check(targetsInSidebar.map(\.id) == [3], "侧栏两列右键应只作用于当前这一张")

        // 双击打开：首击改变选中后，双击还原首击前的选区并返回 true
        try check(!controller.activatePhotoSelection(folderA[0], extending: false, mouseClickCount: 1), "双击第一击")
        try check(controller.selectedPhotoItems.map(\.id) == [2, 3, 4, 1], "第一击临时选中 #1")
        try check(controller.activatePhotoSelection(folderA[0], extending: false, mouseClickCount: 2), "双击第二击应打开")
        try check(controller.selectedPhotoItems.map(\.id) == [2, 3, 4], "双击应还原第一击前的选区")

        // 换文件夹/相册/旅行/待修/从松鸦选的，选中项仍在；锚点重置
        controller.resetPhotoSelectionAnchors()
        controller.photos = folderB
        try check(controller.selectedPhotoItems.map(\.id) == [2, 3, 4], "换列表后已选照片应保留")
        _ = controller.activatePhotoSelection(folderB[1], extending: false, mouseClickCount: 1)
        try check(controller.selectedPhotoItems.map(\.id) == [2, 3, 4, 11], "跨列表可继续多选")

        // 从松鸦选的 N 张（.linked）也支持多选
        controller.linkedPhotos = folderB
        controller.showLinkedPhotos()
        try check(controller.category == .linked && controller.selectedPhotoItems.map(\.id) == [2, 3, 4, 11], "切到 linked 仍保留已选")

        // 断开清空选择
        controller.disconnect()
        try check(controller.selectedPhotoCount == 0 && controller.selectedPhotoItems.isEmpty, "断开时必须清空选择")
    }

    // MARK: - 2. 本机无缓存先下载再粘贴、外观名回传松鸦、铅笔与待传成片、不重复下载

    private static func testDownloadPasteSyncSummaryAndNoDuplicateDownload(root: URL) async throws {
        let sub = root.appendingPathComponent("ms-2")
        try FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
        let host = "pinejay-ms-2.test"
        let server = FakePinejay(host: host, libraryID: "lib-ms-2", root: sub)
        defer { server.close() }

        let p1 = try server.addPhoto(101, name: "Source_01.jpg", bytes: makeSyntheticJPEG(width: 96, height: 64, r: 120, g: 90, b: 60))
        let p2 = try server.addPhoto(102, name: "Target_02.jpg", bytes: makeSyntheticJPEG(width: 96, height: 64, r: 60, g: 130, b: 90))
        let p3 = try server.addPhoto(103, name: "Target_03.jpg", bytes: makeSyntheticJPEG(width: 96, height: 64, r: 70, g: 80, b: 150))
        let p4 = try server.addPhoto(104, name: "Untouched_04.jpg", bytes: makeSyntheticJPEG(width: 96, height: 64, r: 140, g: 140, b: 140))

        let (controller, model, defaults, suite) = try makeControllerAndModel(root: sub, host: host, libraryID: "lib-ms-2")
        defer { defaults.removePersistentDomain(forName: suite) }

        // 打开源照片 p1，调曝光与外观，复制调整
        controller.openPhoto(server.item(p1), in: model)
        try await checkEventually("源照片应成功打开") { model.activeRemotePhoto?.photoID == p1.id && model.file != nil }

        // 注入一个真实 .cube 外观（managedID 与显示名不同，验证批量粘贴时能算出真正的外观显示名）
        let cubeURL = sub.appendingPathComponent("test-look-uuid.cube")
        try "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n1 1 1\n"
            .write(to: cubeURL, atomically: true, encoding: .utf8)
        let customFilm = Film(name: "测试胶片风", url: cubeURL, managedID: "managed-look-01")
        model.films.append(customFilm)
        model.settings.exposure = 1.25
        model.selectedFilmID = customFilm.id
        try check(model.saveEdits(), "保存源照片编辑")
        let payload = try model.copyAdjustments(scope: .custom([.exposure, .look]))

        // p2、p3 本机无缓存，先统一备好
        let prep = await controller.prepareBatchPhotos([server.item(p2), server.item(p3)], action: .paste, in: model)
        try check(!prep.cancelled && prep.abortReason == nil && prep.skipped.isEmpty, "两张目标照片应全部备好")
        try check(prep.prepared.count == 2, "应备好 2 张")

        let downloadCountAfterFirst = server.read { $0.requests.filter { $0.hasPrefix("GET /files/") && $0.hasSuffix("/original") }.count }
        try check(downloadCountAfterFirst == 3, "p1+p2+p3 共下载 3 次，实际 \(downloadCountAfterFirst)")

        // 再次备 p2、p3：已在本机缓存的不应重复下载
        let prepAgain = await controller.prepareBatchPhotos([server.item(p2), server.item(p3)], action: .paste, in: model)
        try check(prepAgain.prepared.count == 2, "二次准备仍应返回 2 张")
        let downloadCountAfterSecond = server.read { $0.requests.filter { $0.hasPrefix("GET /files/") && $0.hasSuffix("/original") }.count }
        try check(downloadCountAfterSecond == downloadCountAfterFirst, "已缓存的原图不得重复下载")

        // 走现有粘贴管线应用到 p2、p3
        let targetURLs = prep.prepared.map(\.activePhoto.cacheURL)
        let operation = try model.prepareAdjustmentPaste(payload: payload, targets: targetURLs, action: .paste)
        model.applyAdjustmentPaste(operation)
        try check(model.adjustmentOutcomes.allSatisfy { $0.status == .applied }, "粘贴应全部成功应用")

        // 立刻检查左下角/右下角编辑标记（来自 outbox + photoID）
        try check(controller.isPhotoEdited(server.item(p2)), "p2 粘贴后应立即显示已编辑标记")
        try check(controller.isPhotoEdited(server.item(p3)), "p3 粘贴后应立即显示已编辑标记")
        try check(!controller.isPhotoEdited(server.item(p4)), "未选中的 p4 不应显示已编辑")

        // 等待防抖同步到假松鸦
        try await checkEventually("p2 与 p3 编辑应同步到松鸦") { server.version(of: p2) >= 1 && server.version(of: p3) >= 1 }
        try check(server.version(of: p4) == 0, "p4 在松鸦上不应被改动")

        // 验证批量改的那两张也算出了外观名字（summary.look）并且同步后进入 pendingRenders（或已传成片）
        let p2SummaryLook = controller.syncStore.remoteEdit(libraryID: "lib-ms-2", fingerprint: p2.fingerprint)?.summary?.look
        let p3SummaryLook = controller.syncStore.remoteEdit(libraryID: "lib-ms-2", fingerprint: p3.fingerprint)?.summary?.look
        try check(p2SummaryLook == customFilm.name && p3SummaryLook == customFilm.name,
                  "批量粘贴后的摘要应带外观名字，实际 p2=\(String(describing: p2SummaryLook)), p3=\(String(describing: p3SummaryLook))")

        let pendingRendersOrUploaded = !controller.syncStore.pendingRenders(for: "lib-ms-2").isEmpty || !server.uploads.isEmpty
        try check(pendingRendersOrUploaded, "批量改完同步后应触发成片补传队列")

        // 撤销这次粘贴事务：p2 和 p3 都要发 DELETE 回到松鸦
        model.changeAdjustmentTransaction(operation.id, undo: true)
        try await checkEventually("撤销粘贴后松鸦上 p2 与 p3 应被清除") {
            server.read { $0.edits[p2.fingerprint]?.cleared == true && $0.edits[p3.fingerprint]?.cleared == true }
        }
        try check(!controller.isPhotoEdited(server.item(p2)) && !controller.isPhotoEdited(server.item(p3)), "撤销同步后小铅笔标记应消失")
    }

    // MARK: - 3. 松鸦已有编辑不被旧的盖掉、本机未上传编辑不丢、正在打开的照片不重备不丢未保存修改

    private static func testPreserveRemoteEditsLocalOutboxAndOpenPhotoDraft(root: URL) async throws {
        let sub = root.appendingPathComponent("ms-3")
        try FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
        let host = "pinejay-ms-3.test"
        let server = FakePinejay(host: host, libraryID: "lib-ms-3", root: sub)
        defer { server.close() }

        let pSrc = try server.addPhoto(201, name: "Src.jpg", bytes: makeSyntheticJPEG(width: 80, height: 60, r: 100, g: 100, b: 100))
        let pRemote = try server.addPhoto(202, name: "RemoteEdited.jpg", bytes: makeSyntheticJPEG(width: 80, height: 60, r: 90, g: 120, b: 110))
        let pOutbox = try server.addPhoto(203, name: "LocalOutbox.jpg", bytes: makeSyntheticJPEG(width: 80, height: 60, r: 130, g: 80, b: 90))
        let pOpen = try server.addPhoto(204, name: "CurrentlyOpen.jpg", bytes: makeSyntheticJPEG(width: 80, height: 60, r: 80, g: 90, b: 140))

        // pRemote 在松鸦上已有 contrast = 0.45
        do {
            var adj = Adjustments()
            adj.contrast = 0.45
            let stateObj = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: adj, filmID: "")))!
            server.write { $0.saveEdit(pRemote.fingerprint, state: stateObj, unknown: NSNull(), cleared: false) }
        }

        let (controller, model, defaults, suite) = try makeControllerAndModel(root: sub, host: host, libraryID: "lib-ms-3", debounceMs: 5000)
        defer { defaults.removePersistentDomain(forName: suite) }

        // 先打开 pSrc 拷贝只包含 exposure = 0.85 的 payload
        controller.openPhoto(server.item(pSrc), in: model)
        try await checkEventually("打开源图") { model.activeRemotePhoto?.photoID == pSrc.id && model.file != nil }
        model.settings.exposure = 0.85
        try check(model.saveEdits(), "保存源图")
        let payload = try model.copyAdjustments(scope: .custom([.exposure]))

        // 给 pOutbox 造一份“本机未上传到松鸦”的编辑（saturation = 0.35），同时松鸦上是旧版 saturation = -0.2
        do {
            var remoteOld = Adjustments()
            remoteOld.saturation = -0.2
            let oldObj = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: remoteOld, filmID: "")))!
            server.write { $0.saveEdit(pOutbox.fingerprint, state: oldObj, unknown: NSNull(), cleared: false) }

            let cachedOutbox = try await controller.originalCache.ensureCached(
                libraryID: "lib-ms-3",
                file: PinejayPhotoFile(id: pOutbox.id, relPath: pOutbox.name, name: pOutbox.name, kind: "jpeg", role: "primary",
                                       size: Int64(pOutbox.bytes.count), fingerprint: pOutbox.fingerprint,
                                       downloadURL: "/api/v1/files/\(pOutbox.id)/original"),
                client: controller.client,
                isPrefetch: false
            )
            var localUnsynced = Adjustments()
            localUnsynced.saturation = 0.35
            let localState = PhotoEditState(settings: localUnsynced, filmID: "")
            let localJSON = try PinejayEditCodec.encodeStateJSON(localState)
            controller.writeSuppressedEdit(localState, to: cachedOutbox.url, in: model)
            controller.syncStore.enqueueOutbox(
                libraryID: "lib-ms-3", fingerprint: pOutbox.fingerprint, op: .put,
                stateJSON: localJSON, unknownSlicesJSON: nil, summary: nil, photoID: pOutbox.id
            )
        }

        // 切去打开 pOpen，并制造未保存修改（dirty = true, highlights = -0.4）
        controller.openPhoto(server.item(pOpen), in: model)
        try await checkEventually("打开 pOpen") { model.activeRemotePhoto?.photoID == pOpen.id && model.file != nil }
        model.saveWork?.cancel()
        model.setInteracting(true)
        model.settings.highlights = -0.4
        try check(model.dirty && abs(model.settings.highlights - (-0.4)) < 0.001, "pOpen 应处于未保存草稿状态")

        let downloadsBefore = server.read { $0.requests.filter { $0.hasSuffix("/original") }.count }

        // 批量准备 [pRemote, pOutbox, pOpen]
        let prep = await controller.prepareBatchPhotos([server.item(pRemote), server.item(pOutbox), server.item(pOpen)], action: .paste, in: model)
        try check(!prep.cancelled && prep.prepared.count == 3, "三张都应备好")
        try check(prep.prepared.first(where: { $0.item.id == pOpen.id })?.wasAlreadyOpen == true, "pOpen 应标记为已打开不重备")
        try check(model.dirty && abs(model.settings.highlights - (-0.4)) < 0.001, "pOpen 的未保存修改绝不能丢")

        let downloadsAfter = server.read { $0.requests.filter { $0.hasSuffix("/original") }.count }
        try check(downloadsAfter == downloadsBefore + 1, "只有未缓存的 pRemote 应下载，pOutbox 和 pOpen 不应重复下载")

        // 先结束 pOpen 交互态再粘贴到 pRemote 与 pOutbox
        model.setInteracting(false)
        let pasteTargets = prep.prepared.filter { !$0.wasAlreadyOpen }.map(\.activePhoto.cacheURL)
        let op = try model.prepareAdjustmentPaste(payload: payload, targets: pasteTargets, action: .paste)
        model.applyAdjustmentPaste(op)

        let pRemoteURL = prep.prepared.first(where: { $0.item.id == pRemote.id })!.activePhoto.cacheURL
        let pOutboxURL = prep.prepared.first(where: { $0.item.id == pOutbox.id })!.activePhoto.cacheURL
        let remoteSaved = try checkUnwrap(model.editStore?.readState(for: pRemoteURL).state?.settings, "pRemote 应有编辑")
        let outboxSaved = try checkUnwrap(model.editStore?.readState(for: pOutboxURL).state?.settings, "pOutbox 应有编辑")

        try check(abs(remoteSaved.exposure - 0.85) < 0.001 && abs(remoteSaved.contrast - 0.45) < 0.001,
                  "pRemote 必须保留松鸦上已有的 contrast=0.45 并叠加新 exposure=0.85")
        try check(abs(outboxSaved.exposure - 0.85) < 0.001 && abs(outboxSaved.saturation - 0.35) < 0.001,
                  "pOutbox 必须保留本机未上传的 saturation=0.35 并叠加新 exposure=0.85")

        // 松鸦上修过、但这次读不到最新编辑的照片必须跳过，不能当成没修过继续改；其余照做，恢复后可以重试
        let pLost = try server.addPhoto(205, name: "EditUnreadable.jpg", bytes: makeSyntheticJPEG(width: 80, height: 60, r: 150, g: 70, b: 60))
        try server.editElsewhere(pLost, exposure: -0.6)
        server.write { $0.failingEditReads = [pLost.id] }
        let partial = await controller.prepareBatchPhotos([server.item(pLost), server.item(pRemote)], action: .paste, in: model)
        try check(partial.prepared.map(\.item.id) == [pRemote.id] && partial.skipped.map(\.photoID) == [pLost.id],
                  "读不到松鸦上最新编辑的那张应跳过，其余照做")
        server.write { $0.failingEditReads = [] }
        let retried = await controller.prepareBatchPhotos([server.item(pLost)], action: .paste, in: model)
        let lostURL = try checkUnwrap(retried.prepared.first?.activePhoto.cacheURL, "恢复后重试应能备好")
        let lostSaved = try checkUnwrap(model.editStore?.readState(for: lostURL).state?.settings, "重试后应带上松鸦已有编辑")
        try check(abs(lostSaved.exposure - (-0.6)) < 0.001, "重试后应保留松鸦上的 exposure=-0.6")
    }

    // MARK: - 4. 只读/离线/视频跳过、全失败不弹面板、磁盘不足不下载、集合内只读拦写

    private static func testSkipReadOnlyOfflineVideoDiskFullAndReadOnlyInCollection(root: URL) async throws {
        let sub = root.appendingPathComponent("ms-4")
        try FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
        let host = "pinejay-ms-4.test"
        let server = FakePinejay(host: host, libraryID: "lib-ms-4", root: sub)
        defer { server.close() }

        let pGood = try server.addPhoto(301, name: "Good.jpg", bytes: makeSyntheticJPEG(width: 80, height: 60, r: 90, g: 120, b: 80))
        let pReadOnly = try server.addPhoto(302, name: "FutureVersion.jpg", bytes: makeSyntheticJPEG(width: 80, height: 60, r: 100, g: 100, b: 100))
        try server.editElsewhere(pReadOnly, exposure: 0.3, requiredFeatures: ["future_v99_feature"])
        let pCollectionRO = try server.addPhoto(303, name: "LaterReadOnly.jpg", bytes: makeSyntheticJPEG(width: 80, height: 60, r: 110, g: 90, b: 130))

        let (controller, model, defaults, suite) = try makeControllerAndModel(root: sub, host: host, libraryID: "lib-ms-4")
        defer { defaults.removePersistentDomain(forName: suite) }

        let offlineItem = PinejayPhotoItem(id: 304, available: false)
        let videoItem = PinejayPhotoItem(id: 305, available: true, isVideo: true)

        // 先测磁盘空间不足：估算总大小大于可用空间 → 不开始任何下载
        controller.batchMinimumFreeDiskBytes = 0
        controller.batchDiskSpaceProvider = { _ in 10 } // 仅剩 10 字节
        let diskFullRes = await controller.prepareBatchPhotos([server.item(pGood)], action: .paste, in: model)
        try check(diskFullRes.abortReason != nil && diskFullRes.prepared.isEmpty, "磁盘不够必须直说并中止")
        let downloadsOnDiskFull = server.read { $0.requests.filter { $0.hasSuffix("/original") }.count }
        try check(downloadsOnDiskFull == 0, "磁盘不足时不能开始下载，实际下载次数 \(downloadsOnDiskFull)")

        // 恢复充足空间，测试混合批：1 正常 + 1 只读 + 1 离线 + 1 视频
        controller.batchDiskSpaceProvider = { _ in 10 * 1_073_741_824 }
        let mixed = await controller.prepareBatchPhotos(
            [server.item(pGood), server.item(pReadOnly), offlineItem, videoItem],
            action: .paste,
            in: model
        )
        try check(mixed.prepared.map(\.item.id) == [pGood.id], "只有正常照片应备好")
        try check(mixed.skipped.count == 3, "只读、离线、视频共 3 张应跳过，实际 \(mixed.skipped.count)")
        try check(mixed.skipped.contains { $0.photoID == pReadOnly.id && $0.displayName == "FutureVersion.jpg" }, "只读跳过应带原文件名")
        try check(mixed.skipped.contains { $0.photoID == offlineItem.id }, "离线照片应跳过")
        try check(mixed.skipped.contains { $0.photoID == videoItem.id }, "视频应跳过")

        // 全都备不好 → runBatchAction 不弹面板，但在 openError 说明原因
        model.adjustmentClipboard = try MacAdjustmentTransfer.capture(
            scope: .custom([.exposure]),
            snapshot: PhotoEditState(settings: Adjustments(), filmID: ""),
            context: MacAdjustmentTransferContext(identifier: "/tmp/dummy.jpg", isRaw: false, sourceIsHDR: false)
        )
        controller.runBatchAction(.paste, on: [server.item(pReadOnly), offlineItem], in: model)
        try await checkEventually("全跳过应在 openError 说明原因") { controller.batchPreparation == nil && controller.openError != nil }
        try check(model.adjustmentSheet == nil, "全都备不好时不准弹后面的粘贴面板")

        // 只读的照片即使已在集合里，也不能被批量写进编辑
        let prepCol = await controller.prepareBatchPhotos([server.item(pCollectionRO)], action: .addToCollection, in: model)
        try check(prepCol.prepared.count == 1, "初始可写照片应顺利备好")
        let colURL = prepCol.prepared[0].activePhoto.cacheURL
        let accepted = model.addCollectionPhotos([colURL], selectExisting: true)
        try check(accepted.count == 1, "已加入选片集合")

        // 加入集合后变成只读（模拟同步拉到更新版本的编辑）
        controller.syncStore.setReadOnly(libraryID: "lib-ms-4", fingerprint: pCollectionRO.fingerprint, reason: "来自更新版本的只读编辑")
        let pasteOp = try model.prepareAdjustmentPaste(payload: model.adjustmentClipboard!, targets: [colURL], action: .synchronize)
        try check(pasteOp.targets.first?.error != nil, "已在集合里的只读照片在准备同步/粘贴时必须被拦住")
        model.applyAdjustmentPaste(pasteOp)
        let savedAfterBlocked = try model.editStore?.readState(for: colURL).state
        try check(savedAfterBlocked == nil, "只读照片绝不能被批量写进编辑")
    }

    // MARK: - 5. 取消后无修改、点开单张让路、中途换松鸦/断开作废

    private static func testCancelYieldToOpenAndSwitchLibraryInvalidation(root: URL) async throws {
        let sub = root.appendingPathComponent("ms-5")
        try FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
        let host = "pinejay-ms-5.test"

        let slowBytes = try makeSyntheticJPEG(width: 96, height: 64, r: 50, g: 110, b: 160, paddingBytes: 64 * 1024)
        let slowFP = try fingerprintOf(slowBytes, tempDir: sub)
        let fastBytes = try makeSyntheticJPEG(width: 64, height: 48, r: 150, g: 80, b: 60)
        let fastFP = try fingerprintOf(fastBytes, tempDir: sub)

        final class Flag: @unchecked Sendable {
            let lock = NSLock()
            var downloadStarted = false
        }
        let flag = Flag()

        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            let path = url.path
            if path == "/api/v1/photos/401" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 401, "available": true,
                    "files": [[
                        "id": 401, "rel_path": "Slow.jpg", "name": "Slow.jpg",
                        "kind": "jpeg", "role": "primary", "size": slowBytes.count,
                        "fingerprint": slowFP, "download_url": "/api/v1/files/401/original"
                    ]],
                    "edits": []
                ])
                return .simple(r, d)
            }
            if path == "/api/v1/photos/402" {
                let (r, d) = try jsonResponse(url, object: [
                    "id": 402, "available": true,
                    "files": [[
                        "id": 402, "rel_path": "Fast.jpg", "name": "Fast.jpg",
                        "kind": "jpeg", "role": "primary", "size": fastBytes.count,
                        "fingerprint": fastFP, "download_url": "/api/v1/files/402/original"
                    ]],
                    "edits": []
                ])
                return .simple(r, d)
            }
            if path == "/api/v1/files/401/original" {
                flag.lock.withLock { flag.downloadStarted = true }
                let chunkSize = max(1024, slowBytes.count / 12)
                var chunks: [Data] = []
                var off = 0
                while off < slowBytes.count {
                    let end = min(slowBytes.count, off + chunkSize)
                    chunks.append(slowBytes.subdata(in: off..<end))
                    off = end
                }
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1",
                                           headerFields: ["Content-Length": "\(slowBytes.count)"])!
                return .chunked(resp, chunks, delayMs: 60)
            }
            if path == "/api/v1/files/402/original" {
                let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1",
                                           headerFields: ["Content-Length": "\(fastBytes.count)"])!
                return .simple(resp, fastBytes)
            }
            if path.hasSuffix("/edit") {
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep1", "file_id": 402, "photo_id": 402, "file_name": "Fast.jpg",
                    "fingerprint": fastFP, "version": 0, "seq": 0, "cleared": false
                ])
                return .simple(r, d)
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }
        defer { MockPinejayURLProtocol.unregister(host: host) }

        let (controller, model, defaults, suite) = try makeControllerAndModel(root: sub, host: host, libraryID: "lib-ms-5")
        defer { defaults.removePersistentDomain(forName: suite) }

        let slowItem = PinejayPhotoItem(id: 401, available: true)
        let fastItem = PinejayPhotoItem(id: 402, available: true)

        // 5a. 取消后什么都不改
        flag.lock.withLock { flag.downloadStarted = false }
        let cancelTask = Task { @MainActor in
            await controller.prepareBatchPhotos([slowItem], action: .paste, in: model)
        }
        try await checkEventually("慢速下载应开始并显示进度") { flag.lock.withLock { flag.downloadStarted } && controller.batchPreparation != nil }
        controller.cancelBatchPreparation()
        let cancelRes = await cancelTask.value
        try check(cancelRes.cancelled && cancelRes.prepared.isEmpty, "取消后应标记 cancelled 且无结果")
        try check(controller.batchPreparation == nil && model.adjustmentSheet == nil, "取消后应清进度且不弹面板")
        try check(controller.pendingSyncCount == 0, "取消后 outbox 应为空")

        // 5b. 备原图进行中点开单张照片：批量备原图立刻让路取消
        flag.lock.withLock { flag.downloadStarted = false }
        let yieldTask = Task { @MainActor in
            await controller.prepareBatchPhotos([slowItem], action: .paste, in: model)
        }
        try await checkEventually("二次慢速下载应开始") { flag.lock.withLock { flag.downloadStarted } }
        controller.openPhoto(fastItem, in: model)
        let yieldRes = await yieldTask.value
        try check(yieldRes.cancelled, "点开单张照片时批量备原图必须让路取消")
        try await checkEventually("点开的单张照片应顺利打开") { model.activeRemotePhoto?.photoID == fastItem.id }

        // 5c. 中途换松鸦/断开作废，不再弹面板
        flag.lock.withLock { flag.downloadStarted = false }
        let switchTask = Task { @MainActor in
            await controller.prepareBatchPhotos([slowItem], action: .paste, in: model)
        }
        try await checkEventually("三次慢速下载应开始") { flag.lock.withLock { flag.downloadStarted } }
        try controller.connection.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.2", platform: "linux", libraryID: "lib-other", photos: 1, starred: 0, albums: 0),
            token: "tok_other"
        )
        let switchRes = await switchTask.value
        try check(switchRes.cancelled && switchRes.prepared.isEmpty && model.adjustmentSheet == nil,
                  "中途换松鸦必须作废且不弹面板")
    }

    // MARK: - 6. 缓存保护独立不互盖、原文件名与重名批量导出、从集合打开仍是松鸦照片

    private static func testCacheProtectionIndependentAndCollectionExportNamesAndOpen(root: URL) async throws {
        let sub = root.appendingPathComponent("ms-6")
        try FileManager.default.createDirectory(at: sub, withIntermediateDirectories: true)
        let host = "pinejay-ms-6.test"
        let server = FakePinejay(host: host, libraryID: "lib-ms-6", root: sub)
        defer { server.close() }

        let p1 = try server.addPhoto(501, name: "IMG_0001.jpg", bytes: makeSyntheticJPEG(width: 96, height: 64, r: 160, g: 90, b: 60))
        let p2 = try server.addPhoto(502, name: "Sunset_View.jpg", bytes: makeSyntheticJPEG(width: 96, height: 64, r: 70, g: 120, b: 170))
        let p3 = try server.addPhoto(503, name: "Next_In_List.jpg", bytes: makeSyntheticJPEG(width: 96, height: 64, r: 90, g: 160, b: 100))

        // 同时准备一张同名本地照片，验证混合集合 + 重名导出规则
        let localDir = sub.appendingPathComponent("local", isDirectory: true)
        try FileManager.default.createDirectory(at: localDir, withIntermediateDirectories: true)
        let localPhotoURL = localDir.appendingPathComponent("IMG_0001.jpg")
        try makeSyntheticJPEG(width: 96, height: 64, r: 120, g: 120, b: 120).write(to: localPhotoURL)

        let (controller, model, defaults, suite) = try makeControllerAndModel(root: sub, host: host, libraryID: "lib-ms-6")
        defer { defaults.removePersistentDomain(forName: suite) }
        controller.photos = [server.item(p1), server.item(p2), server.item(p3)]

        let prep = await controller.prepareBatchPhotos([server.item(p1), server.item(p2)], action: .addToCollection, in: model)
        try check(prep.prepared.count == 2, "两张松鸦照片应备好")
        let remote1URL = prep.prepared[0].activePhoto.cacheURL
        let remote2URL = prep.prepared[1].activePhoto.cacheURL

        // 验证显示名是原文件名，而非指纹名
        try check(remote1URL.lastPathComponent != "IMG_0001.jpg", "缓存文件本身应是指纹名")
        try check(model.displayFileName(for: remote1URL) == "IMG_0001.jpg", "p1 显示名应为原名")
        try check(model.displayFileName(for: remote2URL) == "Sunset_View.jpg", "p2 显示名应为原名")

        // 加入混合选片集合（本地 IMG_0001.jpg + 松鸦 IMG_0001.jpg + 松鸦 Sunset_View.jpg）
        let accepted = model.addCollectionPhotos([localPhotoURL, remote1URL, remote2URL], selectExisting: true)
        try check(accepted.count == 3, "混合集合应接受 3 张")

        // 等异步保护同步完成，再故意调用 clearExportProtection() 确认不会清掉集合保护！
        try await Task.sleep(nanoseconds: 100_000_000)
        await controller.originalCache.clearExportProtection()
        await controller.originalCache.clearBatchTransferProtection()
        _ = await controller.originalCache.clearEvictable()
        try check(FileManager.default.fileExists(atPath: remote1URL.path) && FileManager.default.fileExists(atPath: remote2URL.path),
                  "集合里的松鸦原图在 clearExportProtection + clearEvictable 后必须仍在")

        // 跑集合冻结批量导出：检查输出目录成片文件名（含重名 IMG_0001-中性.jpg 与 IMG_0001-中性-1.jpg）
        let outDir = sub.appendingPathComponent("exports", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)
        let review = try model.prepareCollectionExport(skipping: [], format: .jpeg, longEdge: nil, directory: outDir)
        try check(review.ready && review.snapshots.count == 3, "混合集合导出预检应全部就绪")
        _ = try model.freezeCollectionExport(review)

        // 未完成批量导出任务时：即便从集合移出 p2，批量任务也应保护 p2 不被清理
        let p2ColID = try MacBatchExportItem.resourceKey(remote2URL)
        model.removeCollectionPhoto(p2ColID)
        try await Task.sleep(nanoseconds: 100_000_000)
        _ = await controller.originalCache.clearEvictable()
        try check(FileManager.default.fileExists(atPath: remote2URL.path), "未完成批量导出任务里的原图不得被清缓存")

        // 启动批量导出并等待完成
        try check(model.batch?.start() == true, "应能启动混合集合批量导出")
        try await checkEventually(timeoutSeconds: 15.0, "3 张照片应全部导出成功") {
            model.batch?.running == false && model.batch?.job.succeededCount == 3
        }

        let exportedFiles = try FileManager.default.contentsOfDirectory(atPath: outDir.path).sorted()
        try check(exportedFiles.contains("IMG_0001-中性.jpg"), "应导出 IMG_0001-中性.jpg，实际 \(exportedFiles)")
        try check(exportedFiles.contains("IMG_0001-中性-1.jpg"), "同名照片应按重名规则导出 IMG_0001-中性-1.jpg，实际 \(exportedFiles)")
        try check(exportedFiles.contains("Sunset_View-中性.jpg"), "应导出 Sunset_View-中性.jpg，实际 \(exportedFiles)")
        try check(!exportedFiles.contains(where: { $0.contains(p1.fingerprint) || $0.contains(p2.fingerprint) }),
                  "导出成片绝不能出现指纹文件名，实际 \(exportedFiles)")

        // 任务完成后，p2 已不在集合里且批量任务已完成 → 清缓存时应能清掉！
        try await Task.sleep(nanoseconds: 100_000_000)
        _ = await controller.originalCache.clearEvictable()
        try check(!FileManager.default.fileExists(atPath: remote2URL.path), "移出集合且批量任务完成后，原图应允许被清掉")
        try check(FileManager.default.fileExists(atPath: remote1URL.path), "仍在集合里的 p1 必须继续受保护")

        // 从集合打开单张 p1：必须走松鸦路径（有 activeRemotePhoto、可翻下一张、只读也能拦住）
        let p1ColID = try MacBatchExportItem.resourceKey(remote1URL)
        controller.syncStore.setReadOnly(libraryID: "lib-ms-6", fingerprint: p1.fingerprint, reason: "测试只读提示")
        model.editCollectionPhoto(p1ColID)
        try check(model.activeRemotePhoto?.photoID == p1.id, "从集合打开松鸦照片必须设置 activeRemotePhoto")
        try check(model.displayFileName == "IMG_0001.jpg", "从集合打开后标题栏应显示原文件名")
        try check(model.isEditingLocked && model.remoteReadOnlyReason == "测试只读提示", "只读照片从集合打开必须保持只读锁定")
        try check(controller.noticeBanner?.kind == .readOnlyUnsupported, "只读照片从集合打开应显示同步只读横幅")

        // 解除只读并测试翻下一张（stepPhoto）
        controller.syncStore.setReadOnly(libraryID: "lib-ms-6", fingerprint: p1.fingerprint, reason: nil)
        model.remoteReadOnlyReason = nil
        try check(controller.stepPhoto(delta: 1, in: model), "从集合打开的松鸦照片应能按松鸦列表翻下一张")
        try await checkEventually("翻下一张应打开 p2") { model.activeRemotePhoto?.photoID == p2.id }

        // 把 p1 移出集合并切走后，清缓存应能清掉 p1
        model.removeCollectionPhoto(p1ColID)
        try await Task.sleep(nanoseconds: 100_000_000)
        _ = await controller.originalCache.clearEvictable()
        try check(!FileManager.default.fileExists(atPath: remote1URL.path), "移出集合且非当前打开的 p1 应能被清理")
    }

    private static func checkUnwrap<T>(_ value: T?, _ message: String) throws -> T {
        guard let value else {
            throw NSError(domain: "PinejayMultiSelectTests", code: 2, userInfo: [NSLocalizedDescriptionKey: message])
        }
        return value
    }
}
