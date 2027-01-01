import RawLabKit
import Foundation

@main
struct EditMemoryTests {
    static func check(_ condition: @autoclosure () throws -> Bool, _ message: String) {
        do {
            guard try condition() else { fatalError(message) }
            print("PASS: \(message)")
        } catch {
            fatalError("\(message): \(error)")
        }
    }

    static func resetAll(_ settings: RawSettings,
                         context: EditorAdjustmentContext = .init(isRaw: true, defaultExposureMode: .scene,
                                                                  cameraTemperature: 6500, cameraTint: 0, analogAvailable: true)) -> RawSettings {
        switch EditorAdjustmentRules.prepareReset(.all, snapshot: PhotoEditState(settings: settings), context: context) {
        case .candidate(let state, _): return state.settings
        case .unchanged: return settings
        case .blocked(let reason): fatalError("unexpected reset block: \(reason)")
        }
    }

    static func main() throws {
        RawLabCoreBackends.fileDetect = CoreFileDetectBackendImpl()
        let defaultObject = try JSONSerialization.jsonObject(with: JSONEncoder().encode(RawSettings.default)) as! [String: Any]
        check((defaultObject["processing"] as? [String: Any])?["version"] as? Int == ProcessingIdentity.current.version,
              "new settings persist current processing identity")
        check(defaultObject["x3fMode"] as? String == "normal-v1", "fresh settings select normal X3F rendering")
        var oldObject = defaultObject
        oldObject.removeValue(forKey: "x3fMode")
        var oldSettings = try JSONDecoder().decode(RawSettings.self, from: JSONSerialization.data(withJSONObject: oldObject))
        oldSettings.exposure = 0.5
        let oldEncoded = try JSONSerialization.jsonObject(with: JSONEncoder().encode(resetAll(oldSettings))) as! [String: Any]
        check(oldEncoded["x3fMode"] as? String == "legacy", "old X3F records and reset preserve legacy pixels")
        var freshEdited = RawSettings.default
        freshEdited.exposure = 0.5
        let freshEncoded = try JSONSerialization.jsonObject(with: JSONEncoder().encode(resetAll(freshEdited))) as! [String: Any]
        check(freshEncoded["x3fMode"] as? String == "normal-v1", "fresh normal mode survives reset")
        for (distortion, tca, vignetting) in [
            (true, false, false),
            (false, true, false),
            (false, false, true),
            (true, true, true),
        ] {
            var switched = RawSettings.default
            switched.x3fMode = .legacy
            switched.exposure = 0.25
            switched.lutID = "preserved-look"
            switched.lensCorrection = LensCorrectionSettings(distortion: distortion, tca: tca,
                autoCrop: false, mode: .manual, profileID: "saved-lens-profile",
                focalLength: 35, cropFactor: 1.5, vignetting: vignetting)
            switched.selectX3fMode(.normal)
            check(switched.x3fMode == .normal &&
                  !switched.lensSettings.distortion && !switched.lensSettings.tca &&
                  !switched.lensSettings.vignetting && !switched.lensSettings.isEnabled,
                  "normal X3F switch disables distortion, TCA and vignetting in the same candidate")
            check(switched.lensSettings.profileID == "saved-lens-profile" &&
                  switched.lensSettings.focalLength == 35 &&
                  switched.lensSettings.cropFactor == 1.5 &&
                  switched.lensSettings.mode == .manual && !switched.lensSettings.autoCrop &&
                  switched.exposure == 0.25 && switched.lutID == "preserved-look",
                  "X3F switch preserves lens preferences and unrelated edits")
            let reopened = try JSONDecoder().decode(RawSettings.self, from: JSONEncoder().encode(switched))
            check(reopened == switched, "normal X3F with disabled lens settings survives persistence")
            switched.selectX3fMode(.legacy)
            check(switched.x3fMode == .legacy &&
                  !switched.lensSettings.distortion && !switched.lensSettings.tca &&
                  !switched.lensSettings.vignetting && !switched.lensSettings.isEnabled,
                  "returning to legacy leaves lens correction disabled")
        }
        for mode: Any in [NSNull(), "future", 1] {
            var invalid = defaultObject
            invalid["x3fMode"] = mode
            do {
                _ = try JSONDecoder().decode(RawSettings.self, from: JSONSerialization.data(withJSONObject: invalid))
                fatalError("invalid X3F mode was accepted")
            } catch is DecodingError { }
        }
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-edit-memory-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let mislabeledX3f = root.appendingPathComponent("sigma.jpeg")
        try Data("FOVb".utf8).write(to: mislabeledX3f)
        let x3fSource = try PhotoImportFile.retainSource(mislabeledX3f)
        defer { PhotoImportFile.release(x3fSource.url) }
        check(x3fSource.isRaw && x3fSource.url.pathExtension == "x3f" && x3fSource.displayName == "sigma.jpeg",
              "The Sigma signature selects X3F and preserves the selected filename")
        let mislabeledDNG = root.appendingPathComponent("digital-negative.jpeg")
        let dngHeader: [UInt8] = [
            0x49, 0x49, 42, 0, 8, 0, 0, 0, 1, 0,
            0x12, 0xc6, 1, 0, 4, 0, 0, 0, 1, 4, 0, 0, 0, 0, 0, 0,
        ]
        try Data(dngHeader).write(to: mislabeledDNG)
        let dngSource = try PhotoImportFile.retainSource(mislabeledDNG)
        defer { PhotoImportFile.release(dngSource.url) }
        check(dngSource.isRaw && dngSource.url.pathExtension == "dng",
              "DNGVersion in the first TIFF directory selects the DNG decoder")

        let extensionlessDng = root.appendingPathComponent("10009876")
        try Data(dngHeader).write(to: extensionlessDng)
        let extlessSource = try PhotoImportFile.retainSource(extensionlessDng)
        defer { PhotoImportFile.release(extlessSource.url) }
        check(extlessSource.isRaw && extlessSource.url.pathExtension == "dng",
              "Extensionless DNG is detected as RAW/dng via core file_detect")

        let jpegNamedDng = root.appendingPathComponent("transcoded.DNG")
        let jpegBytes: [UInt8] = [0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01]
        try Data(jpegBytes).write(to: jpegNamedDng)
        let misnamedJpegSource = try PhotoImportFile.retainSource(jpegNamedDng)
        defer { PhotoImportFile.release(misnamedJpegSource.url) }
        check(!misnamedJpegSource.isRaw && misnamedJpegSource.url.pathExtension == "jpg",
              "JPEG named .DNG is detected as raster/jpg via core file_detect")

        let first = PhotoIdentity(resourceIdentifier: "asset-a")
        let second = PhotoIdentity(resourceIdentifier: "asset-b")
        let sameNameA = root.appendingPathComponent("one/IMG_0001.ARW")
        let sameNameB = root.appendingPathComponent("two/IMG_0001.ARW")
        try FileManager.default.createDirectory(at: sameNameA.deletingLastPathComponent(), withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: sameNameB.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data("first".utf8).write(to: sameNameA)
        try Data("second".utf8).write(to: sameNameB)
        let store = try EditPersistence(directory: root)
        var changed = RawSettings.default
        changed.geometrySettings.cropX = 0.125
        changed.geometrySettings.cropY = 0.25
        changed.geometrySettings.cropWidth = 0.75
        changed.geometrySettings.cropHeight = 0.5
        changed.geometrySettings.quarterTurns = 1
        changed.geometrySettings.flipHorizontal = true
        changed.geometrySettings.straightenDegrees = -4.2
        changed.exposure = 0.75
        changed.exposureMode = .sensor
        changed.hslSettings.set(.saturation, channel: 0, value: -60)
        changed.whiteBalanceMode = .custom
        changed.temperature = 4250
        changed.denoise = RawDenoiseSettings(enabled: true, luma: 10, chroma: 72, coarse: 100)
        changed.effectSettings.vignetteMidpoint = 62
        changed.effectSettings.grainSize = 60
        changed.lensCorrection = LensCorrectionSettings(distortion: true, tca: true, autoCrop: false,
                                                       mode: .manual, profileID: "Maker\n镜头 Model,|\nMount\n1.000000")
        try store.save(first, state: PhotoEditState(settings: changed, filmID: "provia"))

        let reopened = try EditPersistence(directory: root)
        check(try reopened.state(for: first)?.settings.exposure == 0.75, "edit survives restart")
        check(try reopened.state(for: first)?.settings.hslSettings == changed.hslSettings && reopened.state(for: first)?.settings.exposureMode == .sensor,
              "HSL and the selected exposure mode survive restart")
        check(try reopened.state(for: first)?.settings.geometrySettings == changed.geometrySettings, "geometry survives restart")
        check(RawSettings.default.geometrySettings.isIdentity, "new photos default to identity geometry")
        var invalidGeometry = try JSONSerialization.jsonObject(with: JSONEncoder().encode(changed)) as! [String: Any]
        invalidGeometry["geometry"] = ["cropX": 0.5, "cropWidth": 0.75]
        do {
            _ = try JSONDecoder().decode(RawSettings.self, from: JSONSerialization.data(withJSONObject: invalidGeometry))
            fatalError("invalid crop was accepted")
        } catch is DecodingError { }
        check(true, "saved geometry rejects crop outside the canvas")
        check(try reopened.state(for: first)?.settings.denoise == changed.denoise, "denoise survives restart")
        check(try reopened.state(for: first)?.settings.lensCorrection == changed.lensCorrection, "lens configuration survives restart")
        check(LensCorrectionSettings(mode: .manual).coreProfileID == "__rawlab_manual_selection_required__", "manual mode never falls back to automatic")
        check(try reopened.state(for: first)?.settings.effectSettings == changed.effectSettings,
              "photo effects auxiliary values survive restart even when amount is zero")
        check(try reopened.state(for: first)?.settings.whiteBalanceMode == .custom, "white balance mode survives restart")
        check(try reopened.state(for: second) == nil, "unseen photo uses no previous record")
        var legacy = try JSONSerialization.jsonObject(with: JSONEncoder().encode(changed)) as! [String: Any]
        legacy.removeValue(forKey: "processing")
        legacy.removeValue(forKey: "geometry")
        legacy.removeValue(forKey: "denoise")
        legacy.removeValue(forKey: "waveletNoiseReduction")
        legacy.removeValue(forKey: "photoEffects")
        legacy.removeValue(forKey: "displayChromaDenoise")
        legacy.removeValue(forKey: "chromaNoiseReduction")
        legacy.removeValue(forKey: "hsl")
        legacy.removeValue(forKey: "exposureMode")
        legacy.removeValue(forKey: "lensCorrection")
        let legacySettings = try JSONDecoder().decode(RawSettings.self, from: JSONSerialization.data(withJSONObject: legacy))
        check(legacySettings.processing == .legacy, "missing identity preserves released processing")
        let resetLegacy = resetAll(legacySettings)
        check(resetLegacy.processing == .legacy && resetLegacy.exposure == 0 && !resetLegacy.denoise.enabled,
              "reset all preserves legacy processing while clearing adjustments")
        let resetIdentity = PhotoIdentity(resourceIdentifier: "reset-v1")
        try store.save(resetIdentity, state: PhotoEditState(settings: resetLegacy))
        let resetStore = try EditPersistence(directory: root)
        check(try resetStore.state(for: resetIdentity)?.settings.processing == .legacy,
              "legacy reset remains legacy after saving and reopening")
        var scopedSource = RawSettings.default
        scopedSource.processing = .legacy
        scopedSource.x3fMode = .legacy
        scopedSource.exposure = 1
        let scopedContext = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .scene,
                                                     cameraTemperature: 5200, cameraTint: 8, analogAvailable: true)
        guard case .candidate(let scopedReset, _) = EditorAdjustmentRules.prepareReset(.all,
            snapshot: PhotoEditState(settings: scopedSource), context: scopedContext) else {
            fatalError("expected legacy reset candidate")
        }
        check(scopedReset.settings.processing == .legacy, "scoped reset all preserves legacy identity")
        check(scopedReset.settings.x3fMode == .legacy, "scoped reset preserves legacy X3F identity")
        var modeSource = RawSettings.default
        modeSource.exposure = 1
        modeSource.proRAWDecodeVersion = 2
        var modeHDR = try modeSource.withHDRMode(true, sourceIsHDR: true)
        AdjustmentKind.exposure.setValue(2, in: &modeHDR)
        let modeSDR = try modeHDR.withHDRMode(false, sourceIsHDR: true)
        let modeContext = EditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, analogAvailable: true)
        var cleanSDR = modeSDR
        cleanSDR.exposure = 0
        check(!EditorAdjustmentRules.isModified(.all, snapshot: PhotoEditState(settings: cleanSDR), context: modeContext),
              "dormant HDR does not mark normal mode modified")
        guard case .candidate(let sdrAll, _) = EditorAdjustmentRules.prepareReset(.all,
            snapshot: PhotoEditState(settings: modeSDR), context: modeContext) else {
            fatalError("expected normal-mode reset candidate")
        }
        check(sdrAll.settings.hdr == modeSDR.hdr && sdrAll.settings.proRAWDecodeVersion == 2 &&
              !sdrAll.settings.isHDREditing && sdrAll.settings.exposure == 0,
              "normal reset all preserves dormant HDR and decode version")
        check(!EditorAdjustmentRules.isModified(.all, snapshot: sdrAll, context: modeContext),
              "normal reset all clears the all marker despite dormant HDR")
        if case .unchanged = EditorAdjustmentRules.prepareReset(.all, snapshot: sdrAll, context: modeContext) {
            check(true, "normal reset all is idempotent with dormant HDR")
        } else { fatalError("normal reset all repeated with dormant HDR") }
        let backToHDR = try sdrAll.settings.withHDRMode(true, sourceIsHDR: true)
        check(backToHDR.hdr == modeHDR.hdr && AdjustmentKind.exposure.value(from: backToHDR) == 2 &&
              backToHDR.proRAWDecodeVersion == 2, "HDR edit survives a normal reset all")
        guard case .candidate(let hdrAll, _) = EditorAdjustmentRules.prepareReset(.all,
            snapshot: PhotoEditState(settings: modeHDR), context: modeContext) else {
            fatalError("expected HDR reset candidate")
        }
        check(hdrAll.settings.isHDREditing && hdrAll.settings.hdr?.isIdentity == true &&
              hdrAll.settings.exposure == 1 && hdrAll.settings.proRAWDecodeVersion == 2,
              "HDR reset all preserves dormant normal snapshot and decode version")
        check(!EditorAdjustmentRules.isModified(.all, snapshot: hdrAll, context: modeContext),
              "HDR reset all clears the all marker despite dormant normal edits")
        if case .unchanged = EditorAdjustmentRules.prepareReset(.all, snapshot: hdrAll, context: modeContext) {
            check(true, "HDR reset all is idempotent with dormant normal edits")
        } else { fatalError("HDR reset all repeated with dormant normal edits") }
        let backToSDR = try hdrAll.settings.withHDRMode(false, sourceIsHDR: true)
        check(!backToSDR.isHDREditing && backToSDR.exposure == 1 && backToSDR.proRAWDecodeVersion == 2,
              "normal edit survives an HDR reset all")
        try store.save(resetIdentity, state: scopedReset)
        let scopedStore = try EditPersistence(directory: root)
        check(try scopedStore.state(for: resetIdentity)?.settings.processing == .legacy,
              "scoped legacy reset survives save and reopen")
        check(try reopened.state(for: first)?.settings.processing == .current, "processing identity survives restart")
        check(ProcessingIdentity.current.version == 5, "new edits use processing v5")
        for version in [1, 2, 3, 4, 5] {
            var versioned = defaultObject
            versioned["processing"] = ["family": "rawlab", "version": version, "quality": "standard"]
            var settings = try JSONDecoder().decode(RawSettings.self,
                from: JSONSerialization.data(withJSONObject: versioned))
            settings.exposure = 0.5
            settings = resetAll(settings)
            check(settings.processing.version == version, "reset preserves every supported processing version")
        }
        for identity: Any in [NSNull(), ["family": "other", "version": 2, "quality": "standard"],
                             ["family": "rawlab", "version": 6, "quality": "standard"],
                             ["family": "rawlab", "version": 2, "quality": "fast"],
                             ["family": "rawlab", "version": 2, "quality": "standard", "future": true]] {
            var invalid = defaultObject
            invalid["processing"] = identity
            do {
                _ = try JSONDecoder().decode(RawSettings.self, from: JSONSerialization.data(withJSONObject: invalid))
                fatalError("invalid processing identity was accepted")
            } catch is DecodingError { }
        }
        check(true, "unknown or null processing identity rejects before rendering")
        check(legacySettings.geometrySettings.isIdentity, "older records default to identity geometry")
        check(legacySettings.denoise == RawDenoiseSettings(), "older records default to disabled denoise")
        check(!legacySettings.lensSettings.isEnabled, "older records default to disabled lens correction")
        check(legacySettings.effectSettings == PhotoEffectsSettings(), "older records default to disabled photo effects")
        check(legacySettings.hslSettings.isIdentity && legacySettings.exposureMode == .scene, "legacy records preserve scene exposure and no HSL")

        try store.save(sameNameA, state: PhotoEditState(settings: changed))
        var other = RawSettings.default
        other.exposure = -1
        try store.save(sameNameB, state: PhotoEditState(settings: other))
        check(try store.state(for: sameNameA)?.settings.exposure == 0.75, "same names in different locations stay separate")
        check(try store.state(for: sameNameB)?.settings.exposure == -1, "second same-named input keeps its own record")

        try store.reset(first)
        check(try store.state(for: first) == nil, "reset removes the persisted record")
        let failureDirectory = root.appendingPathComponent("failure-store")
        let failureStore = try EditPersistence(directory: failureDirectory)
        try failureStore.save(first, state: PhotoEditState(settings: changed))
        let backup = root.appendingPathComponent("last-good")
        try FileManager.default.moveItem(at: failureDirectory, to: backup)
        try Data("not a directory".utf8).write(to: failureDirectory)
        do {
            try failureStore.save(first, state: PhotoEditState(settings: other))
            fatalError("failed write was accepted")
        } catch { }
        check(try failureStore.state(for: first)?.settings == changed, "failed save does not commit in-memory records")
        let lastGood = try EditPersistence(directory: backup)
        check(try lastGood.state(for: first)?.settings == changed, "failed replacement preserves previous durable records")
        var manualTint = RawSettings.default.customWhiteBalance(cameraTemperature: 5200, cameraTint: 8)
        manualTint.tint = 12
        check(manualTint.temperature == 5200 && manualTint.whiteBalanceMode == .custom,
              "editing tint from camera WB preserves the camera temperature")
        var manualTemperature = RawSettings.default.customWhiteBalance(cameraTemperature: 5200, cameraTint: 8)
        manualTemperature.temperature = 6000
        check(manualTemperature.tint == 8, "editing temperature preserves the camera tint")
        let retained = try PhotoImportFile.retain(sameNameA)
        try FileManager.default.removeItem(at: sameNameA)
        let retainedBytes = try Data(contentsOf: retained)
        check(retainedBytes == Data("first".utf8), "picker callback owns bytes after provider file expires")
        PhotoImportFile.release(retained)
        check(!FileManager.default.fileExists(atPath: retained.path), "temporary picker ownership is released after use")
        PhotoImportFile.release(sameNameB)
        check(FileManager.default.fileExists(atPath: sameNameB.path), "temporary cleanup never removes unrelated inputs")
        let documents = root.appendingPathComponent("Documents", isDirectory: true)
        let inbox = documents.appendingPathComponent("Inbox", isDirectory: true)
        try FileManager.default.createDirectory(at: inbox, withIntermediateDirectories: true)
        let inboxInput = inbox.appendingPathComponent("opened-from-files.x3f")
        try Data("FOVb-inbox".utf8).write(to: inboxInput)
        let inboxSource = try PhotoImportFile.retainSource(inboxInput, documentsDirectory: documents)
        defer { PhotoImportFile.release(inboxSource.url) }
        let inboxBytes = try Data(contentsOf: inboxSource.url)
        check(!FileManager.default.fileExists(atPath: inboxInput.path) &&
              inboxBytes == Data("FOVb-inbox".utf8),
              "Retaining an app Inbox source removes only the copied Inbox original")
        let inboxSibling = documents.appendingPathComponent("Inbox-backup", isDirectory: true)
        try FileManager.default.createDirectory(at: inboxSibling, withIntermediateDirectories: true)
        let siblingInput = inboxSibling.appendingPathComponent("sibling.x3f")
        try Data("FOVb-sibling".utf8).write(to: siblingInput)
        let siblingSource = try PhotoImportFile.retainSource(siblingInput, documentsDirectory: documents)
        defer { PhotoImportFile.release(siblingSource.url) }
        check(FileManager.default.fileExists(atPath: siblingInput.path) &&
              !PhotoImportFile.isApplicationInboxFile(siblingInput, documentsDirectory: documents),
              "An Inbox-like sibling directory is outside the app Inbox")
        let outside = root.appendingPathComponent("outside", isDirectory: true)
        try FileManager.default.createDirectory(at: outside, withIntermediateDirectories: true)
        let escape = inbox.appendingPathComponent("escape", isDirectory: true)
        try FileManager.default.createSymbolicLink(at: escape, withDestinationURL: outside)
        let escapedInput = escape.appendingPathComponent("escaped.x3f")
        try Data("FOVb-escaped".utf8).write(to: escapedInput)
        let escapedSource = try PhotoImportFile.retainSource(escapedInput, documentsDirectory: documents)
        defer { PhotoImportFile.release(escapedSource.url) }
        check(FileManager.default.fileExists(atPath: escapedInput.path) &&
              !PhotoImportFile.isApplicationInboxFile(escapedInput, documentsDirectory: documents),
              "An Inbox symlink escape is never treated as an app-owned Inbox source")
        let externalInput = root.appendingPathComponent("outside-inbox.x3f")
        try Data("FOVb-external".utf8).write(to: externalInput)
        let externalSource = try PhotoImportFile.retainSource(externalInput, documentsDirectory: documents)
        defer { PhotoImportFile.release(externalSource.url) }
        check(FileManager.default.fileExists(atPath: externalInput.path),
              "Retaining an external source never removes the caller-owned file")
        let linkedDocuments = root.appendingPathComponent("LinkedDocuments", isDirectory: true)
        try FileManager.default.createDirectory(at: linkedDocuments, withIntermediateDirectories: true)
        let linkedInbox = linkedDocuments.appendingPathComponent("Inbox", isDirectory: true)
        try FileManager.default.createSymbolicLink(at: linkedInbox, withDestinationURL: outside)
        let linkedInput = linkedInbox.appendingPathComponent("linked-inbox.x3f")
        try Data("FOVb-linked-inbox".utf8).write(to: linkedInput)
        let linkedSource = try PhotoImportFile.retainSource(linkedInput, documentsDirectory: linkedDocuments)
        defer { PhotoImportFile.release(linkedSource.url) }
        check(FileManager.default.fileExists(atPath: linkedInput.path),
              "An Inbox directory symlink never grants ownership of an external original")
        try resetRules()
        print("PASS: edit memory regression suite")
    }
}


extension EditMemoryTests {
    static func resetRules() throws {
        let toolOrder: [(EditorAdjustmentGroup, [EditorToolSelection])] = [
            (.looks, [.film, .recipe, .adjustment(.strength)]),
            (.light, [.adjustment(.exposure), .adjustment(.highlights), .adjustment(.shadows),
                      .adjustment(.blackPoint), .adjustment(.whitePoint), .adjustment(.contrast), .adjustment(.toneCurve)]),
            (.color, [.adjustment(.temperature), .adjustment(.saturation), .adjustment(.vibrance), .adjustment(.hsl),
                      .pointColor, .selectiveColor, .bwMixer, .adjustment(.colorGrading), .cameraCalibration]),
            (.effects, [.adjustment(.clarity), .adjustment(.dehaze), .adjustment(.texture), .adjustment(.vignette), .adjustment(.grain), .halation, .bloom]),
            (.detail, [.captureSharpening, .adjustment(.noiseReduction), .adjustment(.sharpening)]),
            (.geometry, [.geometry, .lens]),
            (.hdrRendition, [.hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation])
        ]
        check(toolOrder.map { $0.0 } == EditorAdjustmentGroup.allCases,
              "stable groups follow looks light color effects detail geometry hdrRendition order")
        check(EditorAdjustmentGroup.visibleGroups(isHDREditing: false) == [.looks, .light, .color, .effects, .detail, .geometry] &&
              EditorAdjustmentGroup.visibleGroups(isHDREditing: true) == EditorAdjustmentGroup.allCases,
              "SDR mode exposes six visible groups and HDR exposes all seven")
        var visibleTools = [EditorToolSelection]()
        for (group, expectedTools) in toolOrder {
            let tools = EditorAdjustmentRules.tools(group)
            check(tools == expectedTools, "group \(group) preserves visible tool order and default first tool")
            check(tools.allSatisfy { EditorAdjustmentRules.groupFor($0) == group },
                  "visible tools map back to their owning group \(group)")
            visibleTools += tools
        }
        let expectedVisible = Set(AdjustmentKind.toolCases.map(EditorToolSelection.adjustment) + [
            EditorToolSelection.film, .recipe, .geometry, .lens,
            .pointColor, .selectiveColor, .bwMixer, .cameraCalibration,
            .halation, .bloom, .captureSharpening,
            .hdrPeakLimit, .hdrSDRExposure, .hdrSDRContrast, .hdrSDRSaturation
        ])
        check(visibleTools.count == Set(visibleTools).count && Set(visibleTools) == expectedVisible,
              "all visible tools appear exactly once across the seven groups")
        check(EditorAdjustmentRules.groupFor(.adjustment(.tint)) == .color &&
              !visibleTools.contains(.adjustment(.tint)),
              "legacy tint maps to color without becoming a second visible WB tool")
        let context = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .previewDisplay,
                                              cameraTemperature: 5200, cameraTint: 8, analogAvailable: true)
        let noCamera = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .previewDisplay, analogAvailable: true)
        let raster = EditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, analogAvailable: true)
        let rasterDefault = PhotoEditState(settings: .default)
        for scope in [EditorAdjustmentScope.all, .group(.light), .group(.color)] {
            check(!EditorAdjustmentRules.isModified(scope, snapshot: rasterDefault, context: raster),
                  "raster default has no light color or all marker despite stored preview exposure")
            if case .unchanged = EditorAdjustmentRules.prepareReset(scope, snapshot: rasterDefault, context: raster) {
                check(true, "raster default reset is an effective no-op")
            } else { fatalError("raster default reset unexpectedly produced a candidate") }
        }
        check(!EditorAdjustmentRules.isModified(.tool(.adjustment(.exposure)), snapshot: rasterDefault, context: raster),
              "raster exposure tool ignores disabled stored RAW baseline")
        var rasterWB = RawSettings.default
        rasterWB.whiteBalanceMode = .custom; rasterWB.temperature = 4250; rasterWB.tint = 12
        let rasterCustom = PhotoEditState(settings: rasterWB)
        for scope in [EditorAdjustmentScope.all, .group(.light), .group(.color)] {
            check(!EditorAdjustmentRules.isModified(scope, snapshot: rasterCustom, context: raster),
                  "raster ignores stored custom WB and exposure mode when marking applicable values")
            if case .unchanged = EditorAdjustmentRules.prepareReset(scope, snapshot: rasterCustom, context: raster) {
                check(true, "raster custom WB effective no-op leaves stored values alone")
            } else { fatalError("raster custom WB generated a no-op candidate") }
        }
        var rasterRelativeWB = RawSettings.default
        rasterRelativeWB.temperature = 5400; rasterRelativeWB.tint = 12
        let rasterRelative = PhotoEditState(settings: rasterRelativeWB)
        check(EditorAdjustmentRules.isModified(.group(.color), snapshot: rasterRelative, context: raster) &&
              EditorAdjustmentRules.isModified(.tool(.adjustment(.temperature)), snapshot: rasterRelative, context: raster),
              "raster relative WB marks color group and temperature modified")
        if case .candidate(let resetRaster, _) = EditorAdjustmentRules.prepareReset(.tool(.adjustment(.temperature)), snapshot: rasterRelative, context: raster) {
            check(resetRaster.settings.temperature == 6500 && resetRaster.settings.tint == 0,
                  "raster relative WB resets cleanly to 6500/0")
        } else { fatalError("raster relative WB reset failed") }
        var rasterRecipe = RawSettings.default
        rasterRecipe.masterRecipeID = MasterRecipe.hamadaDaylightV2.id
        rasterRecipe.masterRecipeSettingsVersion = 5
        rasterRecipe.recipeOverlay = nil
        rasterRecipe.tint = 18
        check(!EditorAdjustmentRules.isModified(.group(.color), snapshot: PhotoEditState(settings: rasterRecipe), context: raster),
              "raster recipe tint does not mark the color group as modified")
        check(EditorAdjustmentRules.isModified(.group(.color), snapshot: PhotoEditState(settings: rasterRecipe), context: context),
              "RAW recipe tint still marks the color group as modified")
        var v6RasterRecipe = RawSettings.default
        v6RasterRecipe.applyMasterRecipe(.hamadaDaylightV2, fromOriginal: false, isRaw: false)
        v6RasterRecipe.tint = 18
        check(EditorAdjustmentRules.isModified(.group(.color), snapshot: PhotoEditState(settings: v6RasterRecipe), context: raster),
              "v6 raster recipe base tint marks the color group as modified")
        var rasterAuxiliary = rasterWB
        rasterAuxiliary.effectSettings.grainSize = 61
        rasterAuxiliary.denoise.chroma = 72
        rasterAuxiliary.lensCorrection = LensCorrectionSettings(mode: .manual, profileID: "disabled-profile")
        for group in [EditorAdjustmentGroup.effects, .detail, .geometry] {
            check(EditorAdjustmentRules.isModified(.group(group), snapshot: PhotoEditState(settings: rasterAuxiliary), context: raster),
                  "raster still marks complete disabled auxiliary objects in \(group)")
        }
        let timestamp = Date(timeIntervalSince1970: 1234)
        func state(_ settings: RawSettings, film: String? = "external") -> PhotoEditState {
            PhotoEditState(settings: settings, filmID: film, updatedAt: timestamp)
        }
        func candidate(_ scope: EditorAdjustmentScope, _ original: PhotoEditState,
                       _ context: EditorAdjustmentContext = context) -> PhotoEditState {
            guard case .candidate(let value, _) = EditorAdjustmentRules.prepareReset(scope, snapshot: original, context: context) else {
                fatalError("expected reset candidate for \(scope)")
            }
            check(value.updatedAt == timestamp, "candidate retains snapshot timestamp")
            return value
        }
        func blocked(_ settings: RawSettings, _ scope: EditorAdjustmentScope = .group(.looks),
                     _ context: EditorAdjustmentContext = noCamera) -> Bool {
            if case .blocked = EditorAdjustmentRules.prepareReset(scope, snapshot: state(settings), context: context) { return true }
            return false
        }
        var newRaw = RawSettings.default; newRaw.waveletNoiseReduction = .newRawDefault()
        check(!EditorAdjustmentRules.isModified(.group(.color), snapshot: state(newRaw, film: nil), context: context),
              "RAW camera WB placeholder fields do not claim adjustment against real calibration")
        if case .unchanged = EditorAdjustmentRules.prepareReset(.all, snapshot: state(newRaw, film: nil), context: context) {
            check(true, "neutral RAW camera snapshot remains unchanged with actual calibration")
        } else { fatalError("neutral RAW produced a save candidate") }
        var settings = RawSettings.default
        settings.exposure = 1; settings.exposureMode = .scene; settings.highlights = -0.25
        settings.shadows = 0.2; settings.contrast = 1.1; settings.toneCurve = 0.3
        settings.saturation = 1.2; settings.whiteBalanceMode = .custom
        settings.temperature = 4250; settings.tint = 12
        settings.hslSettings = try JSONDecoder().decode(HSLSettings.self, from: Data("{\"hue\":[0.5,1.5,0,0,0,0,0,0],\"saturation\":[2.5,3.5,0,0,0,0,0,0],\"lightness\":[4.5,5.5,0,0,0,0,0,0]}".utf8))
        settings.cameraCalibration = CameraCalibrationSettings(shadowTint: 15, redHue: -20)
        settings.pointColor = PointColorSettings(swatches: [PointColorSwatch(srcHue: 25, srcSaturation: 0.4, srcLuminance: 0.6, variance: -50)])
        settings.selectiveColor = SelectiveColorSettings(
            method: .absolute,
            bands: SelectiveColorBands(reds: SelectiveColorBand(cyan: 20))
        )
        settings.bwMixer = BwMixerSettings(enabled: true, mixer: BwMixerChannelWeights(red: 30))
        settings.effectSettings.vignetteMidpoint = 63; settings.effectSettings.grainSize = 61
        settings.filmOptics = FilmOpticsSettings(
            halationAmount: 45, halationThreshold: 68, halationRadius: 42, halationHue: 10,
            bloomAmount: 28, bloomThreshold: 64, bloomRadius: 46
        )
        settings.denoise = RawDenoiseSettings(enabled: false, luma: 10, chroma: 72, coarse: 100)
        settings.sharpening = 0.4; settings.displayChromaDenoise = 2
        settings.geometrySettings.quarterTurns = 1
        settings.lensCorrection = LensCorrectionSettings(mode: .manual, profileID: "stored-disabled-profile")
        let original = state(settings)
        for group in EditorAdjustmentGroup.visibleGroups(isHDREditing: false) {
            check(EditorAdjustmentRules.isModified(.group(group), snapshot: original, context: context), "stored changes mark \(group)")
        }
        check(!EditorAdjustmentRules.isModified(.group(.hdrRendition), snapshot: original, context: context),
              "SDR snapshot does not mark hidden hdrRendition group")
        let toolExpectations: [(EditorToolSelection, (inout RawSettings) -> Void)] = [
            (.adjustment(.exposure), { $0.exposure = 0; $0.exposureMode = .previewDisplay }),
            (.adjustment(.highlights), { $0.highlights = 0 }),
            (.adjustment(.shadows), { $0.shadows = 0 }),
            (.adjustment(.contrast), { $0.contrast = 1 }),
            (.adjustment(.toneCurve), { $0.toneCurve = 0 }),
            (.adjustment(.temperature), { $0.whiteBalanceMode = .camera; $0.temperature = 5200; $0.tint = 8 }),
            (.adjustment(.tint), { $0.whiteBalanceMode = .camera; $0.temperature = 5200; $0.tint = 8 }),
            (.adjustment(.saturation), { $0.saturation = 1 }),
            (.adjustment(.hsl), { $0.hslSettings = HSLSettings() }),
            (.pointColor, { $0.pointColor = nil }),
            (.selectiveColor, { $0.selectiveColor = nil }),
            (.bwMixer, { $0.bwMixer = nil }),
            (.cameraCalibration, { $0.cameraCalibration = nil }),
            (.adjustment(.vignette), { $0.effectSettings.resetVignette() }),
            (.adjustment(.grain), { $0.effectSettings.resetGrain() }),
            (.halation, {
                var optics = $0.filmOpticsSettings
                optics.resetHalation()
                $0.filmOptics = optics.isDefault ? nil : optics
            }),
            (.bloom, {
                var optics = $0.filmOpticsSettings
                optics.resetBloom()
                $0.filmOptics = optics.isDefault ? nil : optics
            }),
            (.adjustment(.noiseReduction), { $0.denoise = newRaw.denoise; $0.displayChromaDenoise = 0 }),
            (.adjustment(.sharpening), { $0.sharpening = 0 }),
            (.geometry, { $0.geometrySettings = GeometrySettings() }),
            (.lens, { $0.lensCorrection = nil })
        ]
        for (tool, resetOwnedFields) in toolExpectations {
            var expected = settings; resetOwnedFields(&expected)
            let reset = candidate(.tool(tool), original)
            check(reset.settings == expected && reset.filmID == original.filmID,
                  "current tool \(tool) resets complete owned fields and preserves every unrelated field")
        }
        for identity in [RawSettings.default.processing, try JSONDecoder().decode(RawSettings.self, from: Data("{}".utf8)).processing] {
            var versioned = settings; versioned.processing = identity
            for tool in toolExpectations.map({ $0.0 }) {
                check(candidate(.tool(tool), state(versioned)).settings.processing == identity,
                      "tool reset preserves processing identity")
            }
        }
        check(blocked(settings, .tool(.adjustment(.temperature)), noCamera),
              "WB reset requires actual calibration instead of inventing a camera default")
        var filmOnly = settings; filmOnly.lutID = "provia"; filmOnly.lutStrength = 0.5
        let clearedFilm = candidate(.tool(.film), state(filmOnly))
        var expectedFilm = filmOnly; expectedFilm.lutID = nil
        check(clearedFilm.settings == expectedFilm && clearedFilm.filmID == nil,
              "film-only reset preserves strength and every adjustment")
        let strengthOnly = candidate(.tool(.adjustment(.strength)), state(filmOnly))
        expectedFilm = filmOnly; expectedFilm.lutStrength = 1
        check(strengthOnly.settings == expectedFilm && strengthOnly.filmID == "external",
              "strength-only reset keeps film identity and edits")
        if case .unchanged = EditorAdjustmentRules.prepareReset(.tool(.recipe), snapshot: original, context: context) {
            check(true, "unselected recipe reset is NoChange even when other appearance fields differ")
        } else { fatalError("recipe reset without recipe changed unrelated identity") }
        let light = candidate(.group(.light), original)
        check(light.settings.exposure == 0 && light.settings.exposureMode == .previewDisplay && light.settings.contrast == 1 && light.settings.toneCurve == 0 && light.settings.highlights == 0 && light.settings.shadows == 0,
              "light reset restores every owned value and effective exposure default")
        var expected = settings
        expected.exposure = 0; expected.exposureMode = .previewDisplay; expected.highlights = 0
        expected.shadows = 0; expected.contrast = 1; expected.toneCurve = 0
        check(light.settings == expected && light.filmID == "external", "light reset preserves all unselected values and identity")
        let color = candidate(.group(.color), original)
        check(color.settings.whiteBalanceMode == .camera && color.settings.temperature == 5200 && color.settings.tint == 8 && color.settings.saturation == 1 && color.settings.hslSettings.isIdentity && color.settings.cameraCalibration == nil && color.settings.pointColor == nil && color.settings.selectiveColor == nil && color.settings.bwMixer == nil, "color reset uses actual camera WB and clears HSL and v0.14 color tools")
        check(color.settings.effectSettings == settings.effectSettings && color.settings.exposureMode == .scene, "color reset preserves effects and legacy exposure mode")
        let effects = candidate(.group(.effects), original)
        check(effects.settings.effectSettings == PhotoEffectsSettings() && effects.settings.filmOptics == nil && effects.settings.denoise == settings.denoise, "effects reset includes disabled auxiliary values and film optics")
        let detail = candidate(.group(.detail), original)
        check(detail.settings.denoise == newRaw.denoise && detail.settings.displayChromaDenoise == 0 && detail.settings.sharpening == 0, "detail reset clears modern and legacy complete noise settings")
        let geometry = candidate(.group(.geometry), original)
        check(geometry.settings.geometrySettings.isIdentity && geometry.settings.lensCorrection == nil && geometry.settings.hslSettings == settings.hslSettings, "geometry reset includes complete disabled lens configuration")
        let channel = candidate(.hslChannel(0), original)
        check(channel.settings.hslSettings.hue[0] == 0 && channel.settings.hslSettings.saturation[0] == 0 && channel.settings.hslSettings.lightness[0] == 0 && channel.settings.hslSettings.hue[1] == 1.5 && channel.settings.hslSettings.saturation[1] == 3.5 && channel.settings.hslSettings.lightness[1] == 5.5,
              "HSL channel reset isolates three axes and preserves other fractional channels")
        check(candidate(.allHSL, original).settings.hslSettings.isIdentity, "all HSL reset clears 24 values")
        let all = candidate(.all, original)
        var defaults = newRaw; defaults.temperature = 5200; defaults.tint = 8
        check(all.settings == defaults && all.filmID == nil, "all reset restores effective defaults and clears identities")
        let roundTrip = try JSONDecoder().decode(PhotoEditState.self, from: JSONEncoder().encode(channel))
        check(roundTrip == channel, "candidate JSON round trip preserves fractional HSL and timestamp")
        if case .unchanged = EditorAdjustmentRules.prepareReset(.all, snapshot: all, context: context) { check(true, "default reset is unchanged") } else { fatalError("default reset changed") }
        var nilFilmJSON = try JSONSerialization.jsonObject(with: JSONEncoder().encode(original)) as! [String: Any]
        var lutSettings = settings; lutSettings.lutID = "provia"
        nilFilmJSON["settings"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(lutSettings))
        nilFilmJSON.removeValue(forKey: "filmID")
        let nilFilm = try JSONDecoder().decode(PhotoEditState.self, from: JSONSerialization.data(withJSONObject: nilFilmJSON))
        check(candidate(.allHSL, nilFilm).filmID == nil, "non-look reset preserves explicit nil filmID even with LUT")
        let look = candidate(.group(.looks), nilFilm)
        check(look.filmID == nil && look.settings.lutID == nil && look.settings.masterRecipeID == nil && look.settings.lutStrength == 1 && look.settings.hslSettings == settings.hslSettings, "looks clears all identities without touching independent adjustments")
        let recipe = MasterRecipe.allRecipes[0]
        for strength in [0.0, 0.5, 1, 2] {
            var recipeSettings = settings
            recipeSettings.masterRecipeID = recipe.id; recipeSettings.lutID = "also-lut"
            recipeSettings.whiteBalanceMode = .camera; recipeSettings.tint = 3
            recipeSettings.lutStrength = strength
            let result = candidate(.group(.looks), state(recipeSettings), context)
            check(result.settings.exposure == strength && Float(result.settings.contrast) == Float(1 + 0.1 * strength) && result.settings.hslSettings.hue[0] == 0.5 * strength && result.settings.tint == (strength == 0 ? 0 : 8 + 3 * strength),
                  "looks materializes recipe strength \(strength) with fractional HSL and real WB")
            check(result.settings.masterRecipeID == nil && result.settings.lutID == nil && result.filmID == nil && result.settings.exposureMode == .scene && result.settings.geometrySettings == settings.geometrySettings,
                  "recipe removal clears all look identities and retains other groups")
            check(EditorAdjustmentRules.isModified(.group(.light), snapshot: state(recipeSettings), context: context), "recipe storage remains modified at strength \(strength)")
        }
        var activeRecipe = settings
        activeRecipe.masterRecipeID = recipe.id; activeRecipe.lutStrength = 0.5
        for scope in [EditorAdjustmentScope.tool(.film), .tool(.recipe)] {
            guard case .candidate(let detached, let confirmation) = EditorAdjustmentRules.prepareReset(scope, snapshot: state(activeRecipe), context: context) else {
                fatalError("current look tool must use recipe detach")
            }
            check(confirmation && detached.settings.masterRecipeID == nil && detached.settings.lutID == nil && detached.filmID == nil,
                  "current film and recipe share lossless detach and conversion confirmation")
        }
        var recipeSettings = settings; recipeSettings.masterRecipeID = recipe.id
        check(blocked(recipeSettings), "RAW custom recipe requires real calibration")
        recipeSettings.whiteBalanceMode = .camera; recipeSettings.tint = 1
        check(blocked(recipeSettings), "RAW relative tint recipe requires real calibration")
        check(candidate(.allHSL, state(recipeSettings), noCamera).settings.tint == 1, "unrelated HSL reset does not require camera calibration")
        recipeSettings.tint = 0
        check(candidate(.group(.looks), state(recipeSettings), noCamera).settings.whiteBalanceMode == .camera, "RAW camera zero tint remains calibration-free")
        recipeSettings.whiteBalanceMode = .custom; recipeSettings.tint = 10
        let rasterLook = candidate(.group(.looks), state(recipeSettings), raster)
        check(rasterLook.settings.whiteBalanceMode == recipeSettings.whiteBalanceMode && rasterLook.settings.temperature == recipeSettings.temperature && rasterLook.settings.tint == recipeSettings.tint && rasterLook.settings.lensCorrection == recipeSettings.lensCorrection, "raster materialization retains disabled RAW fields under processor effective constraints")
        recipeSettings.exposure = 4; recipeSettings.lutStrength = 2
        check(blocked(recipeSettings, .group(.looks), context), "unrepresentable scaled exposure blocks without clamping")
        recipeSettings = RawSettings.default; recipeSettings.masterRecipeID = "unknown-recipe"
        check(blocked(recipeSettings, .all), "unknown recipe blocks even all reset")
        for endpoint in [-5.0, 5.0] {
            var endpointSettings = settings; endpointSettings.exposure = endpoint
            check(!blocked(endpointSettings, .allHSL), "ordinary exposure endpoints remain valid during unrelated edits")
        }
        for invalid in [Double.nan, Double.infinity, 5.01, -5.01] {
            var invalidSettings = settings; invalidSettings.exposure = invalid
            check(blocked(invalidSettings, .allHSL), "complete input validation rejects invalid unselected exposure")
        }
        var invalidSettings = settings; invalidSettings.denoise.chroma = 101
        check(blocked(invalidSettings, .group(.light)), "complete validation includes disabled denoise auxiliary values")
        check(blocked(settings, .hslChannel(8)), "invalid channel blocks")
        check(original.settings == settings && original.filmID == "external" && original.updatedAt == timestamp,
              "preparing, discarding and blocking candidates never mutate original snapshot")
        let legacy = try JSONDecoder().decode(RawSettings.self, from: Data("{}".utf8))
        var legacyNeutral = RawSettings.default
        legacyNeutral.processing = legacy.processing
        if case .unchanged = EditorAdjustmentRules.prepareReset(.all, snapshot: state(legacyNeutral, film: nil), context: context) {
            check(true, "legacy neutral all reset is unchanged")
        } else { fatalError("legacy neutral all reset must preserve identity and avoid save/preview") }
        check(EditorAdjustmentRules.isModified(.group(.light), snapshot: state(legacy, film: nil), context: context),
              "legacy scene differs from the caller's explicit preview default")
        let legacyExposureReset = candidate(.all, state(legacy, film: nil))
        check(legacyExposureReset.settings.exposureMode == .previewDisplay && legacyExposureReset.settings.processing == .legacy,
              "all restores explicit preview_display default while preserving legacy processing")
        var legacyChanged = legacy; legacyChanged.hslSettings.set(.hue, channel: 1, value: 5)
        check(candidate(.allHSL, state(legacyChanged), noCamera).settings.exposureMode == .scene,
              "legacy missing exposure mode stays scene for unrelated reset")
        var storedRecipe = settings; storedRecipe.masterRecipeID = recipe.id; storedRecipe.lutStrength = 0
        let lightRecipe = candidate(.group(.light), state(storedRecipe), noCamera)
        check(lightRecipe.settings.masterRecipeID == recipe.id && lightRecipe.settings.hslSettings == settings.hslSettings &&
              lightRecipe.settings.tint == settings.tint && lightRecipe.settings.lutStrength == 0,
              "light reset at recipe strength zero preserves color and recipe without replay")
        let colorRecipe = candidate(.group(.color), state(storedRecipe), context)
        check(colorRecipe.settings.tint == 0 && colorRecipe.settings.masterRecipeID == recipe.id && colorRecipe.settings.exposure == 1,
              "recipe color reset clears relative tint and leaves light contribution stored")
        storedRecipe.tint = 90; storedRecipe.lutStrength = 2
        storedRecipe.hslSettings.set(.saturation, channel: 4, value: 75)
        let clamped = candidate(.group(.looks), state(storedRecipe), context)
        check(clamped.settings.tint == 150 && clamped.settings.hslSettings.saturation[4] == 100,
              "materialization preserves existing native tint and HSL clamp")
        for (key, invalid) in [(\RawSettings.temperature, 1999.0), (\RawSettings.tint, 151.0),
                               (\RawSettings.contrast, 2.01), (\RawSettings.sharpening, -0.01),
                               (\RawSettings.lutStrength, 2.01)] {
            var invalidSettings = settings; invalidSettings[keyPath: key] = invalid
            check(blocked(invalidSettings, .all), "full reset rejects out-of-range input before discarding it")
        }
        var gradingV2 = RawSettings.default
        gradingV2.gradingSettings.shadows = ColorGradingWheel(hue: 220, saturation: 35, luminance: -25)
        gradingV2.gradingSettings.global = ColorGradingWheel(hue: 45, saturation: 30, luminance: 15)
        gradingV2.gradingSettings.blending = 72
        gradingV2.gradingSettings.balance = -20
        check(EditorAdjustmentRules.isModified(.gradingGlobal, snapshot: state(gradingV2), context: raster),
              "gradingGlobal reports modified when global wheel is non-default")
        guard case .candidate(let globalReset, let confirmGlobal) = EditorAdjustmentRules.prepareReset(.gradingGlobal, snapshot: state(gradingV2), context: raster) else {
            fatalError("gradingGlobal reset must produce candidate")
        }
        check(!confirmGlobal && globalReset.settings.gradingSettings.global.isDefault &&
              globalReset.settings.gradingSettings.shadows == gradingV2.gradingSettings.shadows &&
              globalReset.settings.gradingSettings.blending == 72 &&
              globalReset.settings.gradingSettings.balance == -20,
              "gradingGlobal reset clears only global wheel without altering zones, blending, or balance")
        check(!EditorAdjustmentRules.isModified(.gradingGlobal, snapshot: globalReset, context: raster),
              "gradingGlobal reports unmodified after reset")
    }
}
