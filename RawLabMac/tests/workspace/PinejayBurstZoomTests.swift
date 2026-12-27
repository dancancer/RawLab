import AppKit
import Foundation
import RawLabKit
import SwiftUI

/// 连拍翻页锁定放大位置测试（Groups 59–66）。
@MainActor
enum PinejayBurstZoomTests {

    private final class MockState: @unchecked Sendable {
        let lock = NSLock()
        var failDownloadIDs: Set<Int> = []
        var slowDownloadIDs: Set<Int> = []
        var downloadRequests: [Int] = []
        var detailRequests: [Int] = []
    }

    @MainActor
    private struct CanvasHarness {
        let controller: PinejayLibraryController
        let model: EditorModel
        var viewport = PhotoViewport()
        let actualToFitRatio: CGFloat = 2.0

        var isZoomed: Bool { viewport.pixelMode || viewport.isZoomed(fitRatio: actualToFitRatio) }

        mutating func syncZoom() {
            controller.updateCanvasZoomed(isZoomed, for: model)
        }

        mutating func zoomToActual(focus: CGPoint) {
            viewport.actualPixels(anchor: focus)
            if !model.fullResolution { model.fullResolution = true }
            syncZoom()
        }

        mutating func zoomBy(_ multiplier: CGFloat, anchor: CGPoint) {
            viewport.zoomClampedToFit(by: multiplier, anchor: anchor, fitRatio: actualToFitRatio)
            if model.fullResolution != viewport.pixelMode { model.fullResolution = viewport.pixelMode }
            syncZoom()
        }

        mutating func fit() {
            viewport.fit()
            if model.fullResolution { model.fullResolution = false }
            syncZoom()
        }

        /// 模拟 EditorView.applyViewportForSourceChange() + BurstZoomEditorObserver.consumeBurstOrientationMismatch()
        mutating func handleSourceChangeAndResult() throws {
            if let preserved = controller.consumeBurstViewportPreservation(
                for: model.activeRemotePhoto,
                sourceRevision: model.sourceRevision
            ) {
                viewport = preserved.viewport
                let shouldFullRes = preserved.fullResolution || preserved.viewport.pixelMode
                if model.fullResolution != shouldFullRes {
                    model.fullResolution = shouldFullRes
                }
            } else {
                viewport.fit()
                if model.fullResolution { model.fullResolution = false }
            }
            syncZoom()
        }

        mutating func handleRenderedResultIfReady() {
            guard let result = model.result else { return }
            if controller.consumeBurstOrientationMismatch(for: result, sourceRevision: model.sourceRevision) {
                fit()
            }
        }
    }

    static func runAll(root: URL) async throws {
        try await testLockedSteppingBoundsPrefetchAndCrop(root: root)
        print("PASS: 59. 连拍锁定后翻页位置倍率与全分辨率不变、过渡帧衔接、不同裁切保相对位置、预取叠内前后两张")
        print("PASS: 60. 连拍头尾停住，不跳到别的照片也不绕回")

        try await testUnzoomedStepFromBurstCoverAndFolderList(root: root)
        print("PASS: 61. 相册里停在叠内非封面回到适合窗口后从封面位置接着翻；文件夹视图按列表原样翻")

        try await testRapidPressFailureCancelAndManualSwitchNoLeak(root: root)
        print("PASS: 62. 连按、失败、取消、中途点开别的照片后保留令牌不残留")

        try await testOrientationMismatchResetsToFit(root: root)
        print("PASS: 63. 横竖方向不同时自动回到适合窗口（含预判与渲染核验）")

        try await testNonBurstAndLocalFilesUnchanged(root: root)
        print("PASS: 64. 非连拍松鸦照片放大翻页照旧回适合窗口；本地文件翻页不受影响")

        try await testLongBurstWindowExtension(root: root)
        print("PASS: 65. 长叠翻到窗口边缘自动续窗并继续锁定翻页")

        try testBurstLockBadgeRenderingAndAccessibility()
        print("PASS: 66. 连拍锁定浮层标记中文/德语、宽/窄尺寸单行不截断且辅助功能可读")
    }

    // MARK: - 59 & 60: 锁定翻页、倍率/位置/全分辨率/裁切/预取、头尾停住

    private static func testLockedSteppingBoundsPrefetchAndCrop(root: URL) async throws {
        let host = "pinejay-burst-59.test"
        let state = MockState()
        // 列表（相册）：[300(普通前), 302(连拍封面，位于叠内第2张), 310(普通后)]
        // 连拍叠 6 张：[301, 302, 303, 304, 305, 306]，均为横向 160x100
        let allIDs = [300, 301, 302, 303, 304, 305, 306, 310]
        let burstIDs = [301, 302, 303, 304, 305, 306]
        let (files, fps) = try makeImages(ids: allIDs, sizes: [:], defaultSize: (160, 100), root: root)

        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-b59", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        registerBurstServer(
            host: host,
            feedIDs: [300, 302, 310],
            burstStacks: [burstIDs: 302],
            files: files,
            fps: fps,
            sizes: [:],
            defaultSize: (160, 100),
            state: state
        )

        await controller.loadCategory(.starred)
        try check(controller.photos.map(\.id) == [300, 302, 310], "相册/星标应只列出连拍封面：\(controller.photos.map(\.id))")

        var canvas = CanvasHarness(controller: controller, model: model)
        try await openAndSettle(item: controller.photos[1], canvas: &canvas)
        try check(model.activeRemotePhoto?.photoID == 302, "应打开封面 302")
        try check(controller.burstLockBadge(for: model) == nil, "适合窗口时不应出现连拍标记")

        // 给 303 预先存一份不同裁切（验证裁切不同时按相对位置放，不被 committedGeometry 重置回中心）
        let url303 = controller.originalCache.cacheURL(libraryID: "lib-b59", fingerprint: fps[303]!, fileName: "IMG_303.JPG")
        try FileManager.default.createDirectory(at: url303.deletingLastPathComponent(), withIntermediateDirectories: true)
        try files[303]!.write(to: url303)
        var croppedAdj = Adjustments()
        croppedAdj.geometrySettings = GeometrySettings(cropX: 0.1, cropY: 0.1, cropWidth: 0.75, cropHeight: 0.75)
        try model.editStore?.save(url303, state: PhotoEditState(settings: croppedAdj, filmID: ""))

        // ⌘1 放大到 100% 并停在眼睛位置 (0.37, 0.29)
        let eyeFocus = CGPoint(x: 0.37, y: 0.29)
        canvas.zoomToActual(focus: eyeFocus)
        try check(model.fullResolution == true, "放大时 fullResolution 应为 true")
        try check(controller.burstLockBadge(for: model) == PinejayBurstLockBadge(position: 2, total: 6), "锁定后应显示 2 / 6")

        // 锁定时预取列表应为叠内前后各两张（默认向右优先：303, 304, 301）
        let neighbors = controller.preferredPrefetchNeighbors(aroundPhotoID: 302, libraryID: "lib-b59").map(\.id)
        try check(neighbors == [303, 304, 301], "锁定时预取应改为叠内前后各两张，实际 \(neighbors)")

        // 按右键：302 -> 303（叠内第 3 张，有不同裁切），位置、倍率、fullResolution 不变
        let revBefore = model.sourceRevision
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "右键应在叠内翻到 303")
        try await waitForSourceChange(from: revBefore, in: model)
        try check(controller.activeBurstTransitionSnapshot(for: model)?.targetPhotoID == 303, "切图渲染前应有上一帧过渡快照")
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: 303, in: model)
        canvas.handleRenderedResultIfReady()
        try check(controller.activeBurstTransitionSnapshot(for: model) == nil, "新图出帧后应清掉过渡快照")
        try check(model.activeRemotePhoto?.photoID == 303, "应切到叠内 303")
        try check(canvas.viewport.pixelMode && abs(canvas.viewport.magnification - 1) < 0.001, "倍率应保持 100%")
        try check(abs(canvas.viewport.focus.x - eyeFocus.x) < 0.001 && abs(canvas.viewport.focus.y - eyeFocus.y) < 0.001, "相对位置应保持在眼睛处：\(canvas.viewport.focus)")
        try check(model.fullResolution == true, "换照片后 fullResolution 必须继续为 true")
        try check(controller.burstLockBadge(for: model) == PinejayBurstLockBadge(position: 3, total: 6), "标记应更新为 3 / 6")

        // 叠内位置 3（303）预取应包含前后各两张：304, 305, 302, 301
        let neighborsMid = controller.preferredPrefetchNeighbors(aroundPhotoID: 303, libraryID: "lib-b59").map(\.id)
        try check(neighborsMid == [304, 305, 302, 301], "叠中间预取应为前后各两张，实际 \(neighborsMid)")

        // 再放大到 2.5× 并移到另一位置，测试非 100% 的倍率也保持不变，同时翻到叠尾 306
        canvas.zoomBy(2.5, anchor: CGPoint(x: 0.62, y: 0.41))
        let zoomedViewport = canvas.viewport
        for expectedID in [304, 305, 306] {
            let rev = model.sourceRevision
            try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "应翻到 \(expectedID)")
            try await waitForSourceChange(from: rev, in: model)
            try canvas.handleSourceChangeAndResult()
            try await waitUntilRendered(photoID: expectedID, in: model)
            canvas.handleRenderedResultIfReady()
            try check(canvas.viewport == zoomedViewport, "自定义倍率翻到 \(expectedID) 后 viewport 应完全不变")
        }
        try check(controller.burstLockBadge(for: model) == PinejayBurstLockBadge(position: 6, total: 6), "叠尾标记应为 6 / 6")

        // Group 60: 叠尾再按右键 -> 停住，不跳到 310，也不绕回 301
        let steppedPastTail = controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio)
        try check(!steppedPastTail && model.activeRemotePhoto?.photoID == 306, "叠尾按右键必须停住")

        // 翻回叠头 301，再按左键 -> 停住，不跳到 300，也不绕回 306
        for expectedID in [305, 304, 303, 302, 301] {
            let rev = model.sourceRevision
            try check(controller.stepPhoto(delta: -1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "向左应翻到 \(expectedID)")
            try await waitForSourceChange(from: rev, in: model)
            try canvas.handleSourceChangeAndResult()
            try await waitUntilRendered(photoID: expectedID, in: model)
            canvas.handleRenderedResultIfReady()
        }
        let steppedBeforeHead = controller.stepPhoto(delta: -1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio)
        try check(!steppedBeforeHead && model.activeRemotePhoto?.photoID == 301, "叠头按左键必须停住")
    }

    // MARK: - 61: 叠里非封面回到适合窗口后接着翻出去（相册 vs 文件夹）

    private static func testUnzoomedStepFromBurstCoverAndFolderList(root: URL) async throws {
        let host = "pinejay-burst-61.test"
        let state = MockState()
        let burstIDs = [401, 402, 403]
        let allIDs = [400, 401, 402, 403, 404]
        let (files, fps) = try makeImages(ids: allIDs, sizes: [:], defaultSize: (160, 100), root: root)
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-b61", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        // 相册/星标：只列封面 402
        registerBurstServer(
            host: host,
            feedIDs: [400, 402, 404],
            burstStacks: [burstIDs: 402],
            files: files,
            fps: fps,
            sizes: [:],
            defaultSize: (160, 100),
            state: state
        )

        await controller.loadCategory(.starred)
        var canvas = CanvasHarness(controller: controller, model: model)
        try await openAndSettle(item: controller.photos[1], canvas: &canvas) // 打开封面 402
        canvas.zoomToActual(focus: CGPoint(x: 0.4, y: 0.4))

        // 在叠里向右翻到非封面 403（403 不在 photos 列表里）
        let rev1 = model.sourceRevision
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "应翻到非封面 403")
        try await waitForSourceChange(from: rev1, in: model)
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: 403, in: model)
        try check(!controller.photos.contains(where: { $0.id == 403 }), "403 不在相册列表里")

        // 回到适合窗口：标记消失，按右键从封面 402 的位置翻到列表下一张 404！
        canvas.fit()
        try check(controller.burstLockBadge(for: model) == nil, "回到适合窗口后标记应消失")
        let rev2 = model.sourceRevision
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "从叠内非封面回到适合窗口后按右键不能卡死")
        try await waitForSourceChange(from: rev2, in: model)
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: 404, in: model)
        try check(model.activeRemotePhoto?.photoID == 404, "应从封面位置翻到 404，实际 \(String(describing: model.activeRemotePhoto?.photoID))")

        // 文件夹场景：所有连拍逐张列出 [400, 401, 402, 403, 404]，停在 401 回到适合窗口后按右键应按列表去 402
        controller.photos = allIDs.map { PinejayPhotoItem(id: $0, width: 160, height: 100, available: true) }
        try await openAndSettle(item: controller.photos[1], canvas: &canvas) // 401
        canvas.zoomToActual(focus: CGPoint(x: 0.5, y: 0.5))
        canvas.fit()
        let rev3 = model.sourceRevision
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "文件夹模式回适合窗口按右键")
        try await waitForSourceChange(from: rev3, in: model)
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: 402, in: model)
        try check(model.activeRemotePhoto?.photoID == 402, "文件夹视图应按列表顺序翻到 402")
    }

    // MARK: - 62: 连按、失败、取消、中途点开别的照片不残留

    private static func testRapidPressFailureCancelAndManualSwitchNoLeak(root: URL) async throws {
        let host = "pinejay-burst-62.test"
        let state = MockState()
        let burstIDs = [501, 502, 503, 504]
        let allIDs = [501, 502, 503, 504, 599]
        let (files, fps) = try makeImages(ids: allIDs, sizes: [:], defaultSize: (160, 100), root: root)
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-b62", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        registerBurstServer(
            host: host,
            feedIDs: [501, 599],
            burstStacks: [burstIDs: 501],
            files: files,
            fps: fps,
            sizes: [:],
            defaultSize: (160, 100),
            state: state
        )

        await controller.loadCategory(.starred)
        var canvas = CanvasHarness(controller: controller, model: model)
        try await openAndSettle(item: controller.photos[0], canvas: &canvas) // 501
        let focus = CGPoint(x: 0.33, y: 0.66)
        canvas.zoomToActual(focus: focus)

        // 62a. 慢速下载下连按两次右键（501 -> 502 -> 503）：最终打开 503 并保留放大状态，中间取消的 502 不干扰
        state.lock.withLock { state.slowDownloadIDs = [502, 503] }
        let revRapid = model.sourceRevision
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "第一次右键 -> 502")
        try await Task.sleep(nanoseconds: 50_000_000)
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "第二次右键 -> 503")
        try await waitForSourceChange(from: revRapid, in: model, timeout: 15)
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: 503, in: model)
        try check(model.activeRemotePhoto?.photoID == 503, "连按两次应落到 503")
        try check(canvas.viewport.pixelMode && abs(canvas.viewport.focus.x - focus.x) < 0.001, "连按落点应保留放大位置")

        // 62b. 下一张 504 下载失败 -> 清空保留令牌；随后手动点开不相干的 599，必须回到适合窗口
        state.lock.withLock { state.slowDownloadIDs = []; state.failDownloadIDs = [504] }
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "尝试翻到会失败的 504")
        try await PinejayRenderTests.eventually("504 失败") { controller.openError != nil }
        try check(controller.burstZoom.pendingPreservation == nil && controller.burstZoom.armedPreservation == nil, "失败后保留令牌必须清空")
        try await openAndSettle(item: controller.photos[1], canvas: &canvas) // 599
        try check(model.activeRemotePhoto?.photoID == 599 && !canvas.isZoomed && !model.fullResolution, "失败后点开不相干照片 599 必须回到适合窗口")

        // 62c. 取消下载后不残留：回到 501 放大 -> 慢速翻 502 -> 取消 -> 点开 599 必须回到适合窗口
        try await openAndSettle(item: controller.photos[0], canvas: &canvas) // 501
        canvas.zoomToActual(focus: focus)
        state.lock.withLock { state.failDownloadIDs = []; state.slowDownloadIDs = [502] }
        // 清理 502 缓存确保走慢下载
        _ = await controller.clearEvictableCache()
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "开始慢下载 502")
        try await Task.sleep(nanoseconds: 50_000_000)
        controller.cancelActiveDownload()
        try check(controller.burstZoom.pendingPreservation == nil && controller.burstZoom.armedPreservation == nil, "取消后保留令牌必须清空")
        try await openAndSettle(item: controller.photos[1], canvas: &canvas) // 599
        try check(model.activeRemotePhoto?.photoID == 599 && !canvas.isZoomed && !model.fullResolution, "取消后点开 599 必须回到适合窗口")

        // 62d. 中途点了别的照片：回到 501 放大 -> 慢速翻 502 -> 中途点 599 -> 599 必须回到适合窗口
        try await openAndSettle(item: controller.photos[0], canvas: &canvas) // 501
        canvas.zoomToActual(focus: focus)
        _ = await controller.clearEvictableCache()
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "开始慢下载 502")
        try await Task.sleep(nanoseconds: 40_000_000)
        try await openAndSettle(item: controller.photos[1], canvas: &canvas) // 中途直接点 599
        try check(model.activeRemotePhoto?.photoID == 599 && !canvas.isZoomed && !model.fullResolution, "中途点开 599 必须回到适合窗口")
    }

    // MARK: - 63: 横竖方向不同回到适合窗口

    private static func testOrientationMismatchResetsToFit(root: URL) async throws {
        let host = "pinejay-burst-63.test"
        let state = MockState()
        // 601 横 (160x100)，602 竖 (100x160)，603 横 (160x100)
        let burstIDs = [601, 602, 603]
        let sizes: [Int: (Int, Int)] = [601: (160, 100), 602: (100, 160), 603: (160, 100)]
        let (files, fps) = try makeImages(ids: burstIDs, sizes: sizes, defaultSize: (160, 100), root: root)
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-b63", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        registerBurstServer(
            host: host,
            feedIDs: [601],
            burstStacks: [burstIDs: 601],
            files: files,
            fps: fps,
            sizes: sizes,
            defaultSize: (160, 100),
            state: state
        )

        await controller.loadCategory(.starred)
        var canvas = CanvasHarness(controller: controller, model: model)
        try await openAndSettle(item: controller.photos[0], canvas: &canvas) // 601 横
        canvas.zoomToActual(focus: CGPoint(x: 0.42, y: 0.35))

        // 横 -> 竖：必须回到适合窗口
        let rev1 = model.sourceRevision
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "横切竖")
        try await waitForSourceChange(from: rev1, in: model)
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: 602, in: model)
        canvas.handleRenderedResultIfReady()
        try check(model.activeRemotePhoto?.photoID == 602, "应打开竖图 602")
        try check(!canvas.isZoomed && !model.fullResolution, "横切竖必须回到适合窗口")

        // 在竖图 602 上再放大，竖 -> 横 (603)：同样回到适合窗口
        canvas.zoomToActual(focus: CGPoint(x: 0.5, y: 0.3))
        let rev2 = model.sourceRevision
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "竖切横")
        try await waitForSourceChange(from: rev2, in: model)
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: 603, in: model)
        canvas.handleRenderedResultIfReady()
        try check(model.activeRemotePhoto?.photoID == 603 && !canvas.isZoomed && !model.fullResolution, "竖切横必须回到适合窗口")
    }

    // MARK: - 64: 非连拍照片与本地文件不受影响

    private static func testNonBurstAndLocalFilesUnchanged(root: URL) async throws {
        let host = "pinejay-burst-64.test"
        let state = MockState()
        let ids = [701, 702]
        let (files, fps) = try makeImages(ids: ids, sizes: [:], defaultSize: (160, 100), root: root)
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-b64", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        registerBurstServer(
            host: host,
            feedIDs: ids,
            burstStacks: [:], // 非连拍
            files: files,
            fps: fps,
            sizes: [:],
            defaultSize: (160, 100),
            state: state
        )

        await controller.loadCategory(.starred)
        var canvas = CanvasHarness(controller: controller, model: model)
        try await openAndSettle(item: controller.photos[0], canvas: &canvas) // 701
        canvas.zoomToActual(focus: CGPoint(x: 0.25, y: 0.25))
        try check(controller.burstLockBadge(for: model) == nil, "非连拍照片放大不应出现连拍标记")

        let rev = model.sourceRevision
        try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "非连拍可正常翻页")
        try await waitForSourceChange(from: rev, in: model)
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: 702, in: model)
        try check(model.activeRemotePhoto?.photoID == 702 && !canvas.isZoomed && !model.fullResolution, "非连拍翻页照旧回到适合窗口")

        // 本地文件：打开本地照片后清掉远端连拍状态，再放大翻到本地下一张应回到适合窗口
        let localDir = root.appendingPathComponent("local-burst-64", isDirectory: true)
        try FileManager.default.createDirectory(at: localDir, withIntermediateDirectories: true)
        let local1 = localDir.appendingPathComponent("L001.jpg")
        let local2 = localDir.appendingPathComponent("L002.jpg")
        try files[701]!.write(to: local1)
        try files[702]!.write(to: local2)
        let revLocal1 = model.sourceRevision
        model.open(local1)
        try await waitForSourceChange(from: revLocal1, in: model)
        try canvas.handleSourceChangeAndResult()
        try await PinejayRenderTests.eventually("本地照片 1 渲染") { model.file?.standardizedFileURL == local1.standardizedFileURL && model.result != nil }
        try check(model.activeRemotePhoto == nil && controller.burstZoom.activeStack == nil, "切到本地文件应清空远端连拍上下文")
        canvas.zoomToActual(focus: CGPoint(x: 0.3, y: 0.3))
        let revLocal2 = model.sourceRevision
        model.open(local2)
        try await waitForSourceChange(from: revLocal2, in: model)
        try canvas.handleSourceChangeAndResult()
        try await PinejayRenderTests.eventually("本地照片 2 渲染") { model.file?.standardizedFileURL == local2.standardizedFileURL && model.result != nil }
        try check(!canvas.isZoomed && !model.fullResolution, "本地文件翻页应照旧回到适合窗口")
    }

    // MARK: - 65: 长叠窗口边缘自动续窗

    private static func testLongBurstWindowExtension(root: URL) async throws {
        let host = "pinejay-burst-65.test"
        let state = MockState()
        // 整叠 9 张（801...809），服务端每次只返回前后各 2 张（模拟真实 100 张截断窗口）
        let burstIDs = Array(801...809)
        let (files, fps) = try makeImages(ids: burstIDs, sizes: [:], defaultSize: (160, 100), root: root)
        let (controller, model, cleanup) = try makeHarness(host: host, libraryID: "lib-b65", root: root)
        defer { cleanup(); MockPinejayURLProtocol.unregister(host: host) }

        registerBurstServer(
            host: host,
            feedIDs: [801],
            burstStacks: [burstIDs: 801],
            files: files,
            fps: fps,
            sizes: [:],
            defaultSize: (160, 100),
            windowRadius: 2,
            state: state
        )

        await controller.loadCategory(.starred)
        var canvas = CanvasHarness(controller: controller, model: model)
        try await openAndSettle(item: controller.photos[0], canvas: &canvas) // 801 (窗口初始仅 801..803)
        let focus = CGPoint(x: 0.44, y: 0.38)
        canvas.zoomToActual(focus: focus)

        // 连续向右翻过初始窗口边界直到 809，并核对每一步都保持放大位置与计数
        for (stepIdx, expectedID) in (802...809).enumerated() {
            let rev = model.sourceRevision
            try check(controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "长叠应能跨窗翻到 \(expectedID)")
            try await waitForSourceChange(from: rev, in: model)
            try canvas.handleSourceChangeAndResult()
            try await waitUntilRendered(photoID: expectedID, in: model)
            try check(abs(canvas.viewport.focus.x - focus.x) < 0.001 && canvas.viewport.pixelMode, "长叠第 \(stepIdx + 2) 张应保持放大位置")
            try check(controller.burstLockBadge(for: model) == PinejayBurstLockBadge(position: stepIdx + 2, total: 9), "长叠计数应对得上")
        }
        try check(!controller.stepPhoto(delta: 1, in: model, viewport: canvas.viewport, actualToFitRatio: canvas.actualToFitRatio), "长叠到达第 9/9 张后应停住")
    }

    // MARK: - 66: 浮层标记多语言与尺寸检查

    private static func testBurstLockBadgeRenderingAndAccessibility() throws {
        let savedArgDomain = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)
        defer { UserDefaults.standard.setVolatileDomain(savedArgDomain, forName: UserDefaults.argumentDomain) }

        let cases: [(AppLanguage, String)] = [
            (.zhHans, "连拍 3 / 12"),
            (.de, "Serienbild 3 / 12"),
            (.en, "Burst 3 / 12")
        ]
        for (lang, expected) in cases {
            var domain = savedArgDomain
            domain[L10n.preferenceKey] = lang.rawValue
            UserDefaults.standard.setVolatileDomain(domain, forName: UserDefaults.argumentDomain)
            let badge = PinejayBurstLockBadge(position: 3, total: 12)
            try check(badge.text == expected, "\(lang.rawValue) 文案不符：期望 \(expected)，实际 \(badge.text)")
            let host = NSHostingView(
                rootView: PinejayBurstLockBadgeView(badge: badge)
                    .environment(\.locale, Locale(identifier: lang.rawValue))
                    .preferredColorScheme(.dark)
            )
            host.appearance = NSAppearance(named: .darkAqua)
            host.layoutSubtreeIfNeeded()
            let size = host.fittingSize
            try check(size.height > 18 && size.height <= 32, "\(lang.rawValue) 标记应单行紧凑，高 \(size.height)")
            try check(size.width > 50 && size.width <= 200, "\(lang.rawValue) 标记在窄窗内不应过宽，宽 \(size.width)")
        }
    }

    // MARK: - 辅助工具

    private static func makeHarness(
        host: String,
        libraryID: String,
        root: URL
    ) throws -> (PinejayLibraryController, EditorModel, () -> Void) {
        let suite = "pinejay-burst-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        let connection = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try connection.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.1", platform: "linux", libraryID: libraryID, photos: 20, starred: 10, albums: 0),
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
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: dir.appendingPathComponent("model"))
        controller.attach(to: model)
        return (controller, model, { defaults.removePersistentDomain(forName: suite) })
    }

    private static func makeImages(
        ids: [Int],
        sizes: [Int: (Int, Int)],
        defaultSize: (Int, Int),
        root: URL
    ) throws -> ([Int: Data], [Int: String]) {
        var files: [Int: Data] = [:]
        var fps: [Int: String] = [:]
        for (i, id) in ids.enumerated() {
            let (w, h) = sizes[id] ?? defaultSize
            let r = UInt8((60 + i * 21) % 240)
            let g = UInt8((90 + i * 17) % 240)
            let b = UInt8((120 + i * 13) % 240)
            let data = try makeSyntheticJPEG(width: w, height: h, r: r, g: g, b: b, paddingBytes: 60_000 + i * 137)
            files[id] = data
            fps[id] = try fingerprintOf(data, tempDir: root)
        }
        return (files, fps)
    }

    private static func registerBurstServer(
        host: String,
        feedIDs: [Int],
        burstStacks: [[Int]: Int],
        files: [Int: Data],
        fps: [Int: String],
        sizes: [Int: (Int, Int)],
        defaultSize: (Int, Int),
        windowRadius: Int = 100,
        state: MockState
    ) {
        MockPinejayURLProtocol.register(host: host) { req in
            let url = req.url!
            if url.path == "/api/v1/photos" {
                let items = feedIDs.map { id -> [String: Any] in
                    let (w, h) = sizes[id] ?? defaultSize
                    return [
                        "id": id,
                        "taken": ["at": String(format: "2024-06-01T10:00:%02d", id % 60)],
                        "width": w, "height": h,
                        "adjusted": false, "edited": false, "starred": true,
                        "available": true, "has_raw": false, "burst": 0
                    ]
                }
                let (r, d) = try jsonResponse(url, object: ["photos": items, "next_cursor": NSNull(), "total": items.count])
                return .simple(r, d)
            }
            if url.path.hasPrefix("/api/v1/files/") && url.path.hasSuffix("/edit") {
                let parts = url.path.split(separator: "/")
                let fid = Int(parts[3]) ?? 0
                let (r, d) = try jsonResponse(url, object: [
                    "epoch": "ep-burst", "file_id": fid, "photo_id": fid, "file_name": "IMG_\(fid).JPG",
                    "fingerprint": fps[fid] ?? "", "version": 0, "seq": 0, "cleared": false,
                    "state": NSNull(), "unknown_slices": NSNull(), "summary": NSNull(), "snapshots_count": 0
                ])
                return .simple(r, d)
            }
            if url.path.hasPrefix("/api/v1/photos/") {
                let parts = url.path.split(separator: "/")
                if parts.count == 4, let pid = Int(parts[3]), let data = files[pid] {
                    state.lock.withLock { state.detailRequests.append(pid) }
                    var similarObj: [String: Any] = ["burst": [], "burst_start": 0, "burst_total": 0, "burst_cover": NSNull(), "small": []]
                    for (stackIDs, coverID) in burstStacks {
                        if let pos = stackIDs.firstIndex(of: pid) {
                            let start = max(0, pos - windowRadius)
                            let end = min(stackIDs.count - 1, pos + windowRadius)
                            let slice = Array(stackIDs[start...end]).map { sid -> [String: Any] in
                                let (w, h) = sizes[sid] ?? defaultSize
                                return [
                                    "id": sid,
                                    "taken": ["at": String(format: "2024-06-01T10:00:%02d", sid % 60)],
                                    "width": w, "height": h,
                                    "adjusted": false, "edited": false, "starred": true,
                                    "available": true, "has_raw": false, "burst": 0
                                ]
                            }
                            similarObj = [
                                "burst": slice,
                                "burst_start": start,
                                "burst_total": stackIDs.count,
                                "burst_cover": coverID,
                                "small": []
                            ]
                            break
                        }
                    }
                    let (r, d) = try jsonResponse(url, object: [
                        "id": pid, "available": true, "edits": [],
                        "similar": similarObj,
                        "files": [[
                            "id": pid, "rel_path": "IMG_\(pid).JPG", "name": "IMG_\(pid).JPG",
                            "kind": "jpeg", "role": "primary", "size": data.count,
                            "fingerprint": fps[pid]!, "download_url": "/api/v1/files/\(pid)/original"
                        ]]
                    ])
                    return .simple(r, d)
                }
            }
            if url.path.hasPrefix("/api/v1/files/") && url.path.hasSuffix("/original") {
                let parts = url.path.split(separator: "/")
                if parts.count == 5, let fid = Int(parts[3]), let data = files[fid] {
                    let (shouldFail, isSlow) = state.lock.withLock { () -> (Bool, Bool) in
                        state.downloadRequests.append(fid)
                        return (state.failDownloadIDs.contains(fid), state.slowDownloadIDs.contains(fid))
                    }
                    if shouldFail {
                        let (r, d) = try jsonResponse(url, status: 500, object: ["error": ["code": "internal", "message": "模拟下载失败"]])
                        return .simple(r, d)
                    }
                    let resp = HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1", headerFields: ["Content-Length": "\(data.count)"])!
                    if isSlow {
                        let chunks = stride(from: 0, to: data.count, by: 8192).map { data.subdata(in: $0..<min(data.count, $0 + 8192)) }
                        return .chunked(resp, chunks, delayMs: 35)
                    }
                    return .simple(resp, data)
                }
            }
            let (r, d) = try jsonResponse(url, status: 404, object: ["error": ["code": "not_found", "message": "404"]])
            return .simple(r, d)
        }
    }

    private static func openAndSettle(item: PinejayPhotoItem, canvas: inout CanvasHarness) async throws {
        let revBefore = canvas.model.sourceRevision
        canvas.controller.openPhoto(item, in: canvas.model)
        try await waitForSourceChange(from: revBefore, in: canvas.model)
        try canvas.handleSourceChangeAndResult()
        try await waitUntilRendered(photoID: item.id, in: canvas.model)
        canvas.handleRenderedResultIfReady()
    }

    private static func waitForSourceChange(from previous: UUID, in model: EditorModel, timeout: TimeInterval = 15) async throws {
        try await PinejayRenderTests.eventually("等待 sourceRevision 切换", timeout: timeout) {
            model.sourceRevision != previous
        }
    }

    private static func waitUntilRendered(photoID: Int, in model: EditorModel, timeout: TimeInterval = 15) async throws {
        try await PinejayRenderTests.eventually("等待照片 \(photoID) 渲染完成", timeout: timeout) {
            model.activeRemotePhoto?.photoID == photoID && model.result != nil && !model.busy
        }
    }
}
