import Foundation
import RawLabKit
import RawLabNative

// 验证 Mac 端内容变化询问（单张与批量）、云盘“仅在线”后台打开、空闲补算与 3000 条等大小性能基准。
@MainActor
enum PhotoIdentityFlowChecks {
    private static func check(_ condition: Bool, _ message: String) throws {
        try PhotoIdentityChecks.check(condition, message)
    }

    private static func waitUntil(timeout: TimeInterval = 10, _ condition: () -> Bool) -> Bool {
        let deadline = Date().addingTimeInterval(timeout)
        while !condition() && Date() < deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        return condition()
    }

    private static func createContentChangedPhoto(
        at url: URL,
        editsDir: URL,
        oldSeed: UInt8,
        newSeed: UInt8,
        oldExposure: Double
    ) throws {
        try PhotoIdentityChecks.writeSyntheticPNG(to: url, seed: oldSeed, width: 32, height: 32)
        let store = try MacEditPersistence(directory: editsDir)
        var adj = Adjustments(); adj.exposure = oldExposure
        try store.save(url, state: MacPhotoEditState(settings: adj, filmID: ""))
        // 用不同内容和不同尺寸覆盖同一路径，触发核心 needs_decision。
        try PhotoIdentityChecks.writeSyntheticPNG(to: url, seed: newSeed, width: 40, height: 40)
        let attrs = try FileManager.default.attributesOfItem(atPath: url.path)
        let mtime = (attrs[.modificationDate] as? Date) ?? Date()
        try FileManager.default.setAttributes([.modificationDate: mtime.addingTimeInterval(120)], ofItemAtPath: url.path)
    }

    static func run(root: URL) throws {
        RawLabNativeBootstrap.registerAll()
        try testContentChangedPromptsSingleAndBatch(root: root)
        try testCloudOnlyOpenOffMainThreadAndCancelOnSwitch(root: root)
        try testRealStoreBackfillAndExportPause(root: root)
        try testResolveLatencyWith3000EqualSizeEdits(root: root)
        print("PASS: Mac photo identity prompts, cloud-only open, backfill, and 3000-photo benchmark checks")
    }

    private static func testContentChangedPromptsSingleAndBatch(root: URL) throws {
        let base = root.appendingPathComponent("id-needs-decision", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        defer { MacEditPersistence.setSessionContentChangedDecision(nil, forDirectory: editsDir) }

        // 1. 没有可见窗口（未注入确认闭包）时：不弹窗、按无调整打开、旧记录不动。
        let headlessPhoto = base.appendingPathComponent("headless.png")
        try createContentChangedPhoto(at: headlessPhoto, editsDir: editsDir, oldSeed: 1, newSeed: 101, oldExposure: 0.9)
        do {
            let editor = PhotoIdentityChecks.makeModel(base: base)
            editor.open(headlessPhoto)
            try check(editor.committedEdit?.state == nil && abs(editor.settings.exposure) < 1e-6,
                      "headless open with changed content must open unmodified")
            let raw = try RawLabCoreBackends.editStore!.open(directory: editsDir, isMac: true)!
            try check(try raw.getEdit(photoKey: headlessPhoto.resolvingSymlinksInPath().standardizedFileURL.path, includeTombstone: false) != nil,
                      "headless open must leave old edit record untouched")
        }

        // 2. 选“沿用”：问一次，沿用旧调整，再开不再问。
        do {
            let editor = PhotoIdentityChecks.makeModel(base: base)
            var prompts = 0
            editor.confirmContentChangedDecision = { _ in
                prompts += 1
                return PhotoContentChangedDecision(adoptPrevious: true, applyToRemaining: false)
            }
            editor.open(headlessPhoto)
            try check(prompts == 1, "should ask once when adopting previous edit, got \(prompts)")
            try check(abs(editor.settings.exposure - 0.9) < 1e-6, "adopting previous edit must restore 0.9")

            let editor2 = PhotoIdentityChecks.makeModel(base: base)
            editor2.confirmContentChangedDecision = { _ in
                prompts += 1
                return PhotoContentChangedDecision(adoptPrevious: false, applyToRemaining: false)
            }
            editor2.open(headlessPhoto)
            try check(prompts == 1, "reopening adopted photo must not ask again")
            try check(abs(editor2.settings.exposure - 0.9) < 1e-6, "adopted edit must persist on reopen")
        }

        // 3. 选“不沿用”：问一次，按无调整打开，再开不再问。
        let rejectPhoto = base.appendingPathComponent("reject.png")
        try createContentChangedPhoto(at: rejectPhoto, editsDir: editsDir, oldSeed: 2, newSeed: 102, oldExposure: 1.1)
        do {
            let editor = PhotoIdentityChecks.makeModel(base: base)
            var prompts = 0
            editor.confirmContentChangedDecision = { _ in
                prompts += 1
                return PhotoContentChangedDecision(adoptPrevious: false, applyToRemaining: false)
            }
            editor.open(rejectPhoto)
            try check(prompts == 1, "should ask once when rejecting previous edit")
            try check(editor.committedEdit?.state == nil && abs(editor.settings.exposure) < 1e-6,
                      "rejecting previous edit must open unmodified")

            let editor2 = PhotoIdentityChecks.makeModel(base: base)
            editor2.confirmContentChangedDecision = { _ in
                prompts += 1
                return PhotoContentChangedDecision(adoptPrevious: true, applyToRemaining: false)
            }
            editor2.open(rejectPhoto)
            try check(prompts == 1, "reopening rejected photo must not ask again")
            try check(editor2.committedEdit?.state == nil, "rejected photo must stay unmodified")
            let afterReject = try MacEditPersistence(directory: editsDir).inspectPhotoIdentity(for: rejectPhoto, allowCloudDownload: true)
            try check(!afterReject.needsDecision && afterReject.record.state == nil,
                      "rejecting previous edit must clear needsDecision permanently")
        }

        // 4. 勾选“其余照片也这样处理”：第一张问一次，第二张不再问且自动沿用，新建 MacEditPersistence 实例同样自动照办。
        let rem1 = base.appendingPathComponent("rem1.png")
        let rem2 = base.appendingPathComponent("rem2.png")
        let rem3 = base.appendingPathComponent("rem3.png")
        try createContentChangedPhoto(at: rem1, editsDir: editsDir, oldSeed: 3, newSeed: 103, oldExposure: 0.45)
        try createContentChangedPhoto(at: rem2, editsDir: editsDir, oldSeed: 4, newSeed: 104, oldExposure: 0.65)
        try createContentChangedPhoto(at: rem3, editsDir: editsDir, oldSeed: 5, newSeed: 105, oldExposure: 0.85)
        do {
            let editor = PhotoIdentityChecks.makeModel(base: base)
            var prompts = 0
            editor.confirmContentChangedDecision = { _ in
                prompts += 1
                return PhotoContentChangedDecision(adoptPrevious: true, applyToRemaining: true)
            }
            editor.open(rem1)
            try check(prompts == 1 && abs(editor.settings.exposure - 0.45) < 1e-6, "first photo with applyToRemaining asks once and adopts")
            editor.open(rem2)
            try check(prompts == 1 && abs(editor.settings.exposure - 0.65) < 1e-6, "second photo must not prompt again and must auto-adopt")
            let thumbStore = try MacEditPersistence(directory: editsDir)
            let rem3Rec = try thumbStore.readState(for: rem3)
            try check(abs((rem3Rec.state?.settings.exposure ?? 0) - 0.85) < 1e-6,
                      "fresh MacEditPersistence instance must follow remembered session decision")
        }
        MacEditPersistence.setSessionContentChangedDecision(nil, forDirectory: editsDir)

        // 5. 批量导出 3 张里有 2 张内容变了：只在后台查一次并在主线程问一次，选“沿用”后两张都带上旧调整。
        let batchBase = root.appendingPathComponent("id-batch-export", isDirectory: true)
        let batchEdits = batchBase.appendingPathComponent("Edits", isDirectory: true)
        let outDir = batchBase.appendingPathComponent("Out", isDirectory: true)
        try FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

        let b1 = batchBase.appendingPathComponent("b1.png")
        let b2 = batchBase.appendingPathComponent("b2.png")
        let b3 = batchBase.appendingPathComponent("b3.png")
        try PhotoIdentityChecks.writeSyntheticPNG(to: b1, seed: 6, width: 32, height: 32)
        do {
            let st = try MacEditPersistence(directory: batchEdits)
            var a1 = Adjustments(); a1.exposure = 0.4
            try st.save(b1, state: MacPhotoEditState(settings: a1, filmID: ""))
        }
        try createContentChangedPhoto(at: b2, editsDir: batchEdits, oldSeed: 7, newSeed: 107, oldExposure: 0.8)
        try createContentChangedPhoto(at: b3, editsDir: batchEdits, oldSeed: 8, newSeed: 108, oldExposure: 1.2)

        do {
            let editor = PhotoIdentityChecks.makeModel(base: batchBase)
            editor.addCollectionPhotos([b1, b2, b3], selectExisting: true)
            var batchPromptCount = 0
            var promptedCountArg = 0
            var promptOnMain = false
            editor.confirmBatchContentChangedDecision = { count, _ in
                batchPromptCount += 1
                promptedCountArg = count
                promptOnMain = Thread.isMainThread
                return true
            }
            var completedJobID: UUID?
            editor.startCollectionExport(skipping: [], format: .png, longEdge: nil, directory: outDir, completed: { jobID in
                completedJobID = jobID
            })
            try check(waitUntil(timeout: 15) { completedJobID != nil || editor.collectionExportError != nil },
                      "collection export preparation timed out")
            try check(editor.collectionExportError == nil, "collection export should not error: \(editor.collectionExportError ?? "")")
            try check(batchPromptCount == 1 && promptedCountArg == 2 && promptOnMain,
                      "batch export with 2/3 changed photos must prompt once on main thread with count=2, got calls=\(batchPromptCount) count=\(promptedCountArg)")
            try check(waitUntil(timeout: 20) { editor.batch?.running == false }, "batch export run timed out")

            let checkStore = try MacEditPersistence(directory: batchEdits)
            try check(abs((try checkStore.readState(for: b2).state?.settings.exposure ?? 0) - 0.8) < 1e-6, "b2 should adopt 0.8")
            try check(abs((try checkStore.readState(for: b3).state?.settings.exposure ?? 0) - 1.2) < 1e-6, "b3 should adopt 1.2")
        }

        // 6. 同步公用函数：2 张变化选“不沿用”后只问一次并清除旧记录。
        let syncBase = root.appendingPathComponent("id-batch-sync", isDirectory: true)
        let syncEdits = syncBase.appendingPathComponent("Edits", isDirectory: true)
        let s1 = syncBase.appendingPathComponent("s1.png")
        let s2 = syncBase.appendingPathComponent("s2.png")
        try createContentChangedPhoto(at: s1, editsDir: syncEdits, oldSeed: 9, newSeed: 109, oldExposure: 0.5)
        try createContentChangedPhoto(at: s2, editsDir: syncEdits, oldSeed: 10, newSeed: 110, oldExposure: 0.7)
        do {
            let editor = PhotoIdentityChecks.makeModel(base: syncBase)
            var promptCalls = 0
            var done = false
            editor.confirmBatchContentChangedDecision = { count, _ in
                promptCalls += 1
                return count == 2 ? false : nil
            }
            editor.resolveBatchContentChangedIfNeeded(urls: [s1, s2], on: DispatchQueue.global(qos: .userInitiated)) {
                done = true
            }
            try check(waitUntil(timeout: 10) { done }, "shared batch resolve timed out")
            try check(promptCalls == 1, "shared batch resolve must ask once")
            let st = try MacEditPersistence(directory: syncEdits)
            let r1 = try st.inspectPhotoIdentity(for: s1, allowCloudDownload: true)
            let r2 = try st.inspectPhotoIdentity(for: s2, allowCloudDownload: true)
            try check(!r1.needsDecision && r1.record.state == nil && !r2.needsDecision && r2.record.state == nil,
                      "batch reject must clear needsDecision and old records on both changed photos")
        }
    }

    private static func testCloudOnlyOpenOffMainThreadAndCancelOnSwitch(root: URL) throws {
        let base = root.appendingPathComponent("id-cloud-open", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        let origCloud = base.appendingPathComponent("orig-cloud.png")
        let cloudPhoto = base.appendingPathComponent("cloud-moved.png")
        let localPhoto = base.appendingPathComponent("local-fast.png")
        try PhotoIdentityChecks.writeSyntheticPNG(to: origCloud, seed: 61)
        try PhotoIdentityChecks.writeSyntheticPNG(to: localPhoto, seed: 62)

        do {
            let st = try MacEditPersistence(directory: editsDir)
            var cAdj = Adjustments(); cAdj.exposure = 0.95
            try st.save(origCloud, state: MacPhotoEditState(settings: cAdj, filmID: ""))
            try PhotoIdentityChecks.runBackfillToCompletion(st)
            var lAdj = Adjustments(); lAdj.exposure = 0.25
            try st.save(localPhoto, state: MacPhotoEditState(settings: lAdj, filmID: ""))
        }
        try FileManager.default.moveItem(at: origCloud, to: cloudPhoto)

        let editor = PhotoIdentityChecks.makeModel(base: base)
        let gateLock = NSLock()
        var materializeStarted = DispatchSemaphore(value: 0)
        var materializeRelease = DispatchSemaphore(value: 0)
        var materializeRanOnMain = true
        var materializeCalls = 0

        editor.isCloudOnlyPhoto = { $0.lastPathComponent == "cloud-moved.png" }
        editor.materializeCloudOnlyPhoto = { _ in
            let onMain = Thread.isMainThread
            let (startSem, releaseSem): (DispatchSemaphore, DispatchSemaphore) = gateLock.withLock {
                materializeCalls += 1
                materializeRanOnMain = onMain
                return (materializeStarted, materializeRelease)
            }
            startSem.signal()
            _ = releaseSem.wait(timeout: .now() + 5)
        }

        // 1. 打开云盘仅在线照片，中途切到本地照片：不在主线程读，且下载完成后不会跳回云盘照片。
        editor.open(cloudPhoto)
        try check(editor.importing, "opening cloud-only photo must enter importing state immediately")
        try check(editor.file == nil, "cloud-only photo must not activate synchronously before download")
        try check(materializeStarted.wait(timeout: .now() + 5) == .success, "cloud materialize should start in background")
        try check(!gateLock.withLock { materializeRanOnMain }, "cloud materialize must never run on main thread")

        editor.open(localPhoto)
        try check(editor.file == localPhoto && abs(editor.settings.exposure - 0.25) < 1e-6,
                  "switching to local photo must open immediately")
        materializeRelease.signal()
        // 跑一会儿主线程循环，确认作废的云盘回调不会跳回。
        _ = waitUntil(timeout: 0.25) { false }
        try check(editor.file == localPhoto && abs(editor.settings.exposure - 0.25) < 1e-6,
                  "cancelled cloud-only open must never jump back after switching photo")

        // 2. 不切换等待完成：云盘照片后台认出搬家编辑后正常打开。
        gateLock.withLock {
            materializeStarted = DispatchSemaphore(value: 0)
            materializeRelease = DispatchSemaphore(value: 0)
            materializeRanOnMain = true
        }
        editor.open(cloudPhoto)
        try check(editor.importing, "second cloud-only open should set importing=true")
        try check(materializeStarted.wait(timeout: .now() + 5) == .success, "second cloud materialize should start")
        try check(!gateLock.withLock { materializeRanOnMain }, "second cloud materialize must run off main thread")
        materializeRelease.signal()
        try check(waitUntil(timeout: 10) { editor.file == cloudPhoto && !editor.importing },
                  "cloud-only photo should finish opening after download")
        try check(abs(editor.settings.exposure - 0.95) < 1e-6,
                  "cloud-only moved photo must recover exposure 0.95, got \(editor.settings.exposure)")
    }

    private static func testRealStoreBackfillAndExportPause(root: URL) throws {
        let base = root.appendingPathComponent("id-backfill-real", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)

        // 先保存 20 张照片的编辑（保存不读盘，指纹初始为空）。
        var photos: [URL] = []
        do {
            let store = try MacEditPersistence(directory: editsDir)
            for i in 0..<20 {
                let p = base.appendingPathComponent("bf-\(i).png")
                try PhotoIdentityChecks.writeSyntheticPNG(to: p, seed: UInt8(70 + i))
                var adj = Adjustments(); adj.exposure = 0.1 + Double(i) * 0.02
                try store.save(p, state: MacPhotoEditState(settings: adj, filmID: ""))
                photos.append(p)
            }
        }

        let editor = PhotoIdentityChecks.makeModel(base: base)
        guard let store = editor.editStore else {
            throw NSError(domain: "PhotoIdentityFlowChecks", code: 3, userInfo: [NSLocalizedDescriptionKey: "missing editStore"])
        }

        final class BackfillRecorder: @unchecked Sendable {
            let lock = NSLock()
            var steps: [CoreEditBackfillStepResult] = []
            var anyOnMain = false
            var finished = false
            var stoppedByError = false
            func recordStep(_ res: CoreEditBackfillStepResult, onMain: Bool) {
                lock.withLock {
                    steps.append(res)
                    if onMain { anyOnMain = true }
                }
            }
            func recordFinished(_ err: Bool) {
                lock.withLock {
                    finished = true
                    stoppedByError = err
                }
            }
            func snapshot() -> ([CoreEditBackfillStepResult], Bool, Bool, Bool) {
                lock.withLock { (steps, anyOnMain, finished, stoppedByError) }
            }
        }
        let recorder = BackfillRecorder()
        let firstStepSem = DispatchSemaphore(value: 0)
        let doneSem = DispatchSemaphore(value: 0)

        // 先置导出状态为 true，验证导出期间暂停不推进。
        editor.exporting = true
        store.startPhotoIdentityBackfill(
            initialDelay: 0.01,
            stepInterval: 0.01,
            maxItemsPerStep: 8,
            onStep: { res, onMain in
                recorder.recordStep(res, onMain: onMain)
                firstStepSem.signal()
            },
            onFinished: { err in
                recorder.recordFinished(err)
                doneSem.signal()
            }
        )
        Thread.sleep(forTimeInterval: 0.08)
        try check(recorder.snapshot().0.isEmpty, "backfill must pause while EditorModel.exporting is true")

        // 结束导出后自动恢复，跑完所有 20 条并自动停下。
        editor.exporting = false
        try check(firstStepSem.wait(timeout: .now() + 5) == .success, "backfill should resume after exporting=false")
        try check(doneSem.wait(timeout: .now() + 10) == .success, "backfill should finish all 20 items")
        let snap = recorder.snapshot()
        try check(!snap.1, "real backfill must never run on main thread")
        try check(snap.2 && !snap.3, "real backfill should complete cleanly without error")
        try check(snap.0.last?.doneForSession == true, "last backfill step must report doneForSession=true")
        let totalUpdated = snap.0.reduce(0) { $0 + $1.updated }
        try check(totalUpdated == 20, "backfill should fingerprint all 20 saved photos, got \(totalUpdated)")
        try check(!store.isPhotoIdentityBackfillActive, "backfill should stop once doneForSession=true")
    }

    private static func testResolveLatencyWith3000EqualSizeEdits(root: URL) throws {
        let base = root.appendingPathComponent("id-bench-3000", isDirectory: true)
        let editsDir = base.appendingPathComponent("Edits", isDirectory: true)
        try FileManager.default.createDirectory(at: editsDir, withIntermediateDirectories: true)

        let rawStore = try RawLabCoreBackends.editStore!.open(directory: editsDir, isMac: true)!
        let fixedSize: UInt64 = 8192
        let baseTime = Date(timeIntervalSinceReferenceDate: 820_000_000)
        var adj = Adjustments(); adj.exposure = 0.5
        let state = MacPhotoEditState(settings: adj, filmID: "")
        let encoder = JSONEncoder(); encoder.outputFormatting = [.sortedKeys]
        let stateData = try encoder.encode(state)
        let stateStr = String(decoding: stateData, as: UTF8.self)

        for i in 0..<3000 {
            let fakePath = base.appendingPathComponent("existing-\(i).raw").path
            let recJSON = """
            {"identity":{"fileNumber":\(10_000 + i),"modified":\(baseTime.timeIntervalSinceReferenceDate),"path":"\(fakePath)","size":\(fixedSize)},"state":\(stateStr)}
            """
            try rawStore.upsertEdit(photoKey: fakePath, recordJSON: recJSON)
        }

        // 创建一个全新的 8192 字节等大小照片（未编辑过），测量认照片耗时。
        let newPhoto = base.appendingPathComponent("brand-new-photo.raw")
        var payload = Data(count: Int(fixedSize))
        payload.withUnsafeMutableBytes { buf in
            let ptr = buf.bindMemory(to: UInt8.self)
            for idx in 0..<ptr.count { ptr[idx] = UInt8((idx &* 29 &+ 7) & 0xff) }
        }
        try payload.write(to: newPhoto)

        let store = try MacEditPersistence(directory: editsDir)
        let t0 = CFAbsoluteTimeGetCurrent()
        let resolved = try store.readState(for: newPhoto)
        let elapsedMs = (CFAbsoluteTimeGetCurrent() - t0) * 1000.0
        print(String(format: "BENCH: 3000 equal-size edits resolve new photo = %.2f ms", elapsedMs))
        try check(resolved.state == nil, "brand-new photo must resolve to unmodified")
        try check(elapsedMs <= 30.0, String(format: "resolving new photo against 3000 equal-size edits took %.2f ms (> 30 ms)", elapsedMs))
    }
}
