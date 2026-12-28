import Foundation
import RawLabKit
import UIKit

@_silgen_name("rawlab_test_set_free_memory")
private func setFreeMemory(_ bytes: Int)

/// 看完一张大 RAW 马上打开下一张：核心先拒绝完整解码，刚释放的内存过几秒才回来。
@MainActor
enum LargeRawOpenChecks {
    private static let plenty = 4 << 30

    static func run(out: URL, bayer: URL) throws {
        defer { setFreeMemory(0) }
        let store = try EditPersistence(directory: out.appendingPathComponent("large-raw-edits"))
        let raw = out.appendingPathComponent("large-raw.dng")
        try enlarged(Data(contentsOf: bayer)).write(to: raw)

        func open(_ url: URL, edited: RawSettings? = nil, in model: RawEditorViewModel) throws {
            let identity = PhotoIdentity(resourceIdentifier: UUID().uuidString)
            if let edited { try store.save(identity, state: PhotoEditState(settings: edited)) }
            var imported = false
            model.importImage(from: url.pathExtension == "dng" ? .raw(url) : .raster(url), identity: identity, onImported: { imported = true })
            wait("the first picture shows at once") { imported || !model.isBusy }
            check(imported, "the photo opens: \(state(model))")
        }
        func newModel() -> RawEditorViewModel { RawEditorViewModel(editPersistence: store) }
        /// 等画面更新完，返回用了几秒。
        func finish(_ model: RawEditorViewModel) -> TimeInterval {
            let start = Date()
            wait("the preview finishes") { !model.previewRendering }
            return -start.timeIntervalSinceNow
        }
        /// 等内存的时候，界面只是在更新，没有报失败，相机预览还在。
        func checkWaiting(_ model: RawEditorViewModel, _ message: String) {
            let shown = model.previewImage
            pause(0.5)
            check(model.previewRendering && !model.previewFailed && !model.isBusy && model.statusMessage == nil
                  && shown != nil && model.previewImage === shown, "\(message): \(state(model))")
        }

        let model = newModel()
        setFreeMemory(plenty)
        try open(raw, in: model)
        check(finish(model) < 5 && !model.previewFailed, "a photo that fits does not wait")
        let size = model.nativeImageSize!
        // 核心出第一张画面每像素要 6 字节，完整解码要 37。
        let tooLittle = Int(size.width * size.height) * 10
        try runExportCancelAndBackgroundChecks(raw: raw, out: out, store: store, model: model, tooLittle: tooLittle)

        var edited = RawSettings.default
        edited.whiteBalanceMode = .custom
        edited.temperature = 4200
        for (name, settings) in [("a photo", nil), ("a photo with its own white balance", edited)] {
            setFreeMemory(tooLittle)
            try open(raw, edited: settings, in: model)
            checkWaiting(model, "\(name) waits for memory")
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { setFreeMemory(plenty) }
            let seconds = finish(model)
            check(!model.previewFailed && model.basePreviewImage != nil && model.acceptedPreviewRequest?.quality == .final
                  && seconds >= 0.4 && seconds < 5, "\(name) shows its full picture by itself: \(seconds) s, \(state(model))")
        }

        // 裁剪过的照片在导入时就完整解码，同样要等。
        var cropped = RawSettings.default
        cropped.geometry = GeometrySettings(cropWidth: 0.5)
        cropped.exposure = 0.3
        setFreeMemory(tooLittle)
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { setFreeMemory(plenty) }
        let opening = Date()
        try open(raw, edited: cropped, in: model)
        check(-opening.timeIntervalSinceNow >= 1 && -opening.timeIntervalSinceNow < 6 && model.previewImage != nil
              && model.restoredSettings == cropped, "a cropped photo opens once the memory is back: \(-opening.timeIntervalSinceNow) s, \(state(model))")
        _ = finish(model)

        // 照片已经显示，换一套设置重新解码。
        setFreeMemory(tooLittle)
        edited.temperature = 6800
        model.updatePreview(settings: edited)
        checkWaiting(model, "new settings wait for memory")
        setFreeMemory(plenty)
        _ = finish(model)
        check(!model.previewFailed && model.acceptedPreviewRequest?.settings == edited, "new settings show by themselves: \(state(model))")

        // 滑块拖动中的画面不等，也不排在等待后面。
        setFreeMemory(tooLittle)
        try open(raw, in: model)
        checkWaiting(model, "the full picture waits")
        var dragged = RawSettings.default
        dragged.exposure = 0.5
        model.updatePreview(settings: dragged, quality: .interactive)
        var seconds = finish(model)
        check(!model.previewFailed && model.acceptedPreviewRequest?.settings == dragged && seconds < 2, "a slider does not wait: \(seconds) s, \(state(model))")
        setFreeMemory(1)
        dragged.whiteBalanceMode = .custom
        model.updatePreview(settings: dragged, quality: .interactive)
        seconds = finish(model)
        check(model.previewFailed && seconds < 2, "a slider without memory fails at once: \(seconds) s, \(state(model))")

        // 打开另一张照片就不再等上一张。
        setFreeMemory(tooLittle)
        try open(raw, in: model)
        checkWaiting(model, "the full picture waits")
        try open(out.appendingPathComponent("source.png"), in: model)
        dragged = .default
        dragged.exposure = 0.3
        model.updatePreview(settings: dragged)
        seconds = finish(model)
        check(!model.previewFailed && seconds < 2, "the next photo does not wait for the last one: \(seconds) s, \(state(model))")

        // 进后台马上停，回来自己接着更新。
        try open(raw, in: model)
        checkWaiting(model, "the full picture waits")
        model.pauseMemoryWait(true)
        var released = false
        model.renderQueue.async { DispatchQueue.main.async { released = true } }
        let start = Date()
        wait("the render queue is free") { released }
        check(-start.timeIntervalSinceNow < 1, "moving to the background ends the wait: \(-start.timeIntervalSinceNow) s")
        setFreeMemory(plenty)
        checkWaiting(model, "in the background nothing starts and nothing has failed")
        model.pauseMemoryWait(false)
        seconds = finish(model)
        check(!model.previewFailed && model.basePreviewImage != nil && seconds < 5, "coming back shows the full picture: \(seconds) s, \(state(model))")

        // 等的时候加了一个还不起作用的蒙版：回来以后也要接着更新。
        setFreeMemory(tooLittle)
        edited.temperature = 5600
        model.updatePreview(settings: edited)
        checkWaiting(model, "new settings wait for memory")
        edited.localMaskSettings = .init(layers: [LocalMaskLayer(id: "m", components: [.init(id: "c", payload: .linear(.init(
            start: .init(x: 0.2, y: 0.5), end: .init(x: 0.6, y: 0.5))))])])
        model.updatePreview(settings: edited)
        model.pauseMemoryWait(true)
        pause(0.5)
        setFreeMemory(plenty)
        model.pauseMemoryWait(false)
        _ = finish(model)
        check(!model.previewFailed && model.acceptedPreviewRequest?.settings == edited, "a mask added while waiting does not stop the preview: \(state(model))")

        // 真的放不下：等满时间，再试一次，照旧报失败，可以重试。
        setFreeMemory(tooLittle)
        try open(raw, in: model)
        seconds = finish(model)
        check(model.previewFailed && model.statusMessage != nil && model.previewImage != nil && seconds > 14 && seconds < 18,
              "a photo that does not fit fails after one wait: \(seconds) s, \(state(model))")
        setFreeMemory(plenty)
        model.retryPreview(settings: .default)
        _ = finish(model)
        check(!model.previewFailed, "retry shows the full picture: \(state(model))")
        print("PASS: a large RAW opened right after another shows its full picture by itself")

        try runSingleExportChecks(raw: raw, model: model, tooLittle: tooLittle)
        try runBatchExportChecks(raw: raw, out: out, model: model, tooLittle: tooLittle)
    }

    private static func runSingleExportChecks(raw: URL, model: RawEditorViewModel, tooLittle: Int) throws {
        let expectedOOM = L10n.text("可用内存不够。请关掉一些应用后再试。")
        let tmp = FileManager.default.temporaryDirectory
        func tmpEntries() -> Set<String> {
            Set(((try? FileManager.default.contentsOfDirectory(atPath: tmp.path)) ?? [])
                .filter { $0.hasPrefix("RawLab-") || $0.contains("-rendered-") })
        }

        // 单张导出 JPEG / TIFF / PNG：内存短缺时等待，回来后自动导出成功，不留临时文件。
        for format in [BatchOutputFormat.jpeg, .tiff, .png] {
            let beforeTmp = tmpEntries()
            setFreeMemory(tooLittle)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { setFreeMemory(plenty) }
            let start = Date()
            var result: Result<Data, Error>?
            model.exportPhoto(settings: .default, longEdge: 512, format: format) { result = $0 }
            wait("single \(format.rawValue) export finishes") { result != nil && !model.isBusy }
            let seconds = -start.timeIntervalSinceNow
            guard case .success(let data) = result else {
                check(false, "single \(format.rawValue) export should succeed after memory returns: \(String(describing: result))")
                return
            }
            check(!data.isEmpty && seconds >= 0.4 && seconds < 10,
                  "single \(format.rawValue) export waited and succeeded: \(seconds) s, bytes=\(data.count)")
            check(tmpEntries().subtracting(beforeTmp).isEmpty,
                  "single \(format.rawValue) export leaves no temp files")
        }

        // 单张导出 DNG：同样等内存回来再成功。
        do {
            let beforeTmp = tmpEntries()
            setFreeMemory(tooLittle)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { setFreeMemory(plenty) }
            let start = Date()
            var result: Result<URL, Error>?
            model.exportDNG(settings: .default, longEdge: 512) { result = $0 }
            wait("single DNG export finishes") { result != nil && !model.isBusy }
            let seconds = -start.timeIntervalSinceNow
            guard case .success(let url) = result else {
                check(false, "single DNG export should succeed after memory returns: \(String(describing: result))")
                return
            }
            defer { try? FileManager.default.removeItem(at: url) }
            check(FileManager.default.fileExists(atPath: url.path) && seconds >= 0.4 && seconds < 10,
                  "single DNG export waited and succeeded: \(seconds) s")
            check(tmpEntries().subtracting(beforeTmp).subtracting([url.lastPathComponent]).isEmpty,
                  "single DNG export leaves no extra temp files")
        }

        // 等待期间取消（TIFF 与 DNG）：立刻结束、抛 CancellationError、不留半截文件。
        do {
            let beforeTmp = tmpEntries()
            setFreeMemory(tooLittle)
            var result: Result<Data, Error>?
            model.exportPhoto(settings: .default, longEdge: 512, format: .tiff) { result = $0 }
            pause(0.25)
            let cancelAt = Date()
            model.cancelExport()
            wait("cancelled single TIFF export finishes") { result != nil && !model.isBusy }
            let cancelDelay = -cancelAt.timeIntervalSinceNow
            guard case .failure(let error) = result else {
                check(false, "cancelled single TIFF export should fail with CancellationError")
                return
            }
            check(error is CancellationError && cancelDelay < 1.0,
                  "single TIFF cancel ends immediately: delay=\(cancelDelay) s, err=\(error)")
            check(tmpEntries().subtracting(beforeTmp).isEmpty,
                  "cancelled single TIFF export leaves no partial temp file")
        }
        do {
            let beforeTmp = tmpEntries()
            setFreeMemory(tooLittle)
            var result: Result<URL, Error>?
            model.exportDNG(settings: .default, longEdge: 512) { result = $0 }
            pause(0.25)
            let cancelAt = Date()
            model.cancelExport()
            wait("cancelled single DNG export finishes") { result != nil && !model.isBusy }
            let cancelDelay = -cancelAt.timeIntervalSinceNow
            guard case .failure(let error) = result else {
                check(false, "cancelled single DNG export should fail with CancellationError")
                return
            }
            check(error is CancellationError && cancelDelay < 1.0,
                  "single DNG cancel ends immediately: delay=\(cancelDelay) s, err=\(error)")
            check(tmpEntries().subtracting(beforeTmp).isEmpty,
                  "cancelled single DNG export leaves no partial DNG file")
        }

        // 内存始终不回来：等一次后失败，文案是完整本地化句子，不是 "处理失败：out of memory"。
        do {
            let beforeTmp = tmpEntries()
            setFreeMemory(tooLittle)
            let start = Date()
            var result: Result<Data, Error>?
            model.exportPhoto(settings: .default, longEdge: 512, format: .jpeg) { result = $0 }
            wait("single JPEG OOM export finishes") { result != nil && !model.isBusy }
            let seconds = -start.timeIntervalSinceNow
            guard case .failure(let error) = result else {
                check(false, "single JPEG OOM export should fail when memory never returns")
                return
            }
            check(seconds > 14 && seconds < 20, "single JPEG OOM waits once: \(seconds) s")
            check(error.localizedDescription == expectedOOM && !error.localizedDescription.contains("out of memory"),
                  "single JPEG OOM uses localized sentence, got: \(error.localizedDescription)")
            check(tmpEntries().subtracting(beforeTmp).isEmpty, "single JPEG OOM leaves no temp file")
        }
        print("PASS: large RAW single export waits for memory, cancels immediately, and formats OOM message")
    }

    private static func runBatchExportChecks(raw: URL, out: URL, model: RawEditorViewModel, tooLittle: Int) throws {
        let expectedOOM = L10n.text("可用内存不够。请关掉一些应用后再试。")
        let journal = try BatchJournalStore(directory: out.appendingPathComponent("large-raw-batch-journal"))
        let source = BatchSourceSnapshot(
            identity: PhotoIdentity(resourceIdentifier: "batch-src"),
            sourceURL: raw, displayName: "large-raw.dng", sourceKind: .raw, settings: .default
        )
        func makeTargets(_ count: Int) -> [BatchTarget] {
            (0..<count).map { idx in
                BatchTarget(identity: PhotoIdentity(resourceIdentifier: "batch-t-\(UUID().uuidString)-\(idx)"),
                            sourceURL: raw, displayName: "large-\(idx).dng", sourceKind: .raw)
            }
        }

        // 批量导出 2 张 JPEG：每张遇到短缺都各自等待并导出成功。
        do {
            let job = BatchExportJob(source: source, targets: makeTargets(2), outputFormat: .jpeg, longEdge: 512)
            let lock = NSLock()
            var written = 0
            let batch = BatchExportModel(job: job, journalStore: journal, jpegWriter: { data, name, _, checkpoint in
                check(!data.isEmpty, "batch jpeg payload non-empty for \(name)")
                lock.lock(); written += 1; let count = written; lock.unlock()
                if count == 1 {
                    setFreeMemory(tooLittle)
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { setFreeMemory(plenty) }
                }
                try checkpoint("asset-\(name)")
            }, editor: model)
            setFreeMemory(tooLittle)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { setFreeMemory(plenty) }
            let start = Date()
            check(batch.start(), "2-photo JPEG batch starts")
            wait("2-photo JPEG batch completes") { !batch.isRunning }
            let seconds = -start.timeIntervalSinceNow
            check(batch.job.status == .completed && batch.completedCount == 2 && written == 2 && seconds >= 0.8 && seconds < 12,
                  "2-photo JPEG batch waited per photo and succeeded: status=\(batch.job.status), written=\(written), \(seconds) s")
        }

        // 批量导出 TIFF / PNG / DNG：短缺时等待并成功。
        for format in [BatchOutputFormat.tiff, .png, .renderedDNG] {
            let job = BatchExportJob(source: source, targets: makeTargets(1), outputFormat: format, longEdge: 512)
            var written = 0
            let batch = BatchExportModel(job: job, journalStore: journal, jpegWriter: format == .renderedDNG ? nil : { data, name, _, checkpoint in
                check(!data.isEmpty, "batch \(format.rawValue) payload non-empty")
                written += 1
                try checkpoint("asset-\(name)")
            }, editor: model)
            defer {
                if format == .renderedDNG, let dir = try? BatchFileOutputStore.directory(for: job.id) {
                    try? FileManager.default.removeItem(at: dir)
                }
            }
            setFreeMemory(tooLittle)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) { setFreeMemory(plenty) }
            let start = Date()
            check(batch.start(), "batch \(format.rawValue) starts")
            wait("batch \(format.rawValue) completes") { !batch.isRunning }
            let seconds = -start.timeIntervalSinceNow
            check(batch.job.status == .completed && batch.completedCount == 1 && seconds >= 0.3 && seconds < 10,
                  "batch \(format.rawValue) waited and succeeded: status=\(batch.job.status), err=\(batch.job.targets[0].errorMessage ?? "none"), \(seconds) s")
            if format != .renderedDNG { check(written == 1, "batch \(format.rawValue) wrote 1 photo") }
        }

        // 批量导出等待期间取消（DNG）：立刻停止，不留半截文件。
        do {
            let job = BatchExportJob(source: source, targets: makeTargets(2), outputFormat: .renderedDNG, longEdge: 512)
            let batch = BatchExportModel(job: job, journalStore: journal, editor: model)
            defer {
                if let dir = try? BatchFileOutputStore.directory(for: job.id) {
                    try? FileManager.default.removeItem(at: dir)
                }
            }
            setFreeMemory(tooLittle)
            check(batch.start(), "cancellable DNG batch starts")
            pause(0.3)
            let cancelAt = Date()
            batch.cancel()
            wait("cancelled DNG batch stops") { !batch.isRunning }
            let cancelDelay = -cancelAt.timeIntervalSinceNow
            let leftover = (try? FileManager.default.contentsOfDirectory(
                atPath: BatchFileOutputStore.directory(for: job.id).path)) ?? []
            check(cancelDelay < 1.0 && batch.job.status == .cancelled && batch.job.targets.allSatisfy { $0.status == .cancelled },
                  "batch DNG cancel ends immediately: delay=\(cancelDelay) s, status=\(batch.job.status)")
            check(leftover.isEmpty, "cancelled batch DNG leaves no partial files: \(leftover)")
        }

        // 批量导出内存始终不回来（DNG）：等一次后失败，用完整本地化文案，不留半截文件。
        do {
            let job = BatchExportJob(source: source, targets: makeTargets(1), outputFormat: .renderedDNG, longEdge: 512)
            let batch = BatchExportModel(job: job, journalStore: journal, editor: model)
            defer {
                if let dir = try? BatchFileOutputStore.directory(for: job.id) {
                    try? FileManager.default.removeItem(at: dir)
                }
            }
            setFreeMemory(tooLittle)
            let start = Date()
            check(batch.start(), "OOM DNG batch starts")
            wait("OOM DNG batch finishes") { !batch.isRunning }
            let seconds = -start.timeIntervalSinceNow
            let leftover = (try? FileManager.default.contentsOfDirectory(
                atPath: BatchFileOutputStore.directory(for: job.id).path)) ?? []
            check(seconds > 14 && seconds < 20, "batch DNG OOM waits once: \(seconds) s")
            check(batch.job.status == .partialFailure && batch.job.targets[0].status == .failed
                  && batch.job.targets[0].errorMessage == expectedOOM
                  && !(batch.job.targets[0].errorMessage ?? "").contains("out of memory"),
                  "batch DNG OOM uses localized sentence, got: \(batch.job.targets[0].errorMessage ?? "nil")")
            check(leftover.isEmpty, "batch DNG OOM leaves no partial files: \(leftover)")
        }
        print("PASS: large RAW batch export waits per photo, cancels immediately, and cleans up partial files")
    }

    private static func runExportCancelAndBackgroundChecks(
        raw: URL, out: URL, store: EditPersistence, model: RawEditorViewModel, tooLittle: Int
    ) throws {
        let tmp = FileManager.default.temporaryDirectory
        func tmpEntries() -> Set<String> {
            Set(((try? FileManager.default.contentsOfDirectory(atPath: tmp.path)) ?? [])
                .filter { $0.hasPrefix("RawLab-") || $0.contains("-rendered-") })
        }

        // 7a. 切后台只取消 HDR 导出，不取消普通导出。
        do {
            setFreeMemory(tooLittle)
            var result: Result<Data, Error>?
            model.exportPhoto(settings: .default, longEdge: 512, format: .jpeg) { result = $0 }
            pause(0.15)
            model.cancelHDRExport()
            check(!model.isStoppingHDRExport, "background cancelHDRExport does not mark ordinary export as stopping")
            setFreeMemory(plenty)
            wait("ordinary export survives background cancelHDRExport") { result != nil && !model.isBusy }
            guard case .success(let data) = result, !data.isEmpty else {
                check(false, "ordinary export must survive background cancelHDRExport, got: \(String(describing: result))")
                return
            }
        }
        do {
            setFreeMemory(plenty)
            var hdrSettings = RawSettings.default
            hdrSettings.hdr = HDRSettings()
            var result: Result<Data, Error>?
            model.exportPhoto(settings: hdrSettings, longEdge: 512, format: .hdrJPEG) { result = $0 }
            check(model.isExportingHDR, "HDR export sets isExportingHDR")
            model.cancelHDRExport()
            check(model.isStoppingHDRExport, "background cancelHDRExport marks HDR export as stopping")
            wait("HDR export stops on background cancelHDRExport") { result != nil && !model.isBusy }
            guard case .failure(let error) = result, error is CancellationError else {
                check(false, "HDR export must stop with CancellationError on background cancelHDRExport, got: \(String(describing: result))")
                return
            }
        }

        // 7b. 大 RAW 渲染 TIFF 中途取消：核心立刻中断，不跑到渲染结束，不留半截文件。
        do {
            let beforeTmp = tmpEntries()
            setFreeMemory(plenty)
            var result: Result<Data, Error>?
            model.exportPhoto(settings: .default, longEdge: nil, format: .tiff) { result = $0 }
            pause(0.05)
            let cancelAt = Date()
            model.cancelExport()
            wait("running RAW TIFF export stops after cancel") { result != nil && !model.isBusy }
            let cancelDelay = -cancelAt.timeIntervalSinceNow
            guard case .failure(let error) = result, error is CancellationError else {
                check(false, "running RAW TIFF cancel should throw CancellationError, got: \(String(describing: result))")
                return
            }
            check(cancelDelay < 0.3, "running RAW TIFF cancel stops promptly during render: delay=\(cancelDelay) s")
            check(tmpEntries().subtracting(beforeTmp).isEmpty, "cancelled running RAW TIFF leaves no temp file")
        }

        // 7c. 普通照片导出 DNG 取消：不返回成功，且不留 DNG 临时文件。
        do {
            let png = out.appendingPathComponent("raster-cancel.png")
            let renderer = UIGraphicsImageRenderer(size: CGSize(width: 256, height: 256))
            let pngData = renderer.pngData { ctx in
                UIColor(red: 0.5, green: 0.5, blue: 0.5, alpha: 1).setFill()
                ctx.fill(CGRect(x: 0, y: 0, width: 256, height: 256))
            }
            try pngData.write(to: png)
            let rasterModel = RawEditorViewModel(editPersistence: store)
            var imported = false
            rasterModel.importImage(from: .raster(png), identity: PhotoIdentity(resourceIdentifier: UUID().uuidString),
                                    onImported: { imported = true })
            wait("raster opens for DNG cancel check") { imported || !rasterModel.isBusy }
            check(imported, "raster opens for DNG cancel check")
            wait("raster preview finishes") { !rasterModel.previewRendering }

            let beforeTmp = tmpEntries()
            var result: Result<URL, Error>?
            rasterModel.exportDNG(settings: .default, longEdge: nil) { result = $0 }
            rasterModel.cancelExport()
            wait("cancelled raster DNG export finishes") { result != nil && !rasterModel.isBusy }
            guard case .failure(let error) = result, error is CancellationError else {
                check(false, "cancelled raster DNG export must fail with CancellationError, got: \(String(describing: result))")
                return
            }
            check(tmpEntries().subtracting(beforeTmp).isEmpty,
                  "cancelled raster DNG export leaves no file behind: \(tmpEntries().subtracting(beforeTmp))")
        }
        print("PASS: background cancels HDR only, running RAW TIFF stops promptly, raster DNG cancel leaves no file")
    }

    private static func check(_ condition: Bool, _ message: String, line: Int = #line) {
        ViewingRenderTests.check(condition, message, line: line)
    }

    private static func pause(_ seconds: TimeInterval) {
        RunLoop.main.run(until: Date().addingTimeInterval(seconds))
    }

    private static func wait(_ message: String, _ condition: () -> Bool) {
        let deadline = Date().addingTimeInterval(25)
        while !condition(), Date() < deadline { pause(0.01) }
        check(condition(), message)
    }

    private static func state(_ model: RawEditorViewModel) -> String {
        "rendering \(model.previewRendering), failed \(model.previewFailed), status \(model.statusMessage ?? "none")"
    }

    /// 把 128×96 的样片横竖各铺 21 份：照片比预览大，第一张画面才和真的大照片一样不完整解码。
    private static func enlarged(_ dng: Data) -> Data {
        var bytes = [UInt8](dng)
        func read(_ offset: Int, _ count: Int) -> Int { (0..<count).reduce(0) { $0 | Int(bytes[offset + $1]) << (8 * $1) } }
        let directory = read(4, 4)
        let fields = Dictionary(uniqueKeysWithValues: (0..<read(directory, 2)).map { index in
            let entry = directory + 2 + 12 * index
            return (read(entry, 2), entry + 8)
        })
        let copies = 21, width = read(fields[256]!, 4), height = read(fields[257]!, 4)
        let mosaic = Array(bytes[read(fields[273]!, 4)..<(read(fields[273]!, 4) + width * height * 2)])
        for (tag, value) in [256: width * copies, 257: height * copies, 278: height * copies,
                             273: bytes.count, 279: mosaic.count * copies * copies] {
            for index in 0..<4 { bytes[fields[tag]! + index] = UInt8(truncatingIfNeeded: value >> (8 * index)) }
        }
        let rows = (0..<height).flatMap { row -> [UInt8] in
            let line = mosaic[(row * width * 2)..<((row + 1) * width * 2)]
            return (0..<copies).flatMap { _ in line }
        }
        for _ in 0..<copies { bytes += rows }
        return Data(bytes)
    }
}
