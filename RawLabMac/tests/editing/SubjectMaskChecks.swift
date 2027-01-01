import AppKit
import CoreML
import RawLabKit
import RawLabNative

/// 选择主体的流程检查。识别函数由测试注入，不依赖本机的 Vision 结果。
enum SubjectMaskChecks {
    static func check(_ value: @autoclosure () throws -> Bool, _ label: String) throws {
        guard try value() else { throw NSError(domain: label, code: 1) }
        print("PASS: \(label)")
    }

    static func wait(_ label: String, _ predicate: () -> Bool) throws {
        let deadline = Date().addingTimeInterval(30)
        while !predicate(), Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
        guard predicate() else { throw NSError(domain: "timeout: \(label)", code: 1) }
    }

    static func rendered(_ model: EditorModel) throws {
        try wait("render") { !model.busy && !model.workerActive && model.result != nil }
        guard model.error == nil else { throw NSError(domain: model.error ?? "render", code: 1) }
    }

    static func run(root: URL) throws {
        let directory = root.appendingPathComponent("subject-mask")
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let photo = directory.appendingPathComponent("photo.png"), other = directory.appendingPathComponent("other.png")
        try writePhoto(photo); try writePhoto(other, background: 42)
        func makeModel() -> EditorModel {
            EditorModel(lookDirectory: directory.appendingPathComponent("looks"),
                        editDirectory: directory.appendingPathComponent("Edits"),
                        batchDirectory: directory.appendingPathComponent("batch"))
        }
        let model = makeModel()
        // 畸变校正只对 RAW 起作用。
        let raw = directory.appendingPathComponent("photo.dng")
        try FileManager.default.copyItem(at: URL(fileURLWithPath: #filePath).deletingLastPathComponent()
            .appendingPathComponent("../../../lutools/tests/fixtures/bayer-demosaic.dng").standardizedFileURL, to: raw)
        model.open(photo); try rendered(model)
        model.selectLocalEditMode(.localMasks)
        try maskConversionChecks()
        try geometryChecks(model)
        try undoChecks(model)
        try brushChecks(model)
        try overlaySwitchChecks(model, photo: photo, other: other)
        try staleResultChecks(model, photo: photo, other: other)
        try failureChecks(model)
        try lensChangeChecks(model, raw: raw, other: other)
        try sharedMaskChecks(model, reopened: makeModel(), raw: raw)
        try selectBackgroundAndLayerOpsChecks(model, photo: photo, other: other, raw: raw)
        try objectChecks(makeModel(), photo: photo, other: other, raw: raw)
        let devices = MLComputeDevice.allComputeDevices
        let processors = devices.filter { if case .cpu = $0 { return true } else { return false } }
        try check(!processors.isEmpty && SubjectMaskDetector.hardwareDevice(in: processors) == nil,
                  "subject detection refuses to run on the CPU")
    }

    // MARK: 缩放和编码

    private static func maskConversionChecks() throws {
        let mask = try floatMask(width: 2048, height: 1024) { x, y in x < 1024 && y < 512 ? 1 : 0 }
        let raster = try SubjectMaskDetector.raster(from: mask)
        try check(raster.width == 1536 && raster.height == 768 && raster.source == "apple-vision/subject/1",
                  "a Vision mask is scaled to a long edge of 1536")
        let pixels = try decode(raster)
        try check(pixels[200 * 1536 + 400] == 255 && pixels[200 * 1536 + 1200] == 0
            && pixels[600 * 1536 + 400] == 0 && pixels[600 * 1536 + 1200] == 0, "the scaled mask keeps its orientation")

        let small = try SubjectMaskDetector.raster(from: floatMask(width: 60, height: 100) { _, _ in 0.5 })
        try check(small.width == 60 && small.height == 100 && decode(small).allSatisfy { (127...128).contains($0) },
                  "a small mask is not enlarged and keeps soft edges")

        // Vision 在 1365 像素的边上量到的：从照片边往里第 0…5 个像素剩下多少。
        let left: [Float] = [0.525, 0.782, 0.863, 0.946, 0.986, 0.992]
        let faded = try SubjectMaskDetector.raster(from: floatMask(width: 512, height: 1365) { x, y in
            x < 200 || x > 300 ? 0 : (y > 1359 ? left[1364 - y] : 1) * (x < 250 ? 1 : 0.4)
        })
        let edge = try decode(faded).suffix(512)
        try check(edge[edge.startIndex + 225] >= 254 && (100...104).contains(edge[edge.startIndex + 275]) && edge[edge.startIndex + 100] == 0,
                  "a subject cut off by the edge of the photo stays selected up to the edge, soft parts stay soft")

        var state: UInt64 = 1
        func random() -> Float {
            state = state &* 6_364_136_223_846_793_005 &+ 1_442_695_040_888_963_407
            return Float(state >> 40) / Float(1 << 24)
        }
        let noise = try floatMask(width: 2048, height: 2048) { _, _ in random() }
        // 一条噪点带：1536 时编码超限，缩到 1024 后放得下。
        let busy = try floatMask(width: 2048, height: 2048) { _, y in y < 340 ? random() : 0 }
        let reduced = try SubjectMaskDetector.raster(from: busy)
        try check(reduced.width == 1024 && reduced.height == 1024 && reduced.data.utf8.count <= 262_144,
                  "a mask over the size limit is retried at a smaller size (\(reduced.data.utf8.count) characters)")
        let blank = try floatMask(width: 64, height: 64) { _, _ in 0 }
        for (label, buffer, expected) in [("an empty mask", blank, SubjectMaskFailure.noSubject),
                                          ("a mask over the size limit at every size", noise, .maskTooLarge)] {
            do {
                _ = try SubjectMaskDetector.raster(from: buffer)
                throw NSError(domain: "\(label) was accepted", code: 1)
            } catch let failure as SubjectMaskFailure {
                try check(failure == expected, "\(label) is reported as \(expected)")
            }
        }
    }

    private static func floatMask(width: Int, height: Int, value: (Int, Int) -> Float) throws -> CVPixelBuffer {
        var buffer: CVPixelBuffer?
        // 行尾留填充字节，和 Vision 的输出一样不能假定行是紧密排列的。
        CVPixelBufferCreate(nil, width, height, kCVPixelFormatType_OneComponent32Float,
                            [kCVPixelBufferBytesPerRowAlignmentKey: 1024] as CFDictionary, &buffer)
        guard let buffer else { throw NSError(domain: "pixel buffer", code: 1) }
        CVPixelBufferLockBaseAddress(buffer, [])
        defer { CVPixelBufferUnlockBaseAddress(buffer, []) }
        for y in 0..<height {
            let row = (CVPixelBufferGetBaseAddress(buffer)! + y * CVPixelBufferGetBytesPerRow(buffer)).assumingMemoryBound(to: Float.self)
            for x in 0..<width { row[x] = value(x, y) }
        }
        return buffer
    }

    // MARK: 坐标

    private static let photoSize = (width: 240, height: 160)
    /// 只有这一块是亮的，左右上下都不对称。
    private static let subject = CGRect(x: 30, y: 20, width: 60, height: 40)

    private static func geometryChecks(_ model: EditorModel) throws {
        model.detectSubjectOperation = { image, _ in try threshold(image) }
        let plain = try selectSubject(model)
        try check(plain.width == photoSize.width && plain.height == photoSize.height, "subject mask covers the whole photo")
        let bounds = try brightBounds(plain)
        try check(abs(bounds.minX - subject.minX) <= 1 && abs(bounds.minY - subject.minY) <= 1
            && abs(bounds.maxX - subject.maxX) <= 1 && abs(bounds.maxY - subject.maxY) <= 1,
            "subject mask uses photo coordinates (\(bounds))")

        model.settings.setGeometrySettings(GeometrySettings(
            cropX: 0.05, cropY: 0.1, cropWidth: 0.7, cropHeight: 0.6, quarterTurns: 1, flipHorizontal: true,
            straightenDegrees: 4, perspectiveHorizontal: 0.2))
        try check(!model.settings.geometrySettings.isIdentity && model.saveEdits(), "cropped and rotated fixture saves")
        try rendered(model)
        let transformed = try selectSubject(model)
        try check(transformed == plain, "cropping, rotating, flipping and perspective do not move the subject mask")

        // 只旋转时可以直接算出主体落在成片的哪里，用它核对核心也按同一坐标读取蒙版。
        model.resetAllLocalMasks()
        model.settings.setGeometrySettings(GeometrySettings(quarterTurns: 1))
        try check(model.saveEdits(), "rotated fixture saves"); try rendered(model)
        let before = try grayPixels(model.result!.image)
        _ = try selectSubject(model)
        model.settings.localMaskSettings.layers[0].adjustments.exposureEv = -4
        try check(model.saveEdits(), "masked adjustment saves"); try rendered(model)
        let after = try grayPixels(model.result!.image)
        try check(after.width == photoSize.height && after.height == photoSize.width, "fixture is rotated by a quarter turn")
        var inside = 0, outside = 0
        for y in 0..<after.height {
            for x in 0..<after.width where abs(Int(after.pixels[y * after.width + x]) - Int(before.pixels[y * after.width + x])) > 8 {
                let source = CGPoint(x: Double(y) + 0.5, y: Double(photoSize.height - x) - 0.5)
                if subject.insetBy(dx: -2, dy: -2).contains(source) { inside += 1 } else { outside += 1 }
            }
        }
        try check(Double(inside) > 0.9 * Double(subject.width * subject.height) && outside == 0,
                  "the mask changes the subject and nothing else after rotation (\(inside) inside, \(outside) outside)")

        model.settings.setGeometrySettings(GeometrySettings())
        model.resetAllLocalMasks()
        try check(model.saveEdits(), "geometry fixture resets"); try rendered(model)
    }

    // MARK: 撤销

    private static func undoChecks(_ model: EditorModel) throws {
        let before = model.settings, count = model.adjustmentSession!.transactions.count
        let raster = try selectSubject(model)
        try wait("subject mask save") { !model.dirty }
        let layers = model.settings.localMaskSettings.layers
        try check(layers.count == 1 && layers[0].components.map(\.payload) == [.raster(raster)] && layers[0].name == L10n.text("主体"),
                  "one new layer holds one image mask")
        try check(model.selectedMaskLayerID == layers[0].id && model.selectedMaskComponentID == layers[0].components[0].id,
                  "the new subject mask is selected")
        try check(model.adjustmentSession!.transactions.count == count + 1, "subject mask records one undo step")
        try rendered(model)
        model.undoAdjustment(); try rendered(model)
        try check(model.settings == before, "one undo removes the subject mask and nothing else")
        model.redoAdjustment(); try rendered(model)
        try check(model.settings.localMaskSettings.layers == layers, "redo restores the subject mask")

        // 识别期间拖动滑块：两件事各占一步撤销。
        let gate = DispatchSemaphore(value: 0)
        model.detectSubjectOperation = { image, _ in gate.wait(); return try threshold(image) }
        model.selectSubject()
        model.setInteracting(true)
        model.settings.contrast = 1.1
        gate.signal()
        RunLoop.main.run(until: Date().addingTimeInterval(0.4))
        try check(model.isSelectingSubject && model.settings.localMaskSettings.layers.count == 1,
                  "a finished subject mask waits for the slider gesture")
        model.setInteracting(false)
        try wait("deferred subject mask") { !model.isSelectingSubject && !model.dirty }
        try check(model.settings.localMaskSettings.layers.count == 2
            && model.adjustmentSession!.transactions.count == count + 3, "slider and subject mask are separate undo steps")
        try rendered(model)
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.localMaskSettings.layers.count == 1 && model.settings.contrast == 1.1,
                  "undoing the subject mask keeps the slider change")
        model.resetAllLocalMasks(); try check(model.saveEdits(), "undo fixture resets"); try rendered(model)
    }

    // MARK: 过期结果

    private static func staleResultChecks(_ model: EditorModel, photo: URL, other: URL) throws {
        let gate = DispatchSemaphore(value: 0), finished = DispatchSemaphore(value: 0)
        var cancelled = false
        model.detectSubjectOperation = { image, request in
            gate.wait()
            defer { finished.signal() }
            cancelled = request.isCancelled
            return try threshold(image)
        }
        func release() {
            gate.signal(); finished.wait()
            RunLoop.main.run(until: Date().addingTimeInterval(0.3))
        }

        model.selectSubject()
        try wait("detection start") { model.isSelectingSubject && !model.busy }
        // 等渲染结束、识别开始后再切换照片。
        RunLoop.main.run(until: Date().addingTimeInterval(0.3))
        model.open(other)
        try check(!model.isSelectingSubject, "switching photos stops subject selection")
        release(); try rendered(model)
        try check(cancelled && model.settings.localMaskSettings.isEmpty && model.subjectMaskFailure == nil,
                  "a late result is not added to the next photo")
        model.open(photo); try rendered(model)
        try check(model.settings.localMaskSettings.isEmpty, "a late result is not added to the original photo")

        model.selectLocalEditMode(.localMasks)
        model.selectSubject()
        RunLoop.main.run(until: Date().addingTimeInterval(0.3))
        model.cancelSubjectMask()
        try check(!model.isSelectingSubject && model.canSelectSubject, "cancelling frees the button at once")
        release()
        try check(cancelled && model.settings.localMaskSettings.isEmpty && !model.dirty, "a cancelled result is discarded")
    }

    // MARK: 镜头校正

    private static func lensChangeChecks(_ model: EditorModel, raw: URL, other: URL) throws {
        func applyLens(_ change: (inout LensCorrectionSettings) -> Void) throws {
            model.beginGeometryDraft()
            model.updateLensDraft(change)
            try wait("lens draft preview") { model.geometryDraftCanApply }
            try check(model.applyGeometryDraft(), "a lens correction change is applied")
            try rendered(model)
        }
        func undo() throws { model.undoAdjustment(); try rendered(model) }
        func redo() throws { model.redoAdjustment(); try rendered(model) }
        model.open(raw); try rendered(model)
        try applyLens { $0.distortion = true }
        try check(model.subjectMaskFailure == nil, "a distortion change without an image mask shows no notice")

        model.detectSubjectOperation = { image, _ in try threshold(image) }
        model.selectLocalEditMode(.localMasks)
        _ = try selectSubject(model); try rendered(model)
        let masks = model.settings.localMaskSettings
        try check(model.subjectMaskFailure == nil, "a mask selected with the current lens settings shows no notice")
        guard let snapshot = model.createEditSnapshot(name: "distortion on") else { throw NSError(domain: "snapshot: \(model.snapshotActionError ?? model.saveError ?? "blocked")", code: 1) }
        try applyLens { $0.vignetting = true; $0.defringePurpleAmount = 5 }
        try check(model.subjectMaskFailure == nil, "lens changes that do not move the picture show no notice")
        try applyLens { $0.distortion = false }
        try check(model.subjectMaskFailure == .outdated && model.settings.localMaskSettings == masks,
                  "a distortion change after selecting the subject asks to select again and keeps the mask")

        model.settings.contrast = 1.2
        try check(model.saveEdits(), "contrast saves"); try rendered(model)
        try undo()
        try check(model.settings.contrast != 1.2 && model.subjectMaskFailure == .outdated, "undoing another change keeps the notice")
        try undo()
        try check(model.subjectMaskFailure == nil && model.settings.localMaskSettings == masks, "undoing the distortion change clears the notice")
        try redo()
        try check(model.subjectMaskFailure == .outdated, "redoing the distortion change shows the notice again")
        try check(model.applyEditSnapshot(snapshot), "a snapshot is restored"); try rendered(model)
        try check(model.subjectMaskFailure == nil && model.settings.localMaskSettings == masks,
                  "restoring a snapshot with matching lens settings clears the notice")

        try undo()
        try check(model.subjectMaskFailure == .outdated, "undoing the restore shows the notice again")
        let again = try selectSubject(model); try rendered(model)
        guard case .raster(let first) = masks.layers[0].components[0].payload else { throw NSError(domain: "first mask", code: 1) }
        try check(first.data == again.data && model.subjectMaskFailure == nil,
                  "selecting the subject again clears the notice, even when the mask data is the same")
        var lens = model.settings.lensSettings
        lens.distortion = true; lens.autoCrop.toggle()
        model.settings.lensCorrection = lens
        try check(model.saveEdits(), "direct lens change saves"); try rendered(model)
        try check(model.subjectMaskFailure == .outdated, "a distortion change made outside the lens panel shows the notice")
        model.open(other); try rendered(model)
        try check(model.subjectMaskFailure == nil, "a photo without an image mask shows no notice")
        model.open(raw); try rendered(model)
        try check(model.subjectMaskFailure == .outdated, "coming back to the photo shows the notice again")
        model.selectLocalEditMode(.localMasks)
        model.detectSubjectOperation = { _, _ in throw SubjectMaskFailure.noSubject }
        model.selectSubject(); try wait("failure") { !model.isSelectingSubject }
        try check(model.subjectMaskFailure == .noSubject, "a failed selection says why")
        var otherLens = lens
        otherLens.focalLength = 35
        model.settings.lensCorrection = otherLens
        try check(model.saveEdits(), "next lens change saves"); try rendered(model)
        try check(model.subjectMaskFailure == .outdated, "a distortion change replaces an old failure with the notice")
        try undo()
        model.resetAllLocalMasks(); try rendered(model)
        try check(model.settings.localMaskSettings.isEmpty && model.subjectMaskFailure == nil, "deleting the masks clears the notice")
        try undo()
        try check(model.subjectMaskFailure == .outdated, "undoing the deletion shows the notice again")
        guard case .prepared(let reset) = model.prepareReset(scope: .all), model.commitReset(reset) else { throw NSError(domain: "reset", code: 1) }
        try check(model.saveEdits(), "reset saves"); try rendered(model)
        try check(model.settings.localMaskSettings.isEmpty && model.subjectMaskFailure == nil, "resetting everything clears the notice")

        let gate = DispatchSemaphore(value: 0)
        model.detectSubjectOperation = { image, _ in gate.wait(); return try threshold(image) }
        model.selectLocalEditMode(.localMasks)
        model.selectSubject()
        RunLoop.main.run(until: Date().addingTimeInterval(0.3))
        model.settings.lensCorrection = lens
        gate.signal()
        try wait("late result") { !model.isSelectingSubject }
        try check(model.subjectMaskFailure == .outdated && model.settings.localMaskSettings.isEmpty,
                  "a mask found before a distortion change is not used")
        try check(model.saveEdits(), "late result fixture saves"); try rendered(model)
        try undo()
        try check(model.subjectMaskFailure == nil, "undoing that distortion change clears the message")
    }

    private static func sharedMaskChecks(_ model: EditorModel, reopened: EditorModel, raw: URL) throws {
        let copy = raw.deletingLastPathComponent().appendingPathComponent("copy.dng")
        try FileManager.default.copyItem(at: raw, to: copy)
        model.detectSubjectOperation = { image, _ in try threshold(image) }
        model.open(raw); try rendered(model)
        model.settings.lensCorrection = nil
        model.selectLocalEditMode(.localMasks)
        _ = try selectSubject(model)
        try check(model.saveEdits(), "the first photo saves its mask"); try rendered(model)
        var pasted = model.settings
        pasted.lensCorrection = LensCorrectionSettings(distortion: true)
        model.open(copy); try rendered(model)
        model.settings = pasted
        try check(model.saveEdits(), "the second photo saves the same mask"); try rendered(model)

        try check(model.subjectMaskFailure == .outdated, "a mask copied to a photo with other lens settings shows the notice")

        reopened.open(copy); try rendered(reopened)
        try check(reopened.subjectMaskFailure == .outdated, "the notice survives a restart")
        reopened.settings.lensCorrection = nil
        try check(reopened.saveEdits() && reopened.subjectMaskFailure == nil,
                  "the lens settings the mask was made with clear the notice after a restart"); try rendered(reopened)
        reopened.open(raw); try rendered(reopened)
        try check(reopened.settings.localMaskSettings.containsRaster && reopened.subjectMaskFailure == nil,
                  "another photo with the same mask and other lens settings causes no notice")

        reopened.settings.localMaskSettings.layers[0].components[0].payload = .raster(LocalMaskRaster(width: 2, height: 2, data: "eNpj+N/gAAAEQQHA")!)
        reopened.settings.lensCorrection = pasted.lensCorrection
        try check(reopened.subjectMaskFailure == nil, "a mask without a record of its lens settings shows no notice")
        for (source, shown) in [("tool/2;lens=85mm", false), ("tool;lens=", false), ("tool;lens=off;v=2", false), ("tool;lens=off ", false),
                                ("tool;lens=DEADBEEF", false), ("a;lens=off", true), ("a;lens=deadbeef", true)] {
            reopened.settings.localMaskSettings.layers[0].components[0].payload = .raster(
                LocalMaskRaster(width: 2, height: 2, data: "eNpj+N/gAAAEQQHA", source: source)!)
            try check((reopened.subjectMaskFailure == .outdated) == shown, "source \"\(source)\" \(shown ? "is" : "is not") a lens record")
        }

        reopened.selectLocalEditMode(.localMasks)
        reopened.resetAllLocalMasks()
        reopened.detectSubjectOperation = { image, _ in try threshold(image) }
        try check(reopened.saveEdits(), "automatic lens fixture saves"); try rendered(reopened)
        _ = try selectSubject(reopened)
        reopened.settings.lensCorrection?.mode = .manual
        reopened.settings.lensCorrection?.profileID = "manual-profile"
        try check(reopened.subjectMaskFailure == .outdated, "choosing a lens profile by hand shows the notice")
        reopened.settings.lensCorrection?.mode = .automatic
        try check(reopened.subjectMaskFailure == nil, "going back to automatic matching clears the notice")
    }

    // MARK: 失败提示

    private static func failureChecks(_ model: EditorModel) throws {
        for failure in [SubjectMaskFailure.noSubject, .unsupportedDevice, .maskTooLarge] {
            model.detectSubjectOperation = { _, _ in throw failure }
            model.selectSubject()
            try wait("failure") { !model.isSelectingSubject }
            try check(model.subjectMaskFailure == failure && model.settings.localMaskSettings.isEmpty && !model.dirty,
                      "\(failure) is reported without changing the photo")
        }
        model.detectSubjectOperation = { _, _ in throw CocoaError(.fileReadUnknown) }
        model.selectSubject(); try wait("failure") { !model.isSelectingSubject }
        try check(model.subjectMaskFailure == .failed, "an unexpected error is reported as a failure")

        let empty = try SubjectMaskDetector.encode([UInt8](repeating: 0, count: 2048 * 2048), width: 2048, height: 2048)!
        let full = LocalMaskRaster(width: 2048, height: 2048, data: empty)!
        model.detectSubjectOperation = { _, _ in full }
        for _ in 0..<2 { model.selectSubject(); try wait("full mask") { !model.isSelectingSubject } }
        try check(model.subjectMaskFailure == nil && model.settings.localMaskSettings.layers.count == 2, "masks fit up to the total limit")
        model.selectSubject(); try wait("full stack") { !model.isSelectingSubject }
        try check(model.subjectMaskFailure == .stackFull && model.settings.localMaskSettings.layers.count == 2,
                  "a mask over the total limit is not added")
        model.resetAllLocalMasks()
    }

    // MARK: 工具

    static func selectSubject(_ model: EditorModel) throws -> LocalMaskRaster {
        let count = model.settings.localMaskSettings.layers.count
        model.selectSubject()
        guard model.isSelectingSubject else { throw NSError(domain: "subject selection did not start", code: 1) }
        try wait("subject selection") { !model.isSelectingSubject }
        guard model.settings.localMaskSettings.layers.count == count + 1,
              case .raster(let raster)? = model.settings.localMaskSettings.layers.last?.components.first?.payload else {
            throw NSError(domain: "subject mask missing: \(String(describing: model.subjectMaskFailure))", code: 1)
        }
        return raster
    }

    static func grayPixels(_ image: CGImage) throws -> (width: Int, height: Int, pixels: [UInt8]) {
        var pixels = [UInt8](repeating: 0, count: image.width * image.height)
        try pixels.withUnsafeMutableBytes { buffer in
            guard let context = CGContext(data: buffer.baseAddress, width: image.width, height: image.height, bitsPerComponent: 8,
                                          bytesPerRow: image.width, space: CGColorSpaceCreateDeviceGray(),
                                          bitmapInfo: CGImageAlphaInfo.none.rawValue) else { throw NSError(domain: "gray", code: 1) }
            context.draw(image, in: CGRect(x: 0, y: 0, width: image.width, height: image.height))
        }
        return (image.width, image.height, pixels)
    }

    static func threshold(_ image: CGImage) throws -> LocalMaskRaster {
        let gray = try grayPixels(image)
        let data = try SubjectMaskDetector.encode(gray.pixels.map { $0 > 110 ? 255 : 0 }, width: gray.width, height: gray.height)!
        return LocalMaskRaster(width: gray.width, height: gray.height, data: data, source: "test")!
    }

    private static func decode(_ raster: LocalMaskRaster) throws -> [UInt8] {
        var pixels = [UInt8](repeating: 0, count: raster.pixelCount)
        guard sony2fuji_raster_mask_decode(raster.data, UInt32(raster.width), UInt32(raster.height), &pixels, pixels.count) == 0 else {
            throw NSError(domain: "mask does not decode", code: 1)
        }
        return pixels
    }

    private static func brightBounds(_ raster: LocalMaskRaster) throws -> CGRect {
        let pixels = try decode(raster)
        let bright = pixels.indices.filter { pixels[$0] != 0 }
        let columns = bright.map { $0 % raster.width }, rows = bright.map { $0 / raster.width }
        guard let left = columns.min(), let right = columns.max(), let top = rows.min(), let bottom = rows.max() else {
            throw NSError(domain: "mask is empty", code: 1)
        }
        return CGRect(x: left, y: top, width: right - left + 1, height: bottom - top + 1)
    }

    private static func writePhoto(_ url: URL, background: UInt8 = 40) throws {
        var pixels = [UInt8](repeating: background, count: photoSize.width * photoSize.height * 3)
        for y in Int(subject.minY)..<Int(subject.maxY) {
            for x in Int(subject.minX)..<Int(subject.maxX) {
                for channel in 0..<3 { pixels[(y * photoSize.width + x) * 3 + channel] = 200 }
            }
        }
        let image = CGImage(width: photoSize.width, height: photoSize.height, bitsPerComponent: 8, bitsPerPixel: 24,
                            bytesPerRow: photoSize.width * 3, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
                            provider: CGDataProvider(data: Data(pixels) as CFData)!, decode: nil,
                            shouldInterpolate: false, intent: .defaultIntent)!
        let destination = CGImageDestinationCreateWithURL(url as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(destination, image, nil)
        guard CGImageDestinationFinalize(destination) else { throw NSError(domain: "fixture", code: 1) }
    }

    // MARK: 选择背景、复制图层、只看这一层

    private static func selectBackgroundAndLayerOpsChecks(_ model: EditorModel, photo: URL, other: URL, raw: URL) throws {
        model.open(photo); try rendered(model)
        model.resetAllLocalMasks(); model.settings.contrast = 1.0; model.settings.exposure = 0
        try check(model.saveEdits(), "layer-ops fixture resets"); try rendered(model)
        model.selectLocalEditMode(.localMasks)
        model.detectSubjectOperation = { image, _ in try threshold(image) }

        try selectBackgroundChecks(model, raw: raw)
        try duplicateLayerChecks(model, photo: photo)
        try isolateLayerChecks(model, photo: photo, other: other)
    }

    private static func selectBackgroundChecks(_ model: EditorModel, raw: URL) throws {
        let base = try grayPixels(model.result!.image)
        let subjectRaster = try selectSubject(model)
        let countBefore = model.adjustmentSession!.transactions.count
        model.selectBackground()
        try check(model.isSelectingSubject, "selectBackground shares subject detection state")
        try wait("background selection") { !model.isSelectingSubject && !model.dirty }
        try check(model.settings.localMaskSettings.layers.count == 2, "selectBackground adds one layer")
        let bgLayer = model.settings.localMaskSettings.layers[1]
        guard case .raster(let bgRaster)? = bgLayer.components.first?.payload else {
            throw NSError(domain: "background raster missing", code: 1)
        }
        try check(bgLayer.name == L10n.text("背景") && bgLayer.inverted && bgRaster == subjectRaster,
                  "selectBackground creates inverted layer named Background with identical raster data")
        try check(model.adjustmentSession!.transactions.count == countBefore + 1, "selectBackground is one undo step")

        // 核对主体层与背景层权重互补：只开主体层只改主体；只开背景层只改背景。
        model.settings.localMaskSettings.layers[0].adjustments.exposureEv = -4
        model.settings.localMaskSettings.layers[1].adjustments.exposureEv = -4
        model.settings.localMaskSettings.layers[1].enabled = false
        try check(model.saveEdits(), "subject-only saves"); try rendered(model)
        let subjOnly = try grayPixels(model.result!.image)

        model.settings.localMaskSettings.layers[0].enabled = false
        model.settings.localMaskSettings.layers[1].enabled = true
        try check(model.saveEdits(), "background-only saves"); try rendered(model)
        let bgOnly = try grayPixels(model.result!.image)

        var subjChangedInSubj = 0, bgChangedInSubj = 0, subjChangedInBg = 0, bgChangedInBg = 0
        for y in 0..<photoSize.height {
            for x in 0..<photoSize.width {
                let idx = y * photoSize.width + x
                let pt = CGPoint(x: Double(x) + 0.5, y: Double(y) + 0.5)
                let inSubj = subject.contains(pt), farFromEdge = !subject.insetBy(dx: -2, dy: -2).contains(pt)
                let ds = abs(Int(subjOnly.pixels[idx]) - Int(base.pixels[idx])) > 8
                let db = abs(Int(bgOnly.pixels[idx]) - Int(base.pixels[idx])) > 8
                if inSubj { if ds { subjChangedInSubj += 1 }; if db { subjChangedInBg += 1 } }
                if farFromEdge { if ds { bgChangedInSubj += 1 }; if db { bgChangedInBg += 1 } }
            }
        }
        try check(subjChangedInSubj > 2000 && bgChangedInSubj == 0 && subjChangedInBg == 0 && bgChangedInBg > 20000,
                  "subject and background layers cover complementary regions")

        // 反转图层的洋红叠加与羽化也应正常。
        model.selectMaskLayer(id: bgLayer.id)
        model.maskOverlayEnabled = true
        try wait("inverted background overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.maskOverlayImage != nil, "magenta overlay renders for inverted background layer")
        model.setImageMaskFeather(layerID: bgLayer.id, componentID: bgLayer.components[0].id, feather: 60)
        try rendered(model)
        let featheredInsideEdge = (x: 31, y: 40)
        let bgFeathered = try grayPixels(model.result!.image)
        try check(abs(Int(bgFeathered.pixels[featheredInsideEdge.y * photoSize.width + featheredInsideEdge.x])
            - Int(base.pixels[featheredInsideEdge.y * photoSize.width + featheredInsideEdge.x])) > 3,
            "feather softens inverted background boundary")

        // 一步撤销去掉背景层，并核对镜头畸变变化后同样提示“已过时”。
        model.open(raw); try rendered(model)
        model.resetAllLocalMasks(); model.settings.lensCorrection = nil
        try check(model.saveEdits(), "raw background fixture resets"); try rendered(model)
        model.selectLocalEditMode(.localMasks)
        model.detectSubjectOperation = { image, _ in try threshold(image) }
        model.selectBackground()
        try wait("raw background selection") { !model.isSelectingSubject && !model.dirty }
        try check(model.subjectMaskFailure == nil, "fresh background mask has no lens notice")
        model.settings.lensCorrection = LensCorrectionSettings(distortion: true)
        try check(model.saveEdits() && model.subjectMaskFailure == .outdated,
                  "lens distortion change triggers outdated notice for inverted background mask")
        model.undoAdjustment(); try rendered(model)
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.localMaskSettings.isEmpty, "one undo removes selectBackground layer")
    }

    private static func duplicateLayerChecks(_ model: EditorModel, photo: URL) throws {
        model.open(photo); try rendered(model)
        model.resetAllLocalMasks(); model.settings.contrast = 1.0
        try check(model.saveEdits(), "duplicate fixture resets"); try rendered(model)
        model.selectLocalEditMode(.localMasks)
        model.detectSubjectOperation = { image, _ in try threshold(image) }

        _ = try selectSubject(model)
        _ = model.createMaskLayer(kind: .radialGradient)
        try wait("seed layers save") { !model.dirty }
        let firstID = model.settings.localMaskSettings.layers[0].id
        let secondID = model.settings.localMaskSettings.layers[1].id
        model.setMaskLayerAmount(id: firstID, amount: 70)
        model.updateMaskLayerAdjustments(layerID: firstID) { $0.exposureEv = -2.5; $0.saturation = 0.3 }
        try check(model.saveEdits(), "first layer edits save"); try rendered(model)

        // 普通复制：紧跟原图层后、选中新图层、新编号、保留调整/数量/反转、一步撤销。
        let txBefore = model.adjustmentSession!.transactions.count
        let firstBefore = model.settings.localMaskSettings.layers[0]
        guard let copy = model.duplicateMaskLayer(id: firstID, invert: false) else {
            throw NSError(domain: "duplicateLayer failed", code: 1)
        }
        try wait("duplicate save") { !model.dirty }
        try check(model.settings.localMaskSettings.layers.map(\.id) == [firstID, copy.id, secondID],
                  "duplicated layer is inserted right after original")
        try check(model.selectedMaskLayerID == copy.id && model.selectedMaskComponentID == copy.components.first?.id,
                  "duplicated layer becomes selected")
        try check(copy.name == "\(firstBefore.name) \(L10n.text("副本"))"
            && copy.id != firstBefore.id
            && copy.components[0].id != firstBefore.components[0].id
            && copy.amount == 70 && copy.inverted == firstBefore.inverted && copy.adjustments == firstBefore.adjustments,
            "duplicate preserves adjustments, amount, invert and assigns new IDs")
        try check(model.adjustmentSession!.transactions.count == txBefore + 1, "duplicate is one undo step")
        try rendered(model)
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.localMaskSettings.layers.map(\.id) == [firstID, secondID], "undo removes duplicated layer")
        model.redoAdjustment(); try rendered(model)
        try check(model.settings.localMaskSettings.layers.count == 3, "redo restores duplicated layer")
        model.undoAdjustment(); try rendered(model)

        // 复制并反转：反转取反、调整清零、数量 100%，画面逐像素不变。
        let beforeDupInv = try grayPixels(model.result!.image).pixels
        guard let invCopy = model.duplicateMaskLayer(id: firstID, invert: true) else {
            throw NSError(domain: "duplicateAndInvert failed", code: 1)
        }
        try wait("duplicate-invert save") { !model.dirty }; try rendered(model)
        let afterDupInv = try grayPixels(model.result!.image).pixels
        try check(invCopy.inverted == !firstBefore.inverted && invCopy.adjustments == LocalMaskAdjustments()
            && invCopy.amount == 100.0 && model.settings.localMaskSettings.layers[1].id == invCopy.id,
            "duplicate and invert flips invert, clears adjustments and resets amount to 100%")
        try check(afterDupInv == beforeDupInv, "duplicate and invert leaves rendered photo pixel-for-pixel identical")

        // 图层数上限 16 时变灰且不写入；栅格或画笔超额时不写入且走 stackFull 说明。
        model.resetAllLocalMasks(); try rendered(model)
        for _ in 0..<LocalMaskLimits.maxLayers { _ = model.createMaskLayer(kind: .linearGradient) }
        try check(!model.canDuplicateMaskLayer && model.duplicateMaskLayer(id: model.settings.localMaskSettings.layers[0].id, invert: false) == nil,
                  "duplicate is disabled at 16-layer limit")

        model.resetAllLocalMasks(); try rendered(model)
        let empty = try SubjectMaskDetector.encode([UInt8](repeating: 0, count: 2048 * 2048), width: 2048, height: 2048)!
        let bigRaster = LocalMaskRaster(width: 2048, height: 2048, data: empty)!
        model.detectSubjectOperation = { _, _ in bigRaster }
        for _ in 0..<2 { _ = try selectSubject(model) }
        let beforeBudget = model.settings.localMaskSettings
        try check(model.duplicateMaskLayer(id: beforeBudget.layers[0].id, invert: false) == nil
            && model.subjectMaskFailure == .stackFull && model.settings.localMaskSettings == beforeBudget,
            "raster budget overflow refuses duplicate and reports stackFull")
        try rendered(model)

        // 画笔点数超额同理。
        model.resetAllLocalMasks(); try rendered(model)
        let stroke = LocalMaskBrushStroke(points: Array(repeating: LocalMaskPoint(x: 0.5, y: 0.5), count: 512))
        let heavyBrush = LocalMaskComponent(id: EditorModel.makeLocalID(), payload: .brush(LocalMaskBrush(strokes: Array(repeating: stroke, count: 33))))
        let heavyLayer = LocalMaskLayer(id: EditorModel.makeLocalID(), name: "重画笔", components: [heavyBrush])
        model.settings.localMaskSettings = LocalMaskStackSettings(layers: [heavyLayer])
        try check(model.duplicateMaskLayer(id: heavyLayer.id, invert: true) == nil
            && model.subjectMaskFailure == .stackFull && model.settings.localMaskSettings.layers.count == 1,
            "brush point budget overflow refuses duplicate and reports stackFull")
    }

    private static func isolateLayerChecks(_ model: EditorModel, photo: URL, other: URL) throws {
        model.open(photo); try rendered(model)
        model.resetAllLocalMasks(); model.settings.contrast = 1.15
        model.selectLocalEditMode(.localMasks)
        model.detectSubjectOperation = { image, _ in try threshold(image) }
        _ = try selectSubject(model)
        model.selectBackground()
        try wait("bg for isolate") { !model.isSelectingSubject && !model.dirty }
        let subjID = model.settings.localMaskSettings.layers[0].id
        let bgID = model.settings.localMaskSettings.layers[1].id
        model.updateMaskLayerAdjustments(layerID: subjID) { $0.exposureEv = -3.0 }
        model.updateMaskLayerAdjustments(layerID: bgID) { $0.exposureEv = 2.0 }
        try check(model.saveEdits(), "isolate two-layer setup saves"); try rendered(model)

        // 预先算出“仅主体层”、“仅背景层”和“完整两层”的基准画面。
        let fullPixels = try grayPixels(model.result!.image).pixels
        let fullSettings = model.settings
        let engine = try RenderEngine(gpuMode: model.desiredEngineGPUMode)
        let refSubj = try engine.render(photo, settings: fullSettings.isolatingMaskLayer(id: subjID), lut: nil,
                                        edge: model.renderPreviewLongEdge, viewportPreview: true, includeClipping: false)!
        let refBg = try engine.render(photo, settings: fullSettings.isolatingMaskLayer(id: bgID), lut: nil,
                                      edge: model.renderPreviewLongEdge, viewportPreview: true, includeClipping: false)!
        let refSubjPixels = try grayPixels(refSubj.image).pixels
        let refBgPixels = try grayPixels(refBg.image).pixels
        try check(refSubjPixels != fullPixels && refBgPixels != fullPixels && refSubjPixels != refBgPixels,
                  "two layers produce distinct images from single-layer previews")

        // 先在正常状态下导出与取助手统计作为对照。
        let dir = photo.deletingLastPathComponent()
        let normalExport = dir.appendingPathComponent("normal-export.png")
        let isolatedExport = dir.appendingPathComponent("isolated-export.png")
        model.export(to: normalExport, format: .png)
        try wait("normal export") { !model.exporting }
        let normalExportBytes = try Data(contentsOf: normalExport)
        let normalScopes = try syncAwait { try await model.computeCurrentAgentScopes() }

        // 打开“只看这一层”（主体层）：不改编辑、不进撤销、画布等于仅主体层、不影响外观小图/导出/助手/缩略图。
        let txBefore = model.adjustmentSession!.transactions.count
        let tileIDBefore = model.detailTileRenderID
        model.toggleIsolateMaskLayer(id: subjID)
        try rendered(model)
        try check(model.activeIsolatedMaskLayerID == subjID && model.settings == fullSettings
            && !model.dirty && model.adjustmentSession!.transactions.count == txBefore,
            "isolating a layer does not mutate settings, dirty state, or undo history")
        try check(model.detailTileRenderID != tileIDBefore, "isolating a layer invalidates detail tile render ID")
        let isoSubjPixels = try grayPixels(model.result!.image).pixels
        try check(isoSubjPixels == refSubjPixels,
                  "isolated canvas matches rendering only that layer with global adjustments")
        try check(model.completedEditPreview?.image !== model.result!.image,
                  "isolated preview never leaks into thumbnail handoff")
        try check(model.geometryPreviewSettings == fullSettings,
                  "look previews and geometryPreviewSettings still see all layers")

        // 只看一层期间导出：逐字节与平时相同。
        model.export(to: isolatedExport, format: .png)
        try wait("isolated export") { !model.exporting }
        try check(try Data(contentsOf: isolatedExport) == normalExportBytes,
                  "export while isolating a layer is byte-for-byte identical to normal export")

        // 只看一层期间助手统计：仍按全部图层计算。
        let isolatedScopes = try syncAwait { try await model.computeCurrentAgentScopes() }
        try check(abs(isolatedScopes.lumaMean - normalScopes.lumaMean) < 0.01
            && isolatedScopes.histogramBins == normalScopes.histogramBins,
            "agent scopes during isolation still reflect all layers")

        // 停用背景层再直接切到“只看背景层”：停用层在只看模式里当作启用，且修改它时画面及时更新。
        model.toggleMaskLayerEnabled(id: bgID)
        try check(model.saveEdits(), "disabled bg saves"); try rendered(model)
        model.toggleIsolateMaskLayer(id: bgID)
        try rendered(model)
        let isolatedBgPixels = try grayPixels(model.result!.image).pixels
        try check(model.activeIsolatedMaskLayerID == bgID && isolatedBgPixels == refBgPixels,
                  "switching isolation to a disabled layer treats it as enabled")
        model.updateMaskLayerAdjustments(layerID: bgID) { $0.exposureEv = 3.0 }
        try wait("disabled isolated edit saves") { !model.dirty }; try rendered(model)
        try check(try grayPixels(model.result!.image).pixels != refBgPixels,
                  "editing a disabled layer while isolated updates preview instead of keeping old frame")
        model.undoAdjustment(); try rendered(model)

        // 再点一次退出只看：画面回到原完整状态（带回启用背景层后再测完整退出）。
        model.toggleMaskLayerEnabled(id: bgID)
        try check(model.saveEdits(), "re-enable bg saves"); try rendered(model)
        model.toggleIsolateMaskLayer(id: bgID)
        try rendered(model)
        let restoredFullPixels = try grayPixels(model.result!.image).pixels
        try check(model.activeIsolatedMaskLayerID == nil && restoredFullPixels == fullPixels,
                  "exiting isolation restores original all-layer preview without stale cache")

        // 逐一检查每一种自动退出条件。
        // 1. 删掉这一层
        model.toggleIsolateMaskLayer(id: bgID); try rendered(model)
        model.deleteMaskLayer(id: bgID); try rendered(model)
        let afterDeletePixels = try grayPixels(model.result!.image).pixels
        try check(model.activeIsolatedMaskLayerID == nil && afterDeletePixels == refSubjPixels,
                  "deleting the isolated layer exits isolation")
        model.undoAdjustment(); try rendered(model)

        // 2. 撤销使这一层消失
        let temp = model.createMaskLayer(kind: .linearGradient)!
        try wait("temp layer saves") { !model.dirty }
        model.toggleIsolateMaskLayer(id: temp.id); try rendered(model)
        model.undoAdjustment(); try rendered(model)
        try check(model.activeIsolatedMaskLayerID == nil, "undo removing isolated layer exits isolation")

        // 3. 清空全部蒙版
        model.toggleIsolateMaskLayer(id: subjID); try rendered(model)
        model.resetAllLocalMasks(); try rendered(model)
        try check(model.activeIsolatedMaskLayerID == nil, "resetting all masks exits isolation")
        model.undoAdjustment(); try rendered(model)

        // 4. 离开局部蒙版面板
        model.toggleIsolateMaskLayer(id: subjID); try rendered(model)
        model.selectLocalEditMode(.spotHeal); try rendered(model)
        try check(model.activeIsolatedMaskLayerID == nil, "leaving local masks panel exits isolation")
        model.selectLocalEditMode(.localMasks)

        // 5. 助手接管
        model.toggleIsolateMaskLayer(id: subjID); try rendered(model)
        model.agentController.beginOrContinueTakeover(sessionID: "iso-test", sourceKind: .agentAssistant, label: "test")
        try rendered(model)
        try check(model.activeIsolatedMaskLayerID == nil, "agent takeover exits isolation")
        model.agentController.releaseTakeover(sessionID: "iso-test")

        // 6. 切到 HDR
        model.toggleIsolateMaskLayer(id: subjID); try rendered(model)
        var hdr = HDRSettings(); hdr.mode = .hdr
        model.settings.hdr = hdr
        try check(model.activeIsolatedMaskLayerID == nil, "switching to HDR exits isolation")
        model.settings.hdr = nil
        try check(model.saveEdits(), "restore SDR saves"); try rendered(model)
        model.selectLocalEditMode(.localMasks)

        // 7. 退出编辑（窗口关闭 / 隐藏面板）
        model.toggleIsolateMaskLayer(id: subjID); try rendered(model)
        model.handleMainWindowDisappear()
        try check(model.activeIsolatedMaskLayerID == nil, "exiting editor exits isolation")

        // 8. 换照片
        model.toggleIsolateMaskLayer(id: subjID); try rendered(model)
        model.open(other); try rendered(model)
        try check(model.activeIsolatedMaskLayerID == nil, "switching photos exits isolation")

        // 清理 photo 上的测试蒙版，不影响后续 objectChecks。
        model.open(photo); try rendered(model)
        model.resetAllLocalMasks(); model.settings.contrast = 1.0; model.settings.exposure = 0
        try check(model.saveEdits(), "isolate fixture resets"); try rendered(model)
    }

    private static func syncAwait<T>(_ body: @escaping () async throws -> T) throws -> T {
        let box = ResultBox<T>()
        let sem = DispatchSemaphore(value: 0)
        Task { @MainActor in
            do { box.result = .success(try await body()) }
            catch { box.result = .failure(error) }
            sem.signal()
        }
        while sem.wait(timeout: .now() + 0.01) == .timedOut {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        return try box.result!.get()
    }

    private final class ResultBox<T>: @unchecked Sendable {
        var result: Result<T, Error>?
    }
}
