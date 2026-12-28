import Foundation
import RawLabKit
import SwiftUI

/// 选择主体和在图像蒙版上涂抹。识别结果由测试给出，不依赖 Vision。
@MainActor
enum ImageMaskChecks {
    private static let detected = LocalMaskRaster(width: 1, height: 1, data: "eA==", source: "test/1")!

    static func run() {
        testResultIsOneUndoStep()
        testLateResultsAreDropped()
        testChangedPhotoSettingsAskForANewSelection()
        testResultWaitsForTheCurrentAdjustment()
        testFailuresAndLimits()
        testLensNotice()
        testStrokes()
        testMaskAreaDisplay()
        print("PASS: iOS subject selection and image mask strokes")
    }

    private static func session() -> (EditorCoordinator, MockCoordinatorBackend) {
        let backend = MockCoordinatorBackend()
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent("coord-image-mask-\(UUID().uuidString)")
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: directory) })
        coordinator.selectWorkspaceTool(.localMasks)
        return (coordinator, backend)
    }

    private static func wait(_ message: String, _ condition: () -> Bool) {
        let deadline = Date().addingTimeInterval(5)
        while !condition(), Date() < deadline { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
        check(condition(), message)
    }

    /// 给迟到的结果足够时间写入，再确认它没有写。
    private static func settle() { RunLoop.main.run(until: Date().addingTimeInterval(0.25)) }

    @discardableResult
    private static func start(_ coordinator: EditorCoordinator, _ backend: MockCoordinatorBackend) -> SubjectMaskRequest {
        let count = backend.detections.count
        coordinator.selectSubject()
        wait("selecting the subject starts one detection") { backend.detections.count == count + 1 }
        return backend.detections[count].request
    }

    private static func layers(_ coordinator: EditorCoordinator) -> [LocalMaskLayer] {
        coordinator.workingSettings.localMaskSettings.layers
    }

    private static func steps(_ coordinator: EditorCoordinator) -> Int { coordinator.workspaceDraft?.undoSteps.count ?? -1 }

    private static func addSubject(_ coordinator: EditorCoordinator, _ backend: MockCoordinatorBackend,
                                   raster: LocalMaskRaster = detected) {
        let count = layers(coordinator).count
        start(coordinator, backend)
        backend.detections.last!.finish.resume(returning: raster)
        wait("the detected mask arrives") { layers(coordinator).count == count + 1 }
    }

    private static func linearLayer() -> LocalMaskLayer {
        LocalMaskLayer(id: "linear", name: "Linear", components: [.init(id: "c", payload: .linear(.init()))])
    }

    static func testResultIsOneUndoStep() {
        let (coordinator, backend) = session()
        coordinator.workingSettings.localMaskSettings = .init(layers: [linearLayer()])
        let snapshot = coordinator.workingSettings
        start(coordinator, backend)
        check(coordinator.isSelectingSubject && !coordinator.canSelectSubject && backend.detections[0].settings == snapshot,
              "detection runs on the current settings and only once at a time")
        coordinator.workingSettings.localMaskSettings.layers[0].adjustments.exposureEv = 1
        let before = steps(coordinator)
        backend.detections[0].finish.resume(returning: detected)
        wait("the detected mask becomes a layer") { layers(coordinator).count == 2 }

        let layer = layers(coordinator)[1]
        guard case .raster(let raster)? = layer.components.first?.payload else { return check(false, "the new layer holds the image mask") }
        check(layer.name == "主体" && layer.enabled && raster.data == detected.data && raster.source == "test/1;lens=off",
              "the new layer keeps the detected data and the lens record")
        check(coordinator.selectedMaskLayerID == layer.id && coordinator.selectedMaskComponentID == layer.components[0].id
              && !coordinator.isSelectingSubject && coordinator.subjectMaskFailure == nil,
              "the new mask is selected")
        check(steps(coordinator) == before + 1 && layers(coordinator)[0].adjustments.exposureEv == 1,
              "adding the mask is one step on top of what was adjusted meanwhile")
        coordinator.undoEditorDraft()
        check(layers(coordinator).count == 1 && layers(coordinator)[0].adjustments.exposureEv == 1,
              "undo removes only the mask")
        coordinator.redoEditorDraft()

        coordinator.handleScenePhaseChange(.background)
        let restored = EditorCoordinator(backend: backend, draftStoreProvider: coordinator.draftStoreProvider)
        restored.restoreEditorDraft()
        check(layers(restored) == layers(coordinator) && restored.localMasksSelected, "a restored draft keeps the mask")
        coordinator.applyEditorDraft()
        check(coordinator.settings.localMaskSettings.layers.count == 2 && backend.savedSettingsHistory.last?.localMaskSettings.layers.count == 2,
              "applying the draft saves the mask")
    }

    static func testLateResultsAreDropped() {
        let changes: [(String, (EditorCoordinator, MockCoordinatorBackend) -> Void)] = [
            ("cancel", { coordinator, _ in coordinator.cancelSubjectMask() }),
            ("a photo switch the editor has not handled yet", { _, backend in backend.sourceRevision = UUID() }),
            ("a photo switch", { coordinator, backend in
                backend.sourceRevision = UUID()
                coordinator.resetForNewSource()
                coordinator.selectWorkspaceTool(.localMasks)
            }),
            ("leaving the tool and coming back", { coordinator, _ in
                coordinator.selectWorkspaceTool(.spotHeal)
                coordinator.selectWorkspaceTool(.localMasks)
            }),
            ("closing the tool", { coordinator, _ in coordinator.requestToolWorkspaceExit() }),
            ("discarding the draft", { coordinator, _ in
                coordinator.cancelEditorDraft()
                coordinator.selectWorkspaceTool(.localMasks)
            }),
            ("applying the draft", { coordinator, _ in
                coordinator.workingSettings.localMaskSettings = .init(layers: [linearLayer()])
                coordinator.applyEditorDraft()
                coordinator.settings.localMaskSettings = .init()
                coordinator.selectWorkspaceTool(.localMasks)
            }),
            ("switching to HDR editing", { coordinator, _ in
                coordinator.settings.hdr = HDRSettings()
                coordinator.normalizeHDRNavigation(isHDREditing: true)
            }),
            ("moving to the background", { coordinator, _ in coordinator.handleScenePhaseChange(.background) }),
        ]
        for (label, change) in changes {
            for succeeds in [true, false] {
                let (coordinator, backend) = session()
                let request = start(coordinator, backend)
                change(coordinator, backend)
                let settings = coordinator.workingSettings
                let undo = steps(coordinator)
                if succeeds {
                    backend.detections[0].finish.resume(returning: detected)
                } else {
                    backend.detections[0].finish.resume(throwing: SubjectMaskFailure.noSubject)
                }
                settle()
                check(coordinator.workingSettings == settings && coordinator.settings.localMaskSettings.isEmpty && steps(coordinator) == undo
                      && !coordinator.isSelectingSubject && coordinator.subjectMaskFailure == nil,
                      "a late \(succeeds ? "result" : "failure") after \(label) changes nothing")
                if label != "a photo switch the editor has not handled yet" {
                    check(request.isCancelled, "\(label) stops the detection")
                }
            }
        }

        let (coordinator, backend) = session()
        start(coordinator, backend)
        coordinator.cancelSubjectMask()
        start(coordinator, backend)
        backend.detections[0].finish.resume(returning: detected)
        settle()
        check(coordinator.isSelectingSubject && layers(coordinator).isEmpty, "an old result does not end a newer detection")
        backend.detections[1].finish.resume(returning: detected)
        wait("the newer detection still finishes") { layers(coordinator).count == 1 }
    }

    static func testChangedPhotoSettingsAskForANewSelection() {
        let changes: [(String, (EditorCoordinator, MockCoordinatorBackend) -> Void)] = [
            ("a lens change", { coordinator, _ in coordinator.settings.lensCorrection = LensCorrectionSettings(distortion: true) }),
            ("an X3F mode change", { coordinator, _ in
                coordinator.settings.x3fMode = coordinator.settings.x3fMode == .normal ? .legacy : .normal
            }),
        ]
        for (label, change) in changes {
            let (coordinator, backend) = session()
            start(coordinator, backend)
            change(coordinator, backend)
            backend.detections[0].finish.resume(returning: detected)
            wait("\(label) during detection asks for a new selection") { coordinator.subjectMaskFailure == .outdated }
            check(layers(coordinator).isEmpty && steps(coordinator) == 0 && coordinator.canSelectSubject,
                  "\(label) during detection writes nothing")
        }
    }

    static func testResultWaitsForTheCurrentAdjustment() {
        let (coordinator, backend) = session()
        coordinator.workingSettings.localMaskSettings = .init(layers: [linearLayer()])
        start(coordinator, backend)
        coordinator.setSliderEditing(true)
        coordinator.workingSettings.localMaskSettings.layers[0].amount = 60
        backend.detections[0].finish.resume(returning: detected)
        settle()
        check(layers(coordinator).count == 1 && coordinator.isSelectingSubject, "a mask waits while a slider moves")
        coordinator.workingSettings.localMaskSettings.layers[0].amount = 40
        coordinator.setSliderEditing(false)
        wait("the mask arrives after the slider is released") { layers(coordinator).count == 2 }
        coordinator.undoEditorDraft()
        check(layers(coordinator).count == 1 && layers(coordinator)[0].amount == 40, "the slider and the mask are separate steps")

        start(coordinator, backend)
        coordinator.draftExitPresented = true
        backend.detections[1].finish.resume(returning: detected)
        settle()
        check(layers(coordinator).count == 1, "a mask waits behind the unsaved changes question")
        coordinator.draftExitPresented = false
        wait("the mask arrives when the question is dismissed") { layers(coordinator).count == 2 }
    }

    static func testFailuresAndLimits() {
        let (coordinator, backend) = session()
        struct Unknown: Error {}
        let failures: [(Error, SubjectMaskFailure)] = [
            (SubjectMaskFailure.noSubject, .noSubject), (SubjectMaskFailure.unsupportedDevice, .unsupportedDevice),
            (SubjectMaskFailure.maskTooLarge, .maskTooLarge), (SubjectMaskFailure.outOfMemory, .outOfMemory), (Unknown(), .failed),
        ]
        for (error, expected) in failures {
            start(coordinator, backend)
            check(coordinator.subjectMaskFailure == nil, "a new detection clears the last message")
            backend.detections.last!.finish.resume(throwing: error)
            wait("\(expected) is reported") { coordinator.subjectMaskFailure == expected }
            check(layers(coordinator).isEmpty && steps(coordinator) == 0 && coordinator.canSelectSubject, "\(expected) writes nothing")
        }
        coordinator.selectWorkspaceTool(.spotHeal)
        coordinator.selectWorkspaceTool(.localMasks)
        check(coordinator.subjectMaskFailure == nil, "the message is gone after leaving the tool")

        let large = LocalMaskRaster(width: 1, height: 1, data: String(repeating: "A", count: LocalMaskLimits.maxTotalRasterDataLength / 3))!
        for _ in 0..<3 { addSubject(coordinator, backend, raster: large) }
        start(coordinator, backend)
        backend.detections.last!.finish.resume(returning: detected)
        wait("a mask beyond the total size is refused") { coordinator.subjectMaskFailure == .stackFull }
        check(layers(coordinator).count == 3, "a refused mask leaves the others alone")

        coordinator.workingSettings.localMaskSettings = .init(layers: (0..<LocalMaskLimits.maxLayers).map {
            LocalMaskLayer(id: "m\($0)", components: [.init(id: "c\($0)", payload: .linear(.init()))])
        })
        check(!coordinator.canSelectSubject, "no detection starts when no layer can be added")
    }

    static func testLensNotice() {
        let (coordinator, backend) = session()
        addSubject(coordinator, backend)
        coordinator.settings.lensCorrection = LensCorrectionSettings(vignetting: true)
        check(coordinator.subjectMaskFailure == nil, "vignetting does not move the picture")
        coordinator.settings.lensCorrection = LensCorrectionSettings(distortion: true)
        check(coordinator.subjectMaskFailure == .outdated, "turning on distortion correction asks for a new selection")
        backend.isRawSource = false
        backend.isRasterSource = true
        backend.sourceIsHDR = true
        check(coordinator.subjectMaskFailure == nil, "an HDR picture has no distortion correction to compare")
        backend.sourceIsHDR = false
        addSubject(coordinator, backend)
        check(coordinator.subjectMaskFailure == nil, "a new selection with the current lens settings clears the notice")
    }

    static func testStrokes() {
        let (coordinator, backend) = session()
        addSubject(coordinator, backend)
        let layerID = coordinator.selectedMaskLayerID!, image = layers(coordinator)[0].components[0]

        func stroke(erase: Bool, points: Int = 3, x: Double) {
            coordinator.maskBrushErase = erase
            guard var stroke = coordinator.beginImageMaskStroke(layerID: layerID, at: .init(x: x, y: 0)) else {
                return check(false, "a stroke starts")
            }
            coordinator.setSliderEditing(true)
            coordinator.applyImageMaskStroke(stroke)
            for index in 1..<points {
                stroke.extend(to: .init(x: x, y: Double(index) / Double(points)))
                coordinator.applyImageMaskStroke(stroke)
            }
            let live = layers(coordinator)
            coordinator.setSliderEditing(false)
            check(layers(coordinator) == live, "what is drawn while painting is what stays")
        }
        func brush(_ index: Int) -> LocalMaskComponent { layers(coordinator)[0].components[index] }

        let start = steps(coordinator)
        stroke(erase: false, x: 0.2)
        check(steps(coordinator) == start + 1 && brush(1).op == .add && brush(1).brush.strokes.map(\.points.count) == [3],
              "painting on an image mask adds one stroke and one undo step")
        stroke(erase: true, x: 0.2)
        check(brush(2).op == .subtract && brush(2).brush.strokes.count == 1, "erasing goes to a subtracting brush")
        stroke(erase: false, x: 0.2)
        check(brush(1).brush.strokes.count == 2 && brush(2).brush.strokes.map(\.erase) == [false, true],
              "painting over an erased place brings it back")
        check(brush(0) == image && layers(coordinator)[0].components.count == 3 && coordinator.selectedMaskComponentID == image.id,
              "strokes leave the detected mask and the selection alone")
        coordinator.undoEditorDraft()
        coordinator.undoEditorDraft()
        coordinator.undoEditorDraft()
        check(layers(coordinator)[0].components == [image], "each stroke is undone on its own")

        coordinator.workingSettings.localMaskSettings.layers[0].inverted = true
        stroke(erase: true, x: 0.4)
        check(brush(1).op == .add, "erasing on an inverted layer selects more before the inversion")
        coordinator.undoEditorDraft()

        coordinator.geometryGrid.toggle()
        let before = coordinator.workspaceDraft
        coordinator.maskBrushErase = false
        let cancelled = coordinator.beginImageMaskStroke(layerID: layerID, at: .init(x: 0.5, y: 0.5))!
        coordinator.setSliderEditing(true)
        coordinator.applyImageMaskStroke(cancelled)
        coordinator.discardCanvasInteraction(restoring: before)
        check(coordinator.workspaceDraft == before && before?.canRedo == true
              && !coordinator.isAdjustingSlider, "a stroke interrupted by a second finger leaves the undo and redo steps as they were")

        let line = LocalMaskBrushStroke(points: [.init(x: 0, y: 0), .init(x: 1, y: 1)])
        let full = LocalMaskBrush(strokes: Array(repeating: line, count: LocalMaskLimits.maxStrokesPerBrush))
        coordinator.workingSettings.localMaskSettings.layers[0].components += (1..<LocalMaskLimits.maxComponentsPerLayer).map {
            LocalMaskComponent(id: "full\($0)", payload: .brush(full))
        }
        check(coordinator.beginImageMaskStroke(layerID: layerID, at: .init(x: 0.5, y: 0.5)) == nil, "no stroke starts at the limit")
    }

    static func testMaskAreaDisplay() {
        let (coordinator, backend) = session()
        addSubject(coordinator, backend)
        let masks = layers(coordinator)
        coordinator.selectedMaskLayerID = masks[0].id
        check(coordinator.maskOverlayLayerID == masks[0].id, "the mask area shows the selected layer, so erasing is not hidden by another layer")
        coordinator.maskOverlaySelectedLayerOnly = false
        check(coordinator.maskOverlayLayerID == nil, "the menu can still show every layer")
        coordinator.maskOverlaySelectedLayerOnly = true
        coordinator.selectedMaskLayerID = "removed"
        check(coordinator.maskOverlayLayerID == nil, "a layer that is gone is not asked for")
        coordinator.selectedMaskLayerID = masks[0].id
        coordinator.maskOverlayVisible = false
        check(layers(coordinator) == masks, "hiding the mask area keeps every layer enabled")
        coordinator.workingSettings.localMaskSettings.layers[0].enabled = false
        check(!coordinator.maskOverlayVisible, "disabling a layer does not touch the mask area display")
        backend.sourceRevision = UUID()
        coordinator.resetForNewSource()
        coordinator.selectWorkspaceTool(.localMasks)
        check(coordinator.maskOverlayVisible, "the mask area shows again on the next photo")
    }
}
