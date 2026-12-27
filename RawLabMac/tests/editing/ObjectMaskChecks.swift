import AppKit
import CryptoKit
import RawLabKit
import RawLabNative
import SwiftUI

/// 识别的替身：照片里亮的那一块就是物体。选中与否只看传进来的图和提示，所以坐标错了就选不中。
private final class BrightObjectCore: ObjectMaskCore, @unchecked Sendable {
    private let lock = NSLock()
    private var log: [String] = []
    private var gates: [String: DispatchSemaphore] = [:]
    private var asked: [ObjectPrompt] = []
    private var bright: (width: Int, height: Int, pixels: [UInt8]) = (0, 0, [])
    var fineEdge = true
    var failure: ObjectMaskFailure?
    var directory: () throws -> URL = { URL(fileURLWithPath: "/model") }

    var calls: [String] { lock.withLock { log } }
    var prompts: [ObjectPrompt] { lock.withLock { asked } }
    /// 下一次 `name` 开始以后停住，直到放行。
    func hold(_ name: String) -> DispatchSemaphore {
        let gate = DispatchSemaphore(value: 0)
        lock.withLock { gates[name] = gate }
        return gate
    }
    private func note(_ name: String) {
        lock.withLock { () -> DispatchSemaphore? in log.append(name); return gates.removeValue(forKey: name) }?.wait()
    }

    func modelDirectory() throws -> URL {
        if failure == .modelMissing { throw ObjectMaskFailure.modelMissing }
        return try directory()
    }
    func open(_ image: CGImage, modelDirectory: URL, request: SubjectMaskRequest) throws {
        note("open")
        let gray = try SubjectMaskChecks.grayPixels(image)
        bright = (gray.width, gray.height, gray.pixels.map { $0 > 110 ? 255 : 0 })
    }
    private func selection(_ prompt: ObjectPrompt, _ name: String, _ request: SubjectMaskRequest, fine: Bool) throws -> ObjectSelection? {
        lock.withLock { asked.append(prompt) }
        note(name)
        try request.checkCancellation()
        if let failure { throw failure }
        func isBright(_ x: Double, _ y: Double) -> Bool {
            bright.pixels[min(Int(y * Double(bright.height)), bright.height - 1) * bright.width + min(Int(x * Double(bright.width)), bright.width - 1)] != 0
        }
        guard prompt.box.map({ isBright($0.midX, $0.midY) }) ?? isBright(prompt.points[0].x, prompt.points[0].y) else { return nil }
        let data = try SubjectMaskDetector.encode(bright.pixels, width: bright.width, height: bright.height)!
        let raster = LocalMaskRaster(width: bright.width, height: bright.height, data: data, source: "fake/object/1")!
        return ObjectSelection(raster: raster, coverage: Data(bright.pixels), hasFineEdge: fine)
    }
    func select(_ prompt: ObjectPrompt, request: SubjectMaskRequest) throws -> ObjectSelection? {
        try selection(prompt, "select", request, fine: false)
    }
    func refine(_ prompt: ObjectPrompt, freePixels: Int, freeCharacters: Int, request: SubjectMaskRequest) throws -> ObjectSelection? {
        try selection(prompt, "refine", request, fine: fineEdge)
    }
    func idle() { note("idle") }
    func close() { note("close") }
}

/// 「选择物体」：用正式的画布和鼠标事件，识别由替身代替。
extension SubjectMaskChecks {
    // 照片 240×160，亮的一块在 x 30..<90、y 20..<60。
    private static let brightBox = CGRect(x: 26.0 / 240, y: 16.0 / 160, width: 68.0 / 240, height: 48.0 / 160)
    private static let brightCenter = CGPoint(x: 60.0 / 240, y: 40.0 / 160)
    private static let dark = CGPoint(x: 180.0 / 240, y: 120.0 / 160)

    static func objectChecks(_ model: EditorModel, photo: URL, other: URL, raw: URL) throws {
        if let sharedPkg = ObjectMaskModelPackage.shared {
            try assert(sharedPkg.manager.store.excludeFromBackup, "ObjectMaskModelPackage.shared must exclude storage from backup")
            try assert(sharedPkg.manager.store.resumePartialDownloads, "ObjectMaskModelPackage.shared must enable partial download resume")
            try assert(sharedPkg.manager.hasPostInstallWarmup, "ObjectMaskModelPackage.shared must wire post-install warmup")
            try assert(sharedPkg.manager.store.storageRoot.path.hasSuffix("RawLab/AI/ObjectMask"), "ObjectMaskModelPackage.shared must store under RawLab/AI/ObjectMask")
        }
        model.open(photo); try rendered(model)
        model.selectLocalEditMode(.localMasks)
        try objectFlowChecks(model)
        try objectGestureChecks(model)
        try middleButtonChecks(model)
        try panTipChecks(model)
        try objectUndoChecks(model)
        try objectGeometryChecks(model)
        try objectLeavingChecks(model, photo: photo, other: other)
        try objectNoticeChecks(model, raw: raw)
        try objectModelChecks(model)
        try maskOverlayLayerSelectionChecks(model)
        try gradientEscapeChecks(model)
    }

    private static func use(_ core: ObjectMaskCore, _ model: EditorModel) {
        model.objectSelect = ObjectSelectTool(package: { nil }, core: { _ in core })
    }

    private static func openTool(_ model: EditorModel, fineEdge: Bool = true) throws -> BrightObjectCore {
        try rendered(model); try wait("saved") { !model.dirty && !model.hasPendingEditCommits }
        let core = BrightObjectCore()
        core.fineEdge = fineEdge
        use(core, model)
        model.selectObject()
        try wait("object tool") { model.objectSelect.hint == .draw }
        return core
    }

    private static func saved(_ model: EditorModel) throws {
        try rendered(model); try wait("save") { !model.dirty && !model.hasPendingEditCommits }
    }

    private static func objectFlowChecks(_ model: EditorModel) throws {
        // 选中的是图像蒙版时，画笔平时一按就画，工具里不能。
        model.detectSubjectOperation = { image, _ in try threshold(image) }
        _ = try selectSubject(model); try saved(model)
        let before = model.settings, steps = model.adjustmentSession!.transactions.count
        for selected in [true, false] {
            if !selected { model.selectedMaskLayerID = nil; model.selectedMaskComponentID = nil }
            let core = try openTool(model), canvas = Canvas(model)
            canvas.click(brightCenter)
            try wait("selection") { model.objectSelect.state.selection != nil }
            try check(core.prompts.first?.points.map(\.add) == [true] && model.settings == before && !model.isMaskBrushStrokeActive,
                      "a click in the tool asks for the object and does not paint (\(selected ? "with" : "without") a selected mask)")
            try wait("overlay") { model.objectSelect.overlay != nil }
            model.cancelObjectSelect()
            try saved(model)
            try check(model.settings == before && model.adjustmentSession!.transactions.count == steps && !model.objectSelect.state.isOpen
                && model.objectSelect.overlay == nil && model.maskOverlayImage != nil, "Cancel leaves the photo and its history as they were")
        }
        try check(!model.canUndoStep || model.adjustmentSession!.transactions.count == steps, "Cancel adds no undo step")

        let core = try openTool(model), canvas = Canvas(model)
        try check(!model.canSelectSubject && !model.canSelectObject, "both buttons wait for the open tool")
        let gate = core.hold("refine")
        canvas.drag(brightBox)
        try wait("refining") { core.calls.last == "refine" }
        model.finishObjectSelect(); model.finishObjectSelect()
        try check(model.objectSelect.hint == .refining, "Done waits for the edges")
        model.setInteracting(true)
        model.settings.contrast = 1.1
        gate.signal()
        RunLoop.main.run(until: Date().addingTimeInterval(0.4))
        try check(model.settings.localMaskSettings.layers.count == 1, "a finished object waits for the slider gesture")
        model.setInteracting(false)
        try wait("written") { !model.objectSelect.state.isOpen }
        try saved(model)
        let layers = model.settings.localMaskSettings.layers
        try check(layers.count == 2 && layers[1].name == L10n.text("物体") && model.selectedMaskLayerID == layers[1].id
            && model.adjustmentSession!.transactions.count == steps + 2, "Done during the refinement adds one layer in its own undo step")
        guard case .raster(let raster)? = layers[1].components.first?.payload else { throw NSError(domain: "no image mask", code: 1) }
        try check(raster.source?.hasSuffix(";lens=off") == true, "the layer remembers the lens settings")
        try wait("models released") { core.calls.last == "idle" }
        model.undoAdjustment(); try saved(model)
        try check(model.settings.localMaskSettings == before.localMaskSettings && model.settings.contrast == 1.1, "one undo removes exactly the object")
        model.undoAdjustment(); try saved(model)
        model.resetAllLocalMasks(); try saved(model)
    }

    private static func objectGestureChecks(_ model: EditorModel) throws {
        let core = try openTool(model), canvas = Canvas(model)
        func prompt() -> ObjectPrompt { model.objectSelect.state.prompt }
        canvas.drag(brightBox, release: false)
        try check(model.objectSelect.drag?.moved == true, "the box follows the pointer")
        NotificationCenter.default.post(name: NSWindow.didResignKeyNotification, object: canvas.window)
        canvas.mouse(.leftMouseUp, at: CGPoint(x: brightBox.maxX, y: brightBox.maxY))
        try check(model.objectSelect.drag == nil && !model.objectSelect.state.canStepBack, "a drag ends when the window loses focus")

        canvas.drag(brightBox, release: false)
        model.cancelObjectSelect()
        canvas.mouse(.leftMouseDragged, at: brightCenter); canvas.mouse(.leftMouseUp, at: brightCenter)
        try check(model.objectSelect.state.isOpen && !model.objectSelect.state.canStepBack, "the first Escape cancels only the drag")

        canvas.drag(CGRect(x: 0.2, y: 0.2, width: 0.3, height: 10 / canvas.imageRect.height))
        try check(!model.objectSelect.state.canStepBack, "a box that is too flat is ignored")
        canvas.spacePan = true
        canvas.drag(brightBox)
        canvas.spacePan = false
        try check(!model.objectSelect.state.canStepBack && canvas.panned, "panning with the space bar draws no box")

        // 从照片外面拖进来，框只留照片里的部分。
        canvas.drag(CGRect(x: -0.05, y: -0.05, width: 0.5, height: 0.6))
        try check(prompt().box.map { $0.minX == 0 && $0.minY == 0 && abs($0.maxX - 0.45) < 0.005 } == true, "a box may start outside the photo")

        canvas.drag(brightBox)
        let box = prompt().box
        try check(box.map { abs($0.minX - brightBox.minX) < 0.005 && abs($0.maxY - brightBox.maxY) < 0.005 } == true, "the box is where it was drawn")
        try wait("selection") { !model.objectSelect.state.isFinding && model.objectSelect.state.selection != nil }
        canvas.click(dark); canvas.click(CGPoint(x: 0.6, y: 0.2))
        try check(prompt().points.map(\.add) == [true, true], "two quick clicks are two points")
        canvas.click(CGPoint(x: dark.x + 5 / canvas.imageRect.width, y: dark.y))
        try check(prompt().points.count == 1 && prompt().points[0].x == 0.6, "a click on a point removes it")
        canvas.click(brightCenter)
        try check(prompt().points.map(\.add) == [true, false], "a click inside the selection takes away")

        canvas.drag(CGRect(x: 0.5, y: 0.5, width: 0.3, height: 0.3))
        try check(prompt().points.isEmpty && prompt().box != box, "a new box starts over")
        model.undoStep()
        try check(prompt().box == box && prompt().points.count == 2, "step back finds the old box and points again")
        try wait("the newest prompt") { !model.objectSelect.state.isFinding }

        model.reclaimPreviewCaches(releaseEngine: true)
        try check(prompt().points.count == 2 && model.objectSelect.state.selection != nil, "low memory keeps the points and the selection")
        canvas.click(CGPoint(x: 0.9, y: 0.9))
        try wait("after low memory") { !model.objectSelect.state.isFinding && core.prompts.last?.points.count == 3 }
        try check(model.objectSelect.state.selection != nil, "the tool goes on after low memory")
        model.cancelObjectSelect()
    }

    /// 按住鼠标中键拖只移动照片，哪个工具开着都一样。
    private static func middleButtonChecks(_ model: EditorModel) throws {
        func middleDrag(_ canvas: Canvas, release: Bool = true) {
            canvas.mouse(.otherMouseDown, at: brightCenter)
            canvas.mouse(.otherMouseDragged, at: CGPoint(x: brightCenter.x + 0.1, y: brightCenter.y + 0.05))
            if release { canvas.mouse(.otherMouseUp, at: brightCenter) }
        }
        func isMoved(_ canvas: Canvas) -> Bool {
            canvas.pans.count == 1 && abs(canvas.pans[0].width - 0.1 * canvas.imageRect.width) < 1 && abs(canvas.pans[0].height - 0.05 * canvas.imageRect.height) < 1
        }

        _ = try openTool(model)
        var canvas = Canvas(model, zoom: 3)
        middleDrag(canvas)
        try check(isMoved(canvas) && !model.objectSelect.state.canStepBack && model.objectSelect.drag == nil, "the middle button moves the photo and draws no box")
        canvas = Canvas(model, zoom: 3)
        canvas.mouse(.otherMouseDown, at: brightCenter); canvas.mouse(.otherMouseUp, at: brightCenter)
        try check(canvas.pans.isEmpty && !model.objectSelect.state.canStepBack, "a middle click does nothing")
        middleDrag(canvas, release: false)
        canvas.drag(brightBox); canvas.click(brightCenter); canvas.wheel()
        try check(isMoved(canvas) && canvas.magnified == 0 && !model.objectSelect.state.canStepBack, "the left button and the wheel do nothing while the middle button moves the photo")
        canvas.mouse(.otherMouseUp, at: brightCenter)
        canvas = Canvas(model, zoom: 3)
        canvas.drag(brightBox, release: false)
        middleDrag(canvas)
        try check(canvas.pans.isEmpty && model.objectSelect.drag?.moved == true, "the middle button does nothing while a box is drawn")
        canvas.mouse(.leftMouseUp, at: CGPoint(x: brightBox.maxX, y: brightBox.maxY))
        try check(model.objectSelect.state.prompt.box.map { abs($0.maxX - brightBox.maxX) < 0.005 } == true, "and the box is finished")
        model.cancelObjectSelect()

        // 画笔一按就画，渐变的把手一按就拖，污点一按就修。
        for (label, prepare) in [
            ("the brush", { _ = model.createMaskLayer(kind: .brush) }),
            ("a gradient", { _ = model.createMaskLayer(kind: .radialGradient) }),
            ("spot healing", { model.selectLocalEditMode(.spotHeal) }),
        ] {
            prepare(); try saved(model)
            let before = model.settings, canvas = Canvas(model, zoom: 3)
            middleDrag(canvas, release: false)
            try check(isMoved(canvas) && !model.isMaskBrushStrokeActive && !model.scheduler.interacting, "the middle button moves the photo with \(label)")
            canvas.mouse(.otherMouseUp, at: brightCenter)
            try saved(model)
            try check(model.settings == before, "and changes nothing with \(label)")
        }
        model.selectLocalEditMode(.localMasks)
        model.resetAllLocalMasks(); try saved(model)
    }

    private static func panTipChecks(_ model: EditorModel) throws {
        let suite = "dev.rawlab.object-pan-tip.\(UUID().uuidString)", defaults = UserDefaults(suiteName: suite)!
        defer { defaults.removePersistentDomain(forName: suite) }
        func newTool(_ core: BrightObjectCore = BrightObjectCore()) {
            model.objectSelect = ObjectSelectTool(package: { nil }, core: { _ in core }, defaults: UserDefaults(suiteName: suite)!)
        }
        try rendered(model)
        let missing = BrightObjectCore()
        missing.failure = .modelMissing
        newTool(missing)
        try check(!model.objectSelect.showsPanTip, "no tip before the tool opens")
        model.selectObject()
        try wait("missing model") { model.objectSelect.hint == .modelMissing }
        try check(!model.objectSelect.showsPanTip, "no tip while the model is missing")
        missing.failure = nil
        model.changeObjectSelect { $0.modelInstalled() }
        try check(model.objectSelect.showsPanTip, "the tip comes when the tool can be used")
        try wait("model installed") { model.objectSelect.hint == .draw }
        let canvas = Canvas(model)
        canvas.click(brightCenter)
        try wait("selection") { model.objectSelect.state.selection != nil }
        try check(model.objectSelect.showsPanTip, "the tip stays until it is closed")
        model.objectSelect.closePanTip()
        canvas.click(dark)
        try check(!model.objectSelect.showsPanTip, "Close hides it while the tool stays open")
        model.cancelObjectSelect()
        model.selectObject()
        try check(model.objectSelect.showsPanTip, "it is there again the next time")
        model.cancelObjectSelect()
        try check(!model.objectSelect.showsPanTip, "it goes with the tool")
        model.selectObject()
        let before = model.settings
        model.objectSelect.closePanTip(forever: true)
        try check(!model.objectSelect.showsPanTip && model.settings == before && !model.dirty, "Don't Show Again leaves the photo's edits alone")
        model.cancelObjectSelect()
        newTool()
        model.selectObject()
        try check(model.objectSelect.state.isOpen && !model.objectSelect.showsPanTip, "and still holds after a restart")
        model.cancelObjectSelect()
    }

    private static func objectUndoChecks(_ model: EditorModel) throws {
        model.settings.contrast = 1.2; try saved(model)
        let core = try openTool(model), canvas = Canvas(model)
        canvas.click(brightCenter)
        try wait("selection") { model.objectSelect.state.selection != nil }
        model.undoStep()
        try check(!model.objectSelect.state.canStepBack && model.settings.contrast == 1.2, "undo steps back inside the tool first")
        model.undoStep(); try saved(model)
        try check(model.settings.contrast != 1.2 && model.objectSelect.state.isOpen, "without steps undo reaches the photo again")
        try check(model.handleLocalEditKeyDown(charactersIgnoringModifiers: "\r", modifiers: []) && model.objectSelect.state.isOpen,
                  "Return without a selection does nothing")
        canvas.click(brightCenter)
        try check(model.handleLocalEditKeyDown(charactersIgnoringModifiers: "\r", modifiers: []), "Return is Done")
        try wait("written") { !model.objectSelect.state.isOpen }
        try check(core.calls.filter { $0 == "refine" }.count == 1 && model.settings.localMaskSettings.layers.count == 1, "Return writes the layer")
        model.resetAllLocalMasks(); try saved(model)
    }

    /// 亮块在成片里的位置由渲染结果给出，不用画布自己的换算。
    private static func objectGeometryChecks(_ model: EditorModel) throws {
        for (label, geometry, zoom) in [
            ("a zoom of 300 percent", GeometrySettings(), 3.0),
            ("crop, quarter turn and mirror", GeometrySettings(cropX: 0.05, cropY: 0.05, cropWidth: 0.7, cropHeight: 0.8, quarterTurns: 1, flipHorizontal: true), 1),
            ("straightening and perspective at 300 percent",
             GeometrySettings(cropX: 0.02, cropY: 0.02, cropWidth: 0.9, cropHeight: 0.9, straightenDegrees: -4, perspectiveHorizontal: 0.15), 3),
        ] {
            model.settings.setGeometrySettings(geometry)
            try check(model.saveEdits(), "\(label) saves"); try rendered(model)
            let shown = try brightArea(model.result!.image)
            let core = try openTool(model), canvas = Canvas(model, zoom: zoom)
            canvas.click(output: CGPoint(x: shown.midX, y: shown.midY))
            try wait("click with \(label)") { !model.objectSelect.state.isFinding }
            try check(model.objectSelect.state.selection != nil, "a click finds the object with \(label)")
            try wait("overlay with \(label)") { model.objectSelect.overlay != nil }
            let area = try selectedArea(model.objectSelect.overlay!)
            try check(abs(area.minX - shown.minX) < 0.02 && abs(area.maxX - shown.maxX) < 0.02 && abs(area.minY - shown.minY) < 0.02 && abs(area.maxY - shown.maxY) < 0.02,
                      "the selection is shown on the object with \(label) (\(area), object \(shown))")
            canvas.drag(output: shown)
            try wait("box with \(label)") { !model.objectSelect.state.isFinding }
            try check(model.objectSelect.state.selection != nil && core.prompts.last?.box.map {
                $0.insetBy(dx: -0.01, dy: -0.01).contains(CGRect(x: 30.0 / 240, y: 20.0 / 160, width: 60.0 / 240, height: 40.0 / 160))
            } == true, "a box around the object holds all of it with \(label)")
            model.cancelObjectSelect()
        }
        model.settings.setGeometrySettings(GeometrySettings())
        try saved(model)
    }

    private static func objectLeavingChecks(_ model: EditorModel, photo: URL, other: URL) throws {
        _ = model.createMaskLayer(kind: .linearGradient); try saved(model)
        let before = model.settings, layer = model.settings.localMaskSettings.layers[0].id
        let ways: [(String, () -> Void)] = [
            ("selecting another layer", { model.selectMaskLayer(id: layer) }),
            ("the white balance eyedropper", { model.wbEyedropperEnabled = true; model.wbEyedropperEnabled = false }),
            ("leaving the mask panel", { model.selectLocalEditMode(.none); model.selectLocalEditMode(.localMasks) }),
        ]
        for (label, leave) in ways {
            _ = try openTool(model)
            let canvas = Canvas(model)
            canvas.click(brightCenter)
            try wait("selection") { model.objectSelect.state.selection != nil }
            leave()
            try saved(model)
            try check(!model.objectSelect.state.isOpen && model.settings == before, "\(label) is the same as Cancel")
        }

        let core = try openTool(model), canvas = Canvas(model)
        let gate = core.hold("refine")
        canvas.click(brightCenter)
        model.finishObjectSelect()
        try wait("refining") { core.calls.last == "refine" }
        model.open(other)
        gate.signal()
        try rendered(model)
        try wait("closed") { core.calls.contains("close") }
        try check(model.settings.localMaskSettings.isEmpty && !model.objectSelect.state.isOpen, "a late object is not written into the next photo")
        model.open(photo); try rendered(model)
        try check(model.settings.localMaskSettings == before.localMaskSettings, "nor into the photo that was left")
        model.selectLocalEditMode(.localMasks)
        model.resetAllLocalMasks(); try saved(model)
    }

    private static func objectNoticeChecks(_ model: EditorModel, raw: URL) throws {
        _ = try openTool(model)
        Canvas(model).click(dark)
        try wait("nothing found") { !model.objectSelect.state.isFinding }
        try check(model.objectSelect.hint == .notice(.nothingFound) && !model.objectSelect.state.canFinish, "an empty selection says so")
        model.cancelObjectSelect()

        _ = try openTool(model, fineEdge: false)
        Canvas(model).click(brightCenter)
        model.finishObjectSelect()
        try wait("written") { !model.objectSelect.state.isOpen }
        try check(model.objectSelect.state.notice == .edgesNotRefined && model.settings.localMaskSettings.layers.count == 1,
                  "edges that were not refined are still announced after Done")

        model.resetAllLocalMasks(); try saved(model)
        let empty = try SubjectMaskDetector.encode([UInt8](repeating: 0, count: 2048 * 2048), width: 2048, height: 2048)!
        let full = LocalMaskRaster(width: 2048, height: 2048, data: empty)!
        for _ in 0..<2 { _ = model.appendMaskLayer(payload: .raster(full)) }
        try saved(model)
        use(BrightObjectCore(), model)
        model.selectObject()
        try check(!model.objectSelect.state.isOpen && model.objectSelect.state.notice == .stackFull, "a full stack is announced before the work, not after it")
        model.resetAllLocalMasks(); try saved(model)

        model.objectSelect = ObjectSelectTool(package: { nil }, core: { _ in nil })
        model.selectObject()
        try check(!model.canSelectObject && !model.objectSelect.isSupported && !model.objectSelect.state.isOpen, "without a graphics processor the button is off")

        // 畸变校正只对 RAW 起作用。
        model.open(raw); try rendered(model)
        model.settings.lensCorrection = nil
        model.selectLocalEditMode(.localMasks); model.resetAllLocalMasks()
        let core = try openTool(model)
        let gate = core.hold("select")
        Canvas(model).drag(CGRect(x: 0.2, y: 0.2, width: 0.6, height: 0.6))
        model.settings.lensCorrection = LensCorrectionSettings(distortion: true)
        gate.signal()
        try wait("opened again") { core.calls.filter { $0 == "open" }.count == 2 }
        try check(model.objectSelect.hint == .notice(.photoChanged) && !model.objectSelect.state.canStepBack && model.objectSelect.state.selection == nil,
                  "a change of the lens correction starts over and says why")
        model.settings.exposure = 0.3
        try check(model.objectSelect.state.isOpen && core.calls.filter { $0 == "open" }.count == 2, "sliders do not disturb the tool")
        model.cancelObjectSelect()
        try saved(model)
    }

    /// 模型没有装好、装好后全零损坏、运行中外部被删、设置里删掉模型。
    private static func objectModelChecks(_ model: EditorModel) throws {
        let core = BrightObjectCore()
        core.failure = .modelMissing
        use(core, model)
        model.selectObject()
        try wait("missing model") { model.objectSelect.hint == .modelMissing }
        core.failure = nil
        model.changeObjectSelect { $0.modelInstalled() }
        try wait("model installed") { model.objectSelect.hint == .draw }
        model.cancelObjectSelect()
        try check(!model.objectSelect.state.isOpen, "the tool goes on by itself after the download")

        func sha256(_ data: Data) -> String {
            SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
        }
        func makePackage(in root: URL, weights: Data, onDiskWeights: Data? = nil) throws -> (ObjectMaskModelPackage, URL) {
            let manifest = Data("{}".utf8)
            let manifestSha = sha256(manifest)
            let desc = AIModelPackageDescriptor(
                schemaVersion: 1, platform: "object-mask-coreml", url: "https://example.com/m.tar.gz", archiveName: "m.tar.gz",
                archiveSha256: String(repeating: "a", count: 64), archiveBytes: 1024, manifestSha256: manifestSha,
                unpackedBytes: UInt64(weights.count + manifest.count),
                entries: [
                    AIModelArchiveEntry(path: "encoder", kind: .directory, bytes: 0),
                    AIModelArchiveEntry(path: "encoder/weight.bin", kind: .file, bytes: UInt64(weights.count), sha256: sha256(weights)),
                    AIModelArchiveEntry(path: "manifest.json", kind: .file, bytes: UInt64(manifest.count), sha256: manifestSha),
                ]
            )
            let pkgDir = root.appendingPathComponent(manifestSha, isDirectory: true)
            try FileManager.default.createDirectory(at: pkgDir.appendingPathComponent("encoder"), withIntermediateDirectories: true)
            try (onDiskWeights ?? weights).write(to: pkgDir.appendingPathComponent("encoder/weight.bin"))
            try manifest.write(to: pkgDir.appendingPathComponent("manifest.json"))
            let store = AIModelPackageStore(storageRoot: root, descriptor: desc)
            return (ObjectMaskModelPackage(manager: AIModelPackageManager(store: store, isRuntimeSupported: { true })), pkgDir)
        }

        // 1. 磁盘权重全零损坏（大小合法）：打开工具时必须拦截并删掉坏包，且保持工具打开展示损坏提示与下载按钮。
        let damagedRoot = FileManager.default.temporaryDirectory.appendingPathComponent("obj-dmg-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: damagedRoot) }
        let (damagedPkg, damagedDir) = try makePackage(in: damagedRoot, weights: Data(repeating: 7, count: 4096), onDiskWeights: Data(count: 4096))
        let damagedCore = BrightObjectCore()
        damagedCore.directory = { try damagedPkg.directory() }
        model.objectSelect = ObjectSelectTool(package: { damagedPkg }, core: { _ in damagedCore })
        model.selectObject()
        try wait("damaged package discarded") { !FileManager.default.fileExists(atPath: damagedDir.path) }
        RunLoop.main.run(until: Date().addingTimeInterval(0.15))
        guard case .failed(.memberVerificationFailed, _, _) = model.objectSelect.modelState else {
            throw NSError(domain: "expected damaged modelState, got \(model.objectSelect.modelState)", code: 1)
        }
        try check(model.objectSelect.state.isOpen && model.objectSelect.hint == .modelMissing,
                  "damaged all-zero weights keep tool open in modelMissing with redownload prompt")
        model.cancelObjectSelect()

        // 2. 首次正常使用后，模型目录在应用外部被删：再次打开工具应保持打开并显示缺失下载提示，而非瞬间关闭。
        let externalRoot = FileManager.default.temporaryDirectory.appendingPathComponent("obj-ext-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: externalRoot) }
        let (externalPkg, externalDir) = try makePackage(in: externalRoot, weights: Data(repeating: 5, count: 4096))
        let externalCore = BrightObjectCore()
        externalCore.directory = { try externalPkg.directory() }
        model.objectSelect = ObjectSelectTool(package: { externalPkg }, core: { _ in externalCore })
        model.selectObject()
        try wait("open with intact package") { model.objectSelect.hint == .draw }
        model.leaveObjectSelect()
        try FileManager.default.removeItem(at: externalDir)
        model.selectObject()
        try wait("external delete refreshes modelState") { !model.objectSelect.modelState.isInstalled }
        RunLoop.main.run(until: Date().addingTimeInterval(0.15))
        try check(model.objectSelect.state.isOpen && model.objectSelect.hint == .modelMissing,
                  "externally deleted model keeps tool open in modelMissing for download")
        model.cancelObjectSelect()

        // 3. 工具打开着，在设置里主动删掉模型：立刻取消并关闭会话。
        let tempRoot = FileManager.default.temporaryDirectory.appendingPathComponent("obj-del-\(UUID().uuidString)", isDirectory: true)
        defer { try? FileManager.default.removeItem(at: tempRoot) }
        let (pkg, _) = try makePackage(in: tempRoot, weights: Data(repeating: 9, count: 1024))
        let delCore = BrightObjectCore()
        delCore.directory = { try pkg.directory() }
        model.objectSelect = ObjectSelectTool(package: { pkg }, core: { _ in delCore })
        model.selectObject()
        try wait("open with installed package") { model.objectSelect.hint == .draw }
        pkg.manager.removeDownloadedModel()
        try wait("closed after model removal") { !model.objectSelect.state.isOpen && delCore.calls.contains("close") }
        try check(!pkg.manager.state.isInstalled, "removing model in settings closes tool and session")
    }

    /// 已有图层时通过选择物体、选择主体、加组件、移动、删除及撤销/重做，叠加层必须请求并最终显示当前选中图层。
    private static func maskOverlayLayerSelectionChecks(_ model: EditorModel) throws {
        func makeRaster(x0: Int, y0: Int, x1: Int, y1: Int, source: String) throws -> LocalMaskRaster {
            let w = 240, h = 160
            var px = [UInt8](repeating: 0, count: w * h)
            for y in y0..<y1 { for x in x0..<x1 { px[y * w + x] = 255 } }
            let data = try SubjectMaskDetector.encode(px, width: w, height: h)!
            return LocalMaskRaster(width: w, height: h, data: data, source: source)!
        }
        final class FixedRasterCore: ObjectMaskCore, @unchecked Sendable {
            let raster: LocalMaskRaster, coverage: Data
            init(_ raster: LocalMaskRaster, coverage: Data) { self.raster = raster; self.coverage = coverage }
            func modelDirectory() throws -> URL { URL(fileURLWithPath: "/model") }
            func open(_ image: CGImage, modelDirectory: URL, request: SubjectMaskRequest) throws {}
            func select(_ prompt: ObjectPrompt, request: SubjectMaskRequest) throws -> ObjectSelection? {
                ObjectSelection(raster: raster, coverage: coverage, hasFineEdge: false)
            }
            func refine(_ prompt: ObjectPrompt, freePixels: Int, freeCharacters: Int, request: SubjectMaskRequest) throws -> ObjectSelection? {
                ObjectSelection(raster: raster, coverage: coverage, hasFineEdge: true)
            }
            func idle() {}
            func close() {}
        }

        model.selectLocalEditMode(.localMasks)
        model.resetAllLocalMasks(); try saved(model)
        model.maskOverlayEnabled = true

        // 1. 先建第 1 层（左侧区域 x: 12..60, y: 20..120）
        let leftRaster = try makeRaster(x0: 12, y0: 20, x1: 60, y1: 120, source: "sam2.1-small/object/1;edge=vision;lens=off")
        guard let layer1 = model.appendMaskLayer(payload: .raster(leftRaster), name: L10n.text("物体")) else {
            throw NSError(domain: "append layer1 failed", code: 1)
        }
        try saved(model)
        try wait("layer1 overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.selectedMaskLayerID == layer1.id && model.maskOverlayRequestedLayerID == layer1.id,
                  "layer1 requests overlay for layer1")
        let area1 = try selectedArea(model.maskOverlayImage!)
        try check(area1.maxX < 0.35, "layer1 overlay shows left area (\(area1))")

        // 2. 已有图层时通过「选择物体」按完成新增第 2 层（右侧区域 x: 170..228, y: 30..130）
        let rightRaster = try makeRaster(x0: 170, y0: 30, x1: 228, y1: 130, source: "sam2.1-small/object/1;edge=vision")
        var rightCov = [UInt8](repeating: 0, count: 240 * 160)
        for y in 30..<130 { for x in 170..<228 { rightCov[y * 240 + x] = 255 } }
        use(FixedRasterCore(rightRaster, coverage: Data(rightCov)), model)
        model.selectObject()
        try wait("tool ready for layer2") { model.objectSelect.hint == .draw }
        Canvas(model).click(CGPoint(x: 0.8, y: 0.5))
        try wait("layer2 selected") { model.objectSelect.state.selection != nil }
        model.finishObjectSelect()
        try wait("layer2 written") { !model.objectSelect.state.isOpen }
        try saved(model)
        try wait("layer2 overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        let layer2 = model.settings.localMaskSettings.layers[1]
        try check(model.selectedMaskLayerID == layer2.id && model.maskOverlayRequestedLayerID == layer2.id,
                  "Done on 2nd object requests overlay for the new layer, not the old one")
        let area2 = try selectedArea(model.maskOverlayImage!)
        try check(area2.minX > 0.65, "Done on 2nd object arrives with the new layer's right area (\(area2))")

        // 3. 撤销（回到第 1 层）与重做（回到第 2 层）
        model.undoAdjustment(); try saved(model)
        try wait("undo overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.selectedMaskLayerID == layer1.id && model.maskOverlayRequestedLayerID == layer1.id,
                  "Undo requests overlay for surviving layer1")
        let areaUndo = try selectedArea(model.maskOverlayImage!)
        try check(areaUndo.maxX < 0.35, "Undo arrives with layer1 left area (\(areaUndo))")

        model.redoAdjustment(); try saved(model)
        try wait("redo overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.selectedMaskLayerID == layer2.id && model.maskOverlayRequestedLayerID == layer2.id,
                  "Redo requests overlay for restored layer2")
        let areaRedo = try selectedArea(model.maskOverlayImage!)
        try check(areaRedo.minX > 0.65, "Redo arrives with layer2 right area (\(areaRedo))")

        // 4. 已有图层时通过「选择主体」新增第 3 层（中下区域 x: 96..144, y: 100..150）
        let bottomRaster = try makeRaster(x0: 96, y0: 100, x1: 144, y1: 150, source: "apple-vision/subject/1")
        model.detectSubjectOperation = { _, _ in bottomRaster }
        _ = try selectSubject(model); try saved(model)
        try wait("subject overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        let layer3 = model.settings.localMaskSettings.layers[2]
        try check(model.selectedMaskLayerID == layer3.id && model.maskOverlayRequestedLayerID == layer3.id,
                  "Select Subject requests overlay for the new layer3")
        let area3 = try selectedArea(model.maskOverlayImage!)
        try check(area3.minX > 0.35 && area3.maxX < 0.65 && area3.minY > 0.55,
                  "Select Subject arrives with layer3 bottom-center area (\(area3))")

        // 5. 给非当前选中图层加组件（当前选中 layer3，向 layer1 加组件）与移动、删除
        _ = model.addMaskComponent(kind: .radialGradient, toLayerID: layer1.id); try saved(model)
        try wait("addComponent overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.selectedMaskLayerID == layer1.id && model.maskOverlayRequestedLayerID == layer1.id,
                  "addMaskComponent on another layer switches overlay to that layer")

        model.selectMaskLayer(id: layer2.id)
        try wait("select layer2") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        model.moveMaskLayer(id: layer2.id, delta: -1); try saved(model)
        try wait("move layer2 overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.selectedMaskLayerID == layer2.id && model.maskOverlayRequestedLayerID == layer2.id,
                  "moveMaskLayer keeps overlay on moved layer2")
        let areaMoved = try selectedArea(model.maskOverlayImage!)
        try check(areaMoved.minX > 0.65, "moveMaskLayer arrives with layer2 right area (\(areaMoved))")

        model.deleteMaskLayer(id: layer2.id); try saved(model)
        try wait("delete layer2 overlay") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.maskOverlayRequestedLayerID == model.selectedMaskLayerID && model.selectedMaskLayerID != layer2.id,
                  "deleteMaskLayer refreshes overlay to surviving selected layer")

        // 6. 外部热重载与 Agent 编辑新增蒙版图层时，不得抢走用户当前选中的图层和组件；叠加也保持在原选中图层。
        model.selectMaskLayer(id: layer1.id)
        let selectedCompID = model.settings.localMaskSettings.layers.first { $0.id == layer1.id }!.components.last!.id
        model.selectedMaskComponentID = selectedCompID
        try saved(model)
        try wait("layer1 overlay before outside edit") { !model.maskOverlayLoading && model.maskOverlayImage != nil }

        // 6a. 模拟外部进程写入新增图层并热重载
        let externalStore = try MacEditPersistence(directory: model.editDirectory)
        let identity = try OriginalFileIdentity(model.file!)
        var externalSettings = model.settings
        let extComp = LocalMaskComponent(id: "ext-comp-1", op: .add, enabled: true, inverted: false, opacity: 100.0,
                                         payload: .radial(LocalMaskRadial(center: .init(x: 0.8, y: 0.8), radiusX: 0.15, radiusY: 0.15)))
        let extLayer = LocalMaskLayer(id: "ext-layer-1", name: "External", enabled: true, inverted: false, amount: 100.0,
                                      components: [extComp], adjustments: LocalMaskAdjustments())
        externalSettings.localMaskSettings.layers.append(extLayer)
        let savedExt = try externalStore.saveState(identity: identity, state: MacPhotoEditState(settings: externalSettings, filmID: model.selectedFilmID))
        model.evaluateExternalEditsRecord(savedExt)
        try wait("overlay after outside edit") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.settings.localMaskSettings.layers.contains { $0.id == "ext-layer-1" }, "outside edit added new layer")
        try check(model.selectedMaskLayerID == layer1.id && model.selectedMaskComponentID == selectedCompID,
                  "outside edit adding a layer leaves selected layer and component alone")
        try check(model.maskOverlayRequestedLayerID == layer1.id,
                  "outside edit keeps overlay on the user's selected layer")

        // 6b. 模拟 Agent 编辑在保留现有图层的同时新增一层
        let preserved = model.settings.localMaskSettings.layers.map { l -> [String: Any] in
            ["id": l.id, "name": l.name, "components": l.components.map { c -> [String: Any] in
                switch c.payload {
                case .raster: return ["kind": "raster", "id": c.id]
                default: return ["kind": "radial_gradient", "id": c.id, "center_x": 0.5, "center_y": 0.5, "radius_x": 0.25, "radius_y": 0.25]
                }
            }]
        }
        let agentAdded: [String: Any] = [
            "id": "agent-layer-1", "name": "Agent Layer",
            "components": [["kind": "luminance_range", "low": 0.5, "high": 0.9]],
            "adjustments": ["exposure": 0.2],
        ]
        _ = try MainActor.assumeIsolated {
            try model.applyAgentMutation(
                sessionID: "mask-selection-check",
                changes: ["local.masks": preserved + [agentAdded]],
                mode: "diff", units: "ui", confirmLargeJump: false,
                sourceKind: .agentMCP, sourceNote: "Add one mask layer", knownMasks: model.settings.localMasks
            )
        }
        try wait("overlay after agent edit") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.settings.localMaskSettings.layers.contains { $0.id == "agent-layer-1" }, "agent edit added new layer")
        try check(model.selectedMaskLayerID == layer1.id && model.selectedMaskComponentID == selectedCompID,
                  "agent edit adding a layer leaves selected layer and component alone")
        try check(model.maskOverlayRequestedLayerID == layer1.id,
                  "agent edit keeps overlay on the user's selected layer")

        model.resetAllLocalMasks(); try saved(model)
    }

    /// 拖着渐变和污点时按 Esc。
    private static func gradientEscapeChecks(_ model: EditorModel) throws {
        _ = model.createMaskLayer(kind: .linearGradient); try saved(model)
        let before = model.settings, steps = model.adjustmentSession!.transactions.count
        let canvas = Canvas(model)
        canvas.mouse(.leftMouseDown, at: CGPoint(x: 0.5, y: 0.15))
        canvas.mouse(.leftMouseDragged, at: CGPoint(x: 0.3, y: 0.4))
        try check(model.settings != before, "the gradient follows the pointer")
        try check(model.cancelLocalEditDrag() && model.settings == before, "Escape puts the gradient back")
        canvas.mouse(.leftMouseDragged, at: CGPoint(x: 0.2, y: 0.5)); canvas.mouse(.leftMouseUp, at: CGPoint(x: 0.2, y: 0.5))
        try saved(model)
        try check(model.settings == before && model.adjustmentSession!.transactions.count == steps, "and the rest of the drag does nothing")
        try check(!model.cancelLocalEditDrag(), "without a drag Escape is left to others")

        model.selectLocalEditMode(.spotHeal)
        canvas.mouse(.leftMouseDown, at: CGPoint(x: 0.3, y: 0.3)); canvas.mouse(.leftMouseDragged, at: CGPoint(x: 0.4, y: 0.3))
        try check(model.cancelLocalEditDrag(), "Escape during a healing stroke")
        canvas.mouse(.leftMouseDragged, at: CGPoint(x: 0.6, y: 0.3)); canvas.mouse(.leftMouseUp, at: CGPoint(x: 0.6, y: 0.3))
        try saved(model)
        try check(model.settings == before && model.adjustmentSession!.transactions.count == steps, "leaves no healed spot")
        model.selectLocalEditMode(.localMasks)
        model.resetAllLocalMasks(); try saved(model)
    }

    // MARK: 工具

    private static func area(width: Int, height: Int, _ isInside: (Int) -> Bool) throws -> CGRect {
        var left = width, right = -1, top = height, bottom = -1
        for y in 0..<height { for x in 0..<width where isInside(y * width + x) {
            left = min(left, x); right = max(right, x); top = min(top, y); bottom = max(bottom, y)
        } }
        guard right >= left else { throw NSError(domain: "nothing there", code: 1) }
        return CGRect(x: Double(left) / Double(width), y: Double(top) / Double(height),
                      width: Double(right - left + 1) / Double(width), height: Double(bottom - top + 1) / Double(height))
    }

    private static func brightArea(_ image: CGImage) throws -> CGRect {
        let gray = try grayPixels(image)
        return try area(width: gray.width, height: gray.height) { gray.pixels[$0] > 110 }
    }

    private static func selectedArea(_ image: CGImage) throws -> CGRect {
        var pixels = [UInt8](repeating: 0, count: image.width * image.height * 4)
        pixels.withUnsafeMutableBytes { buffer in
            CGContext(data: buffer.baseAddress, width: image.width, height: image.height, bitsPerComponent: 8, bytesPerRow: image.width * 4,
                      space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
                .draw(image, in: CGRect(x: 0, y: 0, width: image.width, height: image.height))
        }
        return try area(width: image.width, height: image.height) { pixels[$0 * 4 + 3] > 70 }
    }

    /// 正式的画布放在不显示的窗口里，事件直接送给它。
    private final class Canvas {
        let window: NSWindow
        let imageRect: CGRect
        var spacePan = false { didSet { show() } }
        private(set) var pans: [CGSize] = []
        private(set) var magnified = 0
        var panned: Bool { !pans.isEmpty }
        private let model: EditorModel
        private let host = NSHostingView(rootView: AnyView(EmptyView()))

        init(_ model: EditorModel, zoom: Double = 1) {
            self.model = model
            let image = model.result!.image
            let width = 480.0 * zoom, height = width * Double(image.height) / Double(image.width)
            imageRect = CGRect(x: 40 - 100 * (zoom - 1), y: 30 - 60 * (zoom - 1), width: width, height: height)
            window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 560, height: 700), styleMask: [.borderless], backing: .buffered, defer: false)
            window.isReleasedWhenClosed = false
            window.contentView = host
            show()
        }

        private func show() {
            host.rootView = AnyView(MaskCanvasOverlay(
                model: model, imageRect: imageRect, sourceSize: CGSize(width: 240, height: 160), geometry: model.settings.geometrySettings,
                spacePanActive: spacePan, onPan: { [weak self] in self?.pans.append($0) }, onPanEnd: {},
                onMagnify: { [weak self] _, _ in self?.magnified += 1 }, onScrollPan: { _ in }, onHover: { _ in }))
            host.layoutSubtreeIfNeeded()
        }

        private func view(_ point: CGPoint) -> CGPoint {
            MaskCanvasGeometry.sourcePointToView(point, sourceSize: CGSize(width: 240, height: 160), geometry: model.settings.geometrySettings, imageRect: imageRect)!
        }

        func mouse(_ type: NSEvent.EventType, at point: CGPoint) { mouse(type, view: view(point)) }

        private var target: NSView {
            func find(_ view: NSView) -> NSView? { view is MacPhotoCanvasResponder ? view : view.subviews.lazy.compactMap(find).first }
            return find(host)!
        }

        func wheel() {
            let event = CGEvent(scrollWheelEvent2Source: nil, units: .line, wheelCount: 1, wheel1: 1, wheel2: 0, wheel3: 0)!
            target.scrollWheel(with: NSEvent(cgEvent: event)!)
        }

        private func mouse(_ type: NSEvent.EventType, view point: CGPoint) {
            let target = target
            let event = NSEvent.mouseEvent(with: type, location: target.convert(point, to: nil), modifierFlags: [], timestamp: 0,
                                           windowNumber: window.windowNumber, context: nil, eventNumber: 0, clickCount: 1, pressure: 1)!
            switch type {
            case .leftMouseDown: target.mouseDown(with: event)
            case .leftMouseDragged: target.mouseDragged(with: event)
            case .otherMouseDown: target.otherMouseDown(with: event.withMiddleButton())
            case .otherMouseDragged: target.otherMouseDragged(with: event.withMiddleButton())
            case .otherMouseUp: target.otherMouseUp(with: event.withMiddleButton())
            default: target.mouseUp(with: event)
            }
        }

        func click(_ point: CGPoint) {
            mouse(.leftMouseDown, at: point); mouse(.leftMouseUp, at: point)
        }

        func drag(_ box: CGRect, release: Bool = true) {
            drag(from: view(box.origin), to: view(CGPoint(x: box.maxX, y: box.maxY)), release: release)
        }

        /// 成片里的位置，0...1。
        func click(output point: CGPoint) {
            let at = CGPoint(x: imageRect.minX + point.x * imageRect.width, y: imageRect.minY + point.y * imageRect.height)
            mouse(.leftMouseDown, view: at); mouse(.leftMouseUp, view: at)
        }

        func drag(output box: CGRect) {
            drag(from: CGPoint(x: imageRect.minX + box.minX * imageRect.width, y: imageRect.minY + box.minY * imageRect.height),
                 to: CGPoint(x: imageRect.minX + box.maxX * imageRect.width, y: imageRect.minY + box.maxY * imageRect.height), release: true)
        }

        private func drag(from start: CGPoint, to end: CGPoint, release: Bool) {
            mouse(.leftMouseDown, view: start)
            for step in 1...4 {
                mouse(.leftMouseDragged, view: CGPoint(x: start.x + (end.x - start.x) * Double(step) / 4, y: start.y + (end.y - start.y) * Double(step) / 4))
            }
            if release { mouse(.leftMouseUp, view: end) }
        }
    }
}
