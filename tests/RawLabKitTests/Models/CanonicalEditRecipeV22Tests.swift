import Foundation
import XCTest
@testable import RawLabKit

final class CanonicalEditRecipeV22Tests: XCTestCase {
    private var tempDir: URL!

    override func setUpWithError() throws {
        tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("CanonicalV22Tests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let tempDir {
            try? FileManager.default.removeItem(at: tempDir)
        }
    }

    func testSchemaVersion22EmittedIffLocalMasksOrSpotHealNonEmpty() throws {
        var base = RawSettings.default
        base.processing = .current
        XCTAssertEqual(try parseSchemaVersion(base.canonicalParamsJSON(isRaster: false)), 7)
        XCTAssertEqual(try parseSchemaVersion(base.sdrSessionStateJSON(isRaster: false)), 17)

        base.toneControls = ToneControlsSettings(blackPoint: 10, whitePoint: 0, vibrance: 0)
        base.atmosphere = AtmosphereSettings(clarity: 0, dehaze: 0, texture: 15)
        XCTAssertEqual(try parseSchemaVersion(base.canonicalParamsJSON(isRaster: false)), 20)
        XCTAssertEqual(try parseSchemaVersion(base.sdrSessionStateJSON(isRaster: false)), 20)

        var withMask = base
        withMask.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "mask-1",
                name: "Subject",
                components: [
                    LocalMaskComponent(
                        id: "rad-1",
                        payload: .radial(.init(center: .init(x: 0.5, y: 0.5), radiusX: 0.2, radiusY: 0.3, rotationDeg: 15, feather: 50, midpoint: 45))
                    )
                ],
                adjustments: .init(exposureEv: 0.75, hueShift: 12, texture: 0.2)
            )
        ])
        let maskFileJSON = try withMask.canonicalParamsJSON(isRaster: false)
        let maskSessionJSON = try withMask.sdrSessionStateJSON(isRaster: false)
        XCTAssertEqual(try parseSchemaVersion(maskFileJSON), 22)
        XCTAssertEqual(try parseSchemaVersion(maskSessionJSON), 22)

        let maskEdits = try parseEdits(maskFileJSON)
        XCTAssertNotNil(maskEdits["local_masks"])
        XCTAssertNil(maskEdits["spot_heal"])

        var withHeal = RawSettings.default
        withHeal.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "dust-1", mode: .heal, shape: .circle, sourceMode: .auto, radius: 0.01, target: .init(x: 0.4, y: 0.6))
        ])
        let healFileJSON = try withHeal.canonicalParamsJSON(isRaster: true)
        XCTAssertEqual(try parseSchemaVersion(healFileJSON), 22)
        let healEdits = try parseEdits(healFileJSON)
        XCTAssertNil(healEdits["local_masks"])
        XCTAssertNotNil(healEdits["spot_heal"])

        // Clearing back to empty drops schema_version back down <= 20
        withMask.localMaskSettings = LocalMaskStackSettings()
        XCTAssertEqual(try parseSchemaVersion(withMask.canonicalParamsJSON(isRaster: false)), 20)
    }

    func testEditsJSONRoundTripPreservesLocalMasksSpotHealAndUnknownFields() throws {
        // iOS EditPersistence edits.json round-trip
        let iosStore = try EditPersistence(directory: tempDir)
        let id = PhotoIdentity(resourceIdentifier: "asset-v22", contentIdentifier: "content-v22")

        var initial = Adjustments()
        initial.exposure = 0.5
        initial.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "l1", name: "Layer 1", components: [.init(id: "c1", payload: .linear(.init()))], adjustments: .init(exposureEv: 1.0))
        ])
        initial.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "sp1", mode: .clone, shape: .stroke, sourceMode: .manual, radius: 0.02, target: .init(x: 0.5, y: 0.5), source: .init(x: 0.2, y: 0.2), points: [.init(x: 0.5, y: 0.5), .init(x: 0.55, y: 0.55)])
        ])
        let saved = try iosStore.saveState(identity: id, state: PhotoEditState(settings: initial))
        XCTAssertEqual(saved.state?.settings.localMaskSettings, initial.localMaskSettings)
        XCTAssertEqual(saved.state?.settings.spotHealSettings, initial.spotHealSettings)

        // Inject unknown keys inside the edits.json record (state + settings) to simulate future/orthogonal slices
        let editsURL = tempDir.appendingPathComponent("edits.json")
        let rawEnvelope = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: editsURL)) as? [String: Any])
        var records = try XCTUnwrap(rawEnvelope["records"] as? [String: [String: Any]])
        var rec = try XCTUnwrap(records[id.editKey])
        rec["future_state_tag"] = "keep-me"
        var settingsDict = try XCTUnwrap(rec["settings"] as? [String: Any])
        settingsDict["future_slider_v99"] = 42
        rec["settings"] = settingsDict
        records[id.editKey] = rec
        var mutatedEnvelope = rawEnvelope
        mutatedEnvelope["records"] = records
        let mutatedData = try JSONSerialization.data(withJSONObject: mutatedEnvelope, options: [.sortedKeys])
        try mutatedData.write(to: editsURL, options: .atomic)

        // Update orthogonal field (exposure) and save again
        var updated = initial
        updated.exposure = 1.25
        _ = try iosStore.saveState(identity: id, state: PhotoEditState(settings: updated))

        let afterEnvelope = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: editsURL)) as? [String: Any])
        let afterRecords = try XCTUnwrap(afterEnvelope["records"] as? [String: [String: Any]])
        let afterRec = try XCTUnwrap(afterRecords[id.editKey])
        let afterSettings = try XCTUnwrap(afterRec["settings"] as? [String: Any])
        XCTAssertEqual(afterRec["future_state_tag"] as? String, "keep-me")
        XCTAssertEqual(afterSettings["future_slider_v99"] as? Int, 42)

        let reloaded = try iosStore.readState(for: id, isX3f: false)
        XCTAssertEqual(reloaded.state?.settings.exposure, 1.25)
        XCTAssertEqual(reloaded.state?.settings.localMaskSettings, initial.localMaskSettings)
        XCTAssertEqual(reloaded.state?.settings.spotHealSettings, initial.spotHealSettings)

        // Mac MacEditPersistence edits.json round-trip + unknown field preservation
        let photoURL = tempDir.appendingPathComponent("sample.ARW")
        try Data("raw".utf8).write(to: photoURL)
        let macDir = tempDir.appendingPathComponent("mac-store", isDirectory: true)
        let macStore = try MacEditPersistence(directory: macDir)
        let macIdentity = try OriginalFileIdentity(photoURL)
        let macSaved = try macStore.saveState(identity: macIdentity, state: PhotoEditState(settings: updated, filmID: "", masterRecipeID: nil))
        XCTAssertEqual(macSaved.state?.settings.localMaskSettings, initial.localMaskSettings)
        XCTAssertEqual(macSaved.state?.settings.spotHealSettings, initial.spotHealSettings)

        let macEditsURL = macDir.appendingPathComponent("edits.json")
        let macEnvelope = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: macEditsURL)) as? [String: Any])
        var macRecords = try XCTUnwrap(macEnvelope["records"] as? [String: [String: Any]])
        let macKey = macIdentity.path
        var macRec = try XCTUnwrap(macRecords[macKey])
        var macState = try XCTUnwrap(macRec["state"] as? [String: Any])
        var macSettings = try XCTUnwrap(macState["settings"] as? [String: Any])
        macSettings["future_mac_slice"] = "preserved"
        macState["settings"] = macSettings
        macRec["state"] = macState
        macRecords[macKey] = macRec
        var mutatedMac = macEnvelope
        mutatedMac["records"] = macRecords
        try JSONSerialization.data(withJSONObject: mutatedMac, options: [.sortedKeys]).write(to: macEditsURL, options: [.atomic])

        var updated2 = updated
        updated2.contrast = 1.1
        _ = try macStore.saveState(identity: macIdentity, state: PhotoEditState(settings: updated2, filmID: "", masterRecipeID: nil))
        let reloadedMac = try macStore.readState(for: photoURL)
        XCTAssertEqual(reloadedMac.state?.settings.contrast, 1.1)
        XCTAssertEqual(reloadedMac.state?.settings.localMaskSettings, initial.localMaskSettings)
        let finalMacEnvelope = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: macEditsURL)) as? [String: Any])
        let finalMacRecords = try XCTUnwrap(finalMacEnvelope["records"] as? [String: [String: Any]])
        let finalMacState = try XCTUnwrap(finalMacRecords[macKey]?["state"] as? [String: Any])
        let finalMacSettings = try XCTUnwrap(finalMacState["settings"] as? [String: Any])
        XCTAssertEqual(finalMacSettings["future_mac_slice"] as? String, "preserved")
    }

    func testEditsPersistenceDropsStaleSchemaVersion22WhenMasksAndHealClearedWhilePreservingFutureKeys() throws {
        // iOS EditPersistence: clearing localMasks/spotHeal drops stale "schemaVersion": 22 while preserving "futureV23Key"
        let iosStore = try EditPersistence(directory: tempDir)
        let id = PhotoIdentity(resourceIdentifier: "asset-schema22", contentIdentifier: "content-schema22")
        var settings = Adjustments()
        settings.localMaskSettings = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "l1")])
        _ = try iosStore.saveState(identity: id, state: PhotoEditState(settings: settings))

        let iosURL = tempDir.appendingPathComponent("edits.json")
        var iosEnvelope = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: iosURL)) as? [String: Any])
        var iosRecords = try XCTUnwrap(iosEnvelope["records"] as? [String: [String: Any]])
        var iosRec = try XCTUnwrap(iosRecords[id.editKey])
        var iosSettings = try XCTUnwrap(iosRec["settings"] as? [String: Any])
        iosSettings["schemaVersion"] = 22
        iosSettings["futureV23Key"] = "keep-v23"
        iosRec["settings"] = iosSettings
        iosRecords[id.editKey] = iosRec
        iosEnvelope["records"] = iosRecords
        try JSONSerialization.data(withJSONObject: iosEnvelope, options: [.sortedKeys]).write(to: iosURL, options: .atomic)

        var cleared = settings
        cleared.localMaskSettings = .init()
        cleared.spotHealSettings = .init()
        _ = try iosStore.saveState(identity: id, state: PhotoEditState(settings: cleared))

        let afterIOSEnvelope = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: iosURL)) as? [String: Any])
        let afterIOSRecords = try XCTUnwrap(afterIOSEnvelope["records"] as? [String: [String: Any]])
        let afterIOSSettings = try XCTUnwrap(afterIOSRecords[id.editKey]?["settings"] as? [String: Any])
        XCTAssertNil(afterIOSSettings["schemaVersion"])
        XCTAssertNil(afterIOSSettings["localMasks"])
        XCTAssertNil(afterIOSSettings["spotHeal"])
        XCTAssertEqual(afterIOSSettings["futureV23Key"] as? String, "keep-v23")

        // Mac MacEditPersistence: same stale "schemaVersion": 22 drop + unknown key preservation
        let photoURL = tempDir.appendingPathComponent("schema22.ARW")
        try Data("raw".utf8).write(to: photoURL)
        let macDir = tempDir.appendingPathComponent("mac-schema22", isDirectory: true)
        let macStore = try MacEditPersistence(directory: macDir)
        let macIdentity = try OriginalFileIdentity(photoURL)
        _ = try macStore.saveState(identity: macIdentity, state: PhotoEditState(settings: settings, filmID: "", masterRecipeID: nil))

        let macURL = macDir.appendingPathComponent("edits.json")
        var macEnvelope = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: macURL)) as? [String: Any])
        var macRecords = try XCTUnwrap(macEnvelope["records"] as? [String: [String: Any]])
        var macRec = try XCTUnwrap(macRecords[macIdentity.path])
        var macState = try XCTUnwrap(macRec["state"] as? [String: Any])
        var macSettings = try XCTUnwrap(macState["settings"] as? [String: Any])
        macSettings["schemaVersion"] = 22
        macSettings["futureV23Key"] = "keep-mac-v23"
        macState["settings"] = macSettings
        macRec["state"] = macState
        macRecords[macIdentity.path] = macRec
        macEnvelope["records"] = macRecords
        try JSONSerialization.data(withJSONObject: macEnvelope, options: [.sortedKeys]).write(to: macURL, options: .atomic)

        _ = try macStore.saveState(identity: macIdentity, state: PhotoEditState(settings: cleared, filmID: "", masterRecipeID: nil))
        let afterMacEnvelope = try XCTUnwrap(try JSONSerialization.jsonObject(with: Data(contentsOf: macURL)) as? [String: Any])
        let afterMacRecords = try XCTUnwrap(afterMacEnvelope["records"] as? [String: [String: Any]])
        let afterMacState = try XCTUnwrap(afterMacRecords[macIdentity.path]?["state"] as? [String: Any])
        let afterMacSettings = try XCTUnwrap(afterMacState["settings"] as? [String: Any])
        XCTAssertNil(afterMacSettings["schemaVersion"])
        XCTAssertNil(afterMacSettings["localMasks"])
        XCTAssertNil(afterMacSettings["spotHeal"])
        XCTAssertEqual(afterMacSettings["futureV23Key"] as? String, "keep-mac-v23")
    }

    private func parseSchemaVersion(_ json: String) throws -> Int {
        let data = try XCTUnwrap(json.data(using: .utf8))
        let root = try XCTUnwrap(try JSONSerialization.jsonObject(with: data) as? [String: Any])
        return try XCTUnwrap(root["schema_version"] as? Int)
    }

    private func parseEdits(_ json: String) throws -> [String: Any] {
        let data = try XCTUnwrap(json.data(using: .utf8))
        let root = try XCTUnwrap(try JSONSerialization.jsonObject(with: data) as? [String: Any])
        return try XCTUnwrap(root["edits"] as? [String: Any])
    }
}
