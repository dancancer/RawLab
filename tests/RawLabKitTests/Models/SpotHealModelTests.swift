import XCTest
@testable import RawLabKit

final class SpotHealModelTests: XCTestCase {
    func testSpotHealModesShapesLimitsAndJSONRoundTrip() throws {
        let circleAuto = SpotHealItem(
            id: "spot-1",
            mode: .heal,
            shape: .circle,
            sourceMode: .auto,
            enabled: true,
            radius: 0.015,
            feather: 45,
            opacity: 100,
            target: .init(x: 0.35, y: 0.45)
        )
        let strokeManual = SpotHealItem(
            id: "spot-2",
            mode: .clone,
            shape: .stroke,
            sourceMode: .manual,
            enabled: true,
            radius: 0.025,
            feather: 60,
            opacity: 85,
            target: .init(x: 0.6, y: 0.7),
            source: .init(x: 0.2, y: 0.2),
            points: [.init(x: 0.58, y: 0.68), .init(x: 0.62, y: 0.72)]
        )

        let settings = SpotHealSettings(items: [circleAuto, strokeManual])
        XCTAssertTrue(settings.isValid)
        XCTAssertFalse(settings.isEmpty)
        XCTAssertEqual(settings.totalStrokePoints, 2)

        let data = try JSONEncoder().encode(settings)
        let root = try XCTUnwrap(try JSONSerialization.jsonObject(with: data) as? [String: Any])
        let itemsJSON = try XCTUnwrap(root["items"] as? [[String: Any]])
        XCTAssertNil(itemsJSON[0]["source"])
        XCTAssertNil(itemsJSON[0]["points"])
        XCTAssertNotNil(itemsJSON[1]["source"])
        XCTAssertNotNil(itemsJSON[1]["points"])

        let decoded = try JSONDecoder().decode(SpotHealSettings.self, from: data)
        XCTAssertEqual(decoded, settings)
    }

    func testStrictSpotHealJSONConstraints() {
        let autoWithSource = """
        {"items":[{"mode":"heal","shape":"circle","source_mode":"auto","radius":0.01,"target":{"x":0.5,"y":0.5},"source":{"x":0.2,"y":0.2}}]}
        """
        XCTAssertThrowsError(try JSONDecoder().decode(SpotHealSettings.self, from: Data(autoWithSource.utf8)))

        let circleWithPoints = """
        {"items":[{"mode":"heal","shape":"circle","source_mode":"auto","radius":0.01,"target":{"x":0.5,"y":0.5},"points":[{"x":0.5,"y":0.5},{"x":0.6,"y":0.6}]}]}
        """
        XCTAssertThrowsError(try JSONDecoder().decode(SpotHealSettings.self, from: Data(circleWithPoints.utf8)))

        let strokeTooFewPoints = """
        {"items":[{"mode":"heal","shape":"stroke","source_mode":"auto","radius":0.01,"target":{"x":0.5,"y":0.5},"points":[{"x":0.5,"y":0.5}]}]}
        """
        XCTAssertThrowsError(try JSONDecoder().decode(SpotHealSettings.self, from: Data(strokeTooFewPoints.utf8)))
    }

    func testExactItemAndStrokePointBudgets() {
        let maxItems = SpotHealSettings(items: (0..<128).map { SpotHealItem(id: "s\($0)") })
        XCTAssertTrue(maxItems.isValid)

        let overMaxItems = SpotHealSettings(items: (0..<129).map { SpotHealItem(id: "s\($0)") })
        XCTAssertFalse(overMaxItems.isValid)
        XCTAssertEqual(overMaxItems.canonicalClamped().items.count, 128)

        let stroke256 = SpotHealItem(
            id: "s",
            shape: .stroke,
            points: Array(repeating: SpotHealPoint(x: 0.4, y: 0.4), count: 256)
        )
        XCTAssertTrue(stroke256.isValid)

        let stroke257 = SpotHealItem(
            id: "s",
            shape: .stroke,
            points: Array(repeating: SpotHealPoint(x: 0.4, y: 0.4), count: 257)
        )
        XCTAssertFalse(stroke257.isValid)

        let atBudget = SpotHealSettings(items: Array(repeating: stroke256, count: 32))
        XCTAssertEqual(atBudget.totalStrokePoints, 8192)
        XCTAssertTrue(atBudget.isValid)

        let overBudget = SpotHealSettings(items: Array(repeating: stroke256, count: 32) + [
            SpotHealItem(id: "extra", shape: .stroke, points: [.init(x: 0.1, y: 0.1), .init(x: 0.2, y: 0.2)])
        ])
        XCTAssertFalse(overBudget.isValid)
        XCTAssertEqual(overBudget.canonicalClamped().totalStrokePoints, 8192)
    }

    func testAdjustmentsDefaultAndResetAllClearsLocalMasksAndSpotHeal() {
        var settings = Adjustments()
        XCTAssertTrue(settings.isDefault)

        settings.localMaskSettings = LocalMaskStackSettings(layers: [
            LocalMaskLayer(id: "l1", components: [.init(payload: .linear(.init()))], adjustments: .init(exposureEv: 0.5))
        ])
        XCTAssertFalse(settings.isDefault)

        settings.spotHealSettings = SpotHealSettings(items: [SpotHealItem(id: "h1")])
        XCTAssertFalse(settings.isDefault)

        let context = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .previewDisplay, neutralFilmID: "", analogAvailable: true)
        let snapshot = PhotoEditState(settings: settings, filmID: "")
        XCTAssertTrue(EditorAdjustmentRules.isModified(.all, snapshot: snapshot, context: context))

        guard case .candidate(let resetMasksState, true) = EditorAdjustmentRules.resetLocalMasks(in: snapshot) else {
            return XCTFail("Expected resetLocalMasks candidate")
        }
        XCTAssertTrue(resetMasksState.settings.localMaskSettings.isEmpty)
        XCTAssertFalse(resetMasksState.settings.spotHealSettings.isEmpty)

        guard case .candidate(let resetAllState, true) = EditorAdjustmentRules.prepareReset(.all, snapshot: snapshot, context: context) else {
            return XCTFail("Expected resetAll candidate")
        }
        XCTAssertEqual(resetAllState.settings, .newRaw)
        XCTAssertTrue(resetAllState.settings.localMaskSettings.isEmpty)
        XCTAssertTrue(resetAllState.settings.spotHealSettings.isEmpty)
    }

    func testAutoSourceOutOfRangeIsRejected() {
        let invalidUpper = SpotHealItem(
            id: "auto-invalid-x",
            mode: .heal,
            shape: .circle,
            sourceMode: .auto,
            radius: 0.01,
            target: .init(x: 0.5, y: 0.5),
            source: .init(x: 1.5, y: 0.5)
        )
        XCTAssertFalse(invalidUpper.isValid)

        let invalidLower = SpotHealItem(
            id: "auto-invalid-y",
            mode: .heal,
            shape: .circle,
            sourceMode: .auto,
            radius: 0.01,
            target: .init(x: 0.5, y: 0.5),
            source: .init(x: 0.5, y: -0.1)
        )
        XCTAssertFalse(invalidLower.isValid)

        let valid = SpotHealItem(
            id: "auto-valid",
            mode: .heal,
            shape: .circle,
            sourceMode: .auto,
            radius: 0.01,
            target: .init(x: 0.5, y: 0.5),
            source: .init(x: 0.5, y: 0.5)
        )
        XCTAssertTrue(valid.isValid)
    }
}
