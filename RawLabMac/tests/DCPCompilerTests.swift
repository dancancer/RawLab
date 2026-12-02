import RawLabNative
import Foundation

@_cdecl("sony2fuji_validate_look") func stubValidateLook(_: UnsafePointer<CChar>?, _: UnsafeMutablePointer<sony2fuji_look_format>?, _: UnsafeMutablePointer<UInt32>?) -> sony2fuji_status { SONY2FUJI_STATUS_INVALID_ARGUMENT }
@_cdecl("sony2fuji_inspect_lut_color") func stubInspectLUTColor(_: UnsafePointer<CChar>?) -> sony2fuji_lut_color_state { sony2fuji_lut_color_state(rawValue: 0) }
@_cdecl("sony2fuji_inspect_lut_compatibility") func stubInspectLUTCompatibility(_: UnsafePointer<CChar>?, _: UnsafeMutablePointer<sony2fuji_blob>?) -> sony2fuji_status { SONY2FUJI_STATUS_INVALID_ARGUMENT }
@_cdecl("sony2fuji_prepare_lut_compatibility") func stubPrepareLUTCompatibility(_: UnsafePointer<CChar>?, _: UnsafePointer<CChar>?, _: UnsafeMutablePointer<sony2fuji_blob>?) -> sony2fuji_status { SONY2FUJI_STATUS_INVALID_ARGUMENT }
@_cdecl("sony2fuji_sample_tone_curve_v2") func stubSampleToneCurveV2(_: UnsafePointer<sony2fuji_tone_curve_config>?, _: UnsafePointer<sony2fuji_tone_curve_parametric_config>?, _: UnsafePointer<Double>?, _: UnsafeMutablePointer<Double>?, _: UInt32) -> sony2fuji_status { SONY2FUJI_STATUS_INVALID_ARGUMENT }
@_cdecl("sony2fuji_session_set_tone_curves_v2") func stubSessionSetToneCurvesV2(_: OpaquePointer?, _: UnsafePointer<sony2fuji_tone_curve_set_v2_config>?) -> sony2fuji_status { SONY2FUJI_STATUS_INVALID_ARGUMENT }
@_cdecl("sony2fuji_analog_available") func stubAnalogAvailable(_: UnsafeMutablePointer<UInt32>?) -> Int32 { 0 }
@_cdecl("sony2fuji_analog_copy_catalog_json") func stubAnalogCopyCatalog(_: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?) -> Int32 { Int32(SONY2FUJI_STATUS_UNSUPPORTED.rawValue) }
@_cdecl("sony2fuji_analog_copy_license_status_json") func stubAnalogCopyLicense(_: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?) -> Int32 { Int32(SONY2FUJI_STATUS_UNSUPPORTED.rawValue) }
@_cdecl("sony2fuji_analog_activate_license") func stubAnalogActivate(_: UnsafePointer<CChar>?, _: UnsafeMutablePointer<UnsafeMutablePointer<CChar>?>?) -> Int32 { Int32(SONY2FUJI_STATUS_UNSUPPORTED.rawValue) }
@_cdecl("sony2fuji_analog_clear_license") func stubAnalogClear() -> Int32 { 0 }
@_cdecl("sony2fuji_analog_trim_memory") func stubAnalogTrimMemory() {}
@_cdecl("sony2fuji_analog_free_string") func stubAnalogFreeString(_: UnsafeMutablePointer<CChar>?) {}

@main
struct DCPCompilerTests {
    static func main() throws {
        if CommandLine.arguments.count == 3 && CommandLine.arguments[1] == "--fixtures" {
            let directory = URL(fileURLWithPath: CommandLine.arguments[2], isDirectory: true)
            try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
            try DCPTestFixtures.make().write(to: directory.appendingPathComponent("Supported camera look.dcp"))
            try DCPTestFixtures.make(missing: [50940]).write(to: directory.appendingPathComponent("Missing tone.dcp"))
            try DCPTestFixtures.make(missing: [51110]).write(to: directory.appendingPathComponent("Auto black.dcp"))
            return
        }
        if CommandLine.arguments.count == 3 {
            do {
                let source = URL(fileURLWithPath: CommandLine.arguments[1])
                let output = try DCPCompiler.compile(source: source)
                try output.write(to: URL(fileURLWithPath: CommandLine.arguments[2]))
            } catch {
                FileHandle.standardError.write(Data((error.localizedDescription + "\n").utf8))
                exit(2)
            }
            return
        }
        var failures = 0
        func check(_ condition: Bool, _ label: String) {
            print("\(condition ? "PASS" : "FAIL") \(label)")
            if !condition { failures += 1 }
        }
        func rejects(_ data: Data, reason: DCPCompilerError, _ label: String) {
            do { _ = try DCPCompiler.compile(data: data, sourceName: "test.dcp"); check(false, label) }
            catch let error as DCPCompilerError { check(error == reason, label) }
            catch { check(false, "\(label): \(error)") }
        }
        for bigEndian in [false, true] {
            let output = try DCPCompiler.compile(data: DCPTestFixtures.make(bigEndian: bigEndian), sourceName: "test.dcp")
            check(output.starts(with: Data("RLOOKDCP".utf8)), "native compiler produces RLOOK for both byte orders")
            check(output[8] == 1 && output.count < 64 * 1024 * 1024, "look-only profiles retain v1 format and bounded output")
            check(output.range(of: Data("test.dcp".utf8)) != nil, "compiled file records its original source name")
        }
        rejects(DCPTestFixtures.make(missing: [50940]), reason: .missingToneCurve, "missing tone is not inferred as identity")
        rejects(DCPTestFixtures.make(missing: [51110]), reason: .automaticBlack, "missing black policy is Adobe Auto, not None")
        for fixture in [DCPTestFixtures.make(), DCPTestFixtures.make(missing: [50940])] {
            do {
                _ = try DCPCompiler.compile(data: fixture, sourceName: "empty-curve.dcp",
                    options: DCPImportOptions(toneCurveJSON: Data()))
                check(false, "an explicitly empty external curve is invalid even with an embedded curve")
            } catch let error as DCPCompilerError {
                check(error == .invalidToneCurve, "an empty external curve has the shared invalid-curve error")
            }
        }
        let externalTone = DCPImportOptions(toneCurveJSON: Data("[[0,0],[1,1]]".utf8))
        let compiledWithExternalTone = try DCPCompiler.compile(
            data: DCPTestFixtures.make(missing: [50940]), sourceName: "external-tone.dcp", options: externalTone)
        check(compiledWithExternalTone.starts(with: Data("RLOOKDCP".utf8)),
              "missing embedded tone accepts an explicit JSON x/y-pairs curve")
        let compiledWithoutAutomaticBlack = try DCPCompiler.compile(
            data: DCPTestFixtures.make(missing: [51110]), sourceName: "omit-black.dcp",
            options: DCPImportOptions(omitAutomaticBlack: true))
        check(compiledWithoutAutomaticBlack.starts(with: Data("RLOOKDCP".utf8)),
              "automatic black can be explicitly omitted")
        let compiledWithBothOptions = try DCPCompiler.compile(
            data: DCPTestFixtures.make(missing: [50940, 51110]), sourceName: "external-tone-omit-black.dcp",
            options: DCPImportOptions(toneCurveJSON: Data("[[0,0],[1,1]]".utf8), omitAutomaticBlack: true))
        check(compiledWithBothOptions.starts(with: Data("RLOOKDCP".utf8)),
              "missing tone and automatic black accept both explicit DCP options")
        rejects(DCPTestFixtures.make(override: [51110: DCPTestFixtures.uint32(0)]), reason: .automaticBlack, "explicit automatic black is unsupported")
        rejects(DCPTestFixtures.make(missing: [50965]), reason: .invalidCalibration, "missing ForwardMatrix is explained")
        rejects(DCPTestFixtures.make(missing: [50779]), reason: .invalidCalibration, "D65 must be explicit")
        rejects(DCPTestFixtures.make(override: [52539: DCPTestFixtures.uint32(1)]), reason: .unsupportedStages, "unsupported HDR stage is explained")
        rejects(DCPTestFixtures.make(override: [52537: DCPTestFixtures.uint32(1)]), reason: .tripleIlluminant, "triple HSM is unsupported")
        rejects(DCPTestFixtures.make(override: [51108: DCPTestFixtures.uint32(2)]), reason: .invalidTable, "unknown HSV encoding is explained")
        rejects(Data("not a DCP".utf8), reason: .malformed, "malformed header is rejected without a trap")
        let valid = DCPTestFixtures.make()
        for length in [0, 7, 8, 10, valid.count - 1] {
            rejects(Data(valid.prefix(length)), reason: .malformed, "truncated DCP is rejected")
        }
        let nearlySingular = DCPTestFixtures.rationals([(1, 1), (1, 1), (0, 1),
            (50000001, 50000000), (50000002, 50000001), (0, 1), (0, 1), (0, 1), (1, 1)])
        rejects(DCPTestFixtures.make(override: [50722: nearlySingular]), reason: .invalidCalibration,
                "near-singular ColorMatrix is rejected consistently with the reference")
        rejects(DCPTestFixtures.overlappingRationals(), reason: .tooLarge,
                "overlapping Rational payloads cannot multiply parser work beyond source size")
        let stageOnly = try DCPCompiler.compile(data: DCPTestFixtures.make(missing: [50981, 50982]), sourceName: "matrix.dcp")
        check(stageOnly[8] == 2, "absent look table uses existing v2 format")
        if failures > 0 { exit(1) }
    }
}
