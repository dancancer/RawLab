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
