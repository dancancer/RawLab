import Foundation
import XCTest
@testable import RawLabKit

final class NeutralBaselineTests: XCTestCase {
    func testNeutralSettingsFollowsLegacyPreviewAndKeepsDefaultForOtherModes() {
        var legacyPreview = Adjustments()
        legacyPreview.exposureMode = .preview
        legacyPreview.exposure = 0.75
        legacyPreview.contrast = 1.2
        XCTAssertEqual(legacyPreview.neutralSettings.exposureMode, .preview)
        XCTAssertEqual(legacyPreview.neutralGeometrySettings.exposureMode, .preview)
        XCTAssertEqual(legacyPreview.neutralSettings.exposure, 0.0)
        XCTAssertEqual(legacyPreview.neutralSettings.contrast, 1.0)

        var untouchedLegacy = Adjustments()
        untouchedLegacy.exposureMode = .preview
        XCTAssertEqual(untouchedLegacy, untouchedLegacy.neutralSettings)

        var previewDisplay = Adjustments()
        previewDisplay.exposureMode = .previewDisplay
        previewDisplay.exposure = 0.5
        XCTAssertEqual(previewDisplay.neutralSettings.exposureMode, .previewDisplay)

        var scene = Adjustments()
        scene.exposureMode = .scene
        XCTAssertEqual(scene.neutralSettings.exposureMode, .previewDisplay)
        XCTAssertEqual(scene.neutralGeometrySettings.exposureMode, .previewDisplay)

        var sensor = Adjustments()
        sensor.exposureMode = .sensor
        XCTAssertEqual(sensor.neutralSettings.exposureMode, .previewDisplay)
        XCTAssertEqual(sensor.neutralGeometrySettings.exposureMode, .previewDisplay)
    }

    func testResetLegacyPreviewEditUsesNewDefaultPreviewDisplay() {
        var legacy = Adjustments()
        legacy.exposureMode = .preview
        legacy.exposure = 0.6
        let state = PhotoEditState(settings: legacy, filmID: "")
        let context = EditorAdjustmentContext(
            isRaw: true,
            defaultExposureMode: Adjustments().exposureMode,
            neutralFilmID: "",
            analogAvailable: true
        )

        guard case .candidate(let resetAll, _) = EditorAdjustmentRules.prepareReset(.all, snapshot: state, context: context) else {
            return XCTFail("Expected reset all to produce candidate")
        }
        XCTAssertEqual(resetAll.settings.exposureMode, .previewDisplay)
        XCTAssertEqual(resetAll.settings.exposure, 0.0)

        guard case .candidate(let resetExposure, _) = EditorAdjustmentRules.prepareReset(.tool(.adjustment(.exposure)), snapshot: state, context: context) else {
            return XCTFail("Expected reset exposure to produce candidate")
        }
        XCTAssertEqual(resetExposure.settings.exposureMode, .previewDisplay)
        XCTAssertEqual(resetExposure.settings.exposure, 0.0)
    }
}
