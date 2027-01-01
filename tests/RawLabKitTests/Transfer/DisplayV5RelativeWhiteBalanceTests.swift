import Foundation
import XCTest
@testable import RawLabKit

final class DisplayV5RelativeWhiteBalanceTests: XCTestCase {
    private struct ScaleFixture: Decodable {
        struct Scale: Decodable {
            let zero_kelvin: Double
            let mired_per_unit: Double
            let min_slider: Double
            let max_slider: Double
        }
        struct RoundTripCase: Decodable {
            let slider: Int
            let kelvin: Double
            let exact: Bool
        }
        struct OutOfRangeCase: Decodable {
            let kelvin: Double
            let expected_slider: Double
        }
        let scale: Scale
        let roundtrip_cases: [RoundTripCase]
        let out_of_range_cases: [OutOfRangeCase]
    }

    private func loadFixture() throws -> ScaleFixture {
        let root = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
        let url = root.appendingPathComponent("Shared/fixtures/display-v5-wb-scale-v1.json")
        let data = try Data(contentsOf: url)
        return try JSONDecoder().decode(ScaleFixture.self, from: data)
    }

    func testSharedFixtureScaleAndConversions() throws {
        let fixture = try loadFixture()
        XCTAssertEqual(DisplayV5RelativeWhiteBalance.zeroKelvin, fixture.scale.zero_kelvin)
        XCTAssertEqual(DisplayV5RelativeWhiteBalance.miredPerUnit, fixture.scale.mired_per_unit)
        XCTAssertEqual(DisplayV5RelativeWhiteBalance.sliderMin, fixture.scale.min_slider)
        XCTAssertEqual(DisplayV5RelativeWhiteBalance.sliderMax, fixture.scale.max_slider)

        for item in fixture.roundtrip_cases {
            let k = DisplayV5RelativeWhiteBalance.kelvinFromSlider(Double(item.slider))
            let uBack = DisplayV5RelativeWhiteBalance.sliderFromKelvin(k)
            if item.exact {
                XCTAssertEqual(k, item.kelvin)
                XCTAssertEqual(uBack, Double(item.slider))
            } else {
                XCTAssertEqual(k, item.kelvin, accuracy: 1e-6, "slider=\(item.slider)")
                XCTAssertEqual(uBack, Double(item.slider), accuracy: 1e-9, "slider=\(item.slider)")
            }
        }
        for item in fixture.out_of_range_cases {
            XCTAssertEqual(DisplayV5RelativeWhiteBalance.sliderFromKelvin(item.kelvin), item.expected_slider)
        }
    }

    func testAll201IntegerRoundTripsDoubleAndFloat() {
        var s = Adjustments()
        s.processing = .v5
        let tempSpec = AdjustmentParameter.temperature.spec(for: s, isRaw: false)
        XCTAssertEqual(tempSpec.displayRange, -100...100)
        XCTAssertEqual(tempSpec.step, 1)
        XCTAssertEqual(tempSpec.unit, "")
        XCTAssertEqual(tempSpec.displayDefault, 0)
        XCTAssertEqual(tempSpec.defaultValue, 6500.0)
        XCTAssertFalse(tempSpec.reciprocalScale)

        XCTAssertEqual(DisplayV5RelativeWhiteBalance.kelvinFromSlider(0), 6500.0)
        XCTAssertEqual(tempSpec.modelValue(0), 6500.0)
        XCTAssertEqual(tempSpec.parse("0"), 6500.0)

        for u in -100...100 {
            let kDouble = tempSpec.modelValue(Double(u))
            let uFromDouble = tempSpec.displayValue(kDouble)
            XCTAssertEqual(Int(uFromDouble.rounded()), u, "double round-trip u=\(u)")
            XCTAssertEqual(uFromDouble, Double(u), accuracy: 1e-6)

            let kFloat = Double(Float(kDouble))
            let uFromFloat = tempSpec.displayValue(kFloat)
            XCTAssertEqual(Int(uFromFloat.rounded()), u, "float round-trip u=\(u)")

            let expectedText = u > 0 ? "+\(u)" : "\(u)"
            XCTAssertEqual(tempSpec.display(kDouble), expectedText)
            XCTAssertEqual(DisplayV5RelativeWhiteBalance.formattedSlider(uFromFloat), expectedText)

            // Slider value(at:) must not round Kelvin to 10 K or 1 K.
            let pos = tempSpec.position(for: kDouble)
            let atPos = tempSpec.value(at: pos)
            XCTAssertEqual(Int(tempSpec.displayValue(atPos).rounded()), u, "value(at:) u=\(u)")
        }
    }

    func testGatingV4RasterRawV5AndHDRUnchanged() {
        XCTAssertTrue(DisplayV5RelativeWhiteBalance.usesRelativeSlider(isRaw: false, isHDREditing: false, processingVersion: 5))
        XCTAssertFalse(DisplayV5RelativeWhiteBalance.usesRelativeSlider(isRaw: false, isHDREditing: false, processingVersion: 4))
        XCTAssertFalse(DisplayV5RelativeWhiteBalance.usesRelativeSlider(isRaw: true, isHDREditing: false, processingVersion: 5))
        XCTAssertFalse(DisplayV5RelativeWhiteBalance.usesRelativeSlider(isRaw: false, isHDREditing: true, processingVersion: 5))

        var rasterV4 = Adjustments()
        rasterV4.processing = .v4
        let tV4 = AdjustmentParameter.temperature.spec(for: rasterV4, isRaw: false)
        let nV4 = AdjustmentParameter.tint.spec(for: rasterV4, isRaw: false)
        XCTAssertEqual(tV4.displayRange, Adjustments.temperatureRange)
        XCTAssertEqual(tV4.unit, "K")
        XCTAssertEqual(tV4.step, 10)
        XCTAssertTrue(tV4.reciprocalScale)
        XCTAssertEqual(nV4.displayRange, Adjustments.tintRange)

        var rawV5 = Adjustments()
        rawV5.processing = .v5
        let tRaw5 = AdjustmentParameter.temperature.spec(for: rawV5, isRaw: true)
        let nRaw5 = AdjustmentParameter.tint.spec(for: rawV5, isRaw: true)
        XCTAssertEqual(tRaw5.displayRange, Adjustments.temperatureRange)
        XCTAssertEqual(tRaw5.unit, "K")
        XCTAssertEqual(tRaw5.step, 10)
        XCTAssertTrue(tRaw5.reciprocalScale)
        XCTAssertEqual(nRaw5.displayRange, Adjustments.tintRange)

        var rasterV5 = Adjustments()
        rasterV5.processing = .v5
        let nRaster5 = AdjustmentParameter.tint.spec(for: rasterV5, isRaw: false)
        XCTAssertEqual(nRaster5.displayRange, -100...100)
        XCTAssertEqual(nRaster5.range, -100...100)
    }

    func testOutOfRangeOpenPreservesStorageAndResetClearsModified() {
        var s = Adjustments()
        s.processing = .v5
        s.whiteBalanceMode = .camera
        s.temperature = 2000.0
        s.tint = 130.0

        let tSpec = AdjustmentParameter.temperature.spec(for: s, isRaw: false)
        let nSpec = AdjustmentParameter.tint.spec(for: s, isRaw: false)
        XCTAssertEqual(tSpec.displayValue(s.temperature), -100.0)
        XCTAssertEqual(tSpec.display(s.temperature), "-100")
        XCTAssertEqual(nSpec.displayValue(s.tint), 100.0)
        XCTAssertEqual(nSpec.display(s.tint), "+100")
        // Opening / displaying must not rewrite stored values.
        XCTAssertEqual(s.temperature, 2000.0)
        XCTAssertEqual(s.tint, 130.0)

        // Switching v5 -> v4 preserves exact stored Kelvin & tint.
        s.processing = .v4
        XCTAssertEqual(AdjustmentParameter.temperature.spec(for: s, isRaw: false).display(s.temperature), "2000 K")
        XCTAssertEqual(s.temperature, 2000.0)
        XCTAssertEqual(s.tint, 130.0)

        // Resetting on v5 stores exact 6500 & 0 and clears modified flag.
        s.processing = .v5
        s.temperature = tSpec.modelValue(0)
        s.tint = nSpec.modelValue(0)
        XCTAssertEqual(s.temperature, 6500.0)
        XCTAssertEqual(s.tint, 0.0)
        let ctx = EditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, neutralFilmID: "", analogAvailable: false)
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.whiteBalance), snapshot: PhotoEditState(settings: s), context: ctx))
    }

    func testCollapsedAndTransferSummariesUseV5ScaleOnlyForV5RelativeRaster() throws {
        var s = Adjustments()
        s.processing = .v5
        s.whiteBalanceMode = .camera
        s.temperature = DisplayV5RelativeWhiteBalance.kelvinFromSlider(37)
        s.tint = -25
        let rasterCtx = EditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, neutralFilmID: "", analogAvailable: false)
        XCTAssertEqual(EditorAdjustmentRules.collapsedSummary(for: .whiteBalance, snapshot: PhotoEditState(settings: s), context: rasterCtx), "+37 · -25")

        s.processing = .v4
        XCTAssertEqual(EditorAdjustmentRules.collapsedSummary(for: .whiteBalance, snapshot: PhotoEditState(settings: s), context: rasterCtx), "9457 K · -25")

        let rasterV5Payload = try AdjustmentTransferPayload(
            source: AdjustmentTransferSource(identifier: "a.jpg", isRaw: false, processingVersion: 5, recipe: nil),
            values: [
                AdjustmentTransferField.whiteBalanceMode.rawValue: .string("relative"),
                AdjustmentTransferField.temperature.rawValue: .number(DisplayV5RelativeWhiteBalance.kelvinFromSlider(37)),
                AdjustmentTransferField.tint.rawValue: .number(-25),
            ]
        )
        let summaryV5 = AdjustmentTransferSummary(payload: rasterV5Payload, locale: Locale(identifier: "en_US_POSIX"))
        XCTAssertEqual(summaryV5.valueText(for: .temperature, lookName: { _, _ in nil }), "+37")
        XCTAssertEqual(summaryV5.valueText(for: .tint, lookName: { _, _ in nil }), "-25")

        let rasterV4Payload = try AdjustmentTransferPayload(
            source: AdjustmentTransferSource(identifier: "b.jpg", isRaw: false, processingVersion: 4, recipe: nil),
            values: [
                AdjustmentTransferField.whiteBalanceMode.rawValue: .string("relative"),
                AdjustmentTransferField.temperature.rawValue: .number(DisplayV5RelativeWhiteBalance.kelvinFromSlider(37)),
                AdjustmentTransferField.tint.rawValue: .number(-25),
            ]
        )
        let summaryV4 = AdjustmentTransferSummary(payload: rasterV4Payload, locale: Locale(identifier: "en_US_POSIX"))
        XCTAssertTrue(summaryV4.valueText(for: .temperature, lookName: { _, _ in nil }).hasSuffix(" K"))

        let rawV5Payload = try AdjustmentTransferPayload(
            source: AdjustmentTransferSource(identifier: "c.arw", isRaw: true, processingVersion: 5, recipe: nil),
            values: [
                AdjustmentTransferField.whiteBalanceMode.rawValue: .string("temperature"),
                AdjustmentTransferField.temperature.rawValue: .number(5200),
            ]
        )
        let summaryRaw5 = AdjustmentTransferSummary(payload: rawV5Payload, locale: Locale(identifier: "en_US_POSIX"))
        XCTAssertEqual(summaryRaw5.valueText(for: .temperature, lookName: { _, _ in nil }), "5200 K")
    }

    func testMacTintSpecPreservesTenthStepAndCollapsedSummaryDecimal() {
        var s = Adjustments()
        s.processing = .v5
        s.whiteBalanceMode = .camera
        s.temperature = DisplayV5RelativeWhiteBalance.kelvinFromSlider(37)
        s.tint = 12.4

        let tintSpec = AdjustmentParameter.tint.spec(for: s, isRaw: false)
        XCTAssertEqual(tintSpec.step, 0.1)
        XCTAssertEqual(tintSpec.decimals, 1)
        XCTAssertEqual(tintSpec.display(12.4), "+12.4")
        XCTAssertEqual(tintSpec.display(130.0), "+100")
        XCTAssertEqual(tintSpec.display(-25.0), "-25")

        let rasterCtx = EditorAdjustmentContext(isRaw: false, defaultExposureMode: .sensor, neutralFilmID: "", analogAvailable: false)
        XCTAssertEqual(
            EditorAdjustmentRules.collapsedSummary(for: .whiteBalance, snapshot: PhotoEditState(settings: s), context: rasterCtx),
            "+37 · +12.4"
        )
    }

    func testBatchSettingsSummaryFormatsRasterV5AndV4WithoutPerPhotoPlaceholder() {
        var rasterV5 = RawSettings.default
        rasterV5.processing = .v5
        rasterV5.whiteBalanceMode = .camera
        rasterV5.temperature = DisplayV5RelativeWhiteBalance.kelvinFromSlider(37)
        rasterV5.tint = 130.0
        let headlineV5 = BatchSettingsSummary.headline(rasterV5, isRaw: false)
        let detailsV5 = BatchSettingsSummary.details(rasterV5, isRaw: false)
        XCTAssertEqual(headlineV5.first { $0.title == L10n.text("白平衡") }?.value, L10n.text("相对白平衡"))
        XCTAssertEqual(detailsV5.first { $0.title == L10n.text("色温") }?.value, "+37")
        XCTAssertEqual(detailsV5.first { $0.title == L10n.text("色调") }?.value, "+100")

        var rasterV4 = RawSettings.default
        rasterV4.processing = .v4
        rasterV4.whiteBalanceMode = .camera
        rasterV4.temperature = 7200.0
        rasterV4.tint = -12.0
        let detailsV4 = BatchSettingsSummary.details(rasterV4, isRaw: false)
        XCTAssertEqual(detailsV4.first { $0.title == L10n.text("色温") }?.value, AdjustmentKind.temperature.displayValue(7200.0))
        XCTAssertEqual(detailsV4.first { $0.title == L10n.text("色调") }?.value, AdjustmentKind.tint.formatted(-12.0))

        var rawV5 = RawSettings.default
        rawV5.processing = .v5
        rawV5.whiteBalanceMode = .camera
        let detailsRawV5 = BatchSettingsSummary.details(rawV5, isRaw: true)
        XCTAssertEqual(detailsRawV5.first { $0.title == L10n.text("色温") }?.value, L10n.text("按每张照片"))
        XCTAssertEqual(detailsRawV5.first { $0.title == L10n.text("色调") }?.value, L10n.text("按每张照片"))
    }
}
