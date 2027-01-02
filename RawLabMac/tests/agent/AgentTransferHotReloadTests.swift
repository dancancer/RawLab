import RawLabKit
import AppKit

private func check(_ value: @autoclosure () throws -> Bool, _ label: String) throws {
    guard try value() else { throw NSError(domain: label, code: 1) }
    print("PASS: \(label)")
}

private func waitUntil(_ timeout: TimeInterval = 3.0, _ condition: () -> Bool) -> Bool {
    let deadline = Date().addingTimeInterval(timeout)
    while !condition() && Date() < deadline {
        RunLoop.main.run(until: Date().addingTimeInterval(0.02))
    }
    return condition()
}

private func rendered(_ model: EditorModel) throws {
    let ok = waitUntil(30.0) { !model.busy }
    try check(ok && model.result != nil && model.error == nil, "native preview completes")
}

private func rasterMaskImportChecks(_ model: EditorModel, exported: Data) throws {
    func transfer(width: Int, data: String) throws -> Data {
        var document = try JSONSerialization.jsonObject(with: exported) as! [String: Any]
        let raster: [String: Any] = ["width": width, "height": 2, "encoding": "zlib-r8", "data": data]
        document["local_masks"] = ["layers": [["id": "l1", "name": "Subject", "adjustments": ["exposure_ev": 0.5],
            "components": [["id": "c1", "kind": "raster", "op": "add", "raster": raster]]]]]
        return try JSONSerialization.data(withJSONObject: document)
    }
    let good = "eNpj+N/gAAAEQQHA"
    let before = model.settings
    for (label, width, data) in [("one changed byte", 2, "eNpj+N/gAAAEQQHB"), ("the wrong size", 3, good), ("text that is not base64", 2, "not base64!!")] {
        var rejected = false
        do { try model.importAdjustmentTransfer(data: transfer(width: width, data: data)) } catch AdjustmentTransferError.invalidPayload { rejected = true }
        try check(rejected && model.settings == before, "an image mask with \(label) is rejected and the photo stays unchanged")
    }
    try model.importAdjustmentTransfer(data: transfer(width: 2, data: good))
    try check(model.settings.localMaskSettings.layers.count == 1, "an intact image mask is imported")
    try rendered(model)
    model.undoAdjustment()
    try check(model.settings == before, "importing an image mask is 1-step undoable")
}

@main struct AgentTransferHotReloadTests {
    static func main() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("rawlab-mac-hotreload-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }

        let photo = root.appendingPathComponent("photo.png")
        let pixels = [UInt8](repeating: 128, count: 12 * 12 * 3)
        let image = CGImage(
            width: 12,
            height: 12,
            bitsPerComponent: 8,
            bitsPerPixel: 24,
            bytesPerRow: 36,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.none.rawValue),
            provider: CGDataProvider(data: Data(pixels) as CFData)!,
            decode: nil,
            shouldInterpolate: false,
            intent: .defaultIntent
        )!
        let destination = CGImageDestinationCreateWithURL(photo as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(destination, image, nil)
        guard CGImageDestinationFinalize(destination) else { fatalError("fixture write failed") }

        let editDir = root.appendingPathComponent("Edits")
        let presetDir = root.appendingPathComponent("Presets")
        let model = EditorModel(
            lookDirectory: root.appendingPathComponent("Looks"),
            editDirectory: editDir,
            batchDirectory: root.appendingPathComponent("Batch"),
            presetDirectory: presetDir
        )
        model.open(photo)
        try rendered(model)

        model.prepareAIOperation = { _, _, _ in }
        model.settings.exposure = 0.55
        model.settings.contrast = 1.12
        model.settings.aiDenoiseEnabled = true
        try check(waitUntil(3.0) { !model.aiState.isRunning }, "AI denoise stub settles")
        try check(model.saveEdits(), "initial adjustment save succeeds")

        let exportedData = try model.exportAdjustmentTransferData()
        let exportedPayload = try AdjustmentTransferPayload.decodeTransferJSON(exportedData)
        try check(abs((exportedPayload[.exposure]?.number ?? 0) - 0.55) < 1e-6, "exported transfer JSON preserves exposure even with AI denoise enabled")

        model.settings.exposure = -0.25
        model.settings.contrast = 0.9
        model.settings.aiDenoiseEnabled = false
        try check(model.saveEdits(), "reset state before JSON import saves")

        try model.importAdjustmentTransfer(data: exportedData)
        try check(abs(model.settings.exposure - 0.55) < 1e-6 && abs(model.settings.contrast - 1.12) < 1e-6,
                  "importing transfer JSON updates EditorModel sliders")
        model.undoAdjustment()
        try check(abs(model.settings.exposure - (-0.25)) < 1e-6, "importing transfer JSON is 1-step undoable")
        try rasterMaskImportChecks(model, exported: exportedData)

        let txCountBeforeSelfSave = model.adjustmentSession?.transactions.count ?? 0
        model.settings.exposure = 0.3
        model.edited()
        _ = waitUntil(2.0) { !model.dirty && !model.hasPendingEditCommits }
        RunLoop.main.run(until: Date().addingTimeInterval(0.15))
        try check(!model.hasActiveExternalReloadBanner, "self-write suppresses external reload banner")
        try check((model.adjustmentSession?.transactions.count ?? 0) == txCountBeforeSelfSave + 1,
                  "self-write creates only normal edit transaction without spurious reload transaction")

        let externalStore = try MacEditPersistence(directory: editDir)
        let identity = try OriginalFileIdentity(photo)
        var extAdj1 = Adjustments()
        extAdj1.exposureMode = .sensor
        extAdj1.exposure = 0.95
        extAdj1.saturation = 1.14
        _ = try externalStore.saveState(identity: identity, state: MacPhotoEditState(settings: extAdj1, filmID: ""))

        let autoReloaded = waitUntil(3.0) {
            abs(model.settings.exposure - 0.95) < 1e-6 && abs(model.settings.saturation - 1.14) < 1e-6
        }
        try check(autoReloaded && !model.hasActiveExternalReloadBanner && !model.dirty,
                  "clean state auto-reloads external edits.json changes without showing banner")
        model.undoAdjustment()
        try check(abs(model.settings.exposure - 0.3) < 1e-6,
                  "external auto-reload is 1-step undoable")

        model.redoAdjustment()
        try check(abs(model.settings.exposure - 0.95) < 1e-6, "external reload redo restores 0.95")

        model.setInteracting(true)
        model.settings.exposure = -0.85
        model.edited()
        try check(model.hasUnsavedManualDraft, "EditorModel reports active unsaved manual draft")

        var extAdj2 = Adjustments()
        extAdj2.exposureMode = .sensor
        extAdj2.exposure = 1.4
        extAdj2.contrast = 1.33
        _ = try externalStore.saveState(identity: identity, state: MacPhotoEditState(settings: extAdj2, filmID: ""))

        let bannerShown = waitUntil(3.0) { model.hasActiveExternalReloadBanner }
        try check(bannerShown, "unsaved manual draft triggers non-blocking external reload banner")
        try check(abs(model.settings.exposure - (-0.85)) < 1e-6,
                  "unsaved manual draft sliders are preserved when external update arrives")

        model.keepCurrentManualDraftOnExternalUpdate()
        try check(!model.hasActiveExternalReloadBanner && abs(model.settings.exposure - (-0.85)) < 1e-6,
                  "keeping manual draft dismisses banner while keeping -0.85")

        Thread.sleep(forTimeInterval: 0.05)
        var extAdj3 = Adjustments()
        extAdj3.exposureMode = .sensor
        extAdj3.exposure = 1.65
        extAdj3.contrast = 1.42
        _ = try externalStore.saveState(identity: identity, state: MacPhotoEditState(settings: extAdj3, filmID: ""))

        let bannerResurfaced = waitUntil(3.0) { model.hasActiveExternalReloadBanner }
        try check(bannerResurfaced, "subsequent external update re-surfaces reload banner")

        model.reloadFromExternalUpdate()
        try check(!model.hasActiveExternalReloadBanner && !model.dirty &&
                  abs(model.settings.exposure - 1.65) < 1e-6 && abs(model.settings.contrast - 1.42) < 1e-6,
                  "clicking Reload Sliders applies external edit and clears draft")
        model.undoAdjustment()
        try check(abs(model.settings.exposure - 0.95) < 1e-6,
                  "Reload Sliders action is 1-step undoable")

        let initialPresetRev = model.presetLibraryRevision
        let externalPresetStore = AdjustmentPresetStore(directory: presetDir)
        let context = model.adjustmentTransferContext(for: photo)
        let presetPayload = try MacAdjustmentTransfer.capture(
            scope: .custom([.exposure]),
            snapshot: model.editState(settings: model.settings),
            context: context
        )
        _ = try externalPresetStore.create(name: "Agent Preset", payload: presetPayload)
        let presetNotified = waitUntil(3.0) { model.presetLibraryRevision > initialPresetRev }
        try check(presetNotified, "external presets.json write bumps presetLibraryRevision")

        model.beginGeometryDraft()
        try check(model.hasUnsavedManualDraft, "un-dirtied geometry draft marks hasUnsavedManualDraft")
        var extAdj4 = Adjustments()
        extAdj4.exposureMode = .sensor
        extAdj4.exposure = 1.85
        _ = try externalStore.saveState(identity: identity, state: MacPhotoEditState(settings: extAdj4, filmID: ""))
        let bannerOnDraft = waitUntil(3.0) { model.hasActiveExternalReloadBanner }
        try check(bannerOnDraft, "external edit during un-dirtied geometry draft shows banner")
        model.keepCurrentManualDraftOnExternalUpdate()
        try check(!model.hasActiveExternalReloadBanner, "Keep Manual Draft dismisses banner")
        model.cancelGeometryDraft()
        let reloadedAfterCancel = waitUntil(3.0) { abs(model.settings.exposure - 1.85) < 1e-6 }
        try check(reloadedAfterCancel, "cancelling un-dirtied geometry draft re-triggers external check and auto-reloads")

        try rendered(model)

        let repoRoot = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
        let buildDir = ProcessInfo.processInfo.environment["RAWLAB_BUILD_DIR"]
            ?? repoRoot.appendingPathComponent("lutools/build-macos").path
        let cliPath = URL(fileURLWithPath: buildDir).appendingPathComponent("sony2fuji").path
        try check(FileManager.default.isExecutableFile(atPath: cliPath), "sony2fuji CLI binary exists at \(cliPath)")

        func runCliSubcommand(_ flag: String, requestObject: [String: Any]) throws -> [String: Any] {
            let reqFile = root.appendingPathComponent("cli-req-\(UUID().uuidString).json")
            let reqData = try JSONSerialization.data(withJSONObject: requestObject, options: [.sortedKeys])
            try reqData.write(to: reqFile)
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: cliPath)
            proc.arguments = [flag, "--request", reqFile.path, "--json"]
            let outPipe = Pipe()
            let errPipe = Pipe()
            proc.standardOutput = outPipe
            proc.standardError = errPipe
            try proc.run()
            proc.waitUntilExit()
            let stdoutData = outPipe.fileHandleForReading.readDataToEndOfFile()
            let stderrText = String(data: errPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
            try check(proc.terminationStatus == 0, "\(flag) exited 0 (stderr: \(stderrText))")
            let envelope = try JSONSerialization.jsonObject(with: stdoutData) as? [String: Any]
            try check((envelope?["ok"] as? Bool) == true, "\(flag) envelope ok=true")
            return envelope?["result"] as? [String: Any] ?? [:]
        }

        let cliPresetRevBefore = model.presetLibraryRevision
        let cliPresetRes = try runCliSubcommand("--save-preset", requestObject: [
            "data_dir": root.path,
            "name": "Live CLI Look",
            "is_raw": true,
            "processing_version": 3,
            "values": [
                "light.exposure": -0.75,
                "light.curve.apply_to_luminosity": true,
                "color.grading.balance": -10.0,
            ],
        ])
        try check((cliPresetRes["action"] as? String) == "created", "live CLI save_preset created preset")
        let cliPresetWatched = waitUntil(3.0) { model.presetLibraryRevision > cliPresetRevBefore }
        try check(cliPresetWatched, "live CLI save_preset bumps EditorModel.presetLibraryRevision")
        let cliPresetsList = try externalPresetStore.list()
        try check(cliPresetsList.contains(where: { $0.name == "Live CLI Look" }),
                  "AdjustmentPresetStore decodes live CLI presets.json entry")

        let cliSyncRes = try runCliSubcommand("--sync-photo-edit", requestObject: [
            "data_dir": root.path,
            "photo_path": photo.path,
            "is_raster": true,
            "adjustments": [
                "exposure": -1.25,
                "contrast": 18.0,
                "white_balance_mode": "relative",
                "temperature": 6100.0,
                "tint": 6.0,
            ],
        ])
        try check((cliSyncRes["action"] as? String) == "updated", "live CLI sync_photo_edit updated record")
        let cliEditReloaded = waitUntil(3.0) {
            abs(model.settings.exposure - (-1.25)) < 1e-6 && abs(model.settings.contrast - 1.18) < 1e-6
        }
        try check(cliEditReloaded && !model.hasActiveExternalReloadBanner,
                  "EditorModel hot-reloads live CLI --sync-photo-edit update")
        try rendered(model)

        let v014PresetRevBefore = model.presetLibraryRevision
        let allSelBands: [String: [String: Double]] = [
            "reds": ["cyan": -12.0, "magenta": 6.0, "yellow": 4.0, "black": 0.0],
            "yellows": ["cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0],
            "greens": ["cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0],
            "cyans": ["cyan": 10.0, "magenta": 0.0, "yellow": -6.0, "black": 0.0],
            "blues": ["cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0],
            "magentas": ["cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0],
            "whites": ["cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0],
            "neutrals": ["cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0],
            "blacks": ["cyan": 0.0, "magenta": 0.0, "yellow": 0.0, "black": 0.0],
        ]
        let allBwMixer: [String: Double] = [
            "red": 22.0, "orange": 16.0, "yellow": 8.0, "green": -10.0,
            "aqua": -20.0, "blue": -28.0, "purple": 6.0, "magenta": 4.0,
        ]
        let swatch: [String: Any] = [
            "src_hue": 20.0, "src_saturation": 0.28, "src_luminance": 0.72,
            "hue_shift": 2.0, "saturation_shift": -6.0, "luminance_shift": 1.0,
            "variance": -30.0, "range": 50.0, "hue_range": 45.0,
            "sat_range": 50.0, "lum_range": 55.0, "enabled": true,
        ]
        let v014PresetRes = try runCliSubcommand("--save-preset", requestObject: [
            "data_dir": root.path,
            "name": "Live CLI V014",
            "is_raw": true,
            "processing_version": 3,
            "values": [
                "color.calibration.shadow_tint": -10.0,
                "color.calibration.red_hue": 8.0,
                "color.calibration.red_saturation": 12.0,
                "color.calibration.green_hue": -4.0,
                "color.calibration.green_saturation": 5.0,
                "color.calibration.blue_hue": -9.0,
                "color.calibration.blue_saturation": 14.0,
                "color.point_color": ["swatches": [swatch]],
                "color.selective_color": ["method": "absolute", "bands": allSelBands],
                "color.bw.enabled": true,
                "color.bw.mixer": allBwMixer,
                "effects.texture": 24.5,
                "effects.grain.tone_curve": "negative_asymmetric",
                "effects.grain.format_preset": "135",
                "effects.halation.amount": 18.0,
                "effects.halation.threshold": 82.0,
                "effects.halation.radius": 44.0,
                "effects.halation.hue": -8.0,
                "effects.bloom.amount": 14.0,
                "effects.bloom.threshold": 70.0,
                "effects.bloom.radius": 48.0,
                "detail.sharpening.luminance_v2": true,
                "detail.sharpening.radius": 1.35,
                "detail.sharpening.detail": 38.0,
                "detail.sharpening.masking": 62.0,
                "geometry.lens.defringe_purple_amount": 5.0,
                "geometry.lens.defringe_purple_hue": 40.0,
                "geometry.lens.defringe_green_amount": 3.5,
                "geometry.lens.defringe_green_hue": 60.0,
            ],
        ])
        try check((v014PresetRes["action"] as? String) == "created", "live CLI save_preset v0.14.0 created preset")
        let v014PresetWatched = waitUntil(3.0) { model.presetLibraryRevision > v014PresetRevBefore }
        try check(v014PresetWatched, "live CLI v0.14.0 save_preset bumps EditorModel.presetLibraryRevision")
        let v014PresetsList = try externalPresetStore.list()
        try check(v014PresetsList.contains(where: { $0.name == "Live CLI V014" }),
                  "AdjustmentPresetStore decodes v0.14.0 CLI presets.json entry")

        let v014SyncRes = try runCliSubcommand("--sync-photo-edit", requestObject: [
            "data_dir": root.path,
            "photo_path": photo.path,
            "is_raster": true,
            "adjustments": [
                "texture": 24.5,
                "calibration": ["shadow_tint": -10.0, "red_hue": 8.0],
                "point_color": ["swatches": [swatch]],
                "selective_color": ["method": "absolute", "bands": allSelBands],
                "bw": ["enabled": true, "mixer": allBwMixer],
                "sharpen_v2": ["luminance_v2": true, "radius": 1.35, "detail": 38.0, "masking": 62.0],
                "film_optics": ["halation_amount": 18.0, "bloom_amount": 14.0],
                "photo_effects": ["grain_tone_curve": "negative_asymmetric", "grain_format_preset": "135"],
                "lens_correction": ["defringe_purple_amount": 5.0, "defringe_green_amount": 3.5],
            ],
        ])
        try check((v014SyncRes["action"] as? String) == "updated", "live CLI v0.14.0 sync_photo_edit updated record")
        let v014EditReloaded = waitUntil(3.0) {
            abs(model.settings.atmosphereSettings.texture - 24.5) < 1e-6 &&
            abs(model.settings.calibrationSettings.shadowTint - (-10.0)) < 1e-6 &&
            model.settings.pointColorSettings.swatches.count == 1 &&
            model.settings.selectiveColorSettings.method == .absolute &&
            model.settings.bwMixerSettings.enabled &&
            model.settings.sharpenV2Settings.luminanceV2 &&
            abs(model.settings.sharpenV2Settings.masking - 62.0) < 1e-6 &&
            abs(model.settings.filmOpticsSettings.halationAmount - 18.0) < 1e-6 &&
            model.settings.effectSettings.grainToneCurve == .negativeAsymmetric &&
            model.settings.effectSettings.grainFormatPreset == .film135 &&
            abs(model.settings.lensSettings.defringePurpleAmount - 5.0) < 1e-6
        }
        try check(v014EditReloaded && !model.hasActiveExternalReloadBanner,
                  "EditorModel hot-reloads live CLI v0.14.0 --sync-photo-edit update")
        try rendered(model)

        let canonicalPhoto = root.appendingPathComponent("canonical-v2-photo.png")
        let canonicalDest = CGImageDestinationCreateWithURL(canonicalPhoto as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(canonicalDest, image, nil)
        guard CGImageDestinationFinalize(canonicalDest) else { fatalError("canonical fixture write failed") }
        let canonicalIdentity = try OriginalFileIdentity(canonicalPhoto)
        let editsFile = editDir.appendingPathComponent("edits.json")
        var rawEditsObj = try JSONSerialization.jsonObject(with: Data(contentsOf: editsFile)) as! [String: Any]
        var rawRecords = rawEditsObj["records"] as! [String: Any]
        rawRecords[canonicalPhoto.path] = [
            "identity": [
                "fileNumber": canonicalIdentity.fileNumber,
                "modified": canonicalIdentity.modified.timeIntervalSinceReferenceDate,
                "path": canonicalIdentity.path,
                "size": canonicalIdentity.size,
            ],
            "state": [
                "filmID": "builtin:astia",
                "settings": [
                    "settingsVersion": 2,
                    "processing": ["family": "rawlab", "quality": "standard", "version": 3],
                    "exposureMode": "scene",
                    "whiteBalanceMode": "camera",
                    "contrast": 1.25,
                    "lutID": "builtin:astia",
                ],
            ],
        ]
        rawEditsObj["records"] = rawRecords
        let seededData = try JSONSerialization.data(withJSONObject: rawEditsObj, options: [.sortedKeys])
        try seededData.write(to: editsFile, options: .atomic)

        let canonicalSyncRes = try runCliSubcommand("--sync-photo-edit", requestObject: [
            "data_dir": root.path,
            "photo_path": canonicalPhoto.path,
            "is_raster": true,
            "adjustments": ["exposure": 0.4],
        ])
        try check((canonicalSyncRes["action"] as? String) == "updated", "CLI sync_photo_edit updates CanonicalV2+lutID record")
        let decodedCanonical = try externalStore.readState(for: canonicalPhoto)
        try check(abs((decodedCanonical.state?.settings.exposure ?? 0) - 0.4) < 1e-6 &&
                  abs((decodedCanonical.state?.settings.contrast ?? 0) - 1.25) < 1e-6 &&
                  decodedCanonical.state?.filmID == "builtin:astia",
                  "MacEditPersistence decodes CanonicalV2+lutID record after CLI --sync-photo-edit")

        let overlapPhoto = root.appendingPathComponent("overlap-photo.png")
        let overlapDest = CGImageDestinationCreateWithURL(overlapPhoto as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(overlapDest, image, nil)
        guard CGImageDestinationFinalize(overlapDest) else { fatalError("overlap fixture write failed") }

        let writeEntered = DispatchSemaphore(value: 0)
        let allowWrite = DispatchSemaphore(value: 0)
        let blockLock = NSLock()
        var blockNextWrite = false
        model.editStore = try MacEditPersistence(directory: editDir, writeData: { data, url in
            let shouldBlock: Bool = {
                blockLock.lock(); defer { blockLock.unlock() }
                if blockNextWrite { blockNextWrite = false; return true }
                return false
            }()
            if shouldBlock {
                writeEntered.signal()
                _ = allowWrite.wait(timeout: .now() + 5.0)
            }
            try data.write(to: url, options: .atomic)
        })
        model.open(overlapPhoto)
        try rendered(model)

        model.settings.exposure = 0.25
        try check(model.saveEdits(), "overlap baseline saves")
        try check(!model.hasPendingEditCommits, "overlap baseline has no pending commits")

        model.setInteracting(true)
        model.settings.exposure = -0.45
        model.edited()
        try check(model.hasUnsavedManualDraft, "overlap manual draft is active")

        let overlapIdentity = try OriginalFileIdentity(overlapPhoto)
        var extOverlap = Adjustments()
        extOverlap.exposureMode = .sensor
        extOverlap.exposure = 1.75
        _ = try externalStore.saveState(identity: overlapIdentity, state: MacPhotoEditState(settings: extOverlap, filmID: ""))
        try check(waitUntil(3.0) { model.hasActiveExternalReloadBanner },
                  "external edit during draft surfaces reload banner before in-flight save")

        blockLock.lock()
        blockNextWrite = true
        blockLock.unlock()
        model.setInteracting(false)
        try check(writeEntered.wait(timeout: .now() + 3.0) == .success,
                  "in-flight async save entered writeData")
        try check(model.hasPendingEditCommits,
                  "hasPendingEditCommits is true while async save is in flight")
        try check(model.hasActiveExternalReloadBanner,
                  "reload banner remains active while in-flight save is blocked")

        DispatchQueue.global().asyncAfter(deadline: .now() + 0.25) {
            allowWrite.signal()
        }
        let beforeAccept = Date()
        model.reloadFromExternalUpdate()
        let acceptElapsed = Date().timeIntervalSince(beforeAccept)
        try check(acceptElapsed < 0.15,
                  "reloadFromExternalUpdate returns immediately without blocking main thread on in-flight commit")
        try check(model.hasPendingEditCommits,
                  "in-flight commit stays pending until background write completes")
        try check(model.hasActiveExternalReloadBanner && model.deferredExternalReloadAccept && model.deferredExternalEditsCheck,
                  "reload banner and deferred accept flags stay active until deferred reload accept flushes")
        try check(abs(model.settings.exposure - (-0.45)) < 1e-6,
                  "deferred reload accept does not overwrite sliders before in-flight commit drains")

        try check(waitUntil(3.0) { !model.hasPendingEditCommits && !model.hasActiveExternalReloadBanner },
                  "deferred reload accept applies automatically after in-flight commit drains")
        try check(!model.deferredExternalReloadAccept && !model.deferredExternalEditsCheck,
                  "deferred reload accept flags clear once external reload is applied")
        try check(!model.dirty && abs(model.settings.exposure - 1.75) < 1e-6,
                  "deferred reload accept adopts external state 1.75 after commit drain")
        model.undoAdjustment()
        try check(abs(model.settings.exposure - (-0.45)) < 1e-6,
                  "deferred reload accept remains 1-step undoable to the drained in-flight edit")

        // 导出的调整文件只写文件名，不含本机目录、用户名或盘符；同名导入不跳过；应用内复制给“来源+另外两张”仍排除来源。
        let transferEditDir = root.appendingPathComponent("TransferEdits")
        let transferModel = EditorModel(
            lookDirectory: root.appendingPathComponent("Looks"),
            editDirectory: transferEditDir,
            batchDirectory: root.appendingPathComponent("TransferBatch"),
            presetDirectory: root.appendingPathComponent("TransferPresets")
        )
        let transferStore = try MacEditPersistence(directory: transferEditDir)
        let userDir = root.appendingPathComponent("alice_mac_secret/旅行相册", isDirectory: true)
        try FileManager.default.createDirectory(at: userDir, withIntermediateDirectories: true)
        let unicodeSource = userDir.appendingPathComponent("摄影样片_🌅.png")
        let otherOne = userDir.appendingPathComponent("另外一张_1.png")
        let otherTwo = userDir.appendingPathComponent("另外一张_2.png")
        for targetURL in [unicodeSource, otherOne, otherTwo] {
            try FileManager.default.copyItem(at: photo, to: targetURL)
        }
        transferModel.open(unicodeSource)
        try rendered(transferModel)
        transferModel.settings.exposure = 0.72
        transferModel.settings.contrast = 1.18
        try check(transferModel.saveEdits(), "unicode source photo saves")

        let unicodeExported = try transferModel.exportAdjustmentTransferData()
        let unicodeExportedText = String(decoding: unicodeExported, as: UTF8.self)
        let unicodeDecoded = try AdjustmentTransferPayload.decodeTransferJSON(unicodeExported)
        try check(unicodeDecoded.source.identifier == "摄影样片_🌅.png",
                  "Mac export writes only filename in source.identifier")
        try check(!unicodeExportedText.contains("alice_mac_secret") &&
                  !unicodeExportedText.contains("旅行相册") &&
                  !unicodeExportedText.contains("/") &&
                  !unicodeExportedText.contains("\\"),
                  "Mac exported JSON contains no directory separators or username")

        // 重置后导入同名文件（source.identifier == 摄影样片_🌅.png），不能因同名被跳过。
        transferModel.settings.exposure = -0.3
        transferModel.settings.contrast = 0.92
        try check(transferModel.saveEdits(), "reset unicode source before same-name import saves")
        try transferModel.importAdjustmentTransfer(data: unicodeExported)
        try check(abs(transferModel.settings.exposure - 0.72) < 1e-6 && abs(transferModel.settings.contrast - 1.18) < 1e-6,
                  "importing filename-only JSON onto same-named photo applies without skipping")

        // 旧版完整路径文件仍可导入。
        var legacyDoc = try JSONSerialization.jsonObject(with: unicodeExported) as! [String: Any]
        var legacySrc = legacyDoc["source"] as! [String: Any]
        legacySrc["identifier"] = "/Volumes/legacy_mac_user/旧目录/摄影样片_🌅.png"
        legacyDoc["source"] = legacySrc
        let legacyBytes = try JSONSerialization.data(withJSONObject: legacyDoc)
        transferModel.settings.exposure = -0.1
        try check(transferModel.saveEdits(), "state before legacy full-path import saves")
        try transferModel.importAdjustmentTransfer(data: legacyBytes)
        try check(abs(transferModel.settings.exposure - 0.72) < 1e-6,
                  "importing legacy full-path JSON still applies cleanly")

        // 应用内复制仍保留完整路径；同步给“来源照片 + 另外两张”照旧排除来源照片。
        let copiedInApp = try transferModel.copyAdjustments(scope: .custom([.exposure, .contrast]))
        let canonicalSourcePath = unicodeSource.resolvingSymlinksInPath().standardizedFileURL.path
        try check(copiedInApp.source.identifier == canonicalSourcePath,
                  "in-app clipboard keeps full source path")
        let syncOperation = try transferModel.prepareAdjustmentPaste(
            payload: copiedInApp,
            targets: [unicodeSource, otherOne, otherTwo],
            action: .synchronize
        )
        try check(syncOperation.targets.count == 2 && !syncOperation.targets.contains { $0.id == canonicalSourcePath },
                  "in-app synchronize excludes source photo from [source, other1, other2]")
        transferModel.applyAdjustmentPaste(syncOperation)
        try check(transferModel.adjustmentOutcomes.allSatisfy { $0.status == .applied },
                  "in-app synchronize applies to both non-source photos")
        let otherOneEdit = try transferStore.readState(for: otherOne).state
        let otherTwoEdit = try transferStore.readState(for: otherTwo).state
        try check(abs((otherOneEdit?.settings.exposure ?? 0) - 0.72) < 1e-6 &&
                  abs((otherTwoEdit?.settings.exposure ?? 0) - 0.72) < 1e-6,
                  "both non-source photos receive copied adjustments")

        print("ALL AgentTransferHotReloadTests PASSED")
    }
}
