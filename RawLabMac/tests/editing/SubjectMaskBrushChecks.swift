import AppKit
import RawLabKit

/// 在图像蒙版上手动涂抹：结果按成片像素检查，不看内部怎么存。
extension SubjectMaskChecks {
    static func brushChecks(_ model: EditorModel) throws {
        // 照片 240×160，主体在 x 30..<90、y 20..<60。
        let kept = (x: 45, y: 40), erased = (x: 75, y: 40), added = (x: 180, y: 120), untouched = (x: 150, y: 40)
        model.detectSubjectOperation = { image, _ in try threshold(image) }
        try rendered(model)
        let before = try grayPixels(model.result!.image)
        func changed(_ point: (x: Int, y: Int), by threshold: Int = 8) throws -> Bool {
            let now = try grayPixels(model.result!.image)
            let index = point.y * now.width + point.x
            return abs(Int(now.pixels[index]) - Int(before.pixels[index])) > threshold
        }
        func stroke(_ point: (x: Int, y: Int), erase: Bool) throws {
            model.maskBrushErase = erase
            let start = LocalMaskPoint(x: (Double(point.x) - 3) / 240, y: Double(point.y) / 160)
            guard model.beginMaskBrushStroke(at: start) else { throw NSError(domain: "stroke did not start", code: 1) }
            model.appendMaskBrushPoint(LocalMaskPoint(x: (Double(point.x) + 3) / 240, y: Double(point.y) / 160))
            model.endMaskBrushStroke()
            try rendered(model); try wait("stroke save") { !model.dirty && !model.hasPendingEditCommits }
        }
        model.maskBrushRadius = 0.04; model.maskBrushFeather = 0; model.maskBrushAutoMask = false
        model.maskBrushFlow = 100; model.maskBrushDensity = 100

        let raster = try selectSubject(model)
        let imageMask = model.selectedMaskComponentID
        try idleStrokeChecks(model)
        model.settings.localMaskSettings.layers[0].adjustments.exposureEv = -4
        try check(model.saveEdits(), "darkened subject saves"); try rendered(model)
        try check(changed(kept) && changed(erased) && !changed(added) && !changed(untouched), "the adjustment starts on the subject only")

        model.maskOverlayEnabled = false
        model.settings.localMaskSettings.layers[0].adjustments.exposureEv = -3
        try check(model.saveEdits(), "adjustment without the overlay saves"); try rendered(model)
        try check(changed(kept) && !changed(added), "adjustments still apply while the mask area is hidden")
        model.maskOverlayEnabled = true

        let beside = (x: 92, y: 40), layerID = model.settings.localMaskSettings.layers[0].id
        try check(!changed(beside, by: 2), "without feather the edge is sharp")
        let beforeFeather = model.adjustmentSession!.transactions.count
        model.setInteracting(true)
        for value in [20.0, 60, 100] { model.setImageMaskFeather(layerID: layerID, componentID: imageMask!, feather: value) }
        model.setInteracting(false)
        try rendered(model); try wait("feather save") { !model.dirty }
        try check(changed(beside, by: 4) && changed(kept) && !changed(added), "feather softens the edge of the subject outward")
        try check(model.adjustmentSession!.transactions.count == beforeFeather + 1, "dragging the feather slider is one undo step")
        model.undoAdjustment(); try rendered(model)
        try check(!changed(beside, by: 2) && model.settings.localMaskSettings.layers[0].components[0].payload == .raster(raster),
                  "undo restores the sharp edge")

        let steps = model.adjustmentSession!.transactions.count
        try stroke(erased, erase: true)
        try check(changed(kept) && !changed(erased), "erasing removes part of the selected subject")
        try stroke(added, erase: false)
        try check(changed(added) && !changed(erased) && !changed(untouched), "painting adds an area next to the subject")
        try stroke(erased, erase: false)
        try check(changed(erased), "painting an erased area brings it back")
        try stroke(added, erase: true)
        try check(!changed(added) && changed(kept), "erasing a painted area removes it again")
        let layer = model.settings.localMaskSettings.layers[0]
        try check(layer.components[0].payload == .raster(raster)
            && model.selectedMaskComponentID == imageMask, "manual strokes keep the detected mask and the selection")
        try check(model.adjustmentSession!.transactions.count == steps + 4, "each stroke is one undo step")
        model.undoAdjustment(); try rendered(model)
        try check(changed(added), "undo takes back the last stroke")
        for _ in 0..<3 { model.undoAdjustment(); try rendered(model) }
        try check(model.settings.localMaskSettings.layers[0].components.count == 1 && changed(erased) && !changed(added),
                  "undoing every stroke leaves the detected mask")

        model.toggleMaskLayerInverted(id: layer.id); try rendered(model)
        try stroke(untouched, erase: true)
        try check(!changed(untouched) && changed(added), "erasing works on an inverted layer")
        try stroke(kept, erase: false)
        try check(changed(kept), "painting works on an inverted layer")
        try stroke(untouched, erase: false)
        try check(changed(untouched), "an erased area comes back on an inverted layer")

        try check(model.saveEdits(), "inverted strokes save")
        try interactiveBrushFollowChecks(model)
        try limitChecks(model, photoChanged: { try changed($0, by: $1) })
        try sharedStrokeChecks(model)
        let count = model.settings.localMaskSettings.layers[0].components.count
        guard model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.9, y: 0.9)) else { throw NSError(domain: "stroke did not start", code: 1) }
        model.cancelMaskBrushStroke(); try rendered(model)
        try check(model.settings.localMaskSettings.layers[0].components.count == count && model.selectedMaskComponentID == imageMask,
                  "a cancelled stroke leaves nothing behind")
        model.maskBrushErase = false
        model.resetAllLocalMasks(); try check(model.saveEdits(), "brush fixture resets"); try rendered(model)
    }

    /// 图层还没有调整时，怎么涂都不会改变照片，不应重新显影，也不应闪出“正在显影…”。
    private static func idleStrokeChecks(_ model: EditorModel) throws {
        let entry = model.settings.localMaskSettings
        // 插入蒙版后的那次显影是应该的，可能还在排队；等它完成，下面只看涂抹本身。
        try rendered(model)
        let photo = model.result!.image
        var developed = false, flashed = false
        func watch(_ seconds: TimeInterval = 0.4) {
            let end = Date().addingTimeInterval(seconds)
            repeat {
                developed = developed || model.workerActive || model.result!.image !== photo
                flashed = flashed || model.showsRenderProgress
                RunLoop.main.run(until: Date().addingTimeInterval(0.002))
            } while Date() < end
        }
        for erase in [false, true] {
            model.maskBrushErase = erase
            guard model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.2, y: 0.2)) else { throw NSError(domain: "stroke did not start", code: 1) }
            for step in 1...10 { model.appendMaskBrushPoint(LocalMaskPoint(x: 0.2 + Double(step) * 0.05, y: 0.2)); watch(0.01) }
            model.endMaskBrushStroke()
            watch()
        }
        try check(!developed, "painting a mask without adjustments never develops the photo again")
        func handsOver(_ image: CGImage) -> Bool {
            model.committedEdit?.state == model.editState(settings: model.settings)
                && model.completedEditPreview == .init(record: model.committedEdit!, image: image)
        }
        try wait("strokes save") { !model.dirty && !model.hasPendingEditCommits }
        try check(handsOver(photo), "the thumbnail gets the photo on screen after a stroke")
        model.undoAdjustment(); try rendered(model)
        try check(handsOver(photo), "the thumbnail gets the photo on screen after an undo")
        model.redoAdjustment(); try rendered(model)
        try check(handsOver(photo), "the thumbnail gets the photo on screen after a redo")
        model.setInteracting(true); watch()
        let layerID = model.settings.localMaskSettings.layers[0].id, imageMask = model.settings.localMaskSettings.layers[0].components[0].id
        let coarse = model.result!.image
        for value in 1...10 { model.setImageMaskFeather(layerID: layerID, componentID: imageMask, feather: Double(value)); watch(0.01) }
        try check(model.result!.image === coarse, "dragging the feather of a mask without adjustments keeps the photo")
        model.setInteracting(false); try rendered(model)
        try check(model.result!.image === photo && model.publishedResultTileRenderID == model.detailTileRenderID,
                  "the finished photo is back at once after the drag")
        try wait("idle strokes save") { !model.dirty && !model.hasPendingEditCommits }
        try check(!flashed, "the progress line stays hidden while painting a mask without adjustments")
        try check(model.completedEditPreview?.record.state == model.editState(settings: model.settings), "the thumbnail follows the saved strokes")
        for _ in 0..<3 { model.undoAdjustment(); try rendered(model) }
        try check(model.settings.localMaskSettings == entry && model.result!.image === photo, "undoing those strokes keeps the photo too")

        let look = model.file!.deletingLastPathComponent().appendingPathComponent("invert.cube")
        let rows = (0..<8).map { "\(1 - $0 & 1) \(1 - ($0 >> 1) & 1) \(1 - ($0 >> 2) & 1)" }
        try ("#Gamma:sRGB to sRGB\n#Gamut:ITU-R BT.709 to ITU-R BT.709\nLUT_3D_SIZE 2\n" + rows.joined(separator: "\n") + "\n").write(to: look, atomically: true, encoding: .utf8)
        let films = model.films
        model.films = [Film(name: "invert", url: look)]
        model.beginAdjustmentInteraction()
        model.selectedFilmID = look.path
        model.settings.localMaskSettings.layers[0].name = "renamed"
        model.finishAdjustmentInteraction()
        try wait("look save") { !model.dirty && !model.hasPendingEditCommits }
        try check(!handsOver(photo), "the old frame is not the thumbnail of a new look")
        try rendered(model)
        let inverted = try grayPixels(model.result!.image).pixels, tiles = model.detailTileRenderID
        model.undoAdjustment(); try rendered(model)
        try check(model.selectedFilmID.isEmpty && model.settings.localMaskSettings == entry, "one undo takes back the look and the layer name")
        try check(grayPixels(model.result!.image).pixels == grayPixels(photo).pixels && grayPixels(photo).pixels != inverted
            && model.detailTileRenderID != tiles, "a look change in the same step develops the photo and its sharp tiles again")

        model.setInteracting(true); model.settings.contrast = 1.3
        try wait("coarse frame") { !model.workerActive && model.publishedResultTileRenderID == nil }
        let dragged = model.result!.image
        model.setInteracting(false)
        try wait("drag save") { !model.dirty && !model.hasPendingEditCommits }
        try check(!handsOver(dragged), "a coarse frame is not used as the thumbnail")
        try rendered(model)
        try check(handsOver(model.result!.image), "the finished frame is used as the thumbnail")
        model.undoAdjustment(); try rendered(model)

        // 外观文件坏了，渲染失败：旧画面不能记到新调整名下。
        let undamaged = try Data(contentsOf: look), old = model.result!.image
        try Data("broken".utf8).write(to: look)
        model.selectedFilmID = look.path
        func failed() -> Bool { model.previewOutdated && !model.busy && !model.dirty && !model.hasPendingEditCommits }
        try wait("look fails") { failed() }
        model.renameMaskLayer(id: layerID, name: "kept")
        try wait("rename saves") { failed() }
        try check(model.result!.image === old && !handsOver(old), "a frame from before a failed render is not used as the thumbnail")
        try undamaged.write(to: look)
        model.maskBrushErase = false
        guard model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.2, y: 0.2)) else { throw NSError(domain: "stroke did not start", code: 1) }
        try wait("photo after the repair") { !model.workerActive && model.result!.image !== old }
        print("PASS: painting after a failed render develops the photo again")
        model.cancelMaskBrushStroke(); try rendered(model)
        model.undoAdjustment(); try wait("rename undone") { !model.busy }
        model.undoAdjustment(); try rendered(model)
        try check(model.settings.localMaskSettings == entry && handsOver(model.result!.image), "undoing the broken look brings the thumbnail back")
        model.films = films
    }

    /// 关掉的蒙版显示只对当前照片有效。
    static func overlaySwitchChecks(_ model: EditorModel, photo: URL, other: URL) throws {
        model.detectSubjectOperation = { image, _ in try threshold(image) }
        // 全程停在蒙版面板里，只换照片。
        func open(_ url: URL) throws {
            model.open(url)
            try wait("photo switched") { model.file == url && !model.importing }
            try rendered(model)
        }
        func hideMaskArea() { model.maskOverlayEnabled = false }
        try open(photo)
        model.selectLocalEditMode(.localMasks)
        _ = try selectSubject(model); try rendered(model)
        try wait("mask area is drawn") { model.maskOverlayImage != nil }
        hideMaskArea()
        model.settings.contrast = 1.1
        try check(model.saveEdits(), "edit with a hidden mask area saves"); try rendered(model)
        try check(!model.maskOverlayEnabled && model.maskOverlayImage == nil, "editing the same photo keeps the mask area hidden")

        try open(other)
        try check(model.maskOverlayEnabled && model.localEditMode == .localMasks, "another photo shows its mask area again")
        hideMaskArea()
        try open(photo)
        try check(model.maskOverlayEnabled, "coming back to a photo shows its mask area again")
        try wait("mask area is drawn again") { model.maskOverlayImage != nil }

        // 带 HDR 信息、按 SDR 编辑的照片打开时直接用现成结果。
        let probe = model.probeHDRSource
        defer { model.probeHDRSource = probe }
        model.probeHDRSource = { url, fallback in url == photo ? HDRSourceInfo(native: sony2fuji_hdr_source_info_v1()) : try probe(url, fallback) }
        hideMaskArea()
        try open(other)
        try open(photo)
        try check(model.sourceIsHDR && !model.settings.isHDREditing && model.maskOverlayEnabled, "HDR photo edited in SDR opens with the switch on")
        try wait("mask area is drawn on an HDR photo edited in SDR") { model.maskOverlayImage != nil }

        model.resetAllLocalMasks(); model.settings.contrast = 1
        try check(model.saveEdits(), "overlay fixture resets"); try rendered(model)
    }

    /// 逐笔回放 Android 也在用的共享用例，两边写进蒙版的笔画必须相同。
    private static func sharedStrokeChecks(_ model: EditorModel) throws {
        struct Brush: Decodable, Equatable { var op: String; var opacity: Double?; var enabled, inverted: Bool?; var strokes: [[Int]] }
        struct Step: Decodable { var erase: Bool; var points: Int; var brushes: [Brush]?; var full: Bool? }
        struct Case: Decodable { var id: String; var inverted: Bool?; var brushes: [Brush]?; var steps: [Step] }
        struct Fixture: Decodable { var cases: [Case] }
        func component(_ brush: Brush) -> LocalMaskComponent {
            let strokes = brush.strokes.flatMap { entry in
                Array(repeating: LocalMaskBrushStroke(erase: entry[1] < 0, points: Array(repeating: LocalMaskPoint(x: 0.5, y: 0.5),
                                                                                          count: abs(entry[1]))), count: entry[0])
            }
            return LocalMaskComponent(id: EditorModel.makeLocalID(), op: LocalMaskBooleanOp(rawValue: brush.op)!, enabled: brush.enabled ?? true,
                                      inverted: brush.inverted ?? false, opacity: brush.opacity ?? 100,
                                      payload: .brush(LocalMaskBrush(strokes: strokes)))
        }
        func summary(_ components: some Sequence<LocalMaskComponent>) -> [String] {
            components.map { "\($0.kind) \($0.op) \($0.enabled) \($0.inverted) \($0.opacity) \($0.brush.strokes.map { $0.erase ? -$0.points.count : $0.points.count })" }
        }
        let entry = model.settings.localMaskSettings, radius = model.maskBrushRadius
        let file = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
            .appendingPathComponent("../../../Shared/fixtures/image-mask-strokes-v1.json").standardizedFileURL
        model.maskBrushRadius = 0.01
        for test in try JSONDecoder().decode(Fixture.self, from: Data(contentsOf: file)).cases {
            var stack = entry
            stack.layers[0].enabled = false
            stack.layers[0].inverted = test.inverted ?? false
            stack.layers[0].components = [entry.layers[0].components[0]] + (test.brushes ?? []).map(component)
            model.settings.localMaskSettings = stack
            for (index, step) in test.steps.enumerated() {
                let label = "shared strokes: \(test.id), step \(index)", before = model.settings.localMaskSettings
                model.maskBrushErase = step.erase
                let points = (0..<step.points).map { LocalMaskPoint(x: $0 % 2 == 0 ? 0.2 : 0.6, y: 0.2 + Double($0) / 6000) }
                let started = model.beginMaskBrushStroke(at: points[0])
                if started {
                    points.dropFirst().forEach(model.appendMaskBrushPoint)
                    model.endMaskBrushStroke()
                }
                let after = model.settings.localMaskSettings.layers[0].components
                guard step.full != true else {
                    try check(!started && model.settings.localMaskSettings == before, label)
                    continue
                }
                try check(started && after[0] == entry.layers[0].components[0]
                    && summary(after.dropFirst()) == summary((step.brushes ?? []).map(component)), label)
            }
        }
        model.maskBrushRadius = radius; model.maskBrushErase = false
        model.settings.localMaskSettings = entry
        try check(model.saveEdits(), "shared strokes restore"); try rendered(model)
    }

    /// 笔画数和点数到上限时，要么照常生效，要么不开始画；绝不能留下无效的蒙版。
    private static func limitChecks(_ model: EditorModel, photoChanged: ((x: Int, y: Int), Int) throws -> Bool) throws {
        let entry = model.settings.localMaskSettings
        func stroke(points: Int, erase: Bool) -> Bool {
            model.maskBrushErase = erase
            guard model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.2, y: 0.2)) else { return false }
            for index in 1..<max(2, points) { model.appendMaskBrushPoint(LocalMaskPoint(x: index % 2 == 0 ? 0.2 : 0.6, y: 0.2)) }
            model.endMaskBrushStroke()
            return true
        }
        func brush(_ op: LocalMaskBooleanOp, strokes: Int, points: Int) -> LocalMaskComponent {
            let line = LocalMaskBrushStroke(radius: 0.01, feather: 0, flow: 100, density: 100, autoMask: false, erase: false,
                                            points: Array(repeating: LocalMaskPoint(x: 0.01, y: 0.99), count: points))
            return LocalMaskComponent(id: EditorModel.makeLocalID(), op: op, enabled: true, inverted: false, opacity: 100,
                                      payload: .brush(LocalMaskBrush(strokes: Array(repeating: line, count: strokes))))
        }
        func start(_ brushes: [LocalMaskComponent], enabled: Bool = true) {
            var stack = entry
            stack.layers[0].inverted = false
            stack.layers[0].enabled = enabled
            stack.layers[0].components = [stack.layers[0].components[0]] + brushes
            model.settings.localMaskSettings = stack
        }
        let kept = (x: 45, y: 40)

        // 减去画笔满 128 笔后，擦除和绘制都继续生效。
        start([brush(.add, strokes: 1, points: 2), brush(.subtract, strokes: 128, points: 1)]); try rendered(model)
        try check(photoChanged(kept, 8), "a full brush far from the subject changes nothing there")
        model.maskBrushRadius = 0.1
        try check(stroke(points: 4, erase: true), "erasing continues after 128 strokes"); try rendered(model)
        try check(model.settings.localMaskSettings.isValid && !photoChanged(kept, 8), "the stroke after the limit still erases")
        try check(stroke(points: 4, erase: false), "painting continues after 128 strokes"); try rendered(model)
        try check(model.settings.localMaskSettings.isValid && photoChanged(kept, 8), "the stroke after the limit still paints")

        // 点数只剩 0...5 个时，擦除和绘制都不能超额。
        // 只核对额度，所以停用图层，免得每次都渲染三万多个点。
        for left in 0...5 {
            for erase in [true, false] {
                let total = LocalMaskLimits.maxTotalBrushPoints - left, full = LocalMaskLimits.maxPointsPerStroke
                start([brush(.subtract, strokes: 63, points: full), brush(.add, strokes: 1, points: 1),
                       brush(.subtract, strokes: 1, points: total - 63 * full - 1)], enabled: false)
                let before = model.settings.localMaskSettings
                try check(before.totalBrushPoints == total && before.isValid, "fixture leaves \(left) points")
                model.maskBrushErase = erase
                let reported = model.imageMaskBrushIsFull
                let started = stroke(points: 40, erase: erase)
                let after = model.settings.localMaskSettings
                try check(after.isValid && started == !reported && started == (left >= (erase ? 2 : 4)) && (after != before) == started,
                          "\(left) points left, \(erase ? "erasing" : "painting"): the stroke fits or does not start")
            }
        }

        // 组件用满后不能再接画笔，面板要能说明。
        start((0..<15).map { _ in brush(.add, strokes: 1, points: 1) })
        model.maskBrushErase = true
        try check(model.imageMaskBrushIsFull && !stroke(points: 4, erase: true), "no room for another brush is reported, not ignored")
        // 后面的组件减去的区域也能画回来。
        start([LocalMaskComponent(id: "r", op: .subtract, payload: .radial(LocalMaskRadial(
            center: .init(x: 45.0 / 240, y: 0.25), radiusX: 0.1, radiusY: 0.1, rotationDeg: 0, feather: 0, midpoint: 50)))])
        try rendered(model); try check(!photoChanged(kept, 8), "a later component removes part of the subject")
        try check(stroke(points: 4, erase: false), "painting starts"); try rendered(model)
        try check(photoChanged(kept, 8), "painting wins over a later component")

        model.maskBrushRadius = 0.04; model.maskBrushErase = false
        model.settings.localMaskSettings = entry
        try check(model.saveEdits(), "limit fixture restores"); try rendered(model)
    }

    /// 预览长边为 2000 时拖动涂抹必须实时更新已发布画面，且抬笔后成片必须先于蒙版叠加层发布。
    private static func interactiveBrushFollowChecks(_ model: EditorModel) throws {
        let savedEdge = model.previewLongEdge
        let savedMode = model.localEditMode
        let savedOverlay = model.maskOverlayEnabled
        let savedErase = model.maskBrushErase
        let savedStack = model.settings.localMaskSettings
        defer {
            model.maskBrushErase = savedErase
            model.maskOverlayEnabled = savedOverlay
            model.selectLocalEditMode(savedMode)
            model.updatePreviewLongEdge(savedEdge)
            model.settings.localMaskSettings = savedStack
        }

        // 先构造含已有画笔组件且启用局部曝光调整的图层，确保 beginMaskBrushStroke 走交互预览路径而非新建组件路径。
        model.selectLocalEditMode(.localMasks)
        model.maskOverlayEnabled = true
        model.updatePreviewLongEdge(2000)
        var stack = savedStack
        stack.layers[0].inverted = false
        stack.layers[0].enabled = true
        stack.layers[0].amount = 100
        stack.layers[0].adjustments.exposureEv = -4
        let seedStroke = LocalMaskBrushStroke(
            radius: 0.03, feather: 0, flow: 100, density: 100, autoMask: false, erase: false,
            points: [LocalMaskPoint(x: 0.1, y: 0.1), LocalMaskPoint(x: 0.12, y: 0.1)]
        )
        stack.layers[0].components = [
            LocalMaskComponent(id: EditorModel.makeLocalID(), op: .add, enabled: true, inverted: false, opacity: 100,
                               payload: .brush(LocalMaskBrush(strokes: [seedStroke])))
        ]
        model.settings.localMaskSettings = stack
        model.selectedMaskLayerID = stack.layers[0].id
        model.selectedMaskComponentID = stack.layers[0].components[0].id
        try rendered(model)
        try wait("initial overlay ready") { !model.maskOverlayLoading && model.maskOverlayImage != nil }
        try check(model.renderPreviewLongEdge == 2000, "preview long edge is 2000 before drag")

        let dragPoint = (x: 180, y: 120)
        let beforeDragImage = model.result!.image
        let beforeDragGray = try grayPixels(beforeDragImage)
        let beforeVal = Int(beforeDragGray.pixels[dragPoint.y * beforeDragGray.width + dragPoint.x])

        model.maskBrushErase = false
        model.maskBrushRadius = 0.05
        guard model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.72, y: 0.75)) else {
            throw NSError(domain: "interactive brush drag did not start", code: 1)
        }
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.75, y: 0.75))
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.78, y: 0.75))
        // 在抬笔（endMaskBrushStroke）之前，已发布画面必须随拖动实时变化。
        try wait("published picture updates during drag at edge 2000") {
            !model.workerActive && model.result?.image !== beforeDragImage
        }
        try check(model.isMaskBrushStrokeActive, "stroke is still active when interactive preview publishes")
        let duringDragImage = model.result!.image
        let duringGray = try grayPixels(duringDragImage)
        let duringVal = Int(duringGray.pixels[dragPoint.y * duringGray.width + dragPoint.x])
        try check(abs(duringVal - beforeVal) > 8, "painted pixel darkens during drag at preview edge 2000")

        // 抬笔后：精确成片必须先发布，蒙版叠加层延后到成片之后再更新。
        model.appendMaskBrushPoint(LocalMaskPoint(x: 0.84, y: 0.75))
        let overlayBeforeRelease = model.maskOverlayImage
        let epochBeforeRelease = model.maskOverlayRequestEpoch
        model.endMaskBrushStroke()
        try check(model.pendingMaskOverlayRefresh && model.maskOverlayRequestEpoch == epochBeforeRelease,
                  "overlay refresh waits behind exact photo render on pointer release")

        var photoPublishedBeforeOverlay = false
        let deadline = Date().addingTimeInterval(5.0)
        while Date() < deadline {
            let exactReady = (model.publishedResultTileRenderID == model.detailTileRenderID)
                && (model.result?.image !== duringDragImage)
            let overlayUpdated = (model.maskOverlayImage !== overlayBeforeRelease)
                && (model.maskOverlayRequestEpoch > epochBeforeRelease)
            if exactReady && !overlayUpdated {
                photoPublishedBeforeOverlay = true
            }
            if exactReady && overlayUpdated && !model.maskOverlayLoading && model.activeBrushPreview.stroke == nil {
                break
            }
            RunLoop.main.run(until: Date().addingTimeInterval(0.002))
        }
        try check(photoPublishedBeforeOverlay, "exact photo publishes before mask overlay updates on pointer release")
        try wait("mask overlay completes after exact photo") {
            !model.maskOverlayLoading && model.maskOverlayRequestEpoch > epochBeforeRelease
                && model.maskOverlayImage !== overlayBeforeRelease && model.activeBrushPreview.stroke == nil
        }
        try wait("interactive brush stroke saves") { !model.dirty && !model.hasPendingEditCommits }
        model.maskBrushErase = savedErase
        model.maskOverlayEnabled = savedOverlay
        model.selectLocalEditMode(savedMode)
        model.updatePreviewLongEdge(savedEdge)
        model.settings.localMaskSettings = savedStack
        try check(model.saveEdits(), "interactive brush fixture restores"); try rendered(model)
    }
}
