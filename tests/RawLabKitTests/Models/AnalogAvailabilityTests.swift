import Foundation
import XCTest
@testable import RawLabKit

/// 没有注册 Analog 引擎的开源构建：复制/预设/批量不暴露、不改动 Analog 字段，“外观”组不因其亮点，探针按 Hook 顺序剥离。
final class AnalogAvailabilityTests: XCTestCase {
    private let analog: Set<AdjustmentTransferField> = [.opticalDiffusion, .filmEmulsion]
    private let ctxOn = AdjustmentTransferContext(identifier: "t.ARW", isRaw: true, analogAvailable: true)
    private let ctxOff = AdjustmentTransferContext(identifier: "t.ARW", isRaw: true, analogAvailable: false)

    private func analogSettings(enabled: Bool) -> Adjustments {
        var s = Adjustments()
        var diff = OpticalDiffusionSettings(); diff.enabled = enabled; diff.intensity = 1.25
        var film = FilmEmulsionSettings(); film.enabled = enabled; film.stock = "Portra 400"
        s.opticalDiffusionSettings = diff
        s.filmEmulsionSettings = film
        return s
    }

    func testFieldSetsHonourAvailability() {
        XCTAssertTrue(analog.isSubset(of: AdjustmentTransferField.legacyFields(analogAvailable: true)))
        XCTAssertTrue(analog.isSubset(of: AdjustmentTransferField.common(analogAvailable: true)))
        XCTAssertTrue(analog.isDisjoint(with: AdjustmentTransferField.legacyFields(analogAvailable: false)))
        XCTAssertTrue(analog.isDisjoint(with: AdjustmentTransferField.common(analogAvailable: false)))
        XCTAssertEqual(AdjustmentTransferField.legacyFields(analogAvailable: false).count + 2,
                       AdjustmentTransferField.legacyFields.count)
        guard case .custom(let f) = AdjustmentTransferScope.standard(isHDR: false, analogAvailable: false).kind else {
            return XCTFail("standard scope must be custom")
        }
        XCTAssertTrue(analog.isDisjoint(with: f))
    }

    func testCaptureOmitsAnalogWhenUnavailableForEveryScope() throws {
        var s = analogSettings(enabled: true)
        s.exposure = 0.5
        let snapshot = PhotoEditState(settings: s)
        let scopes: [AdjustmentTransferScope] = [.all, .modified(), .custom(AdjustmentTransferField.legacyFields)]
        for scope in scopes {
            let off = try MacAdjustmentTransfer.capture(scope: scope, snapshot: snapshot, context: ctxOff)
            XCTAssertTrue(off.fields.isDisjoint(with: analog), "\(scope.kind)")
            XCTAssertTrue(off.fields.contains(.exposure))
            let on = try MacAdjustmentTransfer.capture(scope: scope, snapshot: snapshot, context: ctxOn)
            XCTAssertTrue(analog.isSubset(of: on.fields), "\(scope.kind)")
        }
    }

    func testApplyKeepsTargetAnalogWhenUnavailable() throws {
        let source = try MacAdjustmentTransfer.capture(scope: .custom(AdjustmentTransferField.legacyFields),
            snapshot: PhotoEditState(settings: analogSettings(enabled: true)), context: ctxOn)
        XCTAssertTrue(analog.isSubset(of: source.fields))

        var targetSettings = Adjustments()
        var keptDiff = OpticalDiffusionSettings(); keptDiff.enabled = true; keptDiff.intensity = 0.4
        targetSettings.opticalDiffusionSettings = keptDiff
        targetSettings.exposure = 0.9
        let target = PhotoEditState(settings: targetSettings)

        let off = try MacAdjustmentTransfer.prepare(payload: source, target: target, context: ctxOff)
        XCTAssertEqual(off.settings.opticalDiffusion, keptDiff)
        XCTAssertNil(off.settings.filmEmulsion)

        let on = try MacAdjustmentTransfer.prepare(payload: source, target: target, context: ctxOn)
        XCTAssertEqual(on.settings.opticalDiffusionSettings.intensity, 1.25)
        XCTAssertEqual(on.settings.filmEmulsionSettings.stock, "Portra 400")
    }

    func testSummaryHidesAnalogWhenUnavailable() throws {
        var s = analogSettings(enabled: true)
        s.exposure = 0.5
        let payload = try MacAdjustmentTransfer.capture(scope: .custom(analog.union([.exposure])),
            snapshot: PhotoEditState(settings: s), context: ctxOn)
        let on = AdjustmentTransferSummary(payload: payload)
        let off = AdjustmentTransferSummary(payload: payload, analogAvailable: false)
        XCTAssertEqual(on.fieldCount, 3)
        XCTAssertEqual(off.fieldCount, 1)
        XCTAssertTrue(off.groups.flatMap(\.fields).allSatisfy { !analog.contains($0) })
        XCTAssertTrue(on.groups.flatMap(\.fields).contains(.filmEmulsion))
    }

    func testLooksGroupDotIgnoresDisabledAnalogParametersWhenUnavailable() {
        let snapshot = PhotoEditState(settings: analogSettings(enabled: false), filmID: "")
        let ctxOn = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .preview, neutralFilmID: "", analogAvailable: true)
        let ctxOff = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .preview, neutralFilmID: "", analogAvailable: false)
        XCTAssertFalse(snapshot.settings.isAnalogDefault)
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .group(.looks), snapshot: snapshot, context: ctxOn))
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .group(.looks), snapshot: snapshot, context: ctxOff))
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .all, snapshot: snapshot, context: ctxOn))
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .all, snapshot: snapshot, context: ctxOff))
        // 其他外观改动仍然亮点。
        var other = snapshot; other.settings.exposure = 0.5
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .all, snapshot: other, context: ctxOff))
    }

    func testStage4ProbeStripsFilmEmulsionButKeepsOpticalDiffusion() {
        let settings = analogSettings(enabled: true)
        let stage4 = settings.stage4NeutralSettings()
        XCTAssertNil(stage4.filmEmulsion)
        XCTAssertEqual(stage4.opticalDiffusion, settings.opticalDiffusion)
        XCTAssertNotNil(stage4.opticalDiffusion)
    }
}

extension AnalogAvailabilityTests {
    private func resetContext(_ available: Bool, strictWB: Bool) -> EditorAdjustmentContext {
        EditorAdjustmentContext(isRaw: true, defaultExposureMode: .preview, cameraTemperature: 5500, cameraTint: 0,
                                neutralFilmID: "", requireCameraWhiteBalanceForColorReset: strictWB, analogAvailable: available)
    }

    private func candidate(_ r: EditorAdjustmentResetResult) -> PhotoEditState? {
        if case .candidate(let s, _) = r { return s }
        return nil
    }

    func testResetKeepsAnalogWhenUnavailableAndClearsWhenAvailable() throws {
        var s = analogSettings(enabled: true)
        s.exposure = 0.5
        let snapshot = PhotoEditState(settings: s, filmID: "")
        for strict in [true, false] {
            for scope in [EditorAdjustmentScope.group(.looks), .all] {
                // 只有 Analog 时（外观组）：不可用 = 未修改；其余可有候选。
                let off = candidate(EditorAdjustmentRules.prepareReset(scope, snapshot: snapshot, context: resetContext(false, strictWB: strict)))
                let on = try XCTUnwrap(candidate(EditorAdjustmentRules.prepareReset(scope, snapshot: snapshot, context: resetContext(true, strictWB: strict))))
                XCTAssertTrue(on.settings.isAnalogDefault, "\(scope) strict=\(strict)")
                if scope == .all {
                    let o = try XCTUnwrap(off)
                    XCTAssertEqual(o.settings.opticalDiffusion, s.opticalDiffusion, "\(scope) strict=\(strict)")
                    XCTAssertEqual(o.settings.filmEmulsion, s.filmEmulsion)
                    XCTAssertEqual(o.settings.exposure, 0)
                } else {
                    XCTAssertNil(off, "仅 Analog 参数时外观组复位应为未修改")
                }
            }
            // 外观组含 LUT 时：复位 LUT 但保留 Analog。
            let withLut = PhotoEditState(settings: s, filmID: "film")
            let o = try XCTUnwrap(candidate(EditorAdjustmentRules.prepareReset(.group(.looks), snapshot: withLut, context: resetContext(false, strictWB: strict))))
            XCTAssertEqual(o.filmID, "")
            XCTAssertEqual(o.settings.opticalDiffusion, s.opticalDiffusion)
            XCTAssertEqual(o.settings.filmEmulsion, s.filmEmulsion)
        }
    }

    func testResetScopeVariantKeepsAnalogWhenUnavailable() throws {
        var s = analogSettings(enabled: true)
        s.exposure = 0.5
        let snapshot = PhotoEditState(settings: s, filmID: "film")
        for scope in [EditorResetScope.all, .group(.looks)] {
            let off = try XCTUnwrap(candidate(scope: EditorAdjustmentRules.prepareReset(scope: scope, snapshot: snapshot, context: resetContext(false, strictWB: true))))
            XCTAssertEqual(off.settings.opticalDiffusion, s.opticalDiffusion, "\(scope)")
            XCTAssertEqual(off.settings.filmEmulsion, s.filmEmulsion)
            let on = try XCTUnwrap(candidate(scope: EditorAdjustmentRules.prepareReset(scope: scope, snapshot: snapshot, context: resetContext(true, strictWB: true))))
            XCTAssertTrue(on.settings.isAnalogDefault, "\(scope)")
        }
    }

    private func candidate(scope r: EditorResetResult) -> PhotoEditState? {
        if case .candidate(let s) = r { return s }
        return nil
    }
}

final class AnalogPreviewCacheKeyTests: XCTestCase {
    func testKeyOnlyChangesWithAvailabilityWhenAnalogEnabled() {
        let encoded = Data("state".utf8)
        var enabled = Adjustments()
        var diff = OpticalDiffusionSettings(); diff.enabled = true
        enabled.opticalDiffusionSettings = diff
        XCTAssertNotEqual(enabled.previewCacheAdjustments(encoded, analogAvailable: true),
                          enabled.previewCacheAdjustments(encoded, analogAvailable: false))
        var film = Adjustments()
        var f = FilmEmulsionSettings(); f.enabled = true
        film.filmEmulsionSettings = f
        XCTAssertNotEqual(film.previewCacheAdjustments(encoded, analogAvailable: true),
                          film.previewCacheAdjustments(encoded, analogAvailable: false))
        var disabledButNonDefault = Adjustments()
        var d = OpticalDiffusionSettings(); d.intensity = 2
        disabledButNonDefault.opticalDiffusionSettings = d
        XCTAssertEqual(disabledButNonDefault.previewCacheAdjustments(encoded, analogAvailable: true), encoded)
        XCTAssertEqual(disabledButNonDefault.previewCacheAdjustments(encoded, analogAvailable: false), encoded)
        XCTAssertEqual(Adjustments().previewCacheAdjustments(encoded, analogAvailable: false), encoded)
    }
}
