import CoreGraphics
import Foundation
import RawLabKit
import SwiftUI

/// iOS 端「选择物体」协调器契约测试：识别替身代替 Core ML，不依赖 RawLabNative 与真机 GPU。
private final class FakeIOSObjectCore: ObjectMaskCore, @unchecked Sendable {
    final class Gate: @unchecked Sendable {
        private let lock = NSLock()
        private var hit = false
        private let sem = DispatchSemaphore(value: 0)

        var isEntered: Bool { lock.withLock { hit } }

        fileprivate func enterAndWait() {
            lock.withLock { hit = true }
            _ = sem.wait(timeout: .now() + 5)
        }

        func release() { sem.signal() }
    }

    private let lock = NSLock()
    private var log: [String] = []
    private var gates: [String: Gate] = [:]
    private var asked: [ObjectPrompt] = []
    private var width = 64
    private var height = 64
    var fineEdge = true
    var failure: ObjectMaskFailure?
    var directory: () throws -> URL = { URL(fileURLWithPath: "/fake-model") }

    var calls: [String] { lock.withLock { log } }
    var prompts: [ObjectPrompt] { lock.withLock { asked } }

    /// 阻塞下一次 `name`：返回 `Gate`，测试等 `gate.isEntered` 后调 `gate.release()` 放行。
    func hold(_ name: String) -> Gate {
        let gate = Gate()
        lock.withLock { gates[name] = gate }
        return gate
    }

    private func note(_ name: String) {
        let gate: Gate? = lock.withLock {
            log.append(name)
            return gates.removeValue(forKey: name)
        }
        gate?.enterAndWait()
    }

    func modelDirectory() throws -> URL {
        if failure == .modelMissing { throw ObjectMaskFailure.modelMissing }
        return try directory()
    }

    func open(_ image: CGImage, modelDirectory: URL, request: SubjectMaskRequest) throws {
        note("open")
        try request.checkCancellation()
        if let failure { throw failure }
        lock.withLock {
            width = max(1, image.width)
            height = max(1, image.height)
        }
    }

    func select(_ prompt: ObjectPrompt, request: SubjectMaskRequest) throws -> ObjectSelection? {
        try answer(prompt, name: "select", request: request, fine: false)
    }

    func refine(_ prompt: ObjectPrompt, freePixels: Int, freeCharacters: Int, request: SubjectMaskRequest) throws -> ObjectSelection? {
        try answer(prompt, name: "refine", request: request, fine: fineEdge)
    }

    func idle() { note("idle") }
    func close() { note("close") }

    private func answer(_ prompt: ObjectPrompt, name: String, request: SubjectMaskRequest, fine: Bool) throws -> ObjectSelection? {
        lock.withLock { asked.append(prompt) }
        note(name)
        try request.checkCancellation()
        if let failure { throw failure }
        let hitsBright: Bool
        if let box = prompt.box {
            hitsBright = box.midX < 0.6 && box.midY < 0.6
        } else if let first = prompt.points.first {
            hitsBright = first.x < 0.6 && first.y < 0.6
        } else {
            hitsBright = false
        }
        guard hitsBright else { return nil }
        let ptTag = prompt.points.first.map { String(format: "%.2f", $0.x) } ?? "none"
        let tag = "\(prompt.box.map { String(format: "%.2f", $0.minX) } ?? "pt")-\(prompt.points.count)-\(ptTag)-\(fine ? "f" : "c")"
        let raster = LocalMaskRaster(width: 2, height: 2, data: "eNpj+N/gAAAEQQHA", source: "fake/\(tag)")!
        return ObjectSelection(raster: raster, coverage: Data(repeating: 255, count: 4), hasFineEdge: fine)
    }
}

@MainActor
enum ObjectMaskChecks {
    private static let brightBox = CGRect(x: 0.1, y: 0.1, width: 0.35, height: 0.35)
    private static let secondBox = CGRect(x: 0.15, y: 0.15, width: 0.35, height: 0.35)

    static func run() {
        testFlowC7OrderAndDoneDuringRefining()
        testCancelLeavesDraftAndHistoryEqual()
        testStepBackUndoRedoAndC13LayerSelection()
        testLateResultsAndSettingsChanges()
        testEveryWayOfLeaving()
        testBackgroundPhasesAndDownloadAutoResume()
        testMemoryWarningAndNoRoomAtDone()
        testDetailRestoreAfterObjectSessionOpen()
        testPanTipLifecycleAndEditIsolation()
        print("PASS: iOS Select Object coordinator lifecycle, C7/C13, background, memory, pan tip, and leaving")
    }

    private static func makeTestImage(width: Int = 64, height: Int = 48) -> CGImage {
        let ctx = CGContext(
            data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width * 4,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue
        )!
        return ctx.makeImage()!
    }

    private static func session(supported: Bool = true) -> (EditorCoordinator, MockCoordinatorBackend, FakeIOSObjectCore) {
        let backend = MockCoordinatorBackend()
        let core = FakeIOSObjectCore()
        backend.objectCore = supported ? core : nil
        backend.objectPictureImage = makeTestImage()
        let dir = FileManager.default.temporaryDirectory.appendingPathComponent("coord-object-mask-\(UUID().uuidString)")
        let coordinator = EditorCoordinator(backend: backend, draftStoreProvider: { EditorToolDraftStore(directory: dir) })
        coordinator.selectWorkspaceTool(.localMasks)
        return (coordinator, backend, core)
    }

    private static func wait(_ message: String, timeout: TimeInterval = 5, _ condition: () -> Bool) {
        let deadline = Date().addingTimeInterval(timeout)
        var ok = condition()
        while !ok, Date() < deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
            ok = condition()
        }
        check(ok, message)
    }

    private static func settle(_ seconds: TimeInterval = 0.25) {
        RunLoop.main.run(until: Date().addingTimeInterval(seconds))
    }

    private static func layers(_ coordinator: EditorCoordinator) -> [LocalMaskLayer] {
        coordinator.workingSettings.localMaskSettings.layers
    }

    private static func steps(_ coordinator: EditorCoordinator) -> Int {
        coordinator.workspaceDraft?.undoSteps.count ?? -1
    }

    private static func linearLayer(id: String = "old-linear") -> LocalMaskLayer {
        LocalMaskLayer(id: id, name: "Linear", components: [.init(id: "\(id)-c", payload: .linear(.init()))])
    }

    // MARK: - 1. Done during refining writes once, waits for slider/sheet, and obeys C7 selection-before-write order

    private static func testFlowC7OrderAndDoneDuringRefining() {
        let (coordinator, backend, core) = session()
        defer { _ = (backend, core) }
        coordinator.workingSettings.localMaskSettings = .init(layers: [linearLayer()])
        coordinator.selectedMaskLayerID = "old-linear"
        coordinator.selectedMaskComponentID = "old-linear-c"

        // Observe exact selectedMaskLayerID at the synchronous Observation instant workingSettings.localMaskSettings mutates (C7 order).
        var selectedAtSettingsWrite: String?
        var toolOpenAtSettingsWrite: Bool?
        func armSettingsWriteProbe() {
            withObservationTracking {
                _ = coordinator.workingSettings.localMaskSettings
            } onChange: {
                MainActor.assumeIsolated {
                    selectedAtSettingsWrite = coordinator.selectedMaskLayerID
                    toolOpenAtSettingsWrite = coordinator.objectSelect.state.isOpen
                }
            }
        }

        coordinator.selectObject()
        check(coordinator.objectSelect.state.isOpen && !coordinator.canSelectSubject && !coordinator.canSelectObject,
              "opening Select Object disables both Select Subject and Select Object")
        // While open with no selection yet, temporary overlay clears old layer area.
        check(backend.objectOverlayCalls.last?.settings == nil, "open tool clears old layer area before first selection")

        wait("object session ready") { coordinator.objectSelect.hint == .draw }
        let refineGate = core.hold("refine")
        coordinator.changeObjectSelect { $0.draw(brightBox) }
        wait("coarse selection arrives") { coordinator.objectSelect.state.selection != nil }
        check(backend.objectOverlayCalls.last?.fineEdge == false && backend.objectOverlayCalls.last?.settings != nil,
              "coarse selection requests 1024 temporary overlay")

        wait("refine starts after 0.3s settle") { refineGate.isEntered }
        coordinator.finishObjectSelect()
        coordinator.finishObjectSelect()
        check(coordinator.objectSelect.hint == .refining, "Done during refining waits for clean edge")

        // Hold slider interaction while refine finishes: writing waits so slider and mask stay separate undo steps.
        coordinator.setSliderEditing(true)
        coordinator.workingSettings.localMaskSettings.layers[0].amount = 65
        refineGate.release()
        settle(0.25)
        check(layers(coordinator).count == 1 && coordinator.objectSelect.state.isOpen,
              "finished object waits while slider is dragging")

        let stepsAfterSlider: Int = {
            coordinator.setSliderEditing(false)
            let count = steps(coordinator)
            armSettingsWriteProbe()
            return count
        }()
        wait("object layer written once after slider release") { !coordinator.objectSelect.state.isOpen && layers(coordinator).count == 2 }
        let newLayer = layers(coordinator)[1]
        check(newLayer.name == L10n.text("物体") && coordinator.selectedMaskLayerID == newLayer.id,
              "Done writes exactly one 物体 layer and selects it")
        check(selectedAtSettingsWrite == newLayer.id && toolOpenAtSettingsWrite == false,
              "C7: selectedMaskLayerID and tool close happen BEFORE workingSettings is written so old layer never flashes")
        check(steps(coordinator) == stepsAfterSlider + 1, "Done adds exactly one undo step")
        if case .raster(let raster)? = newLayer.components.first?.payload {
            check(raster.source?.hasSuffix(";lens=off") == true, "written object layer records lens mark")
        } else {
            check(false, "written object layer holds raster component")
        }
        wait("core session idles after Done") { core.calls.last == "idle" }

        // A3: Done must wait while a finger is resting on the photo (even before moving past slop) or dragging a box.
        let (touchCoord, touchBackend, touchCore) = session()
        defer { _ = (touchBackend, touchCore) }
        touchCoord.selectObject()
        wait("touch guard ready") { touchCoord.objectSelect.hint == .draw }
        let touchRefineGate = touchCore.hold("refine")
        touchCoord.changeObjectSelect { $0.draw(brightBox) }
        wait("touch guard refine entered") { touchRefineGate.isEntered }
        touchCoord.finishObjectSelect()
        touchCoord.objectSelect.fingerDown = true
        touchRefineGate.release()
        settle(0.25)
        check(!touchCoord.canWriteDetectedMask && layers(touchCoord).isEmpty && touchCoord.objectSelect.state.isOpen,
              "A3: Done waits while a finger is resting on the photo")
        // Lifted finger registers a correction tap, taking Done back before fingerDown clears.
        touchCoord.changeObjectSelect { $0.click(x: 0.28, y: 0.28) }
        touchCoord.objectSelect.fingerDown = false
        settle(0.25)
        check(layers(touchCoord).isEmpty && touchCoord.objectSelect.state.isOpen,
              "A3: correction tap after Done takes Done back instead of writing under the finger")
        // Now Done again while fingerDown is true, then finger cancels (no prompt change): writes once after lift.
        wait("touch guard re-refined") { touchCoord.objectSelect.state.selection?.hasFineEdge == true }
        touchCoord.objectSelect.fingerDown = true
        touchCoord.finishObjectSelect()
        settle(0.25)
        check(layers(touchCoord).isEmpty && touchCoord.objectSelect.state.isOpen,
              "A3: Done waits while finger is down even when edge is already refined")
        touchCoord.objectSelect.fingerDown = false
        wait("A3: Done writes once finger lifts without correction") {
            !touchCoord.objectSelect.state.isOpen && layers(touchCoord).count == 1
        }

        // Verify C7 order on Select Subject too.
        selectedAtSettingsWrite = nil
        armSettingsWriteProbe()
        coordinator.selectSubject()
        wait("subject started") { backend.detections.count == 1 }
        backend.detections[0].finish.resume(returning: LocalMaskRaster(width: 1, height: 1, data: "eA==", source: "subj/1")!)
        wait("subject written") { layers(coordinator).count == 3 }
        check(selectedAtSettingsWrite == layers(coordinator)[2].id,
              "C7: Select Subject also selects new layer before writing workingSettings")
    }

    // MARK: - 2. Cancel leaves draft & history byte-for-byte equal; first cancel drops active drag only

    private static func testCancelLeavesDraftAndHistoryEqual() {
        let (coordinator, backend, core) = session()
        defer { _ = (backend, core) }
        coordinator.workingSettings.localMaskSettings = .init(layers: [linearLayer()])
        let draftBefore = coordinator.workspaceDraft
        let settingsBefore = coordinator.workingSettings
        let stepsBefore = steps(coordinator)

        coordinator.selectObject()
        wait("ready") { coordinator.objectSelect.hint == .draw }
        coordinator.changeObjectSelect { $0.click(x: 0.25, y: 0.25) }
        wait("selection") { coordinator.objectSelect.state.selection != nil }

        // Active drag: first cancel only clears the drag, keeping tool and prompt intact.
        coordinator.objectSelect.drag = .init(start: .zero, end: CGPoint(x: 40, y: 40), moved: true)
        coordinator.cancelObjectSelect()
        check(coordinator.objectSelect.drag == nil && coordinator.objectSelect.state.isOpen && coordinator.objectSelect.state.canStepBack,
              "first cancel while dragging only cancels the drag")

        // Second cancel closes the tool without touching workingSettings or undo history.
        coordinator.cancelObjectSelect()
        settle(0.15)
        check(!coordinator.objectSelect.state.isOpen
              && coordinator.workingSettings == settingsBefore
              && coordinator.workspaceDraft == draftBefore
              && steps(coordinator) == stepsBefore,
              "Cancel leaves draft and undo history completely unchanged")
    }

    // MARK: - 3. Step back priority, Undo/Redo C13 layer selection vs external/agent edit

    private static func testStepBackUndoRedoAndC13LayerSelection() {
        let (coordinator, backend, core) = session()
        defer { _ = (backend, core) }
        coordinator.workingSettings.localMaskSettings = .init(layers: [linearLayer()])
        let initialUndoSteps = steps(coordinator)

        coordinator.selectObject()
        wait("ready") { coordinator.objectSelect.hint == .draw }
        check(coordinator.canUndoEditorDraft == (initialUndoSteps > 0), "canUndoEditorDraft reflects draft when tool has no steps")

        // Draw box, add point, draw new box -> stepBack via undoEditorDraft restores old box + point!
        coordinator.changeObjectSelect { $0.draw(brightBox) }
        wait("box selected") { coordinator.objectSelect.state.selection != nil }
        coordinator.changeObjectSelect { $0.click(x: 0.3, y: 0.3) }
        check(coordinator.objectSelect.state.prompt.points.count == 1 && coordinator.canUndoEditorDraft,
              "adding a point enables undoEditorDraft")
        coordinator.changeObjectSelect { $0.draw(secondBox) }
        check(coordinator.objectSelect.state.prompt.box == secondBox && coordinator.objectSelect.state.prompt.points.isEmpty,
              "drawing a new box replaces prompt")

        coordinator.undoEditorDraft()
        check(coordinator.objectSelect.state.prompt.box == brightBox
              && coordinator.objectSelect.state.prompt.points.count == 1
              && steps(coordinator) == initialUndoSteps,
              "undoEditorDraft steps back inside Select Object first and restores previous box and points")

        // Finish writing object layer, then verify Undo & Redo select the restored layer (C13), while non-undo edit does NOT.
        coordinator.finishObjectSelect()
        wait("written") { !coordinator.objectSelect.state.isOpen && layers(coordinator).count == 2 }
        let objectLayerID = layers(coordinator)[1].id
        check(coordinator.selectedMaskLayerID == objectLayerID, "new object layer is selected")

        // Select layer 0, undo object layer, then redo -> redo must select restored objectLayerID!
        coordinator.undoEditorDraft()
        check(layers(coordinator).count == 1 && coordinator.selectedMaskLayerID == "old-linear", "undo removes object layer")
        coordinator.redoEditorDraft()
        check(layers(coordinator).count == 2 && coordinator.selectedMaskLayerID == objectLayerID,
              "C13: redo selects the mask layer that came back")

        // Keep layer 0 selected, simulate external/agent settings replacement adding a layer -> selection stays on layer 0!
        coordinator.selectedMaskLayerID = "old-linear"
        var agentEdited = coordinator.workingSettings
        agentEdited.localMaskSettings.layers.append(linearLayer(id: "agent-added"))
        coordinator.workingSettings = agentEdited
        coordinator.syncLocalWorkspaceSelectionFromSettings()
        check(coordinator.selectedMaskLayerID == "old-linear",
              "C13: non-undo/redo edits do not move selectedMaskLayerID to newly added layer")
        _ = core
    }

    // MARK: - 4. Late results dropped across step-back/new-point, lens/X3F change (C3), and error reopen

    private static func testLateResultsAndSettingsChanges() {
        let (coordinator, backend, core) = session()
        defer { _ = (backend, core) }
        coordinator.selectObject()
        wait("ready") { coordinator.objectSelect.hint == .draw }

        // 1. Box -> point A (held in select) -> step back -> point B -> point A finishes late: point B wins.
        coordinator.changeObjectSelect { $0.draw(brightBox) }
        wait("box") { coordinator.objectSelect.state.selection != nil }
        let selGate = core.hold("select")
        coordinator.changeObjectSelect { $0.click(x: 0.2, y: 0.2) }
        wait("point A in select") { selGate.isEntered }
        coordinator.stepBackObjectSelect()
        coordinator.changeObjectSelect { $0.click(x: 0.35, y: 0.35) }
        selGate.release()
        wait("point B finishes") {
            coordinator.objectSelect.state.selection?.raster.source?.contains("-1-0.35-c") == true && !coordinator.objectSelect.state.isFinding
        }
        check(coordinator.objectSelect.state.prompt.points == [ObjectPrompt.Point(x: 0.35, y: 0.35, add: false)],
              "late result from stepped-back point A does not overwrite point B")

        // 2. Lens distortion change (C3) resets selection with .photoChanged notice and drops in-flight work.
        coordinator.settings.lensCorrection = LensCorrectionSettings(distortion: true)
        check(coordinator.objectSelect.hint == .notice(.photoChanged) && coordinator.objectSelect.state.selection == nil,
              "C3: changing lens distortion resets selection and shows photoChanged notice")
        wait("reopened for new lens") { core.calls.filter { $0 == "open" }.count == 2 }

        // 3. X3F mode change on X3F source also triggers photoChanged (C3).
        backend.isX3fSource = true
        coordinator.updateObjectSelectPhoto()
        wait("reopened for X3F source") { core.calls.filter { $0 == "open" }.count == 3 }
        coordinator.changeObjectSelect { $0.draw(brightBox) }
        wait("x3f box") { coordinator.objectSelect.state.selection != nil }
        coordinator.settings.x3fMode = coordinator.settings.x3fMode == .normal ? .legacy : .normal
        check(coordinator.objectSelect.hint == .notice(.photoChanged) && coordinator.objectSelect.state.selection == nil,
              "C3: changing X3F mode resets selection with photoChanged notice")
    }

    // MARK: - 5. Every way of leaving (all ways from ImageMaskChecks) drops late results and writes nothing

    private static func testEveryWayOfLeaving() {
        let ways: [(String, (EditorCoordinator, MockCoordinatorBackend) -> Void)] = [
            ("cancel", { c, _ in c.cancelObjectSelect() }),
            ("unhandled photo revision change", { c, b in b.sourceRevision = UUID(); c.updateObjectSelectPhoto() }),
            ("resetForNewSource", { c, b in
                b.sourceRevision = UUID()
                c.resetForNewSource()
                c.selectWorkspaceTool(.localMasks)
            }),
            ("switching workspace tool to spotHeal", { c, _ in
                c.selectWorkspaceTool(.spotHeal)
                c.selectWorkspaceTool(.localMasks)
            }),
            ("requestToolWorkspaceExit", { c, _ in c.requestToolWorkspaceExit() }),
            ("cancelEditorDraft", { c, _ in
                c.cancelEditorDraft()
                c.selectWorkspaceTool(.localMasks)
            }),
            ("applyEditorDraft", { c, _ in
                c.workingSettings.localMaskSettings = .init(layers: [linearLayer()])
                c.applyEditorDraft()
                c.settings.localMaskSettings = .init()
                c.selectWorkspaceTool(.localMasks)
            }),
            ("switching to HDR editing", { c, _ in
                c.settings.hdr = HDRSettings()
                c.normalizeHDRNavigation(isHDREditing: true)
            }),
        ]

        for (label, leave) in ways {
            let (coordinator, backend, core) = session()
            defer { _ = (backend, core) }
            coordinator.selectObject()
            wait("ready for \(label)") { coordinator.objectSelect.hint == .draw }
            let refGate = core.hold("refine")
            coordinator.changeObjectSelect { $0.draw(brightBox) }
            wait("refine entered for \(label)") { refGate.isEntered }
            coordinator.finishObjectSelect()

            leave(coordinator, backend)
            let snap = coordinator.workingSettings
            let stepCount = steps(coordinator)
            refGate.release()
            settle(0.25)

            check(coordinator.workingSettings == snap && steps(coordinator) == stepCount,
                  "leaving via \(label) while Done waits for refine never writes a late layer")
            if label != "unhandled photo revision change" {
                check(!coordinator.objectSelect.state.isOpen, "\(label) closes Select Object")
            }
        }
    }

    // MARK: - 6. Background in each phase (.inactive no-op, .background suspend, .active resume + partial download resume)

    private static func testBackgroundPhasesAndDownloadAutoResume() {
        // Phase A: preparing, draw, finding, refining -> background suspends GPU work, active resumes & next tap works!
        let (coordinator, backend, core) = session()
        defer { _ = (backend, core) }
        coordinator.selectObject()
        wait("ready") { coordinator.objectSelect.hint == .draw }
        coordinator.changeObjectSelect { $0.draw(brightBox) }
        wait("selected") { coordinator.objectSelect.state.selection != nil }

        // .inactive must NOT suspend or lose prompt.
        let callsBeforeInactive = core.calls
        coordinator.handleScenePhaseChange(.inactive)
        check(core.calls == callsBeforeInactive && coordinator.objectSelect.state.prompt.box == brightBox,
              ".inactive does nothing to Select Object")

        // .background when session == .ready cancels GPU work and idles session while keeping steps and selection.
        coordinator.handleScenePhaseChange(.background)
        wait("background idles ready core session") { core.calls.last == "idle" }
        check(coordinator.objectSelect.state.isOpen && coordinator.objectSelect.state.prompt.box == brightBox,
              ".background preserves open tool and prompt steps without running GPU")

        // .active resumes immediately and next tap works cleanly.
        coordinator.handleScenePhaseChange(.active)
        coordinator.changeObjectSelect { $0.click(x: 0.3, y: 0.3) }
        wait("tap after background works") { coordinator.objectSelect.state.prompt.points.count == 1 && !coordinator.objectSelect.state.isFinding }

        // .background during .opening (preparing) closes half-opened session and .active reopens it cleanly.
        let (prepCoord, prepBackend, prepCore) = session()
        defer { _ = (prepBackend, prepCore) }
        let openGate = prepCore.hold("open")
        prepCoord.selectObject()
        wait("preparing enters open") { openGate.isEntered }
        prepCoord.handleScenePhaseChange(.background)
        openGate.release()
        wait("background during preparing closes core") { prepCore.calls.last == "close" }
        prepCoord.handleScenePhaseChange(.active)
        wait("active after preparing background reopens session") {
            prepCore.calls.filter { $0 == "open" }.count == 2 && prepCoord.objectSelect.hint == .draw
        }

        // Incoming photo from Files/share closes tool while in background: .active must clear suspended so reopening works.
        let (shareCoord, shareBackend, shareCore) = session()
        defer { _ = (shareBackend, shareCore) }
        shareCoord.selectObject()
        wait("share ready") { shareCoord.objectSelect.hint == .draw }
        let opensBeforeBg = shareCore.calls.filter { $0 == "open" }.count
        shareCoord.handleScenePhaseChange(.background)
        wait("share background idles core") { shareCore.calls.last == "idle" }
        shareBackend.sourceRevision = UUID()
        shareCoord.resetForNewSource() // mimics incoming photo closing the tool while backgrounded
        check(!shareCoord.objectSelect.state.isOpen, "incoming photo closes tool while in background")
        shareCoord.handleScenePhaseChange(.inactive)
        shareCoord.handleScenePhaseChange(.active)
        shareCoord.selectWorkspaceTool(.localMasks)
        shareCoord.selectObject()
        wait("reopened after background-close opens core once more") {
            shareCore.calls.filter { $0 == "open" }.count == opensBeforeBg + 1
                && shareCoord.objectSelect.hint == .draw
        }
        shareCoord.changeObjectSelect { $0.draw(brightBox) }
        wait("box drawn after background-close produces a selection") {
            shareCoord.objectSelect.state.selection != nil
        }

        // Phase B: Download interrupted by .background auto-resumes on .active unless user cancelled.
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("obj-dl-\(UUID().uuidString)", isDirectory: true)
        let manifest = Data("{\"version\":1}\n".utf8)
        let manifestHex = "7b809702ab6e3f5206b5c1c9716b5145a55c78a7f144b9a8414585c00201f98e"
        let desc = AIModelPackageDescriptor(
            platform: "object-mask-coreml",
            url: "http://127.0.0.1:9/unreachable.tar.gz",
            archiveName: "m.tar.gz",
            archiveSha256: manifestHex,
            archiveBytes: 1024,
            manifestSha256: manifestHex,
            unpackedBytes: UInt64(manifest.count),
            entries: [AIModelArchiveEntry(path: "manifest.json", kind: .file, bytes: UInt64(manifest.count), sha256: manifestHex)]
        )
        let store = AIModelPackageStore(storageRoot: tempDir, descriptor: desc, allowLoopbackHTTP: true, resumePartialDownloads: true)
        let pkg = ObjectMaskModelPackage(manager: AIModelPackageManager(store: store, isRuntimeSupported: { true }))
        let (dlCoord, dlBackend, dlCore) = session()
        defer { _ = (dlBackend, dlCore) }
        dlCore.failure = .modelMissing
        dlCoord.configureObjectSelectForTesting(package: { pkg }, core: { _ in dlCore })
        dlCoord.selectObject()
        wait("missing model prompt") { dlCoord.objectSelect.hint == .modelMissing }

        // Metered network requires two taps before starting download.
        dlCoord.downloadObjectSelectModel(isExpensiveNetwork: true)
        check(dlCoord.objectSelect.meteredNetworkPromptPending && !dlCoord.objectSelect.downloadRequestedByUser,
              "first tap on expensive network shows metered notice without downloading")
        dlCoord.downloadObjectSelectModel(isExpensiveNetwork: true)
        check(!dlCoord.objectSelect.meteredNetworkPromptPending && dlCoord.objectSelect.downloadRequestedByUser,
              "second tap on expensive network starts download")

        dlCoord.handleScenePhaseChange(.background)
        check(dlCoord.objectSelect.resumeDownloadOnActive, "background marks active download for auto-resume")
        settle(0.1)
        dlCoord.handleScenePhaseChange(.active)
        check(!dlCoord.objectSelect.resumeDownloadOnActive && dlCoord.objectSelect.downloadRequestedByUser,
              "returning to .active resumes interrupted download automatically")

        // User cancel prevents auto-resume on next .background -> .active.
        dlCoord.cancelObjectSelect()
        check(!dlCoord.objectSelect.downloadRequestedByUser, "user cancel clears auto-resume flag")
        try? FileManager.default.removeItem(at: tempDir)
    }

    // MARK: - 7. Memory warning re-requests 2048/1024 area; no room at Done keeps tool and selection

    private static func testMemoryWarningAndNoRoomAtDone() {
        let (coordinator, backend, core) = session()
        defer { _ = (backend, core) }
        coordinator.selectObject()
        wait("ready") { coordinator.objectSelect.hint == .draw }
        coordinator.changeObjectSelect { $0.draw(brightBox) }
        wait("fine refine finishes") { coordinator.objectSelect.state.selection?.hasFineEdge == true }
        check(backend.objectOverlayCalls.last?.fineEdge == true, "fine edge requests 2048 overlay")

        let overlayCountBeforeWarning = backend.objectOverlayCalls.count
        coordinator.handleObjectSelectMemoryWarning()
        settle(0.1)
        check(coordinator.objectSelect.state.isOpen
              && coordinator.objectSelect.state.selection != nil
              && backend.objectOverlayCalls.count > overlayCountBeforeWarning
              && backend.objectOverlayCalls.last?.settings != nil,
              "memory warning suspends/resumes and re-requests overlay area after cache eviction")

        // Fill stack to maxLayers - 1, then fill remaining layer before Done so Done hits stackFull: tool & selection stay!
        coordinator.workingSettings.localMaskSettings = .init(layers: (0..<LocalMaskLimits.maxLayers).map {
            linearLayer(id: "full-\($0)")
        })
        coordinator.finishObjectSelect()
        check(coordinator.objectSelect.state.isOpen
              && coordinator.objectSelect.state.selection != nil
              && coordinator.objectSelect.hint == .notice(.stackFull),
              "no room at Done keeps tool open, preserves selection, and reports stackFull")

        // B5: Memory warning in the background must NOT trigger GPU work (open/refine/close), and pending Done survives to .active.
        let (bgMemCoord, bgMemBackend, bgMemCore) = session()
        defer { _ = (bgMemBackend, bgMemCore) }
        bgMemCoord.selectObject()
        wait("bgMem ready") { bgMemCoord.objectSelect.hint == .draw }
        let bgRefGate = bgMemCore.hold("refine")
        bgMemCoord.changeObjectSelect { $0.draw(brightBox) }
        wait("bgMem refine entered") { bgRefGate.isEntered }
        bgMemCoord.finishObjectSelect()
        bgMemCoord.handleScenePhaseChange(.background)
        bgRefGate.release()
        wait("bgMem background idles core") { bgMemCore.calls.last == "idle" }
        let callsInBgBeforeWarn = bgMemCore.calls
        bgMemCoord.handleObjectSelectMemoryWarning()
        settle(0.15)
        check(bgMemCore.calls == callsInBgBeforeWarn,
              "B5: memory warning in background performs zero GPU/core work")
        bgMemCoord.handleScenePhaseChange(.active)
        wait("B5: pending Done survives background memory warning and writes once on active") {
            !bgMemCoord.objectSelect.state.isOpen && layers(bgMemCoord).count == 1
        }

        // Closed tool + memory warning releases session cleanly.
        coordinator.cancelObjectSelect()
        coordinator.handleObjectSelectMemoryWarning()
        wait("closed tool memory warning closes session") { core.calls.last == "close" }

        // Step 7: Normal mask overlay area restoration after Cancel & Done when maskOverlayVisible is ON vs OFF.
        let (ovCoord, ovBackend, ovCore) = session()
        defer { _ = (ovBackend, ovCore) }
        ovCoord.workingSettings.localMaskSettings = .init(layers: [linearLayer(id: "base-linear")])
        ovCoord.selectedMaskLayerID = "base-linear"
        ovCoord.maskOverlayVisible = true

        ovCoord.selectObject()
        check(ovBackend.objectOverlayCalls.last?.settings == nil, "opening Select Object hides base-linear overlay")
        wait("ov ready") { ovCoord.objectSelect.hint == .draw }
        ovCoord.changeObjectSelect { $0.draw(brightBox) }
        wait("ov fine") { ovCoord.objectSelect.state.selection?.hasFineEdge == true }
        check(ovBackend.objectOverlayCalls.last?.layerID == "object-select-preview" && ovBackend.objectOverlayCalls.last?.fineEdge == true,
              "temporary object overlay uses single preview layer at 2048 fine edge")

        // Cancel restores base-linear normal area immediately when maskOverlayVisible == true!
        ovCoord.cancelObjectSelect()
        check(ovBackend.objectOverlayCalls.last?.layerID == "base-linear" && ovBackend.objectOverlayCalls.last?.settings?.localMaskSettings.layers.count == 1,
              "Cancel restores normal mask overlay area when 蒙版叠加 is enabled")

        // Done transitions directly from temporary object preview to new object layer WITHOUT ever flashing base-linear!
        ovCoord.selectObject()
        wait("ov ready 2") { ovCoord.objectSelect.hint == .draw }
        ovCoord.changeObjectSelect { $0.draw(brightBox) }
        wait("ov fine 2") { ovCoord.objectSelect.state.selection?.hasFineEdge == true }
        let beforeDoneIdx = ovBackend.objectOverlayCalls.count
        ovCoord.finishObjectSelect()
        wait("ov done") { !ovCoord.objectSelect.state.isOpen && layers(ovCoord).count == 2 }
        let doneCalls = Array(ovBackend.objectOverlayCalls.dropFirst(beforeDoneIdx))
        let newObjID = layers(ovCoord)[1].id
        check(!doneCalls.contains(where: { $0.layerID == "base-linear" }) && doneCalls.last?.layerID == newObjID,
              "Done restores normal mask overlay directly on new object layer without flashing old layer")
    }

    // MARK: - 7b. Detail request re-issued once session reports opened (success and failure)

    private static func testDetailRestoreAfterObjectSessionOpen() {
        // 1. Success path: detail stays reclaimed while core.open runs, then restores once opened reports ready.
        let (coordinator, backend, core) = session()
        defer { _ = (backend, core) }
        let openGate = core.hold("open")
        coordinator.selectObject()
        wait("detail restore test enters open") { openGate.isEntered }
        check(backend.restoreObjectMaskDetailCount == 0,
              "detail stays reclaimed while Core ML encodes the photo")
        openGate.release()
        wait("detail restore test ready") { coordinator.objectSelect.hint == .draw }
        check(backend.restoreObjectMaskDetailCount == 1,
              "zoomed detail request is re-issued once object session reports opened")

        // 2. Failure path (outOfMemory): detail also restores when opening fails.
        let (failCoord, failBackend, failCore) = session()
        defer { _ = (failBackend, failCore) }
        failCore.failure = .outOfMemory
        failCoord.selectObject()
        wait("detail restore test open failed") { failCoord.objectSelect.hint == .notice(.outOfMemory) }
        check(failBackend.restoreObjectMaskDetailCount == 1,
              "zoomed detail request is also re-issued when opening fails")

        // 3. Failure path (modelMissing): detail restores when model is missing.
        let (missCoord, missBackend, missCore) = session()
        defer { _ = (missBackend, missCore) }
        missCore.failure = .modelMissing
        missCoord.selectObject()
        wait("detail restore test model missing") { missCoord.objectSelect.hint == .modelMissing }
        check(missBackend.restoreObjectMaskDetailCount == 1,
              "zoomed detail request is also re-issued when model is missing")
    }

    // MARK: - 8. Two-finger pan tip lifecycle, unsupported/modelMissing suppression, and UserDefaults persistence outside edits

    private static func testPanTipLifecycleAndEditIsolation() {
        let suiteName = "rawlab.tests.pantip.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        // 1. Unsupported device / simulator: tool cannot open and tip never shows.
        let (unsupCoord, unsupBackend, unsupCore) = session(supported: false)
        defer { _ = (unsupBackend, unsupCore) }
        unsupCoord.configureObjectSelectForTesting(package: { nil }, core: { _ in nil }, defaults: defaults)
        check(!unsupCoord.objectSelect.showsPanTip, "pan tip hidden before tool opens")
        unsupCoord.selectObject()
        check(!unsupCoord.objectSelect.showsPanTip && !unsupCoord.objectSelect.state.isOpen,
              "pan tip hidden when Select Object is unsupported")

        // 2. Model missing: tip suppressed while modelMissing, appears immediately when modelInstalled().
        let (coord, backend, core) = session()
        defer { _ = (backend, core) }
        core.failure = .modelMissing
        coord.configureObjectSelectForTesting(package: { nil }, core: { _ in core }, defaults: defaults)
        check(!coord.objectSelect.showsPanTip, "pan tip hidden before opening")
        coord.selectObject()
        wait("tip modelMissing") { coord.objectSelect.hint == .modelMissing }
        check(!coord.objectSelect.showsPanTip, "pan tip hidden while model is missing")

        core.failure = nil
        coord.changeObjectSelect { $0.modelInstalled() }
        check(coord.objectSelect.showsPanTip, "pan tip appears as soon as model is installed and tool can be used")
        wait("tip draw ready") { coord.objectSelect.hint == .draw }

        // 3. Stays visible across selection until closed; Close hides only for this open session and does not come back while open.
        coord.changeObjectSelect { $0.click(x: 0.3, y: 0.3) }
        wait("tip selection") { coord.objectSelect.state.selection != nil }
        check(coord.objectSelect.showsPanTip, "pan tip stays visible across taps until dismissed")

        coord.objectSelect.closePanTip()
        check(!coord.objectSelect.showsPanTip, "Close hides pan tip for current open session")
        coord.changeObjectSelect { $0.draw(brightBox) }
        wait("tip box after close") { coord.objectSelect.state.prompt.box == brightBox }
        check(!coord.objectSelect.showsPanTip, "pan tip does not come back while tool stays open")
        coord.settings.lensCorrection = LensCorrectionSettings(distortion: true)
        check(!coord.objectSelect.showsPanTip, "pan tip stays closed on settings change while tool stays open")

        // 4. Comes back next time Select Object opens; goes away with every way of leaving (Cancel, Done, tool switch, photo switch).
        coord.cancelObjectSelect()
        check(!coord.objectSelect.showsPanTip, "pan tip goes away on Cancel")
        coord.selectObject()
        wait("reopened 1") { coord.objectSelect.hint == .draw }
        check(coord.objectSelect.showsPanTip, "Close was only for last session: pan tip returns on next open")

        coord.selectWorkspaceTool(.spotHeal)
        check(!coord.objectSelect.showsPanTip, "pan tip goes away on switching workspace tool")
        coord.selectWorkspaceTool(.localMasks)
        coord.selectObject()
        wait("reopened 2") { coord.objectSelect.hint == .draw }
        check(coord.objectSelect.showsPanTip, "pan tip returns after reopening in localMasks")

        coord.changeObjectSelect { $0.draw(brightBox) }
        wait("fine before Done") { coord.objectSelect.state.selection?.hasFineEdge == true }
        coord.finishObjectSelect()
        wait("Done closes tool and tip") { !coord.objectSelect.state.isOpen }
        check(!coord.objectSelect.showsPanTip, "pan tip goes away on Done")

        // 5. 不再提醒 (forever: true) persists in UserDefaults across restart and NEVER touches edits/draft/history.
        coord.selectObject()
        wait("reopened 3") { coord.objectSelect.hint == .draw }
        check(coord.objectSelect.showsPanTip, "pan tip shown before tapping Don't Show Again")
        let settingsBefore = coord.settings
        let workingBefore = coord.workingSettings
        let draftBefore = coord.workspaceDraft
        let stepsBefore = steps(coord)
        coord.objectSelect.closePanTip(forever: true)
        check(!coord.objectSelect.showsPanTip
              && defaults.bool(forKey: ObjectSelectTool.panTipHiddenKey)
              && coord.settings == settingsBefore
              && coord.workingSettings == workingBefore
              && coord.workspaceDraft == draftBefore
              && steps(coord) == stepsBefore,
              "Don't Show Again persists in UserDefaults without touching photo edits or undo history")
        coord.cancelObjectSelect()

        // Simulate app restart with a fresh EditorCoordinator reading the same UserDefaults:
        let (restarted, rBackend, rCore) = session()
        defer { _ = (rBackend, rCore) }
        restarted.configureObjectSelectForTesting(package: { nil }, core: { _ in rCore }, defaults: defaults)
        restarted.selectObject()
        wait("restarted ready") { restarted.objectSelect.hint == .draw }
        check(restarted.objectSelect.state.isOpen && !restarted.objectSelect.showsPanTip,
              "Don't Show Again still suppresses pan tip after app restart")
        restarted.cancelObjectSelect()
    }
}
