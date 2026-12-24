import Foundation
import RawLabKit
import RawLabNative
import UIKit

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

    private static func masked(at position: Double) -> RawSettings {
        var settings = RawSettings.default
        settings.localMaskSettings = .init(layers: [LocalMaskLayer(id: "m", components: [
            .init(id: "c", payload: .linear(.init(start: .init(x: position, y: 0.5), end: .init(x: position + 0.1, y: 0.5)))),
        ])])
        return settings
    }

    private static func wait(_ message: String, _ condition: () -> Bool) {
        let deadline = Date().addingTimeInterval(15)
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
