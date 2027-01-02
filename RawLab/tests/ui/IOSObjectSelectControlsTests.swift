import CoreGraphics
import Foundation
import PhotosUI
import RawLabKit
import SwiftUI
import UIKit

enum Sony2FujiProcessor {
    struct RawWhiteBalance: Equatable {
        let temperature: Double
        let tint: Double
        let isCalibrated: Bool
    }
}

final class RawEditorViewModel: EditorResetSourceCapabilities {
    enum SourceKind: Equatable { case raw, raster }
    enum EditSaveState: Equatable { case idle, failed(String) }
    var sourceFile: PhotoSourceFile?
    var sourceIdentity: PhotoIdentity?
    var sourceKind: SourceKind? = .raw
    var activeImportRevision: UUID?
    var sourceRevision = UUID()
    var editRecordMetadata: EditorRecordMetadata?
    var isBusy = false
    var hasImage = true
    var rawWhiteBalance: Sony2FujiProcessor.RawWhiteBalance? = .init(temperature: 5500, tint: 0, isCalibrated: true)
    var pendingResetMigrationClear: (EditorEditSource, PhotoEditState, Bool)?
    var failedDraftSource: EditorEditSource?
    var persistedEditorSettings: PersistedEditorSettings?
    var editSaveState: EditSaveState = .idle
    var pendingSettings: RawSettings?
    var adjustmentAnalogAvailable = true
    var defaultCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault
    var sourceIsX3f = false
    var isCameraRawHDR = false
    func cancelQueuedSettingsSave() { pendingSettings = nil }
    func persistEditCandidate(_ candidate: PhotoEditState, source: EditorEditSource) -> Bool { true }
    func queueSettingsSave(_ settings: RawSettings) { pendingSettings = settings }
}

@MainActor
private final class ControlsMockBackend: EditorCoordinatorBackend {
    var hasImage = true
    var isBusy = false
    var isLoadingLUTs = false
    var isImportingLooks = false
    var isUpdatingLooks = false
    var previewRendering = false
    var previewResizePending = false
    var previewFailed = false
    var quickPresetsVisible = false
    var quickPresetStateIsPreparing = false
    var hasAdjustmentDraft = false
    var hasFailedDraftSave = false
    var adjustmentInteractionRejected = false
    var hasActiveAdjustmentInteraction = false
    var sourceRevision = UUID()
    var isRawSource = true
    var isRasterSource = false
    var isX3fSource = false
    var sourceIsHDR = false
    var rawSourceSupportsDetail = true
    var isCameraRawHDR = false
    var defaultCaptureSharpening: CaptureSharpeningSettings = .v4LegacyDefault
    var captureSharpeningReport: CaptureSharpeningReport?
    var captureSharpeningMaskPreviewActive = false
    var sourceIdentity: PhotoIdentity? = PhotoIdentity(resourceIdentifier: "ui-ctrl")
    var statusMessage: String?
    var cameraWhiteBalance: (temperature: Double, tint: Double, isCalibrated: Bool)? = (5500, 0, true)
    var committedPreviewSettings: RawSettings?
    var pendingSettings: RawSettings?
    var objectCore: ObjectMaskCore?
    var objectPackage: ObjectMaskModelPackage?
    var objectPicture: CGImage = {
        let ctx = CGContext(data: nil, width: 16, height: 16, bitsPerComponent: 8, bytesPerRow: 64,
                            space: CGColorSpace(name: CGColorSpace.sRGB)!,
                            bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
        return ctx.makeImage()!
    }()

    var objectMaskPackage: ObjectMaskModelPackage? { objectPackage }
    func makeObjectMaskCore(package: ObjectMaskModelPackage?) -> ObjectMaskCore? { objectCore }
    func loadObjectMaskPicture(settings: RawSettings, request: SubjectMaskRequest, deliver: @escaping (Result<CGImage, Error>) -> Void) {
        deliver(.success(objectPicture))
    }
    func detectSubject(settings: RawSettings, request: SubjectMaskRequest) async throws -> LocalMaskRaster {
        throw SubjectMaskFailure.unsupportedDevice
    }
    func isLookAvailable(for settings: RawSettings) -> Bool { true }
    func saveCurrentSettings(_ settings: RawSettings) -> Bool { true }
    func queueSettingsSave(_ settings: RawSettings) {}
    func retrySave(settings: RawSettings) {}
    func updateCoordinatorPreview(settings: RawSettings, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality) {}
    func scheduleCoordinatorPreviewUpdate(settings: RawSettings, delay: TimeInterval, includeHistogram: Bool, quality: EditorCoordinatorPreviewQuality) {}
    func beginAdjustmentInteraction(settings: RawSettings) -> Bool { true }
    func endAdjustmentInteraction(settings: RawSettings) -> Bool { true }
    func cancelAdjustmentInteraction() -> RawSettings? { nil }
    func prepareDraft(settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> PreparedEditorDraft? { nil }
    func saveDraft(_ prepared: PreparedEditorDraft, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> Bool { true }
    func discardDraftSaveFailure(settings: RawSettings) {}
    func prepareReset(_ scope: EditorAdjustmentScope, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> EditorResetPreparation { .unchanged }
    func commitReset(_ prepared: PreparedEditorReset, settings: RawSettings, revision: UUID, draft: EditorDraftSnapshot) -> PhotoEditState? { nil }
    func currentEditState(settings: RawSettings) -> PhotoEditState { PhotoEditState(settings: settings, updatedAt: .distantPast) }
    func closeQuickPresets() {}
    func setCaptureSharpeningMaskPreview(_ active: Bool, settings: RawSettings) {}
    func clearCaptureSharpeningMaskPreviewCache() {}
    func applyPresetToCurrentPhoto(_ preset: AdjustmentPreset, settings: RawSettings) {}
    func clearAdjustmentHistoryRequest() {}
    func performAdjustmentHistoryStep(undo: Bool) -> [IOSAdjustmentTransferOutcome] { [] }
    func restoreCommittedSettings() throws -> RawSettings { .default }
    func cancelActiveImageImport() {}
    func cancelCollectionExportPreparation() {}
    func cancelQuickPreset() {}
    func cancelHDRExport() {}
    func pauseMemoryWait(_ paused: Bool) {}
    func consumeRestoredSettings(_ settings: RawSettings) -> Bool { false }
    func consumePersistedEditorSettings(_ settings: RawSettings) -> Bool { false }
    func returnBatchSelectionToCollection() {}
    func appendCurrentBatchSelectionPhoto() {}
    func renameLook(id: String, name: String) {}
    func removeLook(id: String) {}
}

private final class ControlsFakeCore: ObjectMaskCore, @unchecked Sendable {
    var missing = false
    var nothing = false
    func modelDirectory() throws -> URL {
        if missing { throw ObjectMaskFailure.modelMissing }
        return URL(fileURLWithPath: "/fake")
    }
    func open(_ image: CGImage, modelDirectory: URL, request: SubjectMaskRequest) throws {}
    func select(_ prompt: ObjectPrompt, request: SubjectMaskRequest) throws -> ObjectSelection? {
        if nothing { return nil }
        let r = LocalMaskRaster(width: 2, height: 2, data: "eNpj+N/gAAAEQQHA", source: "ui")!
        return ObjectSelection(raster: r, coverage: Data(repeating: 255, count: 4), hasFineEdge: true)
    }
    func refine(_ prompt: ObjectPrompt, freePixels: Int, freeCharacters: Int, request: SubjectMaskRequest) throws -> ObjectSelection? {
        try select(prompt, request: request)
    }
    func idle() {}
    func close() {}
}

private func check(_ condition: Bool, _ message: String, line: Int = #line) {
    if !condition {
        print("FAIL line \(line): \(message)")
        exit(1)
    }
}

/// SwiftUI builds its accessibility tree only for a client such as VoiceOver or a UI test; this switch is what XCUITest sets.
private func enableAccessibilityTree() {
    typealias Setter = @convention(c) (Int32) -> Void
    let lib = dlopen("/usr/lib/libAccessibility.dylib", RTLD_NOW)
    guard let symbol = dlsym(lib, "_AXSSetAutomationEnabled") else { check(false, "accessibility switch is missing"); return }
    unsafeBitCast(symbol, to: Setter.self)(1)
}

/// The real button on the screen, not the model function behind it.
@MainActor
private func button(_ id: String, in root: NSObject) -> NSObject? {
    if root.responds(to: Selector(("accessibilityIdentifier"))), root.value(forKey: "accessibilityIdentifier") as? String == id { return root }
    var children = (root.accessibilityElements ?? []).compactMap { $0 as? NSObject }
    if children.isEmpty, root.accessibilityElementCount() != NSNotFound {
        children = (0..<root.accessibilityElementCount()).compactMap { root.accessibilityElement(at: $0) as? NSObject }
    }
    children += (root as? UIView)?.subviews ?? []
    return children.lazy.compactMap { button(id, in: $0) }.first
}

@main
struct IOSObjectSelectControlsTests {
    @MainActor
    static func main() {
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 320, height: 480))
        window.isHidden = false
        enableAccessibilityTree()

        // 1. Simulator / unsupported state: button disabled and >= 44x44pt, notice shows C10 unsupported text.
        let simBackend = ControlsMockBackend()
        let simCoord = EditorCoordinator(backend: simBackend)
        simCoord.selectWorkspaceTool(.localMasks)
        check(!simCoord.isObjectSelectSupported && !simCoord.canSelectObject,
              "unsupported device/simulator disables Select Object")

        let simInput = IOSObjectSelectInput(
            supported: simCoord.isObjectSelectSupported,
            available: simCoord.canSelectObject,
            notice: simCoord.objectSelect.state.notice,
            select: simCoord.selectObject
        )
        let statusView = IOSObjectSelectStatus(input: simInput)
        check(statusView.shownNotice == .unsupported
              && statusView.shownNotice?.text == L10n.text("此设备不支持选择物体。"),
              "C10: unsupported device/simulator surfaces exact unsupported notice text")

        var outerButtonRect: CGRect = .zero
        let btnHost = UIHostingController(rootView: VStack(alignment: .leading) {
            IOSObjectSelectButton(input: simInput, onLayout: { outerButtonRect = $0 })
            statusView
        }.fixedSize())
        window.rootViewController = btnHost
        btnHost.view.frame = CGRect(x: 0, y: 0, width: 320, height: 140)
        btnHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        check(outerButtonRect.width.rounded() >= 44 && outerButtonRect.height.rounded() >= 44,
              "outer Select Object button meets >=44x44pt (\(outerButtonRect.size))")

        // 2. Fixed drawing-hint height stability + real >=44pt measurements for all 3 drawing buttons + disabled Done check.
        let backend = ControlsMockBackend()
        let core = ControlsFakeCore()
        backend.objectCore = core
        let coord = EditorCoordinator(backend: backend)
        coord.selectWorkspaceTool(.localMasks)
        coord.selectObject()
        let deadline = Date().addingTimeInterval(3)
        while coord.objectSelect.hint != .draw, Date() < deadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        check(coord.objectSelect.hint == .draw, "tool reaches .draw hint")

        var drawButtonFrames: [String: CGRect] = [:]
        let drawWorkspaceView = IOSObjectSelectWorkspaceView(
            coordinator: coord,
            expensiveNetworkOverride: true,
            onButtonLayout: { drawButtonFrames = $0 }
        )
        check(drawWorkspaceView.isDoneDisabled, "Done button is disabled before any selection exists")

        let panelHost = UIHostingController(rootView: drawWorkspaceView.frame(width: 320))
        window.rootViewController = panelHost
        panelHost.view.frame = CGRect(x: 0, y: 0, width: 320, height: 240)
        panelHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        let twoLineHeight = panelHost.sizeThatFits(in: CGSize(width: 320, height: 500)).height

        let expectedDrawButtons = ["stepBack", "cancel", "done"]
        check(Set(expectedDrawButtons).isSubset(of: Set(drawButtonFrames.keys)),
              "all 3 drawing workspace buttons reported frames (got \(Array(drawButtonFrames.keys)))")
        for key in expectedDrawButtons {
            let rect = drawButtonFrames[key] ?? .zero
            check(rect.width.rounded() >= 44 && rect.height.rounded() >= 44,
                  "drawing button '\(key)' meets >=44x44pt (\(rect.size))")
        }

        let doneID = "localMask.selectObject.done"
        guard let earlyDone = button(doneID, in: panelHost.view) else { check(false, "Done is on the screen"); return }
        check(earlyDone.accessibilityTraits.contains(.notEnabled), "the Done button itself is off before any selection exists")

        // Force selection -> Done becomes enabled; toggle slow hint and verify panel height does not jump!
        coord.changeObjectSelect { $0.click(x: 0.3, y: 0.3) }
        while coord.objectSelect.state.selection == nil, Date() < Date().addingTimeInterval(2) {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        check(!drawWorkspaceView.isDoneDisabled, "Done button enables once selection exists")
        panelHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        guard let readyDone = button(doneID, in: panelHost.view) else { check(false, "Done is still on the screen"); return }
        check(!readyDone.accessibilityTraits.contains(.notEnabled), "the Done button itself is on with a selection")
        coord.objectSelect.slow = true
        panelHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        let oneLineHeight = panelHost.sizeThatFits(in: CGSize(width: 320, height: 500)).height
        check(abs(twoLineHeight - oneLineHeight) < 1.0 && twoLineHeight >= 90,
              "fixed drawing-hint height prevents panel height jump (\(twoLineHeight) vs \(oneLineHeight))")

        // B9: every hint that can come while drawing keeps the panel at one height, and long German text is not cut after two lines.
        UserDefaults.standard.set("de", forKey: L10n.preferenceKey)
        defer { UserDefaults.standard.removeObject(forKey: L10n.preferenceKey) }
        check(L10n.text("退一步") != "退一步", "German texts are in the test app")
        func panelHeight(_ hint: ObjectSelectState.Hint) -> CGFloat {
            check(coord.objectSelect.hint == hint, "B9 setup reaches \(hint), got \(String(describing: coord.objectSelect.hint))")
            let host = UIHostingController(
                rootView: IOSObjectSelectWorkspaceView(coordinator: coord, expensiveNetworkOverride: false, isSidePanel: false)
                    .environment(\.dynamicTypeSize, .xxxLarge)
                    .frame(width: 280)
                    .fixedSize(horizontal: false, vertical: true)
            )
            return host.sizeThatFits(in: CGSize(width: 280, height: 4000)).height
        }
        func textHeight(_ text: String, lines: Int?) -> CGFloat {
            UIHostingController(rootView: Text(text).font(.caption).lineLimit(lines).fixedSize(horizontal: false, vertical: true)
                .environment(\.dynamicTypeSize, .xxxLarge).frame(width: 256))
                .sizeThatFits(in: CGSize(width: 256, height: 4000)).height
        }
        coord.objectSelect.slow = false
        let deCorrect = panelHeight(.correct)
        coord.changeObjectSelect { $0.stepBack() }
        let deDraw = panelHeight(.draw)
        core.nothing = true
        coord.changeObjectSelect { $0.click(x: 0.4, y: 0.4) }
        let nothingDeadline = Date().addingTimeInterval(3)
        while coord.objectSelect.hint != .notice(.nothingFound), Date() < nothingDeadline {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        let deNothing = panelHeight(.notice(.nothingFound))
        core.nothing = false
        check(abs(deCorrect - deDraw) < 1 && abs(deDraw - deNothing) < 1,
              "B9: panel keeps its height while drawing (\(deCorrect), \(deDraw), \(deNothing))")
        let drawText = ObjectSelectState.Hint.draw.text(modelState: .unavailable)
        let whole = textHeight(drawText, lines: nil), cut = textHeight(drawText, lines: 2)
        check(whole > cut + 1, "B9 setup: the German text needs more than two lines")
        var deFrames: [String: CGRect] = [:]
        let deHost = UIHostingController(
            rootView: IOSObjectSelectWorkspaceView(coordinator: coord, expensiveNetworkOverride: false, isSidePanel: false,
                                                   onButtonLayout: { deFrames = $0 })
                .environment(\.dynamicTypeSize, .xxxLarge)
                .frame(width: 280)
                .fixedSize(horizontal: false, vertical: true)
        )
        window.rootViewController = deHost
        deHost.view.frame = CGRect(x: 0, y: 0, width: 280, height: deDraw)
        deHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        let room = (deFrames["stepBack"]?.minY ?? 0) - 16
        check(room >= whole - 1, "B9: the whole German hint fits above the buttons (room \(room), text \(whole), two lines \(cut))")
        UserDefaults.standard.removeObject(forKey: L10n.preferenceKey)

        let deSideHost = UIHostingController(
            rootView: IOSObjectSelectWorkspaceView(coordinator: coord, expensiveNetworkOverride: false, isSidePanel: true)
                .environment(\.locale, Locale(identifier: "de"))
                .environment(\.dynamicTypeSize, .xxxLarge)
                .frame(width: 240)
        )
        window.rootViewController = deSideHost
        deSideHost.view.frame = CGRect(x: 0, y: 0, width: 240, height: 400)
        deSideHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        let deSideH = deSideHost.sizeThatFits(in: CGSize(width: 240, height: 600)).height
        check(deSideH > 100, "B9: side panel wraps German XXXL with .lineLimit(2...) (\(deSideH))")

        coord.changeObjectSelect { $0.click(x: 0.3, y: 0.3) }
        while coord.objectSelect.state.selection == nil { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
        window.rootViewController = panelHost
        panelHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        check(button(doneID, in: panelHost.view)?.accessibilityActivate() == true, "Done button answers a tap")
        let closeDeadline = Date().addingTimeInterval(3)
        while coord.objectSelect.state.isOpen, Date() < closeDeadline { RunLoop.main.run(until: Date().addingTimeInterval(0.01)) }
        check(!coord.objectSelect.state.isOpen && coord.workingSettings.localMaskSettings.layers.count == 1, "Done button writes one layer")

        // 3. Metered network prompt in workspace view + Settings model card layout.
        let tempDir = FileManager.default.temporaryDirectory.appendingPathComponent("ui-model-\(UUID().uuidString)", isDirectory: true)
        let hex = "7b809702ab6e3f5206b5c1c9716b5145a55c78a7f144b9a8414585c00201f98e"
        let desc = AIModelPackageDescriptor(
            platform: "object-mask-coreml", url: "http://127.0.0.1:9/m.tar.gz", archiveName: "m.tar.gz",
            archiveSha256: hex, archiveBytes: 84_000_000, manifestSha256: hex, unpackedBytes: 16,
            entries: [AIModelArchiveEntry(path: "manifest.json", kind: .file, bytes: 16, sha256: hex)]
        )
        let store = AIModelPackageStore(storageRoot: tempDir, descriptor: desc, allowLoopbackHTTP: true)
        let manager = AIModelPackageManager(store: store, isRuntimeSupported: { true })
        let pkg = ObjectMaskModelPackage(manager: manager)

        let dlBackend = ControlsMockBackend()
        let dlCore = ControlsFakeCore(); dlCore.missing = true
        dlBackend.objectCore = dlCore
        dlBackend.objectPackage = pkg
        let dlCoord = EditorCoordinator(backend: dlBackend)
        dlCoord.selectWorkspaceTool(.localMasks)
        dlCoord.selectObject()
        while dlCoord.objectSelect.hint != .modelMissing, Date() < Date().addingTimeInterval(2) {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        var dlButtonFrames: [String: CGRect] = [:]
        let dlWorkspaceView = IOSObjectSelectWorkspaceView(
            coordinator: dlCoord,
            expensiveNetworkOverride: true,
            onButtonLayout: { dlButtonFrames = $0 }
        )
        let dlHost = UIHostingController(rootView: dlWorkspaceView.frame(width: 320))
        window.rootViewController = dlHost
        dlHost.view.frame = CGRect(x: 0, y: 0, width: 320, height: 240)
        dlHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        let expectedDlButtons = ["download", "cancel"]
        check(Set(expectedDlButtons).isSubset(of: Set(dlButtonFrames.keys)),
              "both missing-model buttons reported frames (got \(Array(dlButtonFrames.keys)))")
        for key in expectedDlButtons {
            let rect = dlButtonFrames[key] ?? .zero
            check(rect.width.rounded() >= 44 && rect.height.rounded() >= 44,
                  "missing-model button '\(key)' meets >=44x44pt (\(rect.size))")
        }

        // Trigger the real Download button action twice under expensiveNetworkOverride = true:
        // 1st tap shows metered prompt without downloading; 2nd tap starts download!
        check(!dlCoord.objectSelect.meteredNetworkPromptPending && !dlCoord.objectSelect.modelState.isBusy,
              "metered prompt starts clear before first tap")
        check(button("localMask.selectObject.download", in: dlHost.view)?.accessibilityActivate() == true, "Download button answers a tap")
        check(dlCoord.objectSelect.meteredNetworkPromptPending
              && dlWorkspaceView.hintText == L10n.text("当前网络可能按流量计费。")
              && !dlCoord.objectSelect.modelState.isBusy,
              "1st tap on Download over metered network displays metered warning without starting download")
        check(button("localMask.selectObject.download", in: dlHost.view)?.accessibilityActivate() == true, "Download button answers a tap")
        check(!dlCoord.objectSelect.meteredNetworkPromptPending && dlCoord.objectSelect.downloadRequestedByUser,
              "2nd tap on Download over metered network confirms and starts download")
        dlCoord.cancelObjectSelect()

        let cardHost = UIHostingController(rootView: Form { IOSObjectMaskModelCard(manager: manager) })
        window.rootViewController = cardHost
        cardHost.view.frame = CGRect(x: 0, y: 0, width: 320, height: 320)
        cardHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        check(cardHost.view.bounds.height > 0, "IOSObjectMaskModelCard renders cleanly in Settings Form")
        try? FileManager.default.removeItem(at: tempDir)

        // 4. Two-finger pan tip card: >=44x44pt buttons (zh-Hans & de), VoiceOver, no focus steal, touch passthrough, notice clearance, zero panel shift.
        let tipSuite = "rawlab.ui.pantip.\(UUID().uuidString)"
        let tipDefaults = UserDefaults(suiteName: tipSuite)!
        defer { tipDefaults.removePersistentDomain(forName: tipSuite) }

        let tipBackend = ControlsMockBackend()
        let tipCore = ControlsFakeCore()
        tipBackend.objectCore = tipCore
        let tipCoord = EditorCoordinator(backend: tipBackend)
        tipCoord.configureObjectSelectForTesting(package: { nil }, core: { _ in tipCore }, defaults: tipDefaults)
        tipCoord.selectWorkspaceTool(.localMasks)
        tipCoord.selectObject()
        while tipCoord.objectSelect.hint != .draw, Date() < Date().addingTimeInterval(2) {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        check(tipCoord.objectSelect.showsPanTip, "pan tip active on opening Select Object")

        // Verify panel height does NOT shift at all when pan tip opens or closes!
        let panelWithTip = UIHostingController(rootView: IOSObjectSelectWorkspaceView(coordinator: tipCoord).frame(width: 320))
        window.rootViewController = panelWithTip
        panelWithTip.view.frame = CGRect(x: 0, y: 0, width: 320, height: 240)
        panelWithTip.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        let panelHeightWhileTipShown = panelWithTip.sizeThatFits(in: CGSize(width: 320, height: 500)).height
        tipCoord.objectSelect.closePanTip()
        panelWithTip.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.05))
        let panelHeightAfterTipClosed = panelWithTip.sizeThatFits(in: CGSize(width: 320, height: 500)).height
        check(panelHeightWhileTipShown == panelHeightAfterTipClosed,
              "closing pan tip causes zero shift in workspace panel (\(panelHeightWhileTipShown) == \(panelHeightAfterTipClosed))")

        // Reopen so showsPanTip is true, then check >=44x44pt hit targets in both zh-Hans and de on narrow 320pt width.
        tipCoord.cancelObjectSelect()
        tipCoord.selectObject()
        while tipCoord.objectSelect.hint != .draw, Date() < Date().addingTimeInterval(2) {
            RunLoop.main.run(until: Date().addingTimeInterval(0.01))
        }
        for lang in ["zh-Hans", "de"] {
            var frames = IOSObjectSelectPanTip.LayoutFrames()
            let tipOnlyHost = UIHostingController(
                rootView: IOSObjectSelectPanTip(tool: tipCoord.objectSelect, onLayout: { frames = $0 })
                    .environment(\.locale, Locale(identifier: lang))
                    .padding(.horizontal, 12)
                    .frame(width: 320)
            )
            window.rootViewController = tipOnlyHost
            tipOnlyHost.view.frame = CGRect(x: 0, y: 0, width: 320, height: 200)
            tipOnlyHost.view.layoutIfNeeded()
            RunLoop.main.run(until: Date().addingTimeInterval(0.08))
            check(frames.neverButton.width.rounded() >= 44 && frames.neverButton.height.rounded() >= 44,
                  "pan tip Don't Show Again button in \(lang) meets >=44x44pt (\(frames.neverButton.size))")
            check(frames.closeButton.width.rounded() >= 44 && frames.closeButton.height.rounded() >= 44,
                  "pan tip Close button in \(lang) meets >=44x44pt (\(frames.closeButton.size))")
            check(!frames.neverButton.intersects(frames.closeButton.insetBy(dx: 1, dy: 1)),
                  "pan tip buttons do not overlap in \(lang)")
            check(frames.card.insetBy(dx: -1, dy: -1).contains(frames.neverButton) &&
                  frames.card.insetBy(dx: -1, dy: -1).contains(frames.closeButton),
                  "pan tip card encloses both >=44x44pt buttons in \(lang)")
        }

        // Verify touch passthrough beside & below the card AND clearance from sibling top notices & corner overlays!
        final class PassthroughProbeView: UIView {}
        struct ProbeRepresentable: UIViewRepresentable {
            let onMake: (PassthroughProbeView) -> Void
            func makeUIView(context: Context) -> PassthroughProbeView {
                let v = PassthroughProbeView()
                v.backgroundColor = .darkGray
                onMake(v)
                return v
            }
            func updateUIView(_ uiView: PassthroughProbeView, context: Context) {}
        }

        var probeView: PassthroughProbeView?
        var cornerGlobalRect: CGRect = .zero
        var histogramGlobalRect: CGRect = .zero
        var overlayFrames = IOSObjectSelectPanTip.LayoutFrames()
        let wideWindow = UIWindow(frame: CGRect(x: 0, y: 0, width: 768, height: 500))
        wideWindow.isHidden = false
        let canvasWithTipHost = UIHostingController(
            rootView: ProbeRepresentable(onMake: { probeView = $0 })
                .frame(width: 768, height: 500)
                .modifier(IOSTopCanvasOverlayLayout(
                    topCenter: {
                        VStack(spacing: 8) {
                            Text("Sibling Banner")
                                .font(.caption)
                                .padding(.horizontal, 12)
                                .frame(height: 36)
                                .background(Color.black.opacity(0.8), in: Capsule())
                            if tipCoord.objectSelect.showsPanTip {
                                IOSObjectSelectPanTip(tool: tipCoord.objectSelect, onLayout: { overlayFrames = $0 })
                                    .padding(.horizontal, 12)
                            }
                        }
                    },
                    topLeading: { inset in
                        Color.clear.frame(width: 80, height: 24)
                            .onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { cornerGlobalRect = $0 }
                            .padding(.top, inset)
                    },
                    topTrailing: { inset in
                        Color.black.opacity(0.75)
                            .frame(width: 180, height: 110)
                            .onGeometryChange(for: CGRect.self) { $0.frame(in: .global) } action: { histogramGlobalRect = $0 }
                            .padding(12)
                            .padding(.top, inset)
                    }
                ))
        )
        wideWindow.rootViewController = canvasWithTipHost
        canvasWithTipHost.view.frame = wideWindow.bounds
        canvasWithTipHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.1))

        guard let underlyingCanvas = probeView else {
            check(false, "ProbeRepresentable created underlying canvas UIView")
            return
        }
        check(overlayFrames.card.minY >= 43
              && cornerGlobalRect.minY >= overlayFrames.card.maxY + 7
              && histogramGlobalRect.minY >= overlayFrames.card.maxY + 7
              && !histogramGlobalRect.intersects(overlayFrames.card),
              "B14: pan tip stands clear below sibling top banner and above both photo info (minY=\(cornerGlobalRect.minY)) and RGB histogram (minY=\(histogramGlobalRect.minY), card.maxY=\(overlayFrames.card.maxY))")

        // Hit-test below the card (center of photo) and beside the card (left/right outside card): must hit underlyingCanvas!
        let belowHit = wideWindow.hitTest(CGPoint(x: 384, y: overlayFrames.card.maxY + 40), with: nil)
        let leftBesideHit = wideWindow.hitTest(CGPoint(x: max(4, overlayFrames.card.minX - 20), y: overlayFrames.card.midY), with: nil)
        let rightBesideHit = wideWindow.hitTest(CGPoint(x: min(764, overlayFrames.card.maxX + 20), y: overlayFrames.card.midY), with: nil)
        check(belowHit === underlyingCanvas,
              "touches below pan tip pass straight through to photo canvas (hit=\(String(describing: belowHit)))")
        check(leftBesideHit === underlyingCanvas && rightBesideHit === underlyingCanvas,
              "touches beside pan tip pass straight through to photo canvas (left=\(String(describing: leftBesideHit)), right=\(String(describing: rightBesideHit)))")

        for btnRect in [overlayFrames.neverButton, overlayFrames.closeButton] {
            let hit = wideWindow.hitTest(CGPoint(x: btnRect.midX, y: btnRect.midY), with: nil)
            check(hit != nil && hit !== underlyingCanvas,
                  "tapping pan tip button (\(btnRect)) hits overlay button instead of falling through")
        }

        // 5. Three detection buttons, isolation banner, and trailing more-menu button (zh-Hans, de, narrow 320pt, landscape 336pt, XXXL, AX3, VoiceOver).
        runMaskLayerControlChecks(window: window)

        print("PASS: iOS Select Object & Mask Layer controls, >=44pt targets, wrapping, German/XXXL, VoiceOver, and 2-finger pan tip")
    }

    @MainActor
    private static func runMaskLayerControlChecks(window: UIWindow) {
        let subjInput = IOSSubjectMaskInput(selecting: false, available: true, failure: nil, select: {}, selectBackground: {}, cancel: {})
        let objInput = IOSObjectSelectInput(supported: true, available: true, notice: nil, select: {})

        // (a) Chinese iPhone portrait 393pt: all 3 buttons fit in 1 row, >=44x44pt, no overlap, inside width.
        var zhFrames: [String: CGRect] = [:]
        let zhButtonsHost = UIHostingController(
            rootView: IOSMaskDetectionButtons(subjectMask: subjInput, objectSelect: objInput, onLayout: { zhFrames = $0 })
                .environment(\.locale, Locale(identifier: "zh-Hans"))
                .frame(width: 393)
        )
        window.rootViewController = zhButtonsHost
        zhButtonsHost.view.frame = CGRect(x: 0, y: 0, width: 393, height: 180)
        zhButtonsHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        for k in ["subject", "background", "object"] {
            let r = zhFrames[k] ?? .zero
            check(r.width.rounded() >= 44 && r.height.rounded() >= 44 && r.maxX <= 394,
                  "zh-Hans portrait detection button '\(k)' >=44x44 and inside 393pt (\(r))")
        }
        check(abs((zhFrames["subject"]?.minY ?? 0) - (zhFrames["object"]?.minY ?? 99)) < 2,
              "zh-Hans 393pt fits all 3 detection buttons on a single row (\(zhFrames))")

        // (b) German narrow 320pt + XXXL + AX3: wraps cleanly to multiple rows, never overflows container width.
        UserDefaults.standard.set("de", forKey: L10n.preferenceKey)
        defer { UserDefaults.standard.removeObject(forKey: L10n.preferenceKey) }
        for (width, dt, label) in [(CGFloat(320), DynamicTypeSize.large, "de-320-large"),
                                   (CGFloat(336), DynamicTypeSize.xxxLarge, "de-336-xxxl"),
                                   (CGFloat(320), DynamicTypeSize.accessibility3, "de-320-ax3")] {
            var frames: [String: CGRect] = [:]
            let host = UIHostingController(
                rootView: IOSMaskDetectionButtons(subjectMask: subjInput, objectSelect: objInput, onLayout: { frames = $0 })
                    .environment(\.locale, Locale(identifier: "de"))
                    .environment(\.dynamicTypeSize, dt)
                    .frame(width: width)
            )
            window.rootViewController = host
            host.view.frame = CGRect(x: 0, y: 0, width: width, height: 320)
            host.view.layoutIfNeeded()
            RunLoop.main.run(until: Date().addingTimeInterval(0.08))
            for k in ["subject", "background", "object"] {
                let r = frames[k] ?? .zero
                check(r.width.rounded() >= 44 && r.height.rounded() >= 44 && r.maxX <= width + 1,
                      "\(label) button '\(k)' >=44pt and within \(width)pt (\(r))")
            }
            check((frames["object"]?.minY ?? 0) > (frames["subject"]?.minY ?? 0) + 10,
                  "\(label) wraps detection buttons onto multiple rows instead of truncating")
        }

        // (c) Isolation banner in zh-Hans (landscape side panel 320pt) and de (narrow 320pt + XXXL) + VoiceOver labels.
        UserDefaults.standard.removeObject(forKey: L10n.preferenceKey)
        var bannerFrames: [String: CGRect] = [:]
        var showAllTapped = false
        let bannerHost = UIHostingController(
            rootView: IOSMaskLayerIsolationBanner(layerName: "主体", showAll: { showAllTapped = true }, onLayout: { bannerFrames = $0 })
                .environment(\.locale, Locale(identifier: "zh-Hans"))
                .frame(width: 320)
        )
        window.rootViewController = bannerHost
        bannerHost.view.frame = CGRect(x: 0, y: 0, width: 320, height: 120)
        bannerHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        let showAllRect = bannerFrames["showAll"] ?? .zero
        let bannerRect = bannerFrames["banner"] ?? .zero
        check(showAllRect.width.rounded() >= 44 && showAllRect.height.rounded() >= 44
              && bannerRect.height <= 90 && showAllRect.maxX <= 321,
              "landscape/narrow isolation banner stays compact and Show All is >=44x44pt (\(bannerRect), \(showAllRect))")
        guard let bannerTextNode = button("localMask.isolate.text", in: bannerHost.view),
              let showAllNode = button("localMask.isolate.showAll", in: bannerHost.view) else {
            check(false, "VoiceOver finds isolation banner text and Show All button")
            return
        }
        check((bannerTextNode.accessibilityLabel ?? "").contains("主体"),
              "VoiceOver reads isolated layer name in banner (\(String(describing: bannerTextNode.accessibilityLabel)))")
        check(showAllNode.accessibilityActivate() && showAllTapped, "Show All button activates via accessibility")

        // (d) Header action row trailing "⋯" menu has VoiceOver label "更多图层操作".
        let sampleLayer = LocalMaskLayer(id: "m1", name: "主体", components: [.init(id: "c1", payload: .linear(.init()))])
        let headerHost = UIHostingController(
            rootView: IOSMaskLayerHeaderActionRow(
                layer: sampleLayer,
                index: 0,
                layerCount: 2,
                actions: .disabled,
                onInvert: {},
                onRename: {},
                onMoveUp: {},
                onMoveDown: {},
                onDelete: {}
            )
            .environment(\.locale, Locale(identifier: "zh-Hans"))
            .frame(width: 375)
        )
        window.rootViewController = headerHost
        headerHost.view.frame = CGRect(x: 0, y: 0, width: 375, height: 120)
        headerHost.view.layoutIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.08))
        guard let moreNode = button("localMask.layer.more", in: headerHost.view) else {
            check(false, "VoiceOver finds trailing More layer actions menu button")
            return
        }
        check(moreNode.accessibilityLabel == L10n.text("更多图层操作"),
              "VoiceOver label for More menu is '更多图层操作' (got \(String(describing: moreNode.accessibilityLabel)))")
    }
}
