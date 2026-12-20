import Foundation
import XCTest
@testable import RawLabKit
@testable import RawLabNativeTypes

final class XmpImportModelTests: XCTestCase {
    private var tempRoot: URL!

    override func setUpWithError() throws {
        try super.setUpWithError()
        tempRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("RawLabXmpModel-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempRoot, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let tempRoot {
            try? FileManager.default.removeItem(at: tempRoot)
        }
        try super.tearDownWithError()
    }

    func testDecodesParametricPresetReportWithInvertedHighlightsAndSkippedItems() throws {
        let json = """
        {
          "schema": "rawlab.xmp_import.v1",
          "kind": "parametric_preset",
          "kind_code": 2,
          "profile_name": "Warm Film Look",
          "dc_title": "Warm Film DC",
          "group": "Custom",
          "uuid": "12345678-1234-1234-1234-1234567890ab",
          "copyright": "© Studio",
          "preset_type": "Normal",
          "process_version": "15.4",
          "supports_amount": true,
          "supports_monochrome": false,
          "default_amount": 1.0,
          "has_look_table": false,
          "has_rgb_table": false,
          "look_table": null,
          "rgb_table": null,
          "cube_contract_state": null,
          "source_bytes": null,
          "source_sha256": null,
          "preset_payload": {
            "payload_version": 1,
            "scope_version": 1,
            "source": {
              "identifier": "warm.xmp",
              "is_raw": true,
              "processing_version": 3
            },
            "values": {
              "light.exposure": 0.45,
              "light.contrast": 1.15,
              "light.highlights": 0.8,
              "light.shadows": 0.3,
              "color.white_balance.mode": "temperature",
              "color.white_balance.temperature_kelvin": 6150,
              "color.white_balance.tint": -8
            }
          },
          "mapped_fields": [
            "light.exposure",
            "light.contrast",
            "light.highlights",
            "light.shadows",
            "color.white_balance.mode",
            "color.white_balance.temperature_kelvin",
            "color.white_balance.tint"
          ],
          "skipped_items": [
            {
              "key": "crs:CameraProfile",
              "reason": "unsupported_adobe_camera_profile",
              "detail": "Adobe CameraProfile metadata is not mapped"
            },
            {
              "key": "crs:MaskGroupBasedCorrections",
              "reason": "unsupported_local_or_ai_mask",
              "detail": "Local masks not mapped"
            },
            {
              "key": "crs:PointColors",
              "reason": "unsupported_point_color_encoding",
              "detail": "PointColors not mapped"
            }
          ],
          "warnings": [
            "RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target"
          ],
          "warning_items": [
            {
              "code": "raw_only_white_balance",
              "detail": "RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target"
            }
          ],
          "sidecar_written": false
        }
        """

        let report = try JSONDecoder().decode(XmpImportReport.self, from: Data(json.utf8))
        XCTAssertEqual(report.kind, .parametricPreset)
        XCTAssertEqual(report.profileName, "Warm Film Look")
        XCTAssertEqual(report.dcTitle, "Warm Film DC")
        XCTAssertEqual(report.sidecarWritten, false)
        XCTAssertTrue(report.hasRawOnlyWhiteBalance)
        XCTAssertEqual(report.mappedFields.count, 7)
        XCTAssertEqual(report.mappedTransferFields.count, 7)
        XCTAssertEqual(report.presetPayload?[.highlights], .number(0.8))
        XCTAssertEqual(report.skippedItems.count, 3)
        XCTAssertEqual(report.warningItems.map(\.code), ["raw_only_white_balance"])
        XCTAssertEqual(
            report.localizedWarnings,
            [L10n.text("包含仅适用于 RAW 的白平衡（色温/色调），无法应用到 JPEG/PNG/TIFF 等栅格照片。")]
        )
        for item in report.skippedItems {
            XCTAssertFalse(item.localizedReason.isEmpty)
            XCTAssertNotEqual(item.localizedReason, item.reason)
        }
    }

    func testDisplayNameResolutionPriorityUsesCoreDcTitle() throws {
        let sourceURL = tempRoot.appendingPathComponent("Filename Stem.xmp")
        let withCrsName = XmpImportReport(
            kind: .enhancedProfile,
            profileName: "  CRS Profile Name  ",
            dcTitle: "DC Default Title"
        )
        XCTAssertEqual(
            withCrsName.resolvedDisplayName(sourceURL: sourceURL),
            "CRS Profile Name"
        )

        let withoutCrsName = XmpImportReport(
            kind: .enhancedProfile,
            profileName: nil,
            dcTitle: "DC Default Title"
        )
        XCTAssertEqual(
            withoutCrsName.resolvedDisplayName(sourceURL: sourceURL),
            "DC Default Title"
        )

        let withoutTitle = XmpImportReport(kind: .enhancedProfile, profileName: nil, dcTitle: nil)
        XCTAssertEqual(
            withoutTitle.resolvedDisplayName(sourceURL: sourceURL),
            "Filename Stem"
        )
    }

    func testWarningLocalizationUsesStructuredCodesAndFallsBackGracefully() throws {
        let cases: [(code: String, expected: String)] = [
            (
                "raw_only_white_balance",
                L10n.text("包含仅适用于 RAW 的白平衡（色温/色调），无法应用到 JPEG/PNG/TIFF 等栅格照片。")
            ),
            (
                "tone_curve_adjusted_approximate",
                L10n.text("色调曲线已近似调整（超过 33 点重采样或非单调过冲钳制）。")
            ),
            (
                "enhanced_profile_companion_parameters",
                L10n.text("Enhanced Profile 附带的滑块参数（crs:Parameters）不会烘焙到独立 LUT 中。")
            ),
        ]
        for entry in cases {
            let item = XmpWarningItem(code: entry.code, detail: "ignored English detail")
            XCTAssertEqual(item.localizedMessage, entry.expected, "Code \(entry.code) must localize by code")
        }

        XCTAssertEqual(
            XmpWarningItem(code: "future_warning", detail: "Fallback detail").localizedMessage,
            "Fallback detail"
        )
        XCTAssertEqual(
            XmpWarningItem(code: "future_warning", detail: "").localizedMessage,
            "future_warning"
        )

        let legacyReport = XmpImportReport(
            kind: .parametricPreset,
            warnings: ["RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target"],
            warningItems: []
        )
        XCTAssertEqual(
            legacyReport.localizedWarnings,
            ["RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target"],
            "Legacy warnings without warning_items pass through without matching English text"
        )

        let legacyJson = """
        {
          "schema": "rawlab.xmp_import.v1",
          "kind": "parametric_preset",
          "kind_code": 2,
          "supports_amount": false,
          "supports_monochrome": false,
          "default_amount": 1.0,
          "has_look_table": false,
          "has_rgb_table": false,
          "mapped_fields": [],
          "skipped_items": [],
          "warnings": ["Legacy fallback warning"],
          "sidecar_written": false
        }
        """
        let decodedLegacy = try JSONDecoder().decode(XmpImportReport.self, from: Data(legacyJson.utf8))
        XCTAssertNil(decodedLegacy.dcTitle)
        XCTAssertTrue(decodedLegacy.warningItems.isEmpty)
        XCTAssertEqual(decodedLegacy.localizedWarnings, ["Legacy fallback warning"])
    }

    func testAllKnownSkippedReasonCodesProduceDistinctLocalizedMessages() {
        let codes = [
            "unsupported_adobe_camera_profile",
            "unsupported_local_or_ai_mask",
            "unsupported_point_color_encoding",
            "unsupported_adaptive_or_proprietary",
            "unsupported_legacy_process_version",
            "unsupported_geometry_or_denoise",
            "non_transferable_geometry",
            "unsupported_named_white_balance",
            "incomplete_xmp_white_balance",
            "unsupported_relative_wb",
            "unsupported_vignette_style",
            "unsupported_value",
            "unsupported_xmp_tag",
        ]
        for code in codes {
            let item = XmpSkippedItem(key: "crs:Test", reason: code, detail: "raw detail")
            XCTAssertFalse(item.localizedReason.isEmpty, "Missing localization for \(code)")
            XCTAssertNotEqual(item.localizedReason, "raw detail", "Fallback used for \(code)")
        }
    }

    func testEnhancedProfileReportAndUserLookApproximateBaseNotice() throws {
        let json = """
        {
          "schema": "rawlab.xmp_import.v1",
          "kind": "enhanced_profile",
          "kind_code": 1,
          "profile_name": "Kodak Profile",
          "group": "Film",
          "uuid": null,
          "copyright": null,
          "preset_type": "Look",
          "process_version": "15.0",
          "supports_amount": true,
          "supports_monochrome": false,
          "default_amount": 1.0,
          "has_look_table": true,
          "has_rgb_table": false,
          "look_table": {
            "hue_divisions": 6,
            "sat_divisions": 6,
            "val_divisions": 2,
            "encoding": "srgb",
            "min_amount": 0.0,
            "max_amount": 2.0
          },
          "rgb_table": null,
          "cube_contract_state": 8,
          "source_bytes": 12345,
          "source_sha256": "abcd",
          "preset_payload": null,
          "mapped_fields": [],
          "skipped_items": [],
          "warnings": [
            "Enhanced Profile companion crs:Parameters adjustments are not baked into the standalone .cube LUT"
          ],
          "warning_items": [
            {
              "code": "enhanced_profile_companion_parameters",
              "detail": "Enhanced Profile companion crs:Parameters adjustments are not baked into the standalone .cube LUT"
            }
          ],
          "sidecar_written": false
        }
        """

        let report = try JSONDecoder().decode(XmpImportReport.self, from: Data(json.utf8))
        XCTAssertEqual(report.kind, .enhancedProfile)
        XCTAssertEqual(report.cubeContractState, 8)
        XCTAssertTrue(report.hasLookTable)
        XCTAssertNil(report.presetPayload)
        XCTAssertEqual(report.warningItems.map(\.code), ["enhanced_profile_companion_parameters"])
        XCTAssertEqual(
            report.localizedWarnings,
            [L10n.text("Enhanced Profile 附带的滑块参数（crs:Parameters）不会烘焙到独立 LUT 中。")]
        )

        let look = UserLook(
            id: UUID().uuidString,
            name: report.resolvedDisplayName(),
            fileName: "test.cube",
            sourceName: "kodak.xmp",
            format: "cube",
            formatVersion: 0,
            colorState: "approximate-base"
        )
        XCTAssertTrue(look.isCompatibility)
        XCTAssertTrue(look.appearanceUnverified)
        XCTAssertEqual(look.colorNotice, L10n.text("近似基础 · 未验证"))
    }

    func testPresetStoreRoundTripDetachesFromSourceAndWritesNoSidecar() throws {
        let sourceDir = tempRoot.appendingPathComponent("xmp-source", isDirectory: true)
        let presetDir = tempRoot.appendingPathComponent("presets", isDirectory: true)
        try FileManager.default.createDirectory(at: sourceDir, withIntermediateDirectories: true)
        let xmpFile = sourceDir.appendingPathComponent("Sample.xmp")
        let xmpData = Data("<x:xmpmeta/>".utf8)
        try xmpData.write(to: xmpFile)

        let payload = try AdjustmentTransferPayload(
            source: .init(identifier: "Sample.xmp", isRaw: false, processingVersion: 3, recipe: nil),
            values: ["light.exposure": .number(0.5), "light.highlights": .number(0.8)]
        )
        let store = AdjustmentPresetStore(directory: presetDir)
        let created = try store.create(name: "Imported XMP", payload: payload)
        XCTAssertEqual(created.payload.source.identifier, "preset:\(created.id)")
        XCTAssertEqual(try FileManager.default.contentsOfDirectory(atPath: sourceDir.path), ["Sample.xmp"])
        XCTAssertEqual(try Data(contentsOf: xmpFile), xmpData)
    }
}
