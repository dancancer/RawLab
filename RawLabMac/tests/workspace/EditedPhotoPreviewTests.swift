import RawLabKit
import AppKit
import Combine
import SwiftUI

/// 和侧栏的一格缩略图一样跟着刷新；编辑器的画面由正式界面用的 CompletedEditPreviewObserver 交过来。
private struct SidebarThumbnail: View {
    let model: EditorModel
    @ObservedObject var previews: MacEditedPhotoPreviews
    /// 不给照片时只转交画面，由测试自己刷新缩略图。
    var photo: URL?
    @State private var state = WorkspacePhotoTileState()

    var body: some View {
        Color.clear
            .onChange(of: model.films, initial: true) { _, films in
                guard previews.films != films else { return }
                previews.films = films
                previews.refresh()
            }
            .onChange(of: model.busy, initial: true) { _, busy in previews.isEditorBusy = busy }
            .modifier(CompletedEditPreviewObserver(model: model, previews: previews))
            .task(id: previews.revision, priority: .utility) {
                guard let photo else { return }
                await WorkspacePhotoTileState.refresh(url: photo, previews: previews, get: { state }, set: { state = $0 })
            }
    }

    @MainActor static func window(_ model: EditorModel, _ previews: MacEditedPhotoPreviews, photo: URL? = nil) -> NSWindow {
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 40, height: 40), styleMask: [.borderless], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = NSHostingView(rootView: SidebarThumbnail(model: model, previews: previews, photo: photo))
        window.contentView?.layoutSubtreeIfNeeded()
        return window
    }
}

@main struct EditedPhotoPreviewTests {
    static func check(_ value: Bool, _ message: String = "", line: UInt = #line) {
        if !value {
            fputs("FAIL (line \(line)): \(message)\n", stderr)
            exit(1)
        }
    }

    @MainActor static func waitEditorIdle(_ model: EditorModel) async {
        let deadline = Date().addingTimeInterval(20)
        while (model.busy || model.importing || model.lookLibraryBusy) && Date() < deadline {
            try? await Task.sleep(nanoseconds: 10_000_000)
        }
        check(!model.busy && !model.importing && !model.lookLibraryBusy, "Editor settled within timeout")
    }
    @MainActor static func main() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let photo = root.appendingPathComponent("photo.jpg")
        try Data([1, 2, 3]).write(to: photo)
        let store = try MacEditPersistence(directory: root.appendingPathComponent("edits"))
        let original = try store.readState(for: photo)
        check(!MacPhotoPreviewPlan.isEdited(original))
        var settings = Adjustments(); settings.exposureMode = .sensor
        let defaults = MacPhotoEditState(settings: settings, filmID: "")
        try store.save(photo, state: defaults)
        check(!MacPhotoPreviewPlan.isEdited(try store.readState(for: photo)))
        settings.exposure = 1
        try store.save(photo, state: .init(settings: settings, filmID: ""))
        let edited = try store.readState(for: photo)
        check(MacPhotoPreviewPlan.isEdited(edited))
        var analogOnly = Adjustments(); analogOnly.exposureMode = .sensor
        var diffusion = OpticalDiffusionSettings(); diffusion.enabled = true; diffusion.intensity = 1.25
        analogOnly.opticalDiffusionSettings = diffusion
        let analogState = MacPhotoEditState(settings: analogOnly, filmID: "")
        let savedAnalogAvailable = MacPhotoPreviewPlan.analogAvailable
        MacPhotoPreviewPlan.analogAvailable = false
        check(!MacPhotoPreviewPlan.isEditedState(analogState, atPath: photo.path), "Analog-only photo is unedited without an Analog engine")
        check(MacPhotoPreviewPlan.isEditedState(MacPhotoEditState(settings: settings, filmID: ""), atPath: photo.path), "Other edits still mark edited without an Analog engine")
        MacPhotoPreviewPlan.analogAvailable = true
        check(MacPhotoPreviewPlan.isEditedState(analogState, atPath: photo.path), "Analog-only photo is edited with an Analog engine")
        MacPhotoPreviewPlan.analogAvailable = false
        check(MacPhotoPreviewPlan.editedRevision(for: analogState, atPath: photo.path) == nil,
              "Analog-only photo has no edited revision without an Analog engine (matches isEdited)")
        MacPhotoPreviewPlan.analogAvailable = true
        check(MacPhotoPreviewPlan.editedRevision(for: analogState, atPath: photo.path) != nil,
              "Analog-only photo has an edited revision with an Analog engine")
        let analogRecord = MacPhotoEditRecord(identity: try OriginalFileIdentity(photo), state: analogState)
        let plainRecord = MacPhotoEditRecord(identity: try OriginalFileIdentity(photo), state: MacPhotoEditState(settings: settings, filmID: ""))
        MacPhotoPreviewPlan.analogAvailable = true
        let analogKeyOn = try MacPhotoPreviewPlan(record: analogRecord, films: []).key
        let plainKeyOn = try MacPhotoPreviewPlan(record: plainRecord, films: []).key
        MacPhotoPreviewPlan.analogAvailable = false
        let analogKeyOff = try MacPhotoPreviewPlan(record: analogRecord, films: []).key
        let plainKeyOff = try MacPhotoPreviewPlan(record: plainRecord, films: []).key
        check(analogKeyOn != analogKeyOff, "thumbnail cache key differs by engine availability when Analog is enabled")
        check(plainKeyOn == plainKeyOff, "thumbnail cache key is unchanged by engine availability without enabled Analog")
        MacPhotoPreviewPlan.analogAvailable = savedAnalogAvailable
        let first = try MacPhotoPreviewPlan(record: edited, films: [])
        check(try first.isCurrent(in: store, films: []))
        try store.save(photo, state: defaults)
        check(try !first.isCurrent(in: store, films: []))
        check(!MacPhotoPreviewPlan.isEdited(try store.readState(for: photo)))
        var turn = GeometrySettings(); turn.quarterTurns = 1; settings.geometry = turn
        let geometry = MacPhotoEditRecord(identity: edited.identity, state: .init(settings: settings, filmID: ""))
        check(try MacPhotoPreviewPlan(record: geometry, films: []).key != first.key)
        let lut = root.appendingPathComponent("look.cube")
        try Data("first".utf8).write(to: lut)
        let lookState = MacPhotoEditState(settings: settings, filmID: "look")
        let film = Film(name: "Test", url: lut, managedID: "look")
        let lookRecord = MacPhotoEditRecord(identity: edited.identity, state: lookState)
        let before = try MacPhotoPreviewPlan(record: lookRecord, films: [film])
        try Data("second".utf8).write(to: lut)
        check(try MacPhotoPreviewPlan(record: lookRecord, films: [film]).key != before.key)
        let x3fEditsDir = root.appendingPathComponent("x3f-preview-edits")
        let x3fStore = try MacEditPersistence(directory: x3fEditsDir)
        let x3fFlagsURL = root.appendingPathComponent("flags-only.X3F")
        let x3fEditedURL = root.appendingPathComponent("edited.X3F")
        try Data("FOVb-flags".utf8).write(to: x3fFlagsURL)
        try Data("FOVb-edited".utf8).write(to: x3fEditedURL)
        var x3fFlags = Adjustments()
        x3fFlags.x3fMode = .normal
        x3fFlags.aiDenoiseEnabled = true
        x3fFlags.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, vignetting: true)
        try x3fStore.save(x3fFlagsURL, state: .init(settings: x3fFlags, filmID: ""))
        var x3fEdited = x3fFlags
        x3fEdited.exposure = 0.6
        x3fEdited.lensCorrection?.profileID = "sigma-45"
        try x3fStore.save(x3fEditedURL, state: .init(settings: x3fEdited, filmID: ""))
        let x3fEditsJSON = x3fEditsDir.appendingPathComponent("edits.json")
        let x3fRawBefore = try Data(contentsOf: x3fEditsJSON)
        let readFlags = try x3fStore.readState(for: x3fFlagsURL)
        check(!MacPhotoPreviewPlan.isEdited(readFlags), "Mac thumbnail read-only state does not mark flags-only old normal X3F as edited")
        let readEdited = try x3fStore.readState(for: x3fEditedURL)
        check(MacPhotoPreviewPlan.isEdited(readEdited), "Mac thumbnail read-only state keeps real edits on old normal X3F")
        let x3fPlan = try MacPhotoPreviewPlan(record: readEdited, films: [], aiModelDirectory: nil)
        check(try x3fPlan.isCurrent(in: x3fStore, films: [], aiModelDirectory: nil),
              "Mac thumbnail plan succeeds without AI model manifest and matches store currency")
        let unrepairedEditedState = MacPhotoEditState(settings: x3fEdited, filmID: "")
        let planRevision = MacPhotoPreviewPlan.editedRevision(for: unrepairedEditedState, atPath: x3fEditedURL.path)
        let storeRevision = MacEditPersistence.editedRevision(for: unrepairedEditedState, atPath: x3fEditedURL.path, analogAvailable: true)
        check(planRevision != nil && planRevision == storeRevision,
              "MacPhotoPreviewPlan.editedRevision matches MacEditPersistence.editedRevision for legacy normal X3F")
        let unrepairedRecord = MacPhotoEditRecord(identity: try OriginalFileIdentity(x3fEditedURL), state: unrepairedEditedState)
        final class Capture: @unchecked Sendable {
            let lock = NSLock()
            var prepareAICalled = false
            var renderedSettings: Adjustments?
        }
        let x3fCapture = Capture()
        let x3fSampleImage: CGImage = {
            let cs = CGColorSpaceCreateDeviceRGB()
            var px: [UInt8] = [180, 120, 60, 255]
            let ctx = CGContext(data: &px, width: 1, height: 1, bitsPerComponent: 8, bytesPerRow: 4,
                                space: cs, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
            return ctx.makeImage()!
        }()
        let x3fPreviews = MacEditedPhotoPreviews(
            editDirectory: x3fEditsDir,
            cacheDirectory: root.appendingPathComponent("x3f-preview-cache"),
            thumbnails: PhotoThumbnails(),
            prepareAI: { _, _, _ in x3fCapture.lock.lock(); x3fCapture.prepareAICalled = true; x3fCapture.lock.unlock() },
            renderThumbnail: { _, settings, _ in
                x3fCapture.lock.lock(); x3fCapture.renderedSettings = settings; x3fCapture.lock.unlock()
                return x3fSampleImage
            }
        )
        _ = try await x3fPreviews.image(for: unrepairedRecord)
        check(!x3fCapture.prepareAICalled && !x3fPreviews.isRunningAIThumbnail,
              "Repaired normal X3F thumbnail render must not invoke prepareAI or mark AI thumbnail running")
        check(x3fCapture.renderedSettings?.aiDenoiseEnabled == false && x3fCapture.renderedSettings?.lensSettings.isEnabled == false &&
              x3fCapture.renderedSettings?.exposure == 0.6,
              "MacPhotoPreviewWorker must render thumbnail with repaired settings from plan.record")
        check((try Data(contentsOf: x3fEditsJSON)) == x3fRawBefore,
              "Mac thumbnail read-only path leaves edits.json untouched on disk")
        try store.save(photo, state: lookState)
        let previews = MacEditedPhotoPreviews(editDirectory: root.appendingPathComponent("edits"), cacheDirectory: root.appendingPathComponent("cache"))
        previews.films = [film]
        previews.watch(photo)
        _ = try await previews.record(for: photo)
        for replacement in ["third", "fourth"] {
            let revision = previews.revision
            try Data(replacement.utf8).write(to: lut, options: .atomic)
            for _ in 0..<200 where previews.revision == revision { try await Task.sleep(nanoseconds: 10_000_000) }
            check(previews.revision > revision)
            _ = try await previews.record(for: photo)
        }
        try FileManager.default.removeItem(at: lut)
        _ = try await previews.record(for: photo)
        let missingRevision = previews.revision
        try Data("restored".utf8).write(to: lut, options: .atomic)
        for _ in 0..<200 where previews.revision == missingRevision { try await Task.sleep(nanoseconds: 10_000_000) }
        check(previews.revision > missingRevision)
        previews.unwatch(photo)
        print("PASS: repeated atomic resource replacement and missing resource restoration refresh visible previews")
        try Data([4, 5, 6, 7]).write(to: photo)
        check(try !first.isCurrent(in: store, films: []))
        check(!MacPhotoPreviewPlan.isEdited(try store.readState(for: photo)))
        let image = NSImage(size: NSSize(width: 160, height: 80), flipped: false) { rect in
            NSColor.red.setFill(); rect.fill(); return true
        }.cgImage(forProposedRect: nil, context: nil, hints: nil)!
        let data = try MacPhotoPreviewPlan.thumbnailData(image, edge: 64)
        let decoded = NSImage(data: data)!
        check(decoded.size == NSSize(width: 64, height: 32))
        let renderedPhoto = root.appendingPathComponent("rendered.png")
        let bitmap = NSBitmapImageRep(cgImage: image)
        try bitmap.representation(using: .png, properties: [:])!.write(to: renderedPhoto)
        var renderSettings = Adjustments(); renderSettings.exposureMode = .sensor; renderSettings.exposure = 1.0
        try store.save(renderedPhoto, state: .init(settings: renderSettings, filmID: ""))
        let isolatedThumbnails = PhotoThumbnails()
        let cachedPreviews = MacEditedPhotoPreviews(editDirectory: root.appendingPathComponent("edits"),
            cacheDirectory: root.appendingPathComponent("render-cache"), thumbnails: isolatedThumbnails)
        let record1 = try await cachedPreviews.record(for: renderedPhoto)
        let firstImage = try await cachedPreviews.image(for: record1)
        let firstStats = await cachedPreviews.renderStats()
        check(firstStats.renders == 1 && firstStats.decodes == 1)
        let secondImage = try await cachedPreviews.image(for: record1)
        let secondStats = await cachedPreviews.renderStats()
        check(secondImage === firstImage && secondStats.renders == 1 && secondStats.diskReads == 0 && secondStats.decodes == 1)
        check(cachedPreviews.cachedThumbnail(for: renderedPhoto)?.image === firstImage)
        check(await cachedPreviews.hasCachedEngine() == false,
              "Single-item thumbnail render releases cached RenderEngine once the worker queue drains")
        try store.save(renderedPhoto, state: defaults)
        check(cachedPreviews.cachedThumbnail(for: renderedPhoto) == nil, "store.save automatically invalidates cachedThumbnail without manual invalidateEdited")
        check(await cachedPreviews.cachedImage(for: record1) == nil)
        print("PASS: semantic edit status, reset, source/resource changes, stale plans, proportional preview")

        try await verifyWorkerEngineLifecycleAndAIModelPassthrough(in: root, sampleImage: image)
        print("PASS: MacPhotoPreviewWorker batch reuse, queue-drain release, editor-busy/reclaim release, and custom aiModelDirectory pass-through")

        try await verifyEditorModelIntegration(in: root, sampleImage: image)
        print("PASS: EditorModel automatic invalidation, single-pass reset/undo idempotency, and look-removal tile cleanup")

        try await verifyIdleMaskEditsReuseTheShownPhoto(in: root, sampleImage: image)
        print("PASS: painting a mask without adjustments never renders the sidebar thumbnail again")

        try await verifyAIThumbnailPreparationProgress(in: root, sampleImage: image)
        print("PASS: AI thumbnail preparation progress indicator updates, clears on exit/cancel, and enforces single-actor memory cap")

        try await verifyDownloadedAIModelThumbnailAndRefresh(in: root, sampleImage: image)
        print("PASS: unbundled downloaded AI model resolves for thumbnails and model install/remove triggers preview refresh")

        try await PhotoIdentityPreviewChecks.run()
    }

    @MainActor static func verifyWorkerEngineLifecycleAndAIModelPassthrough(in root: URL, sampleImage: CGImage) async throws {
        let dir = root.appendingPathComponent("worker-lifecycle-test", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let cacheDir = dir.appendingPathComponent("cache", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)

        let bitmap = NSBitmapImageRep(cgImage: sampleImage)
        let pngBytes = bitmap.representation(using: .png, properties: [:])!
        let store = try MacEditPersistence(directory: editsDir)
        var settings = Adjustments()
        settings.exposureMode = .sensor
        settings.exposure = 0.8

        func makePhoto(_ name: String) throws -> URL {
            let url = dir.appendingPathComponent(name)
            try pngBytes.write(to: url)
            try store.save(url, state: .init(settings: settings, filmID: ""))
            return url
        }

        final class RenderGate: @unchecked Sendable {
            private let lock = NSLock()
            private var pauseFile: String?
            private var entered = false
            private var releaseSemaphore = DispatchSemaphore(value: 0)

            func arm(fileName: String) {
                lock.lock()
                pauseFile = fileName
                entered = false
                releaseSemaphore = DispatchSemaphore(value: 0)
                lock.unlock()
            }

            func clear() {
                lock.lock()
                pauseFile = nil
                entered = false
                lock.unlock()
            }

            func onBeforeRender(_ url: URL) {
                lock.lock()
                let shouldPause = pauseFile == url.lastPathComponent
                let sem = releaseSemaphore
                if shouldPause { entered = true }
                lock.unlock()
                if shouldPause {
                    sem.wait()
                }
            }

            var hasEntered: Bool {
                lock.lock(); defer { lock.unlock() }
                return entered
            }

            func release() {
                lock.lock()
                let sem = releaseSemaphore
                pauseFile = nil
                lock.unlock()
                sem.signal()
            }
        }

        let gate = RenderGate()
        let previews = MacEditedPhotoPreviews(
            editDirectory: editsDir,
            cacheDirectory: cacheDir,
            thumbnails: PhotoThumbnails(),
            onBeforeRender: { gate.onBeforeRender($0) }
        )

        let p1 = try makePhoto("batch-1.png")
        let p2 = try makePhoto("batch-2.png")
        let r1 = try await previews.record(for: p1)
        let r2 = try await previews.record(for: p2)

        gate.arm(fileName: "batch-1.png")
        let t1 = Task { @MainActor in try await previews.image(for: r1) }
        for _ in 0..<200 where !gate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(gate.hasEntered, "Wave 1 first thumbnail entered worker")
        let t2 = Task { @MainActor in try await previews.image(for: r2) }
        for _ in 0..<200 where previews.pendingImageRequestCount < 2 {
            await Task.yield()
        }
        check(previews.pendingImageRequestCount == 2, "Wave 1 second thumbnail queued before first completed")
        gate.release()
        _ = try await t1.value
        _ = try await t2.value
        check(await previews.engineBuildCount() == 1,
              "MacPhotoPreviewWorker reuses a single RenderEngine across an active batch")
        check(await previews.hasCachedEngine() == false,
              "MacPhotoPreviewWorker releases cached RenderEngine automatically when the queue drains")

        let p3 = try makePhoto("wave2-1.png")
        let r3 = try await previews.record(for: p3)
        _ = try await previews.image(for: r3)
        check(await previews.engineBuildCount() == 2,
              "New wave after queue-drain release builds a fresh RenderEngine")
        check(await previews.hasCachedEngine() == false,
              "Wave 2 releases cached RenderEngine on drain")

        let p4 = try makePhoto("busy-1.png")
        let p5 = try makePhoto("busy-2.png")
        let r4 = try await previews.record(for: p4)
        let r5 = try await previews.record(for: p5)
        let buildsBeforeBusy = await previews.engineBuildCount()
        gate.arm(fileName: "busy-1.png")
        let t4 = Task { @MainActor in try await previews.image(for: r4) }
        for _ in 0..<200 where !gate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        let t5 = Task { @MainActor in try await previews.image(for: r5) }
        for _ in 0..<200 where previews.pendingImageRequestCount < 2 {
            await Task.yield()
        }
        previews.isEditorBusy = true
        gate.release()
        _ = try await t4.value
        _ = try await t5.value
        previews.isEditorBusy = false
        check(await previews.engineBuildCount() == buildsBeforeBusy + 2,
              "Setting isEditorBusy = true mid-batch reclaims cached RenderEngine before the queued sibling runs")
        check(await previews.hasCachedEngine() == false,
              "Cached RenderEngine stays released after editor-busy batch completes")

        let p6 = try makePhoto("reclaim-1.png")
        let p7 = try makePhoto("reclaim-2.png")
        let r6 = try await previews.record(for: p6)
        let r7 = try await previews.record(for: p7)
        let buildsBeforeReclaim = await previews.engineBuildCount()
        gate.arm(fileName: "reclaim-1.png")
        let t6 = Task { @MainActor in try await previews.image(for: r6) }
        for _ in 0..<200 where !gate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        let t7 = Task { @MainActor in try await previews.image(for: r7) }
        for _ in 0..<200 where previews.pendingImageRequestCount < 2 {
            await Task.yield()
        }
        previews.reclaimEngine()
        gate.release()
        _ = try await t6.value
        _ = try await t7.value
        check(await previews.engineBuildCount() == buildsBeforeReclaim + 2,
              "reclaimEngine() mid-batch releases cached RenderEngine so the queued sibling rebuilds")
        check(await previews.hasCachedEngine() == false,
              "Cached RenderEngine is nil after reclaim batch drains")

        let customModelDir = dir.appendingPathComponent("custom-ai-model", isDirectory: true)
        try FileManager.default.createDirectory(at: customModelDir, withIntermediateDirectories: true)
        check(RenderEngine.resolvedAIModelDirectory != customModelDir,
              "Injected custom aiModelDirectory differs from default RenderEngine.resolvedAIModelDirectory")
        let customGate = RenderGate()
        let customPreviews = MacEditedPhotoPreviews(
            editDirectory: editsDir,
            cacheDirectory: dir.appendingPathComponent("custom-cache", isDirectory: true),
            thumbnails: PhotoThumbnails(),
            aiModelDirectory: customModelDir,
            onBeforeRender: { customGate.onBeforeRender($0) }
        )
        let p8 = try makePhoto("custom-ai-1.png")
        let p9 = try makePhoto("custom-ai-2.png")
        let r8 = try await customPreviews.record(for: p8)
        let r9 = try await customPreviews.record(for: p9)
        customGate.arm(fileName: "custom-ai-1.png")
        let t8 = Task { @MainActor in try await customPreviews.image(for: r8) }
        for _ in 0..<200 where !customGate.hasEntered {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        let t9 = Task { @MainActor in try await customPreviews.image(for: r9) }
        for _ in 0..<200 where customPreviews.pendingImageRequestCount < 2 {
            await Task.yield()
        }
        customGate.release()
        _ = try await t8.value
        _ = try await t9.value
        check(await customPreviews.engineBuildCount() == 1,
              "Custom aiModelDirectory is passed to RenderEngine(aiModelDirectory:) so consecutive batch thumbnails reuse 1 engine without spurious rebuilds")
        check(await customPreviews.hasCachedEngine() == false,
              "Custom aiModelDirectory batch releases cached RenderEngine on queue drain")
    }

    @MainActor static func verifyAIThumbnailPreparationProgress(in root: URL, sampleImage: CGImage) async throws {
        let dir = root.appendingPathComponent("ai-progress-test", isDirectory: true)
        let editsDir = dir.appendingPathComponent("edits", isDirectory: true)
        let cacheDir = dir.appendingPathComponent("cache", isDirectory: true)
        let aiModelDir = dir.appendingPathComponent("DualDn", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: aiModelDir, withIntermediateDirectories: true)
        try Data("{\"version\":1}".utf8).write(to: aiModelDir.appendingPathComponent("manifest.json"))

        let firstPhoto = dir.appendingPathComponent("ai-one.DNG")
        let secondPhoto = dir.appendingPathComponent("ai-two.DNG")
        let cancelPhoto = dir.appendingPathComponent("ai-cancel.DNG")
        for url in [firstPhoto, secondPhoto, cancelPhoto] {
            try Data("raw-fixture-\(url.lastPathComponent)".utf8).write(to: url)
        }

        let store = try MacEditPersistence(directory: editsDir)
        var aiSettings = Adjustments()
        aiSettings.aiDenoiseEnabled = true
        aiSettings.exposure = 0.4
        for url in [firstPhoto, secondPhoto, cancelPhoto] {
            try store.save(url, state: MacPhotoEditState(settings: aiSettings, filmID: ""))
        }

        final class ConcurrencyProbe: @unchecked Sendable {
            private let lock = NSLock()
            private var active = 0
            private var maxActive = 0
            private var calls = 0
            private var enteredFirst = false
            private var enteredCancel = false
            let releaseFirst = DispatchSemaphore(value: 0)
            let releaseCancel = DispatchSemaphore(value: 0)

            func enter(_ url: URL) -> Int {
                lock.lock()
                calls += 1
                let count = calls
                active += 1
                maxActive = max(maxActive, active)
                if url.lastPathComponent == "ai-one.DNG" { enteredFirst = true }
                if url.lastPathComponent == "ai-cancel.DNG" { enteredCancel = true }
                lock.unlock()
                if url.lastPathComponent == "ai-one.DNG" {
                    releaseFirst.wait()
                } else if url.lastPathComponent == "ai-cancel.DNG" {
                    releaseCancel.wait()
                }
                return count
            }

            func leave() {
                lock.lock()
                active -= 1
                lock.unlock()
            }

            var hasEnteredFirst: Bool {
                lock.lock(); defer { lock.unlock() }
                return enteredFirst
            }

            var hasEnteredCancel: Bool {
                lock.lock(); defer { lock.unlock() }
                return enteredCancel
            }

            var maxConcurrent: Int {
                lock.lock(); defer { lock.unlock() }
                return maxActive
            }
        }

        let probe = ConcurrencyProbe()
        let previews = MacEditedPhotoPreviews(
            editDirectory: editsDir,
            cacheDirectory: cacheDir,
            thumbnails: PhotoThumbnails(),
            aiModelDirectory: aiModelDir,
            prepareAI: { url, _, progress in
                _ = probe.enter(url)
                defer { probe.leave() }
                _ = progress.report(phase: 2, completed: 1, total: 4)
                if progress.isCancelled {
                    throw CancellationError()
                }
                _ = progress.report(phase: 3, completed: 3, total: 4)
                _ = progress.report(phase: 4, completed: 4, total: 4)
            },
            renderThumbnail: { _, _, _ in sampleImage }
        )

        var observedProgress: [AIPreparationProgress?] = []
        let sub = previews.$aiPreparationProgress.sink { observedProgress.append($0) }
        defer { sub.cancel() }

        let rec1 = try await previews.record(for: firstPhoto)
        let rec2 = try await previews.record(for: secondPhoto)
        let task1 = Task { try await previews.image(for: rec1) }
        for _ in 0..<200 where !probe.hasEnteredFirst {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(probe.hasEnteredFirst, "First AI thumbnail entered prepareAI")
        let task2 = Task { try await previews.image(for: rec2) }

        for _ in 0..<50 where previews.aiPreparationProgress?.path != rec1.identity.path {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(previews.aiPreparationProgress?.path == rec1.identity.path,
              "Active AI preparation exposes progress for the running tile")
        check(probe.maxConcurrent == 1,
              "Second AI tile stays queued behind single-actor memory cap while first runs")

        probe.releaseFirst.signal()
        _ = try await task1.value
        _ = try await task2.value
        for _ in 0..<50 where previews.aiPreparationProgress != nil {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(probe.maxConcurrent == 1, "MacPhotoPreviewWorker preserves maxConcurrent == 1 across sequential AI tasks")
        check(previews.aiPreparationProgress == nil, "aiPreparationProgress clears to nil on completion")
        check(observedProgress.compactMap { $0 }.contains { $0.path == rec1.identity.path && $0.phase == 4 && $0.done == 4 && $0.total == 4 },
              "Multi-phase AI progress updates were observed for first tile")
        check(observedProgress.compactMap { $0 }.contains { $0.path == rec2.identity.path },
              "Second queued AI tile also emitted progress once active")

        let recCancel = try await previews.record(for: cancelPhoto)
        let cancelTask = Task { try await previews.image(for: recCancel) }
        for _ in 0..<200 where !probe.hasEnteredCancel {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(probe.hasEnteredCancel, "Cancel test tile entered prepareAI")
        for _ in 0..<50 where previews.aiPreparationProgress?.path != recCancel.identity.path {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        cancelTask.cancel()
        probe.releaseCancel.signal()
        _ = try? await cancelTask.value
        for _ in 0..<50 where previews.aiPreparationProgress != nil {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(previews.aiPreparationProgress == nil, "aiPreparationProgress clears to nil on cancellation")
    }

    @MainActor static func verifyEditorModelIntegration(in root: URL, sampleImage: CGImage) async throws {
        _ = NSApplication.shared
        let workDir = root.appendingPathComponent("editor-integration", isDirectory: true)
        let looksDir = workDir.appendingPathComponent("looks", isDirectory: true)
        let editsDir = workDir.appendingPathComponent("edits", isDirectory: true)
        let batchDir = workDir.appendingPathComponent("batch", isDirectory: true)
        let previewCacheDir = workDir.appendingPathComponent("preview-cache", isDirectory: true)
        try FileManager.default.createDirectory(at: workDir, withIntermediateDirectories: true)

        let photo = workDir.appendingPathComponent("editor-photo.png")
        let bitmap = NSBitmapImageRep(cgImage: sampleImage)
        try bitmap.representation(using: .png, properties: [:])!.write(to: photo)

        let thumbnails = PhotoThumbnails()
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: previewCacheDir, thumbnails: thumbnails)
        let model = EditorModel(lookDirectory: looksDir, editDirectory: editsDir, batchDirectory: batchDir)

        let window = SidebarThumbnail.window(model, previews)
        defer { window.contentView = nil; window.close() }

        model.open(photo)
        await waitEditorIdle(model)
        check(model.error == nil && model.result != nil, "EditorModel opened photo")

        var tile = WorkspacePhotoTileState()
        await tile.refresh(url: photo, previews: previews)
        let uneditedImg = tile.thumbnail
        check(uneditedImg != nil && !tile.edited && !tile.adjustedThumbnail, "Initial tile shows unedited thumbnail")
        check(thumbnails.decodeCount == 1, "Initial unedited decode count == 1")

        model.settings.exposure = 1.2
        model.edited()
        check(model.saveEdits(), "EditorModel saveEdits succeeded")
        check(previews.cachedThumbnail(for: photo) == nil,
              "EditorModel.saveEdits automatically invalidated stale unedited presentation")
        await waitEditorIdle(model)
        for _ in 0..<100 where previews.cachedThumbnail(for: photo) == nil {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        await tile.refresh(url: photo, previews: previews)
        let editedExposureImg = tile.thumbnail
        check(editedExposureImg != nil && editedExposureImg !== uneditedImg && tile.edited && tile.adjustedThumbnail,
              "Tile updated to edited thumbnail after EditorModel save")

        let thumbInvBeforeReset = thumbnails.editedInvalidationCount
        let previewInvBeforeReset = previews.editedInvalidationCount
        guard case .prepared(let resetAll) = model.prepareReset(scope: .all) else {
            check(false, "prepareReset(.all) must succeed")
            return
        }
        check(model.commitReset(resetAll) && model.saveEdits(), "EditorModel Reset All saved")
        check(thumbnails.editedInvalidationCount == thumbInvBeforeReset + 1 && previews.editedInvalidationCount == previewInvBeforeReset + 1,
              "Reset All invalidates edited cache exactly once on commit")

        await tile.refresh(url: photo, previews: previews)
        check(!tile.edited && !tile.adjustedThumbnail && tile.thumbnail === uneditedImg,
              "Tile displays cached unedited thumbnail right after Reset All")
        check(previews.cachedThumbnail(for: photo)?.image === uneditedImg && previews.cachedThumbnail(for: photo)?.isEdited == false,
              "Unedited cachedThumbnail active before exact frame completion")

        await waitEditorIdle(model)
        try await Task.sleep(nanoseconds: 50_000_000)

        check(thumbnails.editedInvalidationCount == thumbInvBeforeReset + 1 && previews.editedInvalidationCount == previewInvBeforeReset + 1,
              "Exact frame completion after Reset All does NOT trigger a second invalidation")
        var rebuiltAfterReset = WorkspacePhotoTileState()
        rebuiltAfterReset.appear(url: photo, previews: previews)
        check(rebuiltAfterReset.thumbnail === uneditedImg && !rebuiltAfterReset.edited && !rebuiltAfterReset.adjustedThumbnail,
              "Rebuilt tile after Reset All exact render synchronously hits unedited thumbnail without miss/flash")

        model.undoAdjustment()
        await waitEditorIdle(model)
        for _ in 0..<100 where previews.cachedThumbnail(for: photo)?.isEdited != true {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        await tile.refresh(url: photo, previews: previews)
        check(tile.edited && tile.adjustedThumbnail, "First undo restored edited state")

        let thumbInvBeforeUndoToDefault = thumbnails.editedInvalidationCount
        let previewInvBeforeUndoToDefault = previews.editedInvalidationCount
        model.undoAdjustment()
        check(thumbnails.editedInvalidationCount == thumbInvBeforeUndoToDefault + 1 && previews.editedInvalidationCount == previewInvBeforeUndoToDefault + 1,
              "Undo back to unmodified invalidates edited cache once")
        await tile.refresh(url: photo, previews: previews)
        await waitEditorIdle(model)
        try await Task.sleep(nanoseconds: 50_000_000)
        check(thumbnails.editedInvalidationCount == thumbInvBeforeUndoToDefault + 1 && previews.editedInvalidationCount == previewInvBeforeUndoToDefault + 1,
              "Exact frame completion after Undo to unmodified does NOT trigger a second invalidation")
        var rebuiltAfterUndo = WorkspacePhotoTileState()
        rebuiltAfterUndo.appear(url: photo, previews: previews)
        check(rebuiltAfterUndo.thumbnail === uneditedImg && !rebuiltAfterUndo.edited,
              "Rebuilt tile after Undo to unmodified synchronously hits unedited thumbnail")

        let lutSource = workDir.appendingPathComponent("TestLook.cube")
        let lutText = "#Gamma:F-Log2 to Model Test\n#Gamut:F-Gamut to ITU-R BT.709\nLUT_3D_SIZE 2\n" +
            Array(repeating: "0.8 0.2 0.1\n", count: 8).joined()
        try lutText.write(to: lutSource, atomically: true, encoding: .utf8)
        model.importLook(lutSource)
        await waitEditorIdle(model)
        guard let importedFilm = model.selectedFilm, let lookID = importedFilm.managedID else {
            check(false, "importLook must select imported managed look")
            return
        }
        model.edited()
        check(model.saveEdits(), "Saved custom look adjustment")
        await waitEditorIdle(model)
        for _ in 0..<100 where previews.cachedThumbnail(for: photo)?.isEdited != true {
            try await Task.sleep(nanoseconds: 10_000_000)
        }

        var mountedLookTile = WorkspacePhotoTileState()
        await mountedLookTile.refresh(url: photo, previews: previews)
        let oldLookImg = mountedLookTile.thumbnail
        check(oldLookImg != nil && oldLookImg !== uneditedImg && mountedLookTile.adjustedThumbnail && mountedLookTile.notice == nil,
              "Mounted tile shows custom look edited thumbnail")

        model.removeLook(id: lookID)
        await waitEditorIdle(model)
        check(model.missingFilm && model.previewOutdated, "EditorModel marks removed look missing and preview outdated")
        check(previews.cachedThumbnail(for: photo) == nil,
              "EditorModel.removeLook invalidates synchronous edited thumbnail cache")

        await mountedLookTile.refresh(url: photo, previews: previews)
        check(mountedLookTile.thumbnail !== oldLookImg && mountedLookTile.thumbnail === uneditedImg && !mountedLookTile.adjustedThumbnail && mountedLookTile.notice == "预览未更新",
              "Mounted tile drops stale look thumbnail and falls back to original after EditorModel.removeLook")

        var rebuiltLookTile = WorkspacePhotoTileState()
        rebuiltLookTile.appear(url: photo, previews: previews)
        check(rebuiltLookTile.thumbnail == nil, "Rebuilt tile onAppear does not load stale look thumbnail")
        await rebuiltLookTile.refresh(url: photo, previews: previews)
        check(rebuiltLookTile.thumbnail !== oldLookImg && rebuiltLookTile.thumbnail === uneditedImg && !rebuiltLookTile.adjustedThumbnail && rebuiltLookTile.notice == "预览未更新",
              "Rebuilt tile after EditorModel.removeLook shows original fallback instead of stale look thumbnail")

        var sensorNeutral = Adjustments()
        sensorNeutral.exposureMode = .sensor
        let sensorState = MacPhotoEditState(settings: sensorNeutral, filmID: "")
        var modified = Adjustments()
        modified.exposure = 0.5
        let modifiedState = MacPhotoEditState(settings: modified, filmID: "")
        for ext in ["tiff", "tif", "heic"] {
            let path = "/tmp/mn3-sample.\(ext)"
            let url = URL(fileURLWithPath: path)
            check(PhotoInputClassification.isRasterInput(url) && RenderEngine.isRasterInput(url),
                  "\(ext) is classified as raster on both paths")
            check(MacPhotoPreviewPlan.isEditedState(sensorState, atPath: path) ==
                  (MacEditPersistence.editedRevision(for: sensorState, atPath: path, analogAvailable: true) != nil) &&
                  !MacPhotoPreviewPlan.isEditedState(sensorState, atPath: path),
                  "Neutral .sensor state is unedited for \(ext) on both paths")
            check(MacPhotoPreviewPlan.isEditedState(modifiedState, atPath: path) ==
                  (MacEditPersistence.editedRevision(for: modifiedState, atPath: path, analogAvailable: true) != nil) &&
                  MacPhotoPreviewPlan.isEditedState(modifiedState, atPath: path),
                  "Exposure-modified state is edited for \(ext) on both paths")
        }
        let rawPath = "/tmp/mn3-sample.arw"
        let rawURL = URL(fileURLWithPath: rawPath)
        check(!PhotoInputClassification.isRasterInput(rawURL) && !RenderEngine.isRasterInput(rawURL),
              "ARW is classified as non-raster on both paths")
        check(MacPhotoPreviewPlan.isEditedState(sensorState, atPath: rawPath) ==
              (MacEditPersistence.editedRevision(for: sensorState, atPath: rawPath, analogAvailable: true) != nil) &&
              MacPhotoPreviewPlan.isEditedState(sensorState, atPath: rawPath),
              "RAW .sensor state differs from default .preview on both paths")
    }

    /// 给还没有调整的蒙版涂抹不改变照片：侧栏缩略图跟上新记录，但不重新显影。
    @MainActor static func verifyIdleMaskEditsReuseTheShownPhoto(in root: URL, sampleImage: CGImage) async throws {
        let workDir = root.appendingPathComponent("idle-mask", isDirectory: true)
        let editsDir = workDir.appendingPathComponent("edits", isDirectory: true)
        try FileManager.default.createDirectory(at: workDir, withIntermediateDirectories: true)
        let photo = workDir.appendingPathComponent("photo.png"), other = workDir.appendingPathComponent("other.png")
        for url in [photo, other] {
            try NSBitmapImageRep(cgImage: sampleImage).representation(using: .png, properties: [:])!.write(to: url)
        }
        let previews = MacEditedPhotoPreviews(editDirectory: editsDir, cacheDirectory: workDir.appendingPathComponent("cache"),
                                              thumbnails: PhotoThumbnails())
        let model = EditorModel(lookDirectory: workDir.appendingPathComponent("looks"), editDirectory: editsDir,
                                batchDirectory: workDir.appendingPathComponent("batch"))
        // 写盘慢一些：记录还没写进磁盘就交过去的画面会被缩略图拒收。
        model.editStore = try MacEditPersistence(directory: editsDir, writeData: { data, url in
            Thread.sleep(forTimeInterval: 0.1)
            try data.write(to: url, options: .atomic)
        })
        let window = SidebarThumbnail.window(model, previews, photo: photo)
        defer { window.contentView = nil; window.close() }

        func rendersThumbnail(_ label: String, _ edit: () -> Void) async throws -> Int {
            let before = await previews.renderStats().renders
            edit()
            for _ in 0..<1000 where model.busy || model.dirty || model.hasPendingEditCommits { try await Task.sleep(nanoseconds: 5_000_000) }
            let record = try MacEditPersistence(directory: editsDir).readState(for: photo)
            check(record.state == model.editState(settings: model.settings), "\(label) is saved")
            var shown: NSImage?
            for _ in 0..<1000 where shown == nil || previews.pendingImageRequestCount > 0 {
                try await Task.sleep(nanoseconds: 5_000_000)
                shown = await previews.cachedImage(for: record)
            }
            check(shown != nil, "The sidebar thumbnail follows: \(label)")
            return await previews.renderStats().renders - before
        }
        func paint(erase: Bool = false) {
            model.maskBrushErase = erase
            check(model.beginMaskBrushStroke(at: LocalMaskPoint(x: 0.2, y: 0.5)), "Stroke starts")
            model.appendMaskBrushPoint(LocalMaskPoint(x: 0.8, y: 0.5))
            model.endMaskBrushStroke()
        }

        model.open(photo)
        await waitEditorIdle(model)
        _ = try await rendersThumbnail("exposure") { model.settings.exposure = 1.2 }
        let developed = model.result!.image
        model.selectLocalEditMode(.localMasks)
        var renders = [String: Int]()
        renders["new mask"] = try await rendersThumbnail("new mask") { model.createMaskLayer(kind: .brush) }
        renders["stroke"] = try await rendersThumbnail("stroke") { paint() }
        renders["erasing"] = try await rendersThumbnail("erasing") { paint(erase: true) }
        renders["two quick strokes"] = try await rendersThumbnail("two quick strokes") { paint(); paint() }
        renders["name"] = try await rendersThumbnail("name") { model.renameMaskLayer(id: model.settings.localMaskSettings.layers[0].id, name: "sky") }
        renders["name saved at once"] = try await rendersThumbnail("name saved at once") {
            model.renameMaskLayer(id: model.settings.localMaskSettings.layers[0].id, name: "sea")
            check(model.saveEdits(), "Name saves")
        }
        renders["dragged opacity"] = try await rendersThumbnail("dragged opacity") {
            model.setInteracting(true)
            for value in 1...5 { model.settings.localMaskSettings.layers[0].components[0].opacity = Double(100 - value) }
            model.setInteracting(false)
        }
        for step in 1...4 { renders["undo \(step)"] = try await rendersThumbnail("undo \(step)") { model.undoAdjustment() } }
        for step in 1...4 { renders["redo \(step)"] = try await rendersThumbnail("redo \(step)") { model.redoAdjustment() } }
        check(model.result!.image === developed, "Idle mask edits keep the developed photo")
        check(renders.values.allSatisfy { $0 == 0 }, "Idle mask edits rendered the thumbnail: \(renders.filter { $0.value > 0 })")

        // 刚画完就换照片：旧画面不能记到新照片名下。
        paint()
        model.open(other)
        for _ in 0..<400 where model.file != other || model.busy || model.importing {
            check(model.completedEditPreview.map { $0.record.identity.path.hasSuffix("photo.png") } != false, "The old frame stays with its own photo")
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(model.file == other && model.completedEditPreview?.record.identity.path.hasSuffix("photo.png") == true,
              "An unedited photo hands over nothing")
    }

    @MainActor static func verifyDownloadedAIModelThumbnailAndRefresh(in root: URL, sampleImage: CGImage) async throws {
        _ = NSApplication.shared
        let workDir = root.appendingPathComponent("downloaded-ai-thumb", isDirectory: true)
        let storageRoot = workDir.appendingPathComponent("model-storage", isDirectory: true)
        let looksDir = workDir.appendingPathComponent("looks", isDirectory: true)
        let editsDir = workDir.appendingPathComponent("edits", isDirectory: true)
        let batchDir = workDir.appendingPathComponent("batch", isDirectory: true)
        let cacheDir = workDir.appendingPathComponent("cache", isDirectory: true)
        try FileManager.default.createDirectory(at: storageRoot, withIntermediateDirectories: true)

        let manifestBytes = Data("{\"version\":1,\"model\":\"downloaded-test\"}".utf8)
        let manifestSha = String(repeating: "a", count: 64)
        let descriptor = AIModelPackageDescriptor(
            platform: "macos-arm64",
            url: "https://example.invalid/model.tar.gz",
            archiveName: "model.tar.gz",
            archiveSha256: String(repeating: "b", count: 64),
            archiveBytes: 128,
            manifestSha256: manifestSha,
            unpackedBytes: UInt64(manifestBytes.count),
            entries: [
                AIModelArchiveEntry(path: "manifest.json", kind: .file, bytes: UInt64(manifestBytes.count), sha256: manifestSha),
            ]
        )
        let isolatedStore = AIModelPackageStore(storageRoot: storageRoot, descriptor: descriptor)
        let manager = AIModelPackageManager(
            store: isolatedStore,
            isRuntimeSupported: { true },
            overrideProvider: { nil },
            bundledProvider: { nil }
        )

        let previousStore = RenderEngine.aiModelStore
        let previousOverride = RenderEngine.aiModelOverrideDirectory
        RenderEngine.aiModelStore = isolatedStore
        RenderEngine.aiModelOverrideDirectory = nil
        defer {
            RenderEngine.aiModelStore = previousStore
            RenderEngine.aiModelOverrideDirectory = previousOverride
        }
        check(RenderEngine.bundledAIModel == nil, "Test binary has no bundled AI model")
        check(RenderEngine.resolvedAIModelDirectory == nil, "Initially no downloaded AI model is installed")

        let photo = workDir.appendingPathComponent("ai-edited.DNG")
        try Data("raw-fixture-bytes".utf8).write(to: photo)
        let editStore = try MacEditPersistence(directory: editsDir)
        var aiSettings = Adjustments()
        aiSettings.aiDenoiseEnabled = true
        aiSettings.exposure = 0.35
        try editStore.save(photo, state: MacPhotoEditState(settings: aiSettings, filmID: ""))

        let model = EditorModel(lookDirectory: looksDir, editDirectory: editsDir, batchDirectory: batchDir, aiModelManager: manager)
        let previews = MacEditedPhotoPreviews(
            editDirectory: editsDir,
            cacheDirectory: cacheDir,
            thumbnails: PhotoThumbnails(),
            prepareAI: { _, _, _ in },
            renderThumbnail: { _, _, _ in sampleImage }
        )

        var tile = WorkspacePhotoTileState()
        await tile.refresh(url: photo, previews: previews)
        check(!tile.adjustedThumbnail && tile.notice == "预览未更新",
              "Without downloaded model, AI-edited tile falls back with '预览未更新'")

        let installedDir = isolatedStore.installedDirectoryURL!
        try FileManager.default.createDirectory(at: installedDir, withIntermediateDirectories: true)
        try manifestBytes.write(to: installedDir.appendingPathComponent("manifest.json"))

        let revisionBeforeInstall = previews.revision
        manager.refresh()
        for _ in 0..<50 where previews.revision == revisionBeforeInstall {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(previews.revision > revisionBeforeInstall,
              "EditorModel AI model install-state change triggers MacEditedPhotoPreviews.refresh()")
        check(RenderEngine.resolvedAIModelDirectory == installedDir,
              "RenderEngine.resolvedAIModelDirectory resolves the downloaded model directory")

        let record = try await previews.record(for: photo)
        let plan = try MacPhotoPreviewPlan(record: record, films: [])
        check(plan.resourceURLs.contains(installedDir.appendingPathComponent("manifest.json")),
              "MacPhotoPreviewPlan tracks downloaded manifest.json with no bundled model")

        await tile.refresh(url: photo, previews: previews)
        check(tile.adjustedThumbnail && tile.notice == nil && tile.thumbnail != nil,
              "AI-edited tile renders edited thumbnail using downloaded model")

        let revisionBeforeRemove = previews.revision
        check(model.canRemoveDownloadedAIModel, "Idle EditorModel allows removing downloaded model")
        model.removeDownloadedAIModel()
        for _ in 0..<50 where previews.revision == revisionBeforeRemove {
            try await Task.sleep(nanoseconds: 5_000_000)
        }
        check(previews.revision > revisionBeforeRemove,
              "EditorModel AI model removal triggers MacEditedPhotoPreviews.refresh()")
        check(RenderEngine.resolvedAIModelDirectory == nil, "Removed model is no longer resolved")
        await tile.refresh(url: photo, previews: previews)
        check(!tile.adjustedThumbnail && tile.notice == "预览未更新",
              "After model removal, AI-edited tile drops stale thumbnail and reports '预览未更新'")
    }
}
