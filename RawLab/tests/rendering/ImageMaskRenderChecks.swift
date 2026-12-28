import Foundation
import RawLabKit
import RawLabNative
import UIKit

@_silgen_name("rawlab_test_set_free_memory")
private func setFreeMemory(_ bytes: Int)

/// 蒙版区域的显示，以及交给主体识别的那张图。识别器由测试给出。
@MainActor
enum ImageMaskRenderChecks {
    static func run(out: URL, raw: URL?) throws {
        let photo = out.appendingPathComponent("image-mask-source.png")
        let format = UIGraphicsImageRendererFormat(); format.scale = 1
        try UIGraphicsImageRenderer(size: CGSize(width: 2560, height: 1920), format: format).image { context in
            UIColor.red.setFill(); context.fill(CGRect(x: 0, y: 0, width: 1280, height: 1920))
            UIColor.blue.setFill(); context.fill(CGRect(x: 1280, y: 0, width: 1280, height: 1920))
        }.pngData()!.write(to: photo)

        func model(_ name: String, url: URL, raw: Bool = false) throws -> RawEditorViewModel {
            let model = RawEditorViewModel(editPersistence: try EditPersistence(directory: out.appendingPathComponent("image-mask-\(name)")))
            model.hasImage = true
            model.sourceKind = raw ? .raw : .raster
            model.sourceFile = .externallyManaged(url)
            return model
        }

        // 以 HDR 打开、再转为按 SDR 编辑的照片，没有留下可以直接用的 SDR 画面。
        let hdr = try model("hdr", url: photo)
        hdr.sourceIsHDR = true
        hdr.updateLocalMaskOverlay(visible: true, settings: masked(at: 0.5), layerID: "m")
        wait("the mask area shows for an HDR photo edited in SDR") { hdr.localMaskOverlayImage != nil }

        // 手指移动时请求来得比渲染快。
        let drag = try model("drag", url: photo)
        var shownWhileDragging = false
        let end = Date().addingTimeInterval(2)
        while Date() < end {
            let position = 0.1 + 0.3 * (1 - end.timeIntervalSinceNow / 2)
            drag.updateLocalMaskOverlay(visible: true, settings: masked(at: position), layerID: "m", interactive: true)
            RunLoop.main.run(until: Date().addingTimeInterval(0.008))
            shownWhileDragging = shownWhileDragging || drag.localMaskOverlayImage != nil
        }
        ViewingRenderTests.check(shownWhileDragging, "the mask area is drawn while the finger is still moving")
        drag.updateLocalMaskOverlay(visible: true, settings: masked(at: 0.8), layerID: "m", interactive: true)
        let still = try model("still", url: photo)
        still.updateLocalMaskOverlay(visible: true, settings: masked(at: 0.8), layerID: "m", interactive: true)
        wait("a single mask area request finishes") { still.localMaskOverlayImage != nil }
        wait("the mask area ends on the newest position") {
            drag.localMaskOverlayImage?.pngData() == still.localMaskOverlayImage?.pngData()
        }
        drag.updateLocalMaskOverlay(visible: true, settings: masked(at: 0.2), layerID: "m", interactive: true)
        drag.updateLocalMaskOverlay(visible: true, settings: masked(at: 0.3), layerID: "m", interactive: true)
        drag.updateLocalMaskOverlay(visible: false, settings: masked(at: 0.3), layerID: "m")
        RunLoop.main.run(until: Date().addingTimeInterval(0.6))
        ViewingRenderTests.check(drag.localMaskOverlayImage == nil, "a hidden mask area is not brought back by an older request")

        var edited = masked(at: 0.5)
        // 曝光和白平衡在蒙版之前生效，和 Mac 一样保留；蒙版之后的颜色和影调不能带进去。
        edited.saturation = 0
        edited.toneCurve = 1
        edited.geometrySettings = GeometrySettings(cropWidth: 0.5, quarterTurns: 1)
        let seen = try detect(with: model("detect", url: photo), settings: edited)
        ViewingRenderTests.check(seen.width == 2048 && seen.height == 1536, "detection gets the whole picture, not rotated or cropped")
        let left = pixel(seen, x: 0.25), right = pixel(seen, x: 0.75)
        ViewingRenderTests.check(left[0] > 200 && left[2] < 60 && right[2] > 200 && right[0] < 60,
                                 "detection gets the picture without the later color and tone adjustments: \(left) \(right)")
        if let raw {
            let plain = try detect(with: model("raw-plain", url: raw, raw: true), settings: .default)
            let turned = try detect(with: model("raw-edited", url: raw, raw: true), settings: edited)
            ViewingRenderTests.check(plain.width == turned.width && plain.height == turned.height
                                     && max(plain.width, plain.height) <= SubjectMaskDetector.imageLongEdge
                                     && plain.dataProvider?.data == turned.dataProvider?.data,
                                     "a RAW photo gives detection the same pixels whatever the later adjustments and geometry")
        }

        if let raw {
            // 连着画几笔时，上一次还没画完就被新的一笔取消。
            let strokes = try model("raw-strokes", url: raw, raw: true)
            func overlay(cancelled: () -> Bool = { false }) throws -> UIImage? {
                try strokes.processor.renderMaskOverlay(url: raw, buffer: nil, settings: masked(at: 0.5), previewLongEdge: 1024,
                                                        lutURL: nil, layerID: "m", cancelled: cancelled)
            }
            func seconds(_ body: () throws -> Void) rethrows -> TimeInterval {
                let start = Date(); try body(); return Date().timeIntervalSince(start)
            }
            let decoding = try seconds { _ = try overlay() }
            strokes.updatePreview(settings: masked(at: 0.5))
            wait("the RAW photo is developed") { !strokes.previewRendering && strokes.previewImage != nil }
            var asked = 0
            do {
                _ = try overlay { asked += 1; return asked > 2 }
                ViewingRenderTests.check(false, "the mask area stops when it is cancelled")
            } catch is CancellationError {}
            var image: UIImage?
            let next = try seconds { image = try overlay() }
            ViewingRenderTests.check(image != nil && next < decoding / 3,
                                     "after a cancelled stroke the mask area does not wait for the RAW again: \(next) s, decoding takes \(decoding) s")
        }

        // 画得很满时设置数据有几 MB，蒙版区域仍要显示。
        var full = masked(at: 0.5)
        var points = LocalMaskLimits.maxTotalBrushPoints
        while points > 0 {
            let count = min(points, LocalMaskLimits.maxPointsPerStroke)
            let line = LocalMaskBrushStroke(points: (0..<count).map { LocalMaskPoint(x: (Double($0) / Double(count)).squareRoot(), y: (Double(points + $0) / 40_000).squareRoot()) })
            if case .brush(var brush)? = full.localMaskSettings.layers[0].components.last?.payload,
               brush.strokes.count < LocalMaskLimits.maxStrokesPerBrush {
                brush.strokes.append(line)
                full.localMaskSettings.layers[0].components[full.localMaskSettings.layers[0].components.count - 1].payload = .brush(brush)
            } else {
                full.localMaskSettings.layers[0].components.append(.init(id: "b\(points)", payload: .brush(.init(strokes: [line]))))
            }
            points -= count
        }
        ViewingRenderTests.check(full.localMaskSettings.isValid, "the full mask is still valid")
        let crowded = try model("crowded", url: photo)
        crowded.updateLocalMaskOverlay(visible: true, settings: full, layerID: "m")
        wait("the mask area shows with as many strokes as allowed") { crowded.localMaskOverlayImage != nil }

        // 蒙版区域画得出来，就能应用和保存；照片本身渲染不了的话，存下的照片会打不开，也导不出。
        let small = out.appendingPathComponent("image-mask-small.png")
        format.opaque = true
        try UIGraphicsImageRenderer(size: CGSize(width: 240, height: 180), format: format).image { context in
            UIColor.orange.setFill(); context.fill(CGRect(x: 0, y: 0, width: 240, height: 180))
        }.pngData()!.write(to: small)
        full.localMaskSettings.layers[0].adjustments.exposureEv = 1
        let applied = try model("applied", url: small)
        applied.updatePreview(settings: full)
        wait("the photo renders with as many strokes as allowed") { !applied.previewRendering && applied.previewImage != nil }

        let cancelled = try model("cancelled", url: photo)
        cancelled.detectSubjectOperation = { _, _ in
            ViewingRenderTests.check(false, "a cancelled request does not reach detection")
            throw SubjectMaskFailure.failed
        }
        let request = SubjectMaskRequest()
        request.cancel()
        ViewingRenderTests.check(outcome(cancelled, .default, request).failure is CancellationError, "a cancelled request stops before detection")

        // 模拟器会列出 GPU，但 Vision 在上面无法运行；这时要说不支持，不能让用户一直重试。
        let simulator = outcome(try model("simulator", url: photo), .default, SubjectMaskRequest())
        ViewingRenderTests.check(simulator.failure as? SubjectMaskFailure == .unsupportedDevice,
                                 "the simulator reports that subject selection is not supported: \(simulator)")
        print("PASS: iOS mask area display and subject detection input")
    }

    /// 刚释放的内存过几秒才算回来：这段时间里核心不肯解码，要等，不能报失败。
    static func runShortOfMemory(out: URL, raw: URL) throws {
        let plenty = 4 << 30
        defer { setFreeMemory(0) }
        func model(_ name: String) throws -> RawEditorViewModel {
            let model = RawEditorViewModel(editPersistence: try EditPersistence(directory: out.appendingPathComponent("short-of-memory-\(name)")))
            model.hasImage = true
            model.sourceKind = .raw
            model.sourceFile = .externallyManaged(raw)
            model.detectSubjectOperation = { image, _ in
                LocalMaskRaster(width: 1, height: 1, data: "eA==", source: "test/\(image.width)")!
            }
            return model
        }
        struct Answer { var error: Error?; var seconds: TimeInterval }
        /// 两个工具各用一个模型同时要图；`back` 秒以后内存回来。
        func ask(_ models: [RawEditorViewModel], _ settings: RawSettings, free: Int, back: TimeInterval?,
                 request: SubjectMaskRequest = SubjectMaskRequest()) -> (object: Answer, subject: Answer) {
            setFreeMemory(free)
            let start = Date()
            var object: Answer?, subject: Answer?
            models[0].loadObjectMaskPicture(settings: settings, request: request) { result in
                DispatchQueue.main.async { object = Answer(error: result.failure, seconds: -start.timeIntervalSinceNow) }
            }
            Task { @MainActor in
                var failure: Error?
                do { _ = try await models[1].detectSubject(settings: settings, request: request) } catch { failure = error }
                subject = Answer(error: failure, seconds: -start.timeIntervalSinceNow)
            }
            if let back { DispatchQueue.main.asyncAfter(deadline: .now() + back) { setFreeMemory(plenty) } }
            wait("both tools answer when memory is short") { object != nil && subject != nil }
            return (object!, subject!)
        }

        func opened(_ name: String) throws -> [RawEditorViewModel] {
            let models = [try model("object-\(name)"), try model("subject-\(name)")]
            setFreeMemory(plenty)
            for model in models { model.updatePreview(settings: .default) }
            wait("the RAW photo is developed") { models.allSatisfy { !$0.previewRendering && $0.previewImage != nil } }
            return models
        }
        let shown = try opened("waits")
        let previews = shown.map(\.previewImage)
        // 核心每像素至少要 12 字节才肯换一套设置重新解码，用解码好的 RAW 出图只要 7。
        let picture = previews[0]!.cgImage!
        let tooLittle = picture.width * picture.height * 10

        var other = RawSettings.default
        other.exposureMode = .sensor
        let waited = ask(shown, other, free: tooLittle, back: 1)
        // 紧接着上一张大照片打开时，屏幕上那一次渲染也会被拒绝，不过它自己先等满 15 秒。
        let failed = [try model("object-failed"), try model("subject-failed")]
        setFreeMemory(tooLittle)
        for model in failed { model.updatePreview(settings: .default) }
        wait("the core refuses to develop the photo") { failed.allSatisfy(\.previewFailed) }
        let waitedAgain = ask(failed, .default, free: tooLittle, back: 1)
        for answer in [waited.object, waited.subject, waitedAgain.object, waitedAgain.subject] {
            ViewingRenderTests.check(answer.error == nil && answer.seconds >= 1 && answer.seconds < 5,
                                     "decoding waits for the memory and starts as soon as it is back: \(waited) \(waitedAgain)")
        }
        ViewingRenderTests.check(zip(shown, previews).allSatisfy { $0.previewImage === $1 }, "the photo on screen stays")

        let ready = try opened("developed")
        let developed = ask(ready, .default, free: tooLittle, back: 1)
        ViewingRenderTests.check(developed.subject.error == nil && developed.subject.seconds < 0.9, "a developed RAW photo needs no waiting: \(developed)")
        ViewingRenderTests.check(developed.object.error == nil && developed.object.seconds >= 1, "the object model gets its memory before it starts: \(developed)")
        let released = ask([ready[1], ready[0]], .default, free: tooLittle, back: 1)
        ViewingRenderTests.check(released.subject.error == nil && released.subject.seconds >= 1, "waiting gives the developed RAW back: \(released)")

        let cancelled = SubjectMaskRequest()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) { cancelled.cancel() }
        let stopped = ask(shown, other, free: tooLittle, back: nil, request: cancelled)
        ViewingRenderTests.check(stopped.object.error is CancellationError && stopped.object.seconds < 2
                                 && stopped.subject.error is CancellationError && stopped.subject.seconds < 2, "closing the tool ends the waiting: \(stopped)")

        // 会话里没有想象中的 RAW：核心拒绝以后等满时间，再试最后一次。
        let refused = ask([try model("object-refused"), try model("subject-refused")], .default, free: tooLittle, back: nil)
        ViewingRenderTests.check(refused.object.error as? ObjectMaskFailure == .outOfMemory && refused.subject.error as? SubjectMaskFailure == .outOfMemory,
                                 "the user reads that memory is short, not that it failed: \(refused)")
        let retried = ask([try model("object-retried"), try model("subject-retried")], .default, free: tooLittle, back: 1)
        ViewingRenderTests.check(retried.object.error == nil && retried.subject.error == nil, "a refused picture is made once memory is back: \(retried)")
        print("PASS: Select Object and Select Subject wait for memory instead of failing")
    }

    private static func masked(at position: Double) -> RawSettings {
        var settings = RawSettings.default
        settings.localMaskSettings = .init(layers: [LocalMaskLayer(id: "m", components: [
            .init(id: "c", payload: .linear(.init(start: .init(x: position, y: 0.5), end: .init(x: position + 0.1, y: 0.5)))),
        ])])
        return settings
    }

    private static func wait(_ message: String, _ condition: () -> Bool) {
        let deadline = Date().addingTimeInterval(25)
        while !condition(), Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.02)) }
        ViewingRenderTests.check(condition(), message)
    }

    private static func detect(with model: RawEditorViewModel, settings: RawSettings) throws -> CGImage {
        var seen: CGImage?
        model.detectSubjectOperation = { image, _ in
            ViewingRenderTests.check(!Thread.isMainThread, "detection runs off the main thread")
            seen = image
            return LocalMaskRaster(width: 1, height: 1, data: "eA==", source: "test/1")!
        }
        let result = outcome(model, settings, SubjectMaskRequest())
        ViewingRenderTests.check(result.failure == nil && seen != nil, "detection finishes: \(result)")
        return seen!
    }

    private static func outcome(_ model: RawEditorViewModel, _ settings: RawSettings,
                                _ request: SubjectMaskRequest) -> Result<LocalMaskRaster, Error> {
        var result: Result<LocalMaskRaster, Error>?
        Task { @MainActor in
            do {
                result = .success(try await model.detectSubject(settings: settings, request: request))
            } catch {
                result = .failure(error)
            }
        }
        wait("detection returns") { result != nil }
        return result!
    }

    private static func pixel(_ image: CGImage, x: Double) -> [UInt8] {
        var bytes = [UInt8](repeating: 0, count: 4)
        let context = CGContext(data: &bytes, width: 1, height: 1, bitsPerComponent: 8, bytesPerRow: 4,
                                space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
        context.draw(image, in: CGRect(x: -x * Double(image.width), y: -0.5 * Double(image.height),
                                       width: Double(image.width), height: Double(image.height)))
        return bytes
    }
}

private extension Result {
    var failure: Failure? {
        if case .failure(let error) = self { return error }
        return nil
    }
}
