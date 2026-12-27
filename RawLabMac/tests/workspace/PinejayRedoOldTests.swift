import AppKit
import CoreGraphics
import Foundation
import ImageIO
import RawLabKit
import RawLabNative
import SwiftUI
import UniformTypeIdentifiers

/// 老照片 AI 降噪批量重修全覆盖自动化测试（Groups 82–91）与中/德文离屏截图生成。
@MainActor
enum PinejayRedoOldTests {

    static func runAll(root: URL) async throws {
        try await testGroup82FilterQueryPaginationAndExclude(root: root)
        print("PASS: 82. 挑照片条件参数（年份/ISO/星标/未修/RAW）、分页去重与单独去掉不做")

        try await testGroup83TrialHighestISOCancelReuseAndReadOnly(root: root)
        print("PASS: 83. 试一张默认挑最高 ISO、切换取消、改强度/拖局部不重算 AI 且绝不写编辑")

        try await testGroup84BatchOnlyChangesDenoiseAndFailureKeepsNoEdit(root: root)
        print("PASS: 84. 整批只改降噪别的参数一字不变、渲染失败/缺外观/更新版本/不支持格式不留编辑")

        try await testGroup85VersionConflictAndLocalOutboxPreserved(root: root)
        print("PASS: 85. 版本冲突记“这张刚在别处改过”不覆盖、本机未传编辑优先保留不丢")

        try await testGroup86UndoBatchWithModifiedSkippedAndRestartPersistence(root: root)
        print("PASS: 86. 整批撤销（原未修清掉、原有退回含成片、之后改过不动并列出、重开仍可撤销只留最近一批）")

        try await testGroup87OpenPhotoDeferredAndNotOverwritten(root: root)
        print("PASS: 87. 编辑器正打开的那张先跳过最后做，做完编辑器见新编辑且不被旧版盖回")

        try await testGroup88MutualExclusionAndScreenshots(root: root)
        print("PASS: 88. 与按相册导出互斥、更新守卫及中/德文离屏截图")

        try await testGroup89ReviewFixesNoDataLoss(root: root)
        print("PASS: 89. 渲染中途打开重算、写编辑期间修改不盖回、落盘早于传成片、超时重发判等")

        try await testGroup90ReviewFixesUndoAndTrialCropMath(root: root)
        print("PASS: 90. 停止后撤销开着的照片、解不开不清空、清缓存撤销重开、断网续撤、100%局部算法与关面板释放")

        try await testGroup91BatchesStaySeparateAndTrialKeepsUp(root: root)
        print("PASS: 91. 两批撤销记录不混、取编辑途中的修改不丢、试一张算完跟上新的强度和取景、整像素取景")
    }

    // MARK: - Group 82: 筛选条件参数、分页去重、只列 RAW、去掉的不做

    private static func testGroup82FilterQueryPaginationAndExclude(root: URL) async throws {
        let dir = root.appendingPathComponent("g82", isDirectory: true)
        let harness = try makeHarness(host: "redo-g82.local", libraryID: "lib-ro82", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g82.local", libraryID: "lib-ro82", root: dir)
        defer { server.close() }

        try server.addRawPhoto(1, name: "OLD_1.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 50), year: 2019, iso: 3200, starred: true, edited: false)
        try server.addRawPhoto(2, name: "OLD_2.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 90), year: 2020, iso: 1600, starred: false, edited: false)
        try server.addRawPhoto(3, name: "OLD_3.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 130), year: 2020, iso: 1600, starred: false, edited: true)
        try server.addRawPhoto(4, name: "NEW_4.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 170), year: 2025, iso: 3200, starred: true, edited: false)
        try server.addNonRawPhoto(5, name: "OLD_JPG.JPG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 210), year: 2019, iso: 3200)

        let redo = harness.controller.redoOld
        redo.pageSize = 1 // 强制走多页分页
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { _, _ in }
        redo.batchRenderOperation = makeFastFakeBatchRender()

        // 1. 默认条件：五年前、ISO 1600+、不限星标、只要未修、只要 RAW
        let expectedDefaultYear = PinejayRedoOldFilter.defaultMaxYear()
        try check(redo.filter.maxYear == expectedDefaultYear, "默认年份应为五年前（\(expectedDefaultYear)），实际 \(redo.filter.maxYear)")
        try check(redo.filter.isoMin == .iso1600, "默认感光度应为 1600")
        try check(!redo.filter.starredOnly && redo.filter.uneditedOnly, "默认应不限星标、只要未修")

        redo.open()
        await redo.waitForCatalogLoad()
        let firstReq = server.lastPhotosQuery()
        try check(firstReq["has_raw"] == "true", "必须传 has_raw=true")
        try check(firstReq["date_to"] == "\(expectedDefaultYear)-12-31", "date_to 应匹配默认年份，实际 \(firstReq)")
        try check(firstReq["iso_min"] == "1600", "iso_min 应为 1600")
        try check(firstReq["edited"] == "false", "只要未修时应传 edited=false")
        try check(firstReq["starred"] == nil, "不限星标时不应传 starred")
        try check(redo.catalogItems.map(\.id) == [1, 2], "分页后应只列出符合条件的 RAW [1, 2]，实际 \(redo.catalogItems.map(\.id))")

        // 2. 改条件立刻更新请求和张数
        redo.updateFilter {
            $0.maxYear = 2025
            $0.isoMin = .iso3200
            $0.starredOnly = true
            $0.uneditedOnly = false
        }
        await redo.waitForCatalogLoad()
        let secondReq = server.lastPhotosQuery()
        try check(secondReq["date_to"] == "2025-12-31", "改年份应立刻更新 date_to")
        try check(secondReq["iso_min"] == "3200", "改感光度应立刻更新 iso_min")
        try check(secondReq["starred"] == "true", "开星标应传 starred=true")
        try check(secondReq["edited"] == nil, "关只要未修时不应传 edited")
        try check(redo.catalogItems.map(\.id) == [1, 4], "新条件应匹配 [1, 4]，实际 \(redo.catalogItems.map(\.id))")

        // 3. 单独去掉 #4，只做 #1
        redo.excludePhoto(4)
        try check(redo.selectedPhotoCount == 1 && redo.selectedCatalogItems.map(\.id) == [1], "去掉 #4 后应只剩 #1")
        try check(redo.startBatch(), "应成功启动整批重修")
        await redo.waitForBatchCompletion()
        try check(redo.phase == .completed && redo.succeededCount == 1, "应完成 1 张")
        try check(server.editCount(forPhotoID: 1) == 1 && server.editCount(forPhotoID: 4) == 0, "去掉的照片绝不能被修改")
    }

    // MARK: - Group 83: 试一张默认挑最高 ISO、切换取消、改强度/拖局部不重算 AI、不写编辑

    private static func testGroup83TrialHighestISOCancelReuseAndReadOnly(root: URL) async throws {
        let dir = root.appendingPathComponent("g83", isDirectory: true)
        let harness = try makeHarness(host: "redo-g83.local", libraryID: "lib-ro83", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g83.local", libraryID: "lib-ro83", root: dir)
        defer { server.close() }

        try server.addRawPhoto(11, name: "ISO800.DNG", bytes: try makeTaggedJPEG(width: 120, height: 80, shade: 60), year: 2019, iso: 800, starred: false, edited: false)
        try server.addRawPhoto(12, name: "ISO6400.DNG", bytes: try makeTaggedJPEG(width: 120, height: 80, shade: 120), year: 2019, iso: 6400, starred: false, edited: false)
        try server.addRawPhoto(13, name: "ISO1600.DNG", bytes: try makeTaggedJPEG(width: 120, height: 80, shade: 180), year: 2019, iso: 1600, starred: false, edited: false)

        let redo = harness.controller.redoOld
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { _, _ in }

        let fullPrepareCount = TestSyncBox<Int>(0)
        let strengthOnlyCount = TestSyncBox<Int>(0)
        let cropMoveCount = TestSyncBox<Int>(0)
        let cancelledFirst = TestSyncBox<Bool>(false)
        let slowFirstPhoto = TestSyncBox<Bool>(false)
        let sampleCG = makeSolidCGImage(width: 120, height: 80, r: 90, g: 120, b: 140)

        redo.trialOperation = { input, token in
            switch input.kind {
            case .fullPrepare:
                fullPrepareCount.update { $0 += 1 }
                if slowFirstPhoto.get() && input.photoID == 12 {
                    for _ in 0..<80 {
                        if token.isCancelled {
                            cancelledFirst.set(true)
                            throw RenderError.aiCancelled
                        }
                        Thread.sleep(forTimeInterval: 0.01)
                    }
                }
            case .strengthOnly:
                strengthOnlyCount.update { $0 += 1 }
            case .cropMoveOnly:
                cropMoveCount.update { $0 += 1 }
            }
            return PinejayRedoOldController.TrialRenderOutput(
                overviewImage: sampleCG,
                beforeCrop: sampleCG,
                afterCrop: sampleCG,
                nativeSize: CGSize(width: 4000, height: 3000),
                actualNormalizedRect: CGRect(x: max(0, input.cropCenter.x - 0.1), y: max(0, input.cropCenter.y - 0.1), width: 0.2, height: 0.2)
            )
        }

        redo.updateFilter { $0.isoMin = .iso400 }
        await redo.waitForCatalogLoad()
        redo.goToStep(.trial)
        await redo.waitForDefaultTrialSelection()
        await redo.waitForTrialCompletion()

        try check(redo.trialPhotoID == 12, "默认应选中 ISO 最高的那张 (#12, ISO 6400)，实际 \(String(describing: redo.trialPhotoID))")
        try check(redo.trialState == .ready, "试一张应进入 ready，实际 \(redo.trialState)")
        try check(fullPrepareCount.get() == 1, "首次试修应执行 1 次完整 AI 准备")

        // 调整降噪强度与拖动 100% 局部：不得重算 AI！
        redo.updateTrialStrength(65)
        await redo.waitForTrialCompletion()
        redo.updateTrialCropCenter(CGPoint(x: 0.25, y: 0.72))
        await redo.waitForTrialCompletion()
        try check(fullPrepareCount.get() == 1, "改强度和拖局部绝不能重新算 AI，实际 fullPrepare=\(fullPrepareCount.get())")
        try check(strengthOnlyCount.get() == 1 && cropMoveCount.get() == 1, "应分别走局部重渲路径")

        // 切换照片时必须取消上一张
        slowFirstPhoto.set(true)
        redo.selectTrialPhoto(12)
        try await Task.sleep(nanoseconds: 50_000_000)
        redo.selectTrialPhoto(13)
        await redo.waitForTrialCompletion()
        try check(cancelledFirst.get(), "换照片时必须取消上一张正在进行的 AI 试算")
        try check(redo.trialPhotoID == 13 && redo.trialState == .ready, "切换后新照片应完成试修")

        // 试修绝不写任何编辑（远端和本机）
        try check(server.totalPutEdits == 0 && server.totalPutRenders == 0, "试一张绝不能向松鸦写编辑或传成片")
        try check(harness.controller.syncStore.pendingCount(for: "lib-ro83") == 0, "试一张绝不能产生本机待同步队列")
    }

    // MARK: - Group 84: 只改降噪别的参数一字不变 + 渲染失败/缺外观/更新版本/不支持格式不留编辑

    private static func testGroup84BatchOnlyChangesDenoiseAndFailureKeepsNoEdit(root: URL) async throws {
        let dir = root.appendingPathComponent("g84", isDirectory: true)
        let harness = try makeHarness(host: "redo-g84.local", libraryID: "lib-ro84", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g84.local", libraryID: "lib-ro84", root: dir)
        defer { server.close() }

        let pExisting = try server.addRawPhoto(21, name: "EDITED.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 40), year: 2018, iso: 3200, starred: false, edited: false)
        let pMissingLook = try server.addRawPhoto(22, name: "MISSING_LOOK.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 85), year: 2018, iso: 3200, starred: false, edited: false)
        let pNewerEdit = try server.addRawPhoto(23, name: "NEWER.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 130), year: 2018, iso: 3200, starred: false, edited: false)
        let pUnsupportedCam = try server.addRawPhoto(24, name: "UNSUPPORTED.X3F", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 175), year: 2018, iso: 3200, starred: false, edited: false)
        let pRenderFail = try server.addRawPhoto(25, name: "FAIL_RENDER.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 220), year: 2018, iso: 3200, starred: false, edited: false)

        // pExisting：带丰富参数 + 未知字段 + unknown_slices
        var rich = Adjustments()
        rich.exposure = 1.35
        rich.temperature = 5850
        rich.tint = -12
        rich.contrast = 1.18
        rich.highlights = -0.24
        rich.shadows = 0.31
        rich.saturation = 0.09
        let richState = PhotoEditState(settings: rich, filmID: "")
        let baseJSON = try PinejayEditCodec.encodeStateJSON(richState)
        var richDict = PinejayEditCodec.parseJSONObjectDict(baseJSON)!
        richDict["future_custom_tag"] = "keep-me-intact"
        let richJSON = String(decoding: try JSONSerialization.data(withJSONObject: richDict, options: [.sortedKeys]), as: UTF8.self)
        try server.setRawEdit(pExisting, stateJSON: richJSON, unknownSlices: ["extra_module": ["v": 42]])

        // pMissingLook：引用本机不存在的外观
        let missingState = PhotoEditState(settings: Adjustments(), filmID: "custom:MissingFilm99.cube")
        try server.setRawEdit(pMissingLook, stateJSON: try PinejayEditCodec.encodeStateJSON(missingState))

        // pNewerEdit：来自更新版本（required_features）
        var newerDict = PinejayEditCodec.parseJSONObjectDict(try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: Adjustments(), filmID: "")))!
        newerDict["required_features"] = ["future_super_engine_v9"]
        let newerJSON = String(decoding: try JSONSerialization.data(withJSONObject: newerDict, options: [.sortedKeys]), as: UTF8.self)
        try server.setRawEdit(pNewerEdit, stateJSON: newerJSON)

        let redo = harness.controller.redoOld
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { url, _ in
            if url.pathExtension.lowercased() == "x3f" {
                throw PinejayBatchJobError.unsupportedCameraFormatForAI
            }
        }
        redo.strength = 72
        let fastRender = makeFastFakeBatchRender()
        redo.batchRenderOperation = { req, token in
            if req.state.filmID == "custom:MissingFilm99.cube" {
                throw PinejayRenderJobError.missingLook(name: "MissingFilm99.cube")
            }
            if req.original.lastPathComponent.hasSuffix(".dng"),
               let failFP = try? PinejayFingerprint.compute(for: req.original),
               failFP == pRenderFail.fingerprint {
                throw RenderError.failed("模拟 GPU 渲染失败")
            }
            return try fastRender(req, token)
        }

        redo.updateFilter { $0.uneditedOnly = false }
        await redo.waitForCatalogLoad()
        try check(redo.startBatch(), "应启动整批重修")
        await redo.waitForBatchCompletion()

        try check(redo.succeededCount == 1 && redo.failedCount == 4, "应 1 成功 4 失败，实际成功 \(redo.succeededCount) 失败 \(redo.failedCount)")

        // 核对 pExisting：只改了 AI 降噪开关和强度，别的参数、未知字段、unknown_slices 一字不变
        let savedDict = try unwrap(server.editStateDict(for: pExisting), "pExisting 应写回松鸦")
        try check(savedDict["future_custom_tag"] as? String == "keep-me-intact", "未知字段必须一字不变保留")
        let savedUnknown = server.editUnknownSlices(for: pExisting) as? [String: Any]
        try check((savedUnknown?["extra_module"] as? [String: Any])?["v"] as? Int == 42, "unknown_slices 必须原样保留")
        let savedJSON = String(decoding: try JSONSerialization.data(withJSONObject: savedDict), as: UTF8.self)
        guard case .decoded(let decoded) = PinejayEditCodec.decodeStateJSON(savedJSON) else {
            throw TestFailure("无法解码写回后的编辑")
        }
        try check(decoded.settings.aiDenoiseEnabled == true && abs(decoded.settings.aiDenoiseStrength - 72) < 0.01, "应开启 AI 降噪并设为 72%")
        try check(abs(decoded.settings.exposure - 1.35) < 0.0001, "exposure 不得被改")
        try check(abs(decoded.settings.temperature - 5850) < 0.01 && abs(decoded.settings.tint - (-12)) < 0.01, "白平衡不得被改")
        try check(abs(decoded.settings.contrast - 1.18) < 0.001 && abs(decoded.settings.highlights - (-0.24)) < 0.001, "反差和高光不得被改")
        try check(abs(decoded.settings.shadows - 0.31) < 0.001 && abs(decoded.settings.saturation - 0.09) < 0.001, "阴影和饱和度不得被改")
        try check(server.renderVersion(for: pExisting) == 2, "成功后必须把新版本成片传回松鸦")

        // 核对 4 张失败：都不留下新编辑，且原因准确
        try check(server.editVersion(for: pMissingLook) == 1, "缺外观失败不能覆盖原编辑")
        try check(server.editVersion(for: pNewerEdit) == 1, "更新版本编辑失败不能覆盖原编辑")
        try check(server.editVersion(for: pUnsupportedCam) == 0, "不支持格式失败不能留下编辑")
        try check(server.editVersion(for: pRenderFail) == 0, "渲染失败绝不能留下编辑")

        func reasonFor(_ id: Int) -> String {
            guard let item = redo.items.first(where: { $0.id == id }), case .failed(let r) = item.status else { return "" }
            return r
        }
        try check(reasonFor(22).contains("MissingFilm99.cube"), "缺外观应说明外观名，实际：\(reasonFor(22))")
        try check(reasonFor(23).contains("更新版本"), "更新版本应说明原因，实际：\(reasonFor(23))")
        try check(reasonFor(24).contains("不支持 AI 降噪"), "相机格式不支持应说明原因，实际：\(reasonFor(24))")
        try check(reasonFor(25).contains("模拟 GPU 渲染失败"), "渲染失败应说明原因，实际：\(reasonFor(25))")
    }

    // MARK: - Group 85: 版本冲突记“这张刚在别处改过”不覆盖 + 本机未传编辑优先保留不丢

    private static func testGroup85VersionConflictAndLocalOutboxPreserved(root: URL) async throws {
        let dir = root.appendingPathComponent("g85", isDirectory: true)
        let harness = try makeHarness(host: "redo-g85.local", libraryID: "lib-ro85", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g85.local", libraryID: "lib-ro85", root: dir)
        defer { server.close() }

        let bytes1 = try makeTaggedJPEG(width: 96, height: 64, shade: 80)
        let bytes2 = try makeTaggedJPEG(width: 96, height: 64, shade: 160)
        let pConflict = try server.addRawPhoto(31, name: "CONFLICT.DNG", bytes: bytes1, year: 2019, iso: 3200, starred: false, edited: false)
        let pLocalPending = try server.addRawPhoto(32, name: "LOCAL_OUTBOX.DNG", bytes: bytes2, year: 2019, iso: 3200, starred: false, edited: false)

        var srv1 = Adjustments(); srv1.exposure = 0.25
        try server.setRawEdit(pConflict, stateJSON: try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: srv1, filmID: "")))
        var srv2 = Adjustments(); srv2.exposure = -1.0
        try server.setRawEdit(pLocalPending, stateJSON: try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: srv2, filmID: "")))

        // pLocalPending 在本机 outbox 里有还没传上去的编辑（exposure = +2.40，基于 version 1）
        var localAdj = Adjustments(); localAdj.exposure = 2.40
        let localJSON = try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: localAdj, filmID: ""))
        _ = harness.controller.syncStore.enqueueOutbox(
            libraryID: "lib-ro85",
            fingerprint: pLocalPending.fingerprint,
            op: .put,
            stateJSON: localJSON,
            unknownSlicesJSON: nil,
            summary: nil,
            photoID: pLocalPending.id,
            overrideBaseVersion: 1,
            overrideBaseEpoch: "ep-redo"
        )

        let redo = harness.controller.redoOld
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { _, _ in }
        redo.strength = 88
        let fastRender = makeFastFakeBatchRender()

        // 在渲染 pConflict 时，模拟另一台设备抢先把松鸦版本推到 version 2（exposure = +3.0）
        redo.batchRenderOperation = { req, token in
            let fp = try? PinejayFingerprint.compute(for: req.original)
            if fp == pConflict.fingerprint {
                var elsewhere = Adjustments(); elsewhere.exposure = 3.0
                try? server.setRawEdit(pConflict, stateJSON: try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: elsewhere, filmID: "")))
            }
            return try fastRender(req, token)
        }

        redo.updateFilter { $0.uneditedOnly = false }
        await redo.waitForCatalogLoad()
        try check(redo.startBatch(), "应启动整批重修")
        await redo.waitForBatchCompletion()

        // 1. pConflict 必须 409 失败且提示“这张刚在别处改过”，服务端 +3.0 不被覆盖
        guard let conflictItem = redo.items.first(where: { $0.id == 31 }),
              case .failed(let conflictReason) = conflictItem.status else {
            throw TestFailure("pConflict 应失败")
        }
        try check(conflictReason == L10n.text("这张刚在别处改过"), "冲突失败原因应为“这张刚在别处改过”，实际：\(conflictReason)")
        let serverConflictDict = try unwrap(server.editStateDict(for: pConflict), "pConflict 服务端记录应在")
        let serverConflictJSON = String(decoding: try JSONSerialization.data(withJSONObject: serverConflictDict), as: UTF8.self)
        guard case .decoded(let decodedConflict) = PinejayEditCodec.decodeStateJSON(serverConflictJSON) else {
            throw TestFailure("无法解码 pConflict 服务端记录")
        }
        try check(abs(decodedConflict.settings.exposure - 3.0) < 0.001 && !decodedConflict.settings.aiDenoiseEnabled,
                  "版本冲突绝不能覆盖松鸦上的新编辑")

        // 2. pLocalPending 必须基于本机未传编辑 +2.40 打开 AI 降噪，不丢本机改动
        guard let localItem = redo.items.first(where: { $0.id == 32 }),
              case .succeeded = localItem.status else {
            throw TestFailure("pLocalPending 应成功")
        }
        let serverLocalDict = try unwrap(server.editStateDict(for: pLocalPending), "pLocalPending 应写回松鸦")
        let serverLocalJSON = String(decoding: try JSONSerialization.data(withJSONObject: serverLocalDict), as: UTF8.self)
        guard case .decoded(let decodedLocal) = PinejayEditCodec.decodeStateJSON(serverLocalJSON) else {
            throw TestFailure("无法解码 pLocalPending 服务端记录")
        }
        try check(abs(decodedLocal.settings.exposure - 2.40) < 0.001, "必须保留本机未传编辑 exposure=+2.40，实际 \(decodedLocal.settings.exposure)")
        try check(decodedLocal.settings.aiDenoiseEnabled && abs(decodedLocal.settings.aiDenoiseStrength - 88) < 0.01,
                  "应在本机未传编辑上打开 88% AI 降噪")
    }

    // MARK: - Group 86: 整批撤销（原未修清掉、原有退回含成片、之后改过不动并列出、重开仍可撤销只留最近一批）

    private static func testGroup86UndoBatchWithModifiedSkippedAndRestartPersistence(root: URL) async throws {
        let dir = root.appendingPathComponent("g86", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let sharedSyncDir = dir.appendingPathComponent("sync-shared", isDirectory: true)
        let sharedCacheDir = dir.appendingPathComponent("cache-shared", isDirectory: true)
        let server = RedoOldFakeServer(host: "redo-g86.local", libraryID: "lib-ro86", root: dir)
        defer { server.close() }

        let b0 = try makeTaggedJPEG(width: 96, height: 64, shade: 30)
        let b1 = try makeTaggedJPEG(width: 96, height: 64, shade: 65)
        let b2 = try makeTaggedJPEG(width: 96, height: 64, shade: 110)
        let b3 = try makeTaggedJPEG(width: 96, height: 64, shade: 165)
        let b4 = try makeTaggedJPEG(width: 96, height: 64, shade: 215)
        let pFirstBatchOnly = try server.addRawPhoto(40, name: "FIRST_BATCH.DNG", bytes: b0, year: 2019, iso: 3200, starred: false, edited: false)
        let pUnedited = try server.addRawPhoto(41, name: "UNEDITED.DNG", bytes: b1, year: 2019, iso: 3200, starred: false, edited: false)
        let pEdited = try server.addRawPhoto(42, name: "PRIOR_EDITED.DNG", bytes: b2, year: 2019, iso: 3200, starred: false, edited: false)
        let pModifiedAfter = try server.addRawPhoto(43, name: "MODIFIED_LATER.DNG", bytes: b3, year: 2019, iso: 3200, starred: false, edited: false)
        let pLocalModifiedAfter = try server.addRawPhoto(44, name: "LOCAL_MOD_LATER.DNG", bytes: b4, year: 2019, iso: 3200, starred: false, edited: false)

        var priorAdj = Adjustments(); priorAdj.exposure = 0.75; priorAdj.contrast = 1.12
        try server.setRawEdit(pEdited, stateJSON: try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: priorAdj, filmID: "")))

        // 第一次启动会话：跑两批，验证只留最近一批
        let h1 = try makeHarness(host: "redo-g86.local", libraryID: "lib-ro86", root: dir.appendingPathComponent("run1"),
                                 syncDir: sharedSyncDir, cacheDir: sharedCacheDir)
        defer { h1.cleanup() }
        let redo1 = h1.controller.redoOld
        redo1.customAIReadinessBlocker = { nil }
        redo1.customAISupportValidator = { _, _ in }
        redo1.batchRenderOperation = makeFastFakeBatchRender()
        redo1.strength = 80
        redo1.updateFilter { $0.uneditedOnly = false }
        await redo1.waitForCatalogLoad()

        // 第一批只做 #40，然后第二批只做 #41-#44 -> 磁盘里应只留最近这一批，撤销时不触碰 #40
        redo1.excludePhoto(41); redo1.excludePhoto(42); redo1.excludePhoto(43); redo1.excludePhoto(44)
        try check(redo1.startBatch(), "第一批应启动")
        await redo1.waitForBatchCompletion()
        let firstBatchID = redo1.lastBatchRecord?.batchID

        redo1.resetForNewSession()
        redo1.reloadCatalog()
        await redo1.waitForCatalogLoad()
        redo1.excludePhoto(40)
        try check(redo1.startBatch(), "第二批应启动")
        await redo1.waitForBatchCompletion()
        let secondBatchID = redo1.lastBatchRecord?.batchID
        try check(firstBatchID != nil && secondBatchID != nil && firstBatchID != secondBatchID, "磁盘只留最近一批记录")
        try check(redo1.lastBatchRecord?.entries.count == 4, "最近一批应记录 4 张")

        // 模拟 #43 之后在松鸦别处又被改过
        var laterAdj = Adjustments(); laterAdj.exposure = -2.0
        try server.setRawEdit(pModifiedAfter, stateJSON: try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: laterAdj, filmID: "")))

        // 模拟关掉软件再重新打开（构造全新的 controller 和 model，挂同一 syncDir/cacheDir）
        let h2 = try makeHarness(host: "redo-g86.local", libraryID: "lib-ro86", root: dir.appendingPathComponent("run2"),
                                 syncDir: sharedSyncDir, cacheDir: sharedCacheDir)
        defer { h2.cleanup() }
        let redo2 = h2.controller.redoOld
        redo2.customAIReadinessBlocker = { nil }
        redo2.customAISupportValidator = { _, _ in }
        redo2.batchRenderOperation = makeFastFakeBatchRender()

        // 等启动自动同步跑完，再模拟 #44 之后在本机又改过（停留在尚未上传的 outbox）
        await h2.controller.syncCoordinator.syncNow()
        var localLater = Adjustments(); localLater.exposure = 1.9
        _ = h2.controller.syncStore.enqueueOutbox(
            libraryID: "lib-ro86",
            fingerprint: pLocalModifiedAfter.fingerprint,
            op: .put,
            stateJSON: try PinejayEditCodec.encodeStateJSON(PhotoEditState(settings: localLater, filmID: "")),
            unknownSlicesJSON: nil,
            summary: nil,
            photoID: pLocalModifiedAfter.id,
            overrideBaseVersion: server.editVersion(for: pLocalModifiedAfter),
            overrideBaseEpoch: "ep-redo"
        )

        try check(redo2.canUndoLastBatch && redo2.lastBatchRecord?.batchID == secondBatchID, "重开软件后必须仍可撤销最近一批")
        try check(redo2.undoLastBatch(), "应成功启动整批撤销")
        await redo2.waitForUndoCompletion()

        let outcome = try unwrap(redo2.undoOutcome, "撤销完成后应有汇总结果")
        try check(outcome.revertedCount == 2, "应成功退回 2 张（#41 原未修、#42 原已修），实际 \(outcome.revertedCount)")
        try check(Set(outcome.skippedModified.map(\.photoID)) == Set([43, 44]),
                  "之后改过的 #43 与 #44 必须不动并列出，实际 \(outcome.skippedModified.map(\.photoID))")
        try check(outcome.failedItems.isEmpty, "不应有撤销失败项")

        // 核对 #40：属于更早一批，不在最近一批记录内，应保持原状不动
        try check(!server.isEditCleared(for: pFirstBatchOnly) && server.editVersion(for: pFirstBatchOnly) == 1,
                  "#40 属于更早一批，撤销最近一批时不应触碰")
        // 核对 #41：原本未修 -> 已清除，成片也跟着删掉
        try check(server.isEditCleared(for: pUnedited), "#41 原未修，撤销后编辑应被清除")
        try check(server.renderVersion(for: pUnedited) == nil, "#41 撤销清除后成片也应跟着清除")

        // 核对 #42：原本有编辑 -> 退回 +0.75 / contrast 12 且 AI 降噪关闭，成片版本跟着升到最新退回版本
        let reverted42Dict = try unwrap(server.editStateDict(for: pEdited), "#42 应退回原编辑")
        let reverted42JSON = String(decoding: try JSONSerialization.data(withJSONObject: reverted42Dict), as: UTF8.self)
        guard case .decoded(let decoded42) = PinejayEditCodec.decodeStateJSON(reverted42JSON) else {
            throw TestFailure("无法解码 #42 退回结果")
        }
        try check(!decoded42.settings.aiDenoiseEnabled && abs(decoded42.settings.exposure - 0.75) < 0.001 && abs(decoded42.settings.contrast - 1.12) < 0.001,
                  "#42 应退回写之前的样子")
        try check(server.renderVersion(for: pEdited) == server.editVersion(for: pEdited), "#42 成片也应跟着退回新版")

        // 核对 #43：之后在松鸦改过的绝不动
        let kept43Dict = try unwrap(server.editStateDict(for: pModifiedAfter), "#43 应保留之后改过的编辑")
        let kept43JSON = String(decoding: try JSONSerialization.data(withJSONObject: kept43Dict), as: UTF8.self)
        guard case .decoded(let decoded43) = PinejayEditCodec.decodeStateJSON(kept43JSON) else {
            throw TestFailure("无法解码 #43")
        }
        try check(abs(decoded43.settings.exposure - (-2.0)) < 0.001, "#43 之后改过的编辑绝不能被撤销盖掉")
        try check(h2.controller.syncStore.outboxEntry(libraryID: "lib-ro86", fingerprint: pLocalModifiedAfter.fingerprint) != nil,
                  "#44 本机之后改过的 outbox 绝不能被撤销清掉")
    }

    // MARK: - Group 87: 正在编辑器打开着的那张先跳过最后做，编辑器见新编辑不被旧版盖回去

    private static func testGroup87OpenPhotoDeferredAndNotOverwritten(root: URL) async throws {
        let dir = root.appendingPathComponent("g87", isDirectory: true)
        let harness = try makeHarness(host: "redo-g87.local", libraryID: "lib-ro87", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g87.local", libraryID: "lib-ro87", root: dir)
        defer { server.close() }

        let b1 = try makeTaggedJPEG(width: 96, height: 64, shade: 70)
        let b2 = try makeTaggedJPEG(width: 96, height: 64, shade: 130)
        let b3 = try makeTaggedJPEG(width: 96, height: 64, shade: 190)
        let pOpen = try server.addRawPhoto(51, name: "OPEN_IN_EDITOR.DNG", bytes: b1, year: 2019, iso: 3200, starred: false, edited: false)
        let p2 = try server.addRawPhoto(52, name: "SECOND.DNG", bytes: b2, year: 2019, iso: 3200, starred: false, edited: false)
        let p3 = try server.addRawPhoto(53, name: "THIRD.DNG", bytes: b3, year: 2019, iso: 3200, starred: false, edited: false)

        // 先在编辑器里真正打开 #51，并做一点手动调整（exposure = +0.60）
        let openItem = PinejayPhotoItem(id: pOpen.id, width: 96, height: 64, available: true, hasRaw: true)
        harness.controller.openPhoto(openItem, in: harness.model)
        for _ in 0..<200 where harness.model.activeRemotePhoto?.photoID != pOpen.id {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        try check(harness.model.activeRemotePhoto?.photoID == pOpen.id, "编辑器应已打开 #51")
        harness.model.settings.exposure = 0.60
        try check(harness.model.saveEdits(), "应先落盘编辑器修改")
        _ = harness.model.editStore?.flushPendingCommits()

        let redo = harness.controller.redoOld
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { _, _ in }
        redo.strength = 77
        redo.foregroundQuietDelay = 0.02

        let processedOrder = TestSyncBox<[String]>([])
        let fastRender = makeFastFakeBatchRender()
        redo.batchRenderOperation = { req, token in
            if let fp = try? PinejayFingerprint.compute(for: req.original) {
                processedOrder.update { $0.append(fp) }
            }
            return try fastRender(req, token)
        }

        redo.updateFilter { $0.uneditedOnly = false }
        await redo.waitForCatalogLoad()
        try check(redo.startBatch(), "应启动整批重修")
        await redo.waitForBatchCompletion()

        let order = processedOrder.get()
        try check(order.count == 3 && order.last == pOpen.fingerprint,
                  "正在编辑器打开的 #51 必须先跳过、最后才做，实际顺序：\(order)")
        try check(Set(order.prefix(2)) == Set([p2.fingerprint, p3.fingerprint]), "前两张应先做其他照片")

        // 做完后编辑器里必须能直接看到新编辑（AI 降噪开 + 77% + 原曝光 +0.60），且 dirty == false 不会被旧编辑盖回
        try check(harness.model.settings.aiDenoiseEnabled == true, "编辑器里应看到 AI 降噪已打开")
        try check(abs(harness.model.settings.aiDenoiseStrength - 77) < 0.01, "编辑器里应看到 77% 强度")
        try check(abs(harness.model.settings.exposure - 0.60) < 0.001, "编辑器里原有的曝光 +0.60 不能丢失")
        try check(!harness.model.dirty, "同步后编辑器 dirty 必须为 false，防止旧定时保存把新编辑盖回去")

        // 模拟编辑器再触发一次保存检查，远端与本地仍保留 AI 降噪
        _ = harness.model.saveEdits()
        _ = harness.model.editStore?.flushPendingCommits()
        let disk = try harness.model.editStore?.readState(for: unwrap(harness.model.file, "应有打开文件"))
        try check(disk?.state?.settings.aiDenoiseEnabled == true && abs((disk?.state?.settings.aiDenoiseStrength ?? 0) - 77) < 0.01,
                  "本机 edits.db 必须保持新编辑不被旧版盖回去")
    }

    // MARK: - Group 88: 和按相册导出互斥、App 更新守卫 & 中/德文离屏截图

    private static func testGroup88MutualExclusionAndScreenshots(root: URL) async throws {
        let dir = root.appendingPathComponent("g88", isDirectory: true)
        let harness = try makeHarness(host: "redo-g88.local", libraryID: "lib-ro88", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g88.local", libraryID: "lib-ro88", root: dir)
        defer { server.close() }

        let bytes = try makeTaggedJPEG(width: 96, height: 64, shade: 140)
        try server.addRawPhoto(61, name: "MUTEX_1.DNG", bytes: bytes, year: 2019, iso: 3200, starred: false, edited: false)
        server.setAlbum(600, title: "互斥测试相册", photoIDs: [61])

        let redo = harness.controller.redoOld
        let exporter = harness.controller.albumExport
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { _, _ in }

        let gate = DispatchSemaphore(value: 0)
        let fastRender = makeFastFakeBatchRender()
        redo.batchRenderOperation = { req, token in
            _ = gate.wait(timeout: .now() + 2.0)
            return try fastRender(req, token)
        }

        redo.updateFilter { $0.uneditedOnly = false }
        await redo.waitForCatalogLoad()
        try check(redo.startBatch(), "应启动老照片重修")
        try await Task.sleep(nanoseconds: 60_000_000)

        // 1. 老照片重修运行中：App 更新守卫 & 成品图上传排队生效，按相册导出必须被挡住并弹出提示
        try check(harness.model.isAlbumExportActive(), "老照片重修运行中 App 更新守卫必须感知")
        try check(harness.controller.renderUploader.isAlbumExportActive(), "老照片重修运行中成品图上传应排队让路")
        exporter.open(for: .album(id: 600, title: "互斥测试相册", totalHint: 1, isTodo: false, isAuto: false))
        try check(!exporter.isSheetPresented && exporter.busyAlertMessage != nil && exporter.busyAlertIsExternalTask,
                  "老照片重修进行中点相册导出必须弹出互斥提示")
        exporter.busyAlertMessage = nil

        gate.signal()
        await redo.waitForBatchCompletion()

        // 2. 反过来：相册导出运行中点老照片重修必须被挡住并提示
        let expGate = DispatchSemaphore(value: 0)
        exporter.renderOperation = { req, token in
            _ = expGate.wait(timeout: .now() + 2.0)
            return try fastRender(req, token)
        }
        let expOut = dir.appendingPathComponent("exp-out", isDirectory: true)
        try FileManager.default.createDirectory(at: expOut, withIntermediateDirectories: true)
        exporter.options.editedOnly = false
        exporter.options.outputDirectory = expOut
        exporter.open(for: .album(id: 600, title: "互斥测试相册", totalHint: 1, isTodo: false, isAuto: false))
        await exporter.waitForCatalogLoad()
        try check(exporter.startExport(), "应启动相册导出")
        try await Task.sleep(nanoseconds: 60_000_000)

        redo.isSheetPresented = false
        redo.open()
        try check(!redo.isSheetPresented && redo.busyAlertMessage != nil && redo.busyAlertIsExternalTask,
                  "相册导出进行中点老照片重修必须弹出互斥提示")
        expGate.signal()
        await exporter.waitForCompletion()

        // 3. 离屏截图（中文与德语）：挑照片、试一张、进行中、有失败、做完可撤销、侧栏进度
        let shotsDir = ProcessInfo.processInfo.environment["PINEJAY_REDO_OLD_SHOTS_DIR"]
            .flatMap { $0.isEmpty ? nil : URL(fileURLWithPath: $0, isDirectory: true) }
        if let shotsDir {
            try FileManager.default.createDirectory(at: shotsDir, withIntermediateDirectories: true)
        }
        try renderAllRedoOldScreenshots(harness: harness, shotsDir: shotsDir)
    }

    // MARK: - Group 89: 总控评审第 1–4 条（防丢修改）

    private static func testGroup89ReviewFixesNoDataLoss(root: URL) async throws {
        let dir = root.appendingPathComponent("g89", isDirectory: true)
        let harness = try makeHarness(host: "redo-g89.local", libraryID: "lib-ro89", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g89.local", libraryID: "lib-ro89", root: dir)
        defer { server.close() }

        let pMidOpen = try server.addRawPhoto(71, name: "MID_OPEN.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 45), year: 2019, iso: 3200, starred: false, edited: false)
        let pDuringPut = try server.addRawPhoto(72, name: "DURING_PUT.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 95), year: 2019, iso: 3200, starred: false, edited: false)
        let pEarlySave = try server.addRawPhoto(73, name: "EARLY_SAVE.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 145), year: 2019, iso: 3200, starred: false, edited: false)
        let pDropReply = try server.addRawPhoto(74, name: "DROP_REPLY.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 195), year: 2019, iso: 3200, starred: false, edited: false)

        let redo = harness.controller.redoOld
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { _, _ in }
        redo.strength = 80
        redo.foregroundQuietDelay = 0.01
        let fastRender = makeFastFakeBatchRender()

        // 子测 1（评审 #1）：渲染开始时 #71 还没在编辑器打开，渲染途中才打开并修改 exposure = +1.80 -> 必须重来，不得拿旧版盖掉
        let midOpenedOnce = TestSyncBox<Bool>(false)
        let renderCount71 = TestSyncBox<Int>(0)
        redo.batchRenderOperation = { req, token in
            let fp = try? PinejayFingerprint.compute(for: req.original)
            if fp == pMidOpen.fingerprint {
                renderCount71.update { $0 += 1 }
                if !midOpenedOnce.get() {
                    midOpenedOnce.set(true)
                    let sem = DispatchSemaphore(value: 0)
                    DispatchQueue.main.async {
                        let active = ActivePinejayPhoto(
                            libraryID: "lib-ro89", photoID: pMidOpen.id, fileID: pMidOpen.id, fileName: pMidOpen.name,
                            fileKind: "raw", fileSize: Int64(pMidOpen.bytes.count), fingerprint: pMidOpen.fingerprint,
                            downloadURL: "/api/v1/files/\(pMidOpen.id)/original", cacheURL: req.original
                        )
                        harness.controller.pathRegistry.register(url: req.original, libraryID: "lib-ro89", fingerprint: pMidOpen.fingerprint, photoID: pMidOpen.id)
                        harness.controller.pathRegistry.setActive(libraryID: "lib-ro89", fingerprint: pMidOpen.fingerprint, photoID: pMidOpen.id)
                        harness.model.openPinejayPhoto(active)
                        harness.model.settings.exposure = 1.80
                        _ = harness.model.saveEdits()
                        _ = harness.model.editStore?.flushPendingCommits()
                        sem.signal()
                    }
                    _ = sem.wait(timeout: .now() + 2.0)
                }
            }
            return try fastRender(req, token)
        }

        // 子测 2（评审 #2）：#72 在 putEdit 等网络回来前，用户在编辑器把 exposure 改成 +2.60 -> 返回后绝不盖本机和编辑器
        let modifiedDuringPut = TestSyncBox<Bool>(false)
        server.onBeforePutEditReply = { fp in
            guard fp == pDuringPut.fingerprint, !modifiedDuringPut.get() else { return }
            modifiedDuringPut.set(true)
            let sem = DispatchSemaphore(value: 0)
            DispatchQueue.main.async {
                let cacheURL = harness.controller.originalCache.cacheURL(libraryID: "lib-ro89", fingerprint: fp, fileName: pDuringPut.name)
                let active = ActivePinejayPhoto(
                    libraryID: "lib-ro89", photoID: pDuringPut.id, fileID: pDuringPut.id, fileName: pDuringPut.name,
                    fileKind: "raw", fileSize: Int64(pDuringPut.bytes.count), fingerprint: fp,
                    downloadURL: "/api/v1/files/\(pDuringPut.id)/original", cacheURL: cacheURL
                )
                harness.controller.pathRegistry.register(url: cacheURL, libraryID: "lib-ro89", fingerprint: fp, photoID: pDuringPut.id)
                harness.controller.pathRegistry.setActive(libraryID: "lib-ro89", fingerprint: fp, photoID: pDuringPut.id)
                harness.model.openPinejayPhoto(active)
                harness.model.settings.exposure = 2.60
                _ = harness.model.saveEdits()
                _ = harness.model.editStore?.flushPendingCommits()
                sem.signal()
            }
            _ = sem.wait(timeout: .now() + 2.0)
        }

        // 子测 3（评审 #3）：#73 传成片开始时，磁盘上必须已经保存了它的撤销记录
        let undoSavedBeforeRenderUpload = TestSyncBox<Bool>(false)
        server.onBeforePutRender = { fp in
            if fp == pEarlySave.fingerprint {
                let persisted = redo.batchStore.load(libraryID: "lib-ro89")
                if persisted?.entries.contains(where: { $0.fingerprint == fp }) == true {
                    undoSavedBeforeRenderUpload.set(true)
                }
            }
        }

        // 子测 4（评审 #4）：#74 首次 PUT /edits 落库后丢回包（超时），重试收到 409 必须按语义判等视为成功，不误报冲突
        server.dropReplyOnceForPutEdit.insert(pDropReply.fingerprint)

        redo.updateFilter { $0.uneditedOnly = false }
        await redo.waitForCatalogLoad()
        try check(redo.startBatch(), "Group 89 整批应启动")
        await redo.waitForBatchCompletion()

        try check(redo.succeededCount == 4 && redo.failedCount == 0,
                  "Group 89 四张都应成功，实际成功 \(redo.succeededCount) 失败 \(redo.failedCount)")

        // 核对 #1：渲染途中打开修改的 #71 必须重算且服务端包含 +1.80 + AI 降噪（含前台让路重试可能 >= 2 次）
        try check(renderCount71.get() >= 2, "渲染途中打开并修改 #71 后必须重算，实际 \(renderCount71.get())")
        let saved71JSON = String(decoding: try JSONSerialization.data(withJSONObject: try unwrap(server.editStateDict(for: pMidOpen), "#71 应落库")), as: UTF8.self)
        guard case .decoded(let dec71) = PinejayEditCodec.decodeStateJSON(saved71JSON) else { throw TestFailure("解码 #71 失败") }
        try check(abs(dec71.settings.exposure - 1.80) < 0.001 && dec71.settings.aiDenoiseEnabled,
                  "#71 必须保留渲染途中用户在编辑器里的 +1.80 并带 AI 降噪，实际 exposure=\(dec71.settings.exposure)")

        // 核对 #2：putEdit 期间被用户改过的 #72，编辑器里的 +2.60 和本机 outbox 绝不能被盖掉
        try check(abs(harness.model.settings.exposure - 2.60) < 0.001,
                  "#72 在 putEdit 期间用户新改的 +2.60 绝不能被刷回，实际 \(harness.model.settings.exposure)")
        try check(harness.controller.syncStore.outboxEntry(libraryID: "lib-ro89", fingerprint: pDuringPut.fingerprint) != nil,
                  "#72 的用户新改必须保留在待发队列")

        // 核对 #3：撤销记录在传成片之前就已落盘
        try check(undoSavedBeforeRenderUpload.get(), "putEdit 成功后必须立即把撤销记录落盘，不能等到传完成片才写")

        // 核对 #4：超时丢回包重试 409 语义判等成功，且撤销时 DELETE 丢回包同样判等成功
        try check(redo.lastBatchRecord?.entries.contains(where: { $0.fingerprint == pDropReply.fingerprint }) == true,
                  "#74 超时重发判等成功后必须记入撤销记录")
        server.dropReplyOnceForDeleteEdit.insert(pDropReply.fingerprint)
        try check(redo.undoLastBatch(), "应可启动撤销")
        await redo.waitForUndoCompletion()
        try check(server.isEditCleared(for: pDropReply), "#74 撤销 DELETE 丢回包重试 409 后仍应判定撤销成功")
    }

    // MARK: - Group 90: 总控评审第 5–8、10、14 条（撤销边界 + 100% 范围算法 + 关面板清理）

    private static func testGroup90ReviewFixesUndoAndTrialCropMath(root: URL) async throws {
        let dir = root.appendingPathComponent("g90", isDirectory: true)
        let harness = try makeHarness(host: "redo-g90.local", libraryID: "lib-ro90", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g90.local", libraryID: "lib-ro90", root: dir)
        defer { server.close() }

        let pOpenUndo = try server.addRawPhoto(81, name: "UNDO_OPEN.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 55), year: 2019, iso: 3200, starred: false, edited: false)
        let pEvictedUndo = try server.addRawPhoto(82, name: "UNDO_EVICTED.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 115), year: 2019, iso: 3200, starred: false, edited: false)
        let pNetFail1 = try server.addRawPhoto(83, name: "UNDO_NET1.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 175), year: 2019, iso: 3200, starred: false, edited: false)
        let pNetFail2 = try server.addRawPhoto(84, name: "UNDO_NET2.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 225), year: 2019, iso: 3200, starred: false, edited: false)

        // 先测评审 #8：100% 局部取景范围纯函数（拖动保 1:1 比例，改强度严格沿用上一次范围）
        let nativeSize = CGSize(width: 6000, height: 4000)
        let stageSize = CGSize(width: 900, height: 600)
        let initialRect = TrialEngineHolder.resolveCropRect(
            kind: .fullPrepare, cropCenter: CGPoint(x: 0.5, y: 0.5),
            cropPixels: stageSize, nativeSize: nativeSize, previousNormalizedRect: nil
        )
        try check(abs(initialRect.width * nativeSize.width - stageSize.width) < 0.01 &&
                  abs(initialRect.height * nativeSize.height - stageSize.height) < 0.01,
                  "首次取景必须严格 1:1 像素比例")
        let movedRect = TrialEngineHolder.resolveCropRect(
            kind: .cropMoveOnly, cropCenter: CGPoint(x: 0.3, y: 0.7),
            cropPixels: stageSize, nativeSize: nativeSize, previousNormalizedRect: initialRect
        )
        try check(abs(movedRect.width * nativeSize.width - stageSize.width) < 0.01 &&
                  abs(movedRect.height * nativeSize.height - stageSize.height) < 0.01 &&
                  abs(movedRect.midX - 0.3) < 0.001 && abs(movedRect.midY - 0.7) < 0.001,
                  "拖动局部后仍必须严格 100%（宽 \(movedRect.width * nativeSize.width)）")
        let strengthRect = TrialEngineHolder.resolveCropRect(
            kind: .strengthOnly, cropCenter: CGPoint(x: 0.9, y: 0.1),
            cropPixels: CGSize(width: 100, height: 100), nativeSize: .zero, previousNormalizedRect: movedRect
        )
        try check(strengthRect == movedRect, "仅改强度必须严格沿用上一次实际范围，保证前后同一块像素")

        let redo = harness.controller.redoOld
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { _, _ in }
        redo.batchRenderOperation = makeFastFakeBatchRender()
        redo.strength = 82
        redo.foregroundQuietDelay = 0.01
        redo.networkRetryDelayNanoseconds = 10_000_000

        // 评审 #10：没在整批做时关闭面板必须清试一张状态并回到第一步
        redo.updateFilter { $0.uneditedOnly = false }
        await redo.waitForCatalogLoad()
        redo.step = .trial
        redo.trialPhotoID = 81
        redo.trialOverviewImage = makeSolidCGImage(width: 40, height: 30, r: 10, g: 20, b: 30)
        redo.dismissSheet()
        try check(redo.step == .pick && redo.trialPhotoID == nil && redo.trialOverviewImage == nil,
                  "关闭面板应清空试一张状态和引擎并回到第一步")

        // 先正常整批做完 4 张
        redo.reloadCatalog()
        await redo.waitForCatalogLoad()
        try check(redo.startBatch(), "Group 90 整批应启动")
        await redo.waitForBatchCompletion()
        try check(redo.succeededCount == 4, "应完成 4 张")

        // 评审 #5：模拟上一批曾经停过（stopRequested 残留 true），并且在编辑器里打开 #81 改了未保存草稿
        redo.runner.stopRequested = true
        let open81 = PinejayPhotoItem(id: pOpenUndo.id, width: 96, height: 64, available: true, hasRaw: true)
        harness.controller.openPhoto(open81, in: harness.model)
        for _ in 0..<200 where harness.model.activeRemotePhoto?.photoID != pOpenUndo.id {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        harness.model.settings.exposure = 1.45 // 停在草稿里，尚未点保存！

        // 评审 #7：清空 #82 的原图缓存（文件从磁盘消失）
        _ = await harness.controller.originalCache.clearEvictable()
        let evictedPath = harness.controller.originalCache.cacheURL(libraryID: "lib-ro90", fingerprint: pEvictedUndo.fingerprint, fileName: pEvictedUndo.name)
        try check(!FileManager.default.fileExists(atPath: evictedPath.path), "#82 原图应已从缓存清掉")

        // 评审 #14：撤销到 #83 时断网 -> 必须立刻停下来不继续请求 #84，剩余的留在记录里可再点撤销
        server.offlineForDeleteFingerprints = [pNetFail1.fingerprint, pNetFail2.fingerprint]

        try check(redo.undoLastBatch(), "应启动撤销")
        await redo.waitForUndoCompletion()

        let partial = try unwrap(redo.undoOutcome, "应有部分撤销结果")
        try check(partial.skippedModified.contains(where: { $0.photoID == pOpenUndo.id }),
                  "编辑器里开着且有未保存草稿的 #81 必须被识别为之后改过，不覆盖")
        try check(abs(harness.model.settings.exposure - 1.45) < 0.001, "#81 草稿必须保留")
        try check(partial.revertedCount == 1, "#82 应已撤销，实际 \(partial.revertedCount)")
        try check(partial.interruptedReason != nil, "断网时撤销必须中断并给出原因")
        try check(server.deleteAttempts(for: pNetFail2.fingerprint) == 0,
                  "撤销遇断网必须立刻停下，绝不能继续请求后面的 #84，实际请求次数 \(server.deleteAttempts(for: pNetFail2.fingerprint))")
        try check(redo.canUndoLastBatch, "断网中断后剩余未撤销项必须留着，恢复后可再点撤销")

        // 评审 #7 续：重新打开缓存被清掉并已撤销的 #82，看到的必须是撤销后的未修状态（不是降噪版）
        let reopen82 = PinejayPhotoItem(id: pEvictedUndo.id, width: 96, height: 64, available: true, hasRaw: true)
        harness.controller.openPhoto(reopen82, in: harness.model)
        for _ in 0..<200 where harness.model.activeRemotePhoto?.photoID != pEvictedUndo.id {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        try check(!harness.model.settings.aiDenoiseEnabled, "清缓存后撤销再重开 #82，必须是撤销后的未修状态而非残留降噪版")

        // 恢复网络，再点一次撤销，把剩下的 #83、#84 退回
        server.offlineForDeleteFingerprints.removeAll()
        try check(redo.undoLastBatch(), "恢复网络后应能接着撤销剩余项")
        await redo.waitForUndoCompletion()
        try check(server.isEditCleared(for: pNetFail1) && server.isEditCleared(for: pNetFail2),
                  "恢复网络续撤后 #83 和 #84 都应撤销完成")

        // 评审 #6：撤销退回非清除且旧编辑解不开时，绝不能把本机 edits.db 清空
        let cache82 = harness.controller.originalCache.cacheURL(libraryID: "lib-ro90", fingerprint: pEvictedUndo.fingerprint, fileName: pEvictedUndo.name)
        var keepAdj = Adjustments(); keepAdj.exposure = 0.55
        try harness.model.editStore?.save(cache82, state: PhotoEditState(settings: keepAdj, filmID: ""))
        let unreadablePrior = "{\"settings\":{\"exposure\":0.2},\"filmID\":\"\",\"required_features\":[\"future_v99\"]}"
        let curVer82 = server.editVersion(for: pEvictedUndo)
        let syntheticBatch = PinejayRedoOldBatchRecord(
            batchID: UUID(), libraryID: "lib-ro90", createdAt: Date().timeIntervalSince1970, strength: 80,
            entries: [PinejayRedoOldUndoEntry(
                photoID: pEvictedUndo.id, fileID: pEvictedUndo.id, fileName: pEvictedUndo.name,
                fingerprint: pEvictedUndo.fingerprint, writtenVersion: curVer82, writtenEpoch: "ep-redo",
                wasUneditedBefore: false, priorStateJSON: unreadablePrior, priorUnknownSlicesJSON: nil, priorSummary: nil, undone: false
            )]
        )
        redo.batchStore.save(syntheticBatch)
        redo.reloadLastBatchRecord()
        try check(redo.undoLastBatch(), "应能撤销含不可解码旧编辑的记录")
        await redo.waitForUndoCompletion()
        let localAfter82 = try harness.model.editStore?.readState(for: cache82)
        try check(localAfter82?.state != nil && abs((localAfter82?.state?.settings.exposure ?? 0) - 0.55) < 0.001,
                  "撤销退回非清除且旧编辑解不开时，绝不能把本机 edits.db 清空")
    }

    // MARK: - 离屏截图（中文 & 德语）

    // MARK: - Group 91: 两批撤销记录分开、取编辑途中的修改、试一张跟上新设置、整像素取景

    private static func testGroup91BatchesStaySeparateAndTrialKeepsUp(root: URL) async throws {
        let dir = root.appendingPathComponent("g91", isDirectory: true)
        let harness = try makeHarness(host: "redo-g91.local", libraryID: "lib-ro91", root: dir)
        defer { harness.cleanup() }
        let server = RedoOldFakeServer(host: "redo-g91.local", libraryID: "lib-ro91", root: dir)
        defer { server.close() }

        let pFirst = try server.addRawPhoto(91, name: "FIRST.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 50), year: 2019, iso: 6400, starred: false, edited: false)
        let pSecond = try server.addRawPhoto(92, name: "SECOND.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 110), year: 2019, iso: 3200, starred: false, edited: false)
        let pFetch = try server.addRawPhoto(93, name: "DURING_FETCH.DNG", bytes: try makeTaggedJPEG(width: 96, height: 64, shade: 170), year: 2019, iso: 3200, starred: false, edited: false)

        let redo = harness.controller.redoOld
        redo.customAIReadinessBlocker = { nil }
        redo.customAISupportValidator = { _, _ in }
        redo.strength = 80
        redo.foregroundQuietDelay = 0.01

        try checkWholePixelCrops()
        try await checkTrialKeepsUp(redo)
        try await checkBatchesStaySeparate(redo, server: server, first: pFirst, second: pSecond)
        try await checkEditDuringFetchSurvives(redo, harness: harness, server: server, photo: pFetch)
    }

    /// 按引擎自己的取整办法算：任何位置都正好取到舞台那么多像素，不会多一列再缩回来。
    private static func checkWholePixelCrops() throws {
        for native in [CGSize(width: 6016, height: 4016), CGSize(width: 5568, height: 3712), CGSize(width: 9520, height: 6328)] {
            for center in [CGPoint(x: 0.5, y: 0.5), CGPoint(x: 0.3137, y: 0.7291), CGPoint(x: 0, y: 1), CGPoint(x: 0.99, y: 0.013)] {
                for crop in [CGSize(width: 1383, height: 875), CGSize(width: 560, height: 380)] {
                    let rect = TrialEngineHolder.normalizedCropRect(center: center, cropPixels: crop, nativeSize: native)
                    let sent = TrialEngineHolder.insideWholePixels(rect, nativeSize: native)
                    let w = ceil(sent.maxX * native.width) - floor(sent.minX * native.width)
                    let h = ceil(sent.maxY * native.height) - floor(sent.minY * native.height)
                    try check(w == crop.width && h == crop.height, "取景应正好 \(crop)，实际 \(w)×\(h)（\(native)，\(center)）")
                }
            }
        }
    }

    private static func checkTrialKeepsUp(_ redo: PinejayRedoOldController) async throws {
        let seen = TestSyncBox<[(PinejayRedoOldController.TrialRenderKind, Double, CGSize)]>([])
        let gate = DispatchSemaphore(value: 0)
        let sample = makeSolidCGImage(width: 120, height: 80, r: 90, g: 120, b: 140)
        redo.trialOperation = { input, _ in
            seen.update { $0.append((input.kind, input.afterState.settings.aiDenoiseStrength, input.cropPixelSize)) }
            if case .fullPrepare = input.kind { _ = gate.wait(timeout: .now() + 5) }
            return PinejayRedoOldController.TrialRenderOutput(
                overviewImage: sample, beforeCrop: sample, afterCrop: sample,
                nativeSize: CGSize(width: 6000, height: 4000),
                actualNormalizedRect: CGRect(x: 0.4, y: 0.4, width: 0.2, height: 0.2)
            )
        }
        redo.reloadCatalog()
        await redo.waitForCatalogLoad()
        redo.goToStep(.trial)
        for _ in 0..<300 where seen.get().isEmpty { try await Task.sleep(nanoseconds: 10_000_000) }
        try check(seen.get().count == 1, "应已开始头一次计算")
        // 头一次还没算完，用户就改了强度，窗口也排好了
        redo.updateTrialStrength(40)
        redo.updateTrialCropPixelSize(CGSize(width: 1384, height: 876))
        gate.signal()
        for _ in 0..<300 where !(redo.trialState == .ready && seen.get().count >= 2) { try await Task.sleep(nanoseconds: 10_000_000) }
        let last = try unwrap(seen.get().last, "应有补渲")
        try check(last.1 == 40 && last.2 == CGSize(width: 1384, height: 876), "算完后必须按新的强度和取景补渲，实际 \(last)")
        try check(seen.get().count == 2, "只该补渲一次，且不重算 AI，实际 \(seen.get().count) 次")
        try check(redo.trialState == .ready, "补渲后应停在 ready")
        redo.strength = 80
        redo.trialOperation = nil
        redo.goToStep(.pick)
    }

    private static func checkBatchesStaySeparate(
        _ redo: PinejayRedoOldController, server: RedoOldFakeServer, first: RedoOldFakeServer.Photo, second: RedoOldFakeServer.Photo
    ) async throws {
        redo.batchRenderOperation = makeFastFakeBatchRender()
        for id in redo.catalogItems.map(\.id) where id != first.id { redo.excludePhoto(id) }
        try check(redo.startBatch(), "第一批应启动")
        await redo.waitForBatchCompletion()
        try check(redo.succeededCount == 1 && redo.canUndoLastBatch, "第一批应成功且能撤销")

        // 第二批全失败：不能把上一批当成“这一批”
        redo.resetForNewSession()
        redo.reloadCatalog()
        await redo.waitForCatalogLoad()
        for id in redo.catalogItems.map(\.id) where id != second.id { redo.excludePhoto(id) }
        redo.batchRenderOperation = { _, _ in throw RenderError.failed("模拟渲染失败") }
        try check(redo.startBatch(), "第二批应启动")
        await redo.waitForBatchCompletion()
        try check(redo.failedCount == 1, "第二批应失败 1 张")
        try check(!redo.canUndoLastBatch, "第二批什么都没写，不能给出会撤掉上一批的“撤销这一批”")
        try check(redo.batchStore.load(libraryID: "lib-ro91")?.entries.map(\.photoID) == [first.id], "上一批的记录应还在盘上")

        redo.batchRenderOperation = makeFastFakeBatchRender()
        try check(redo.retryFailed(), "应能重试")
        await redo.waitForBatchCompletion()
        try check(redo.lastBatchRecord?.entries.map(\.photoID) == [second.id], "重试写进去的只属于第二批")
        try check(redo.undoLastBatch(), "应能撤销第二批")
        await redo.waitForUndoCompletion()
        try check(server.isEditCleared(for: second) && !server.isEditCleared(for: first), "只撤第二批，第一批不动")
    }

    /// 松鸦已读出旧编辑、回包还在路上时，用户打开这张改了曝光：必须在新的那版上降噪。
    private static func checkEditDuringFetchSurvives(
        _ redo: PinejayRedoOldController, harness: Harness, server: RedoOldFakeServer, photo: RedoOldFakeServer.Photo
    ) async throws {
        redo.resetForNewSession()
        redo.reloadCatalog()
        await redo.waitForCatalogLoad()
        for id in redo.catalogItems.map(\.id) where id != photo.id { redo.excludePhoto(id) }
        let edited = TestSyncBox<Bool>(false)
        server.onBeforeFileEditReply = { fp in
            guard fp == photo.fingerprint, !edited.get() else { return }
            edited.set(true)
            let done = DispatchSemaphore(value: 0)
            DispatchQueue.main.async {
                let url = harness.controller.originalCache.cacheURL(libraryID: "lib-ro91", fingerprint: fp, fileName: photo.name)
                harness.controller.pathRegistry.register(url: url, libraryID: "lib-ro91", fingerprint: fp, photoID: photo.id)
                harness.controller.pathRegistry.setActive(libraryID: "lib-ro91", fingerprint: fp, photoID: photo.id)
                harness.model.openPinejayPhoto(ActivePinejayPhoto(
                    libraryID: "lib-ro91", photoID: photo.id, fileID: photo.id, fileName: photo.name,
                    fileKind: "raw", fileSize: Int64(photo.bytes.count), fingerprint: fp,
                    downloadURL: "/api/v1/files/\(photo.id)/original", cacheURL: url
                ))
                harness.model.settings.exposure = 1.2
                _ = harness.model.saveEdits()
                _ = harness.model.editStore?.flushPendingCommits()
                done.signal()
            }
            _ = done.wait(timeout: .now() + 2)
        }
        try check(redo.startBatch(), "应启动")
        await redo.waitForBatchCompletion()
        server.onBeforeFileEditReply = nil
        try check(edited.get() && redo.succeededCount == 1, "应成功 1 张，实际失败 \(redo.failedCount)")
        let json = String(decoding: try JSONSerialization.data(withJSONObject: try unwrap(server.editStateDict(for: photo), "应已写入")), as: UTF8.self)
        guard case .decoded(let saved) = PinejayEditCodec.decodeStateJSON(json) else { throw TestFailure("解码失败") }
        try check(abs(saved.settings.exposure - 1.2) < 0.001 && saved.settings.aiDenoiseEnabled,
                  "取编辑途中改的曝光必须保留并带上降噪，实际 \(saved.settings.exposure)")
        try check(abs(harness.model.settings.exposure - 1.2) < 0.001, "编辑器里的曝光不能被盖回去")
    }

    private static func renderAllRedoOldScreenshots(harness: Harness, shotsDir: URL?) throws {
        let controller = harness.controller
        let redo = controller.redoOld
        redo.customAIReadinessBlocker = { nil }

        let baseItems: [PinejayRedoOldItem] = [
            .init(id: 201, photo: PinejayPhotoItem(id: 201, taken: PinejayPhotoTaken(at: "2019-11-08T21:14:00", source: "camera", inferred: false), width: 320, height: 213, starred: true, available: true, hasRaw: true), fileName: "DSC04812.ARW", iso: 6400, cameraName: "Sony ILCE-7RM2", status: .waiting),
            .init(id: 202, photo: PinejayPhotoItem(id: 202, taken: PinejayPhotoTaken(at: "2019-11-08T21:18:00", source: "camera", inferred: false), width: 320, height: 213, starred: false, available: true, hasRaw: true), fileName: "DSC04819.ARW", iso: 3200, cameraName: "Sony ILCE-7RM2", status: .waiting),
            .init(id: 203, photo: PinejayPhotoItem(id: 203, taken: PinejayPhotoTaken(at: "2020-02-14T20:05:00", source: "camera", inferred: false), width: 320, height: 213, starred: true, available: true, hasRaw: true), fileName: "IMG_9021.CR2", iso: 3200, cameraName: "Canon EOS 6D", status: .waiting),
            .init(id: 204, photo: PinejayPhotoItem(id: 204, taken: PinejayPhotoTaken(at: "2020-08-22T22:41:00", source: "camera", inferred: false), width: 320, height: 213, starred: false, available: true, hasRaw: true), fileName: "DSCF3104.RAF", iso: 1600, cameraName: "FUJIFILM X-T2", status: .waiting)
        ]

        let noisyCrop = makeNoisyPatternCGImage(width: 1400, height: 900, noiseAmp: 46)
        let cleanCrop = makeNoisyPatternCGImage(width: 1400, height: 900, noiseAmp: 4)
        let overview = makeNoisyPatternCGImage(width: 360, height: 240, noiseAmp: 12)

        let savedLang = UserDefaults.standard.string(forKey: L10n.preferenceKey)
        defer {
            if let savedLang { UserDefaults.standard.set(savedLang, forKey: L10n.preferenceKey) }
            else { UserDefaults.standard.removeObject(forKey: L10n.preferenceKey) }
        }

        for lang in [AppLanguage.zhHans, AppLanguage.de] {
            UserDefaults.standard.set(lang.rawValue, forKey: L10n.preferenceKey)
            let tag = lang == .zhHans ? "zh" : "de"

            // 1. 挑照片
            redo.seedPreviewState(step: .pick, phase: .configuring, catalogItems: baseItems, excludedPhotoIDs: [204])
            let pickImg = renderOffscreen(PinejayRedoOldView(pinejay: controller, model: harness.model), size: CGSize(width: 980, height: 700), locale: lang.rawValue)
            try check(pickImg.size.width >= 920, "\(tag) 挑照片截图尺寸异常")
            if let shotsDir { try savePNG(pickImg, to: shotsDir.appendingPathComponent("pick-\(tag).png")) }

            // 2. 试一张
            redo.seedPreviewState(
                step: .trial, phase: .configuring, catalogItems: baseItems,
                trialPhotoID: 201, trialFileName: "DSC04812.ARW", trialISO: 6400, trialCameraName: "Sony ILCE-7RM2",
                trialState: .ready, trialOverviewImage: overview, trialBeforeCrop: noisyCrop, trialAfterCrop: cleanCrop,
                trialWipeSplit: 0.52, strength: 85
            )
            let trialImg = renderOffscreen(PinejayRedoOldView(pinejay: controller, model: harness.model), size: CGSize(width: 980, height: 700), locale: lang.rawValue)
            if let shotsDir { try savePNG(trialImg, to: shotsDir.appendingPathComponent("trial-\(tag).png")) }

            // 3. 进行中 + 侧栏进度
            var runningItems = baseItems
            runningItems[0].status = .succeeded(notice: nil)
            runningItems[1].status = .rendering
            runningItems[2].status = .downloading(received: 16_000_000, total: 32_000_000)
            runningItems[3].status = .waiting
            redo.seedPreviewState(step: .batch, phase: .running, catalogItems: baseItems, items: runningItems, strength: 85)
            let runImg = renderOffscreen(PinejayRedoOldView(pinejay: controller, model: harness.model), size: CGSize(width: 980, height: 700), locale: lang.rawValue)
            if let shotsDir { try savePNG(runImg, to: shotsDir.appendingPathComponent("running-\(tag).png")) }

            controller.todo.album = PinejayAlbum(id: 901, title: L10n.text("待修"), photos: 4, isAuto: false)
            controller.category = .albums
            controller.albums = [PinejayAlbum(id: 902, title: lang == .zhHans ? "胶片夜景" : "Nachtfotos", photos: 18, isAuto: false)]
            let sidebarImg = renderOffscreen(
                PinejaySidebarView(pinejay: controller, model: harness.model, foldersOnly: false),
                size: CGSize(width: 248, height: 680),
                locale: lang.rawValue
            )
            if let shotsDir { try savePNG(sidebarImg, to: shotsDir.appendingPathComponent("sidebar-progress-\(tag).png")) }

            // 4. 有失败
            var failedItems = baseItems
            failedItems[0].status = .succeeded(notice: nil)
            failedItems[1].status = .failed(reason: L10n.text("这张刚在别处改过"))
            failedItems[2].status = .failed(reason: L10n.format("本机没有外观文件“%@”。", "Portra400.cube"))
            failedItems[3].status = .failed(reason: L10n.text("此相机格式不支持 AI 降噪。"))
            redo.seedPreviewState(step: .batch, phase: .completed, catalogItems: baseItems, items: failedItems, strength: 85)
            let failImg = renderOffscreen(PinejayRedoOldView(pinejay: controller, model: harness.model), size: CGSize(width: 980, height: 700), locale: lang.rawValue)
            if let shotsDir { try savePNG(failImg, to: shotsDir.appendingPathComponent("failed-\(tag).png")) }

            // 5. 做完可撤销
            var doneItems = baseItems
            for idx in doneItems.indices { doneItems[idx].status = .succeeded(notice: nil) }
            let sampleRecord = PinejayRedoOldBatchRecord(
                batchID: UUID(), libraryID: controller.connection.libraryID, createdAt: Date().timeIntervalSince1970, strength: 85,
                entries: doneItems.map {
                    PinejayRedoOldUndoEntry(
                        photoID: $0.id, fileID: $0.id, fileName: $0.fileName, fingerprint: "fp\($0.id)",
                        writtenVersion: 1, writtenEpoch: "ep", wasUneditedBefore: true,
                        priorStateJSON: nil, priorUnknownSlicesJSON: nil, priorSummary: nil, undone: false
                    )
                }
            )
            redo.seedPreviewState(step: .batch, phase: .completed, catalogItems: baseItems, items: doneItems, strength: 85, lastBatchRecord: sampleRecord)
            let doneImg = renderOffscreen(PinejayRedoOldView(pinejay: controller, model: harness.model), size: CGSize(width: 980, height: 700), locale: lang.rawValue)
            if let shotsDir { try savePNG(doneImg, to: shotsDir.appendingPathComponent("completed-undo-\(tag).png")) }
        }
    }

    // MARK: - 夹具与图像辅助

    private struct Harness {
        let controller: PinejayLibraryController
        let model: EditorModel
        let defaults: UserDefaults
        let suiteName: String
        func cleanup() {
            defaults.removePersistentDomain(forName: suiteName)
        }
    }

    private static func makeHarness(
        host: String,
        libraryID: String,
        root: URL,
        syncDir: URL? = nil,
        cacheDir: URL? = nil
    ) throws -> Harness {
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let suite = "pinejay-ro-\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suite)!
        let conn = PinejayConnectionStore(defaults: defaults, secretStore: InMemoryAgentSecretStore())
        try conn.saveConnectedSession(
            baseURL: URL(string: "http://\(host):8080")!,
            library: PinejayLibraryInfo(version: "0.2", platform: "linux", libraryID: libraryID, photos: 10, starred: 0, albums: 1),
            token: "tok_\(libraryID)"
        )
        let cfg = URLSessionConfiguration.ephemeral
        cfg.protocolClasses = [MockPinejayURLProtocol.self]
        let controller = PinejayLibraryController(
            connection: conn,
            originalCacheDirectory: cacheDir ?? root.appendingPathComponent("orig", isDirectory: true),
            thumbnailCacheDirectory: root.appendingPathComponent("thumb", isDirectory: true),
            syncStoreDirectory: syncDir ?? root.appendingPathComponent("sync", isDirectory: true),
            legacyMirrorDirectory: nil,
            urlSessionConfiguration: cfg,
            syncDebounceNanoseconds: 60_000_000_000,
            enableNetworkMonitor: false
        )
        let model = PinejayLibraryTests.makeIsolatedEditorModel(root: root.appendingPathComponent("editor", isDirectory: true))
        controller.attach(to: model)
        controller.redoOld.networkRetryDelayNanoseconds = 20_000_000
        controller.redoOld.foregroundQuietDelay = 0.02
        return Harness(controller: controller, model: model, defaults: defaults, suiteName: suite)
    }

    private static func makeFastFakeBatchRender() -> PinejayRedoOldController.BatchRenderOperation {
        return { request, token in
            if token.isCancelled { throw RenderError.cancelled }
            let jpeg = try makeTaggedJPEG(width: 96, height: 64, shade: 150)
            try jpeg.write(to: request.output, options: .atomic)
            return PinejayRenderOutcome(lookName: "", actualFormat: .jpeg)
        }
    }

    private static func makeSolidCGImage(width: Int, height: Int, r: UInt8, g: UInt8, b: UInt8) -> CGImage {
        var bytes = [UInt8](repeating: 255, count: width * height * 4)
        for i in stride(from: 0, to: bytes.count, by: 4) {
            bytes[i] = r; bytes[i + 1] = g; bytes[i + 2] = b; bytes[i + 3] = 255
        }
        let ctx = CGContext(data: &bytes, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width * 4,
                            space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        return ctx.makeImage()!
    }

    private static func makeNoisyPatternCGImage(width: Int, height: Int, noiseAmp: Int) -> CGImage {
        var bytes = [UInt8](repeating: 255, count: width * height * 4)
        var seed: UInt64 = 0x5EED_C0DE
        for y in 0..<height {
            for x in 0..<width {
                seed = seed &* 6364136223846793005 &+ 1442695040888963407
                let n = Int((seed >> 33) % UInt64(max(1, noiseAmp * 2 + 1))) - noiseAmp
                let sky = y < height / 2
                let baseR = sky ? 28 + (x * 40 / max(1, width)) : 52 + ((x + y) % 35)
                let baseG = sky ? 36 + (y * 30 / max(1, height)) : 48 + ((x * 2) % 28)
                let baseB = sky ? 68 + (x * 24 / max(1, width)) : 42 + (y % 24)
                let off = (y * width + x) * 4
                bytes[off] = UInt8(min(255, max(0, baseR + n)))
                bytes[off + 1] = UInt8(min(255, max(0, baseG + n)))
                bytes[off + 2] = UInt8(min(255, max(0, baseB + n)))
                bytes[off + 3] = 255
            }
        }
        let ctx = CGContext(data: &bytes, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width * 4,
                            space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        return ctx.makeImage()!
    }

    private static func renderOffscreen<V: View>(_ view: V, size: CGSize, locale: String) -> NSImage {
        let host = NSHostingView(rootView: view.environment(\.locale, Locale(identifier: locale)))
        host.appearance = NSAppearance(named: .darkAqua)
        host.frame = NSRect(origin: .zero, size: size)
        host.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        host.layoutSubtreeIfNeeded()
        let rep = host.bitmapImageRepForCachingDisplay(in: host.bounds)!
        host.cacheDisplay(in: host.bounds, to: rep)
        let image = NSImage(size: size)
        image.addRepresentation(rep)
        return image
    }

    private static func savePNG(_ image: NSImage, to url: URL) throws {
        guard let tiff = image.tiffRepresentation,
              let rep = NSBitmapImageRep(data: tiff),
              let png = rep.representation(using: .png, properties: [:]) else {
            throw TestFailure("无法编码 PNG：\(url.lastPathComponent)")
        }
        try png.write(to: url, options: .atomic)
    }

    private struct TestFailure: Error, CustomStringConvertible {
        let message: String
        init(_ message: String) { self.message = message }
        var description: String { message }
    }

    private static func unwrap<T>(_ value: T?, _ message: String) throws -> T {
        guard let value else { throw TestFailure(message) }
        return value
    }

    private final class TestSyncBox<T>: @unchecked Sendable {
        private let lock = NSLock()
        private var value: T
        init(_ value: T) { self.value = value }
        func get() -> T { lock.withLock { value } }
        func set(_ next: T) { lock.withLock { value = next } }
        func update(_ body: (inout T) -> Void) { lock.withLock { body(&value) } }
    }
}

// MARK: - 老照片重修专用假松鸦服务（支持 date_to / iso_min / has_raw / starred / edited / camera.iso / PUT+DELETE+render）

private final class RedoOldFakeServer: @unchecked Sendable {
    struct Photo {
        let id: Int
        let name: String
        let bytes: Data
        let fingerprint: String
        let year: Int
        let iso: Int
        let starred: Bool
        let hasRaw: Bool
        let kind: String
    }
    struct EditRec {
        var version: Int
        var seq: Int
        var cleared: Bool
        var state: Any
        var unknown: Any
    }

    let host: String
    let libraryID: String
    let root: URL
    private let lock = NSLock()
    private var photos: [Int: Photo] = [:]
    private var order: [Int] = []
    private var albums: [Int: (String, [Int])] = [:]
    private var edits: [String: EditRec] = [:]
    private var renders: [String: Int] = [:]
    private var seq = 0
    private var photosQueries: [[String: String]] = []
    private(set) var totalPutEdits = 0
    private(set) var totalPutRenders = 0
    var onBeforePutEditReply: (@Sendable (String) -> Void)?
    var onBeforePutRender: (@Sendable (String) -> Void)?
    /// 松鸦已经读出编辑、还没把回包送到时调用。
    var onBeforeFileEditReply: (@Sendable (String) -> Void)?
    var dropReplyOnceForPutEdit: Set<String> = []
    var dropReplyOnceForDeleteEdit: Set<String> = []
    var offlineForDeleteFingerprints: Set<String> = []
    private var deleteAttemptCounts: [String: Int] = [:]

    func deleteAttempts(for fp: String) -> Int {
        lock.withLock { deleteAttemptCounts[fp.lowercased()] ?? 0 }
    }

    init(host: String, libraryID: String, root: URL) {
        self.host = host
        self.libraryID = libraryID
        self.root = root
        MockPinejayURLProtocol.registerSimple(host: host) { [weak self] req in
            guard let self else { throw URLError(.cannotConnectToHost) }
            return try self.respond(req)
        }
    }

    func close() { MockPinejayURLProtocol.unregister(host: host) }

    @discardableResult
    func addRawPhoto(_ id: Int, name: String, bytes: Data, year: Int, iso: Int, starred: Bool, edited: Bool) throws -> Photo {
        let fp = try fingerprintOf(bytes, tempDir: root)
        let p = Photo(id: id, name: name, bytes: bytes, fingerprint: fp, year: year, iso: iso, starred: starred, hasRaw: true, kind: "raw")
        lock.withLock {
            photos[id] = p
            if !order.contains(id) { order.append(id) }
            if edited && edits[fp] == nil {
                seq += 1
                edits[fp] = EditRec(version: 1, seq: seq, cleared: false, state: ["settings": [:], "filmID": ""], unknown: NSNull())
            }
        }
        return p
    }

    @discardableResult
    func addNonRawPhoto(_ id: Int, name: String, bytes: Data, year: Int, iso: Int) throws -> Photo {
        let fp = try fingerprintOf(bytes, tempDir: root)
        let p = Photo(id: id, name: name, bytes: bytes, fingerprint: fp, year: year, iso: iso, starred: true, hasRaw: false, kind: "jpeg")
        lock.withLock {
            photos[id] = p
            if !order.contains(id) { order.append(id) }
        }
        return p
    }

    func setAlbum(_ id: Int, title: String, photoIDs: [Int]) {
        lock.withLock { albums[id] = (title, photoIDs) }
    }

    func setRawEdit(_ photo: Photo, stateJSON: String, unknownSlices: [String: Any]? = nil) throws {
        let stateObj = try JSONSerialization.jsonObject(with: Data(stateJSON.utf8))
        lock.withLock {
            seq += 1
            let ver = (edits[photo.fingerprint]?.version ?? 0) + 1
            edits[photo.fingerprint] = EditRec(version: ver, seq: seq, cleared: false, state: stateObj, unknown: unknownSlices ?? NSNull())
        }
    }

    func lastPhotosQuery() -> [String: String] {
        lock.withLock { photosQueries.last ?? [:] }
    }

    func editCount(forPhotoID id: Int) -> Int {
        lock.withLock {
            guard let fp = photos[id]?.fingerprint, let rec = edits[fp], !rec.cleared else { return 0 }
            return rec.version
        }
    }

    func editVersion(for photo: Photo) -> Int {
        lock.withLock { edits[photo.fingerprint]?.version ?? 0 }
    }

    func isEditCleared(for photo: Photo) -> Bool {
        lock.withLock { edits[photo.fingerprint]?.cleared == true }
    }

    func renderVersion(for photo: Photo) -> Int? {
        lock.withLock { renders[photo.fingerprint] }
    }

    func editStateDict(for photo: Photo) -> [String: Any]? {
        lock.withLock { edits[photo.fingerprint]?.state as? [String: Any] }
    }

    func editUnknownSlices(for photo: Photo) -> Any? {
        lock.withLock { edits[photo.fingerprint]?.unknown }
    }

    private func respond(_ request: URLRequest) throws -> (HTTPURLResponse, Data) {
        let url = request.url!
        let method = request.httpMethod ?? "GET"
        let body = requestBodyData(request)
        let path = String(url.path.dropFirst("/api/v1".count))
        let queryItems = URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems ?? []
        let query = Dictionary(uniqueKeysWithValues: queryItems.map { ($0.name, $0.value ?? "") })
        let parts = path.split(separator: "/").map(String.init)
        let obj = (try? JSONSerialization.jsonObject(with: body)) as? [String: Any] ?? [:]

        return try lock.withLock {
            func reply(_ value: Any, _ status: Int = 200) throws -> (HTTPURLResponse, Data) {
                try jsonResponse(url, status: status, object: value)
            }
            func fail(_ status: Int, _ code: String, _ msg: String, _ details: [String: Any] = [:]) throws -> (HTTPURLResponse, Data) {
                try reply(["error": ["code": code, "message": msg, "details": details]], status)
            }
            func editRecordDict(_ fp: String) -> [String: Any] {
                let rec = edits[fp]
                let files = photos.values.filter { $0.fingerprint == fp }.map { ["file_id": $0.id, "photo_id": $0.id] }
                return [
                    "epoch": "ep-redo", "fingerprint": fp, "files": files,
                    "version": rec?.version ?? 0, "seq": rec?.seq ?? 0, "cleared": rec?.cleared ?? false,
                    "state": rec.map { $0.cleared ? NSNull() : $0.state } ?? NSNull(),
                    "unknown_slices": rec.map { $0.cleared ? NSNull() : $0.unknown } ?? NSNull(),
                    "summary": NSNull(), "updated_at": ISO8601DateFormatter().string(from: Date()), "snapshots": 0
                ]
            }

            switch (method, parts.first, parts.count) {
            case ("GET", "photos", 1):
                photosQueries.append(query)
                let baseIDs: [Int]
                if let albumStr = query["album_id"], let aid = Int(albumStr), let album = albums[aid] {
                    baseIDs = album.1
                } else {
                    baseIDs = order
                }
                let filtered = baseIDs.compactMap { photos[$0] }.filter { p in
                    if query["has_raw"] == "true" && !p.hasRaw { return false }
                    if let dateTo = query["date_to"], dateTo.count >= 4, let maxY = Int(dateTo.prefix(4)), p.year > maxY { return false }
                    if let isoStr = query["iso_min"], let minISO = Int(isoStr), p.iso < minISO { return false }
                    if query["starred"] == "true" && !p.starred { return false }
                    let isEdited = (edits[p.fingerprint].map { !$0.cleared && $0.version > 0 }) ?? false
                    if query["edited"] == "false" && isEdited { return false }
                    if query["edited"] == "true" && !isEdited { return false }
                    return true
                }
                let start = Int(query["cursor"] ?? "0") ?? 0
                let limit = Int(query["limit"] ?? "100") ?? 100
                let end = min(filtered.count, start + limit)
                let page: [[String: Any]] = filtered[min(start, end)..<end].map { p in
                    let isEdited = (edits[p.fingerprint].map { !$0.cleared && $0.version > 0 }) ?? false
                    return [
                        "id": p.id, "width": 96, "height": 64, "adjusted": false, "edited": isEdited,
                        "starred": p.starred, "available": true, "has_raw": p.hasRaw, "burst": 0,
                        "taken": ["at": "\(p.year)-06-15T20:00:00", "source": "camera", "inferred": false]
                    ]
                }
                return try reply([
                    "photos": page,
                    "total": filtered.count,
                    "next_cursor": end < filtered.count ? String(end) as Any : NSNull()
                ])

            case ("GET", "photos", 2):
                guard let id = Int(parts[1]), let p = photos[id] else { break }
                let rec = edits[p.fingerprint]
                let activeEdits: [[String: Any]] = (rec != nil && !rec!.cleared) ? [[
                    "file_id": p.id, "file_name": p.name, "version": rec!.version, "seq": rec!.seq, "fingerprint": p.fingerprint
                ]] : []
                let renderObj: Any = renders[p.fingerprint].map { ver in
                    ["version": ver, "current": ver == rec?.version, "full": true] as [String: Any]
                } ?? NSNull()
                return try reply([
                    "id": p.id, "available": true,
                    "camera": ["name": "Sony A7R II", "iso": p.iso, "width": 96, "height": 64],
                    "taken": ["at": "\(p.year)-06-15T20:00:00", "source": "camera", "inferred": false],
                    "files": [[
                        "id": p.id, "rel_path": p.name, "name": p.name, "kind": p.kind, "role": "primary",
                        "size": p.bytes.count, "fingerprint": p.fingerprint, "download_url": "/api/v1/files/\(p.id)/original"
                    ]],
                    "edits": activeEdits,
                    "render": renderObj
                ])

            case ("GET", "files", 3) where parts[2] == "original":
                guard let id = Int(parts[1]), let p = photos[id] else { break }
                return (HTTPURLResponse(url: url, statusCode: 200, httpVersion: "HTTP/1.1",
                                        headerFields: ["Content-Length": "\(p.bytes.count)"])!, p.bytes)

            case ("GET", "files", 3) where parts[2] == "edit":
                guard let id = Int(parts[1]), let p = photos[id] else { break }
                var d = editRecordDict(p.fingerprint)
                d["file_id"] = p.id
                d["photo_id"] = p.id
                d["file_name"] = p.name
                d["previous"] = NSNull()
                d["auto_recipe"] = NSNull()
                onBeforeFileEditReply?(p.fingerprint)
                return try reply(d)

            case ("PUT", "edits", 2):
                totalPutEdits += 1
                let fp = parts[1].lowercased()
                let expected = obj["expected_version"] as? Int ?? -1
                let curVer = edits[fp]?.version ?? 0
                guard expected == curVer else {
                    return try fail(409, "conflict", "版本不对", [
                        "reason": "version_mismatch", "epoch": "ep-redo", "current": editRecordDict(fp)
                    ])
                }
                seq += 1
                edits[fp] = EditRec(version: curVer + 1, seq: seq, cleared: false,
                                    state: obj["state"] ?? NSNull(), unknown: obj["unknown_slices"] ?? NSNull())
                if dropReplyOnceForPutEdit.remove(fp) != nil {
                    throw URLError(.timedOut)
                }
                if let hook = onBeforePutEditReply {
                    hook(fp)
                }
                return try reply(editRecordDict(fp))

            case ("DELETE", "edits", 2):
                let fp = parts[1].lowercased()
                deleteAttemptCounts[fp, default: 0] += 1
                if offlineForDeleteFingerprints.contains(fp) {
                    throw URLError(.notConnectedToInternet)
                }
                let expected = Int(query["expected_version"] ?? "") ?? -1
                let curVer = edits[fp]?.version ?? 0
                guard expected == curVer else {
                    return try fail(409, "conflict", "版本不对", [
                        "reason": "version_mismatch", "epoch": "ep-redo", "current": editRecordDict(fp)
                    ])
                }
                seq += 1
                edits[fp] = EditRec(version: curVer + 1, seq: seq, cleared: true, state: NSNull(), unknown: NSNull())
                renders.removeValue(forKey: fp) // DELETE 同步清除成片
                if dropReplyOnceForDeleteEdit.remove(fp) != nil {
                    throw URLError(.timedOut)
                }
                return try reply(editRecordDict(fp))

            case ("PUT", "edits", 3) where parts[2] == "render":
                totalPutRenders += 1
                let fp = parts[1].lowercased()
                if let hook = onBeforePutRender {
                    hook(fp)
                }
                let ver = Int(query["version"] ?? "") ?? -1
                guard let rec = edits[fp], !rec.cleared else { return try fail(404, "not_found", "没有编辑") }
                guard rec.version == ver else { return try fail(409, "conflict", "版本不对", ["version": rec.version]) }
                renders[fp] = ver
                return try reply(["fingerprint": fp, "version": ver, "full": query["full"] == "true"])

            case ("GET", "edits", 2) where parts[1] == "changes":
                return try reply(["epoch": "ep-redo", "changes": [], "next_after": seq, "has_more": false, "latest_seq": seq])

            default:
                break
            }
            return try fail(404, "not_found", "没有这个地址")
        }
    }
}
