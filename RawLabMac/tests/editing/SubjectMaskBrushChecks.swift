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
            try rendered(model); try wait("stroke save") { !model.dirty }
        }
        model.maskBrushRadius = 0.04; model.maskBrushFeather = 0; model.maskBrushAutoMask = false
        model.maskBrushFlow = 100; model.maskBrushDensity = 100

        let raster = try selectSubject(model)
        let imageMask = model.selectedMaskComponentID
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
        try check(layer.components[0].payload == .raster(raster) && layer.components.count == 3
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

        let count = model.settings.localMaskSettings.layers[0].components.count
        guard model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.9, y: 0.9)) else { throw NSError(domain: "stroke did not start", code: 1) }
        model.cancelMaskBrushStroke(); try rendered(model)
        try check(model.settings.localMaskSettings.layers[0].components.count == count && model.selectedMaskComponentID == imageMask,
                  "a cancelled stroke leaves nothing behind")
        model.maskBrushErase = false
        model.resetAllLocalMasks(); try check(model.saveEdits(), "brush fixture resets"); try rendered(model)
    }
}
