import CoreGraphics
import Foundation
import XCTest
@testable import RawLabKit

final class ScopesModelTests: XCTestCase {
    func testScopeCardPreferencesOrderNormalizationAndMove() {
        var prefs = ScopeCardPreferences(order: [.vectorscope, .vectorscope, .lumaWaveform])
        XCTAssertEqual(prefs.order, [.vectorscope, .lumaWaveform, .rgbParade])

        prefs.move(.vectorscope, offset: 1)
        XCTAssertEqual(prefs.order, [.lumaWaveform, .vectorscope, .rgbParade])

        prefs.move(kind: .rgbParade, before: .lumaWaveform)
        XCTAssertEqual(prefs.order, [.rgbParade, .lumaWaveform, .vectorscope])

        // Boundary clamps cleanly
        prefs.move(.rgbParade, offset: -5)
        XCTAssertEqual(prefs.order, [.rgbParade, .lumaWaveform, .vectorscope])
    }

    func testScopeCardPreferencesCollapseAndUserDefaultsPersistence() {
        let suiteName = "rawlab.scopes.model.tests.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: suiteName)!
        defer { defaults.removePersistentDomain(forName: suiteName) }

        var prefs = ScopeCardPreferences()
        XCTAssertFalse(prefs.panelExpanded)
        XCTAssertEqual(prefs.side, .after)

        prefs.panelExpanded = true
        prefs.side = .before
        prefs.toggleCollapsed(.rgbParade)
        prefs.move(.vectorscope, offset: -2)
        prefs.save(defaults: defaults)

        let reloaded = ScopeCardPreferences.load(defaults: defaults)
        XCTAssertEqual(reloaded, prefs)
        XCTAssertTrue(reloaded.panelExpanded)
        XCTAssertEqual(reloaded.side, .before)
        XCTAssertTrue(reloaded.isCollapsed(.rgbParade))
        XCTAssertFalse(reloaded.isCollapsed(.lumaWaveform))
        XCTAssertEqual(reloaded.order, [.vectorscope, .lumaWaveform, .rgbParade])
    }

    func testScopeProbeLocusChannelLookup() {
        let points = [
            ToneCurvePoint(x: 0.1, y: 0.2),
            ToneCurvePoint(x: 0.3, y: 0.4),
            ToneCurvePoint(x: 0.5, y: 0.6),
            ToneCurvePoint(x: 0.7, y: 0.8),
        ]
        let probe = ScopeProbeLocus(
            valid: true,
            sampleCount: 9,
            r: 0.8,
            g: 0.5,
            b: 0.3,
            luma: 0.54,
            cb: -0.13,
            cr: 0.16,
            waveformX: 0.25,
            waveformY: 0.54,
            paradeX: 0.25,
            paradeR: 0.8,
            paradeG: 0.5,
            paradeB: 0.3,
            vectorscopeX: 0.4,
            vectorscopeY: 0.37,
            toneCurvePoints: points
        )
        XCTAssertEqual(probe.toneCurvePoint(for: .rgb), points[0])
        XCTAssertEqual(probe.toneCurvePoint(for: .red), points[1])
        XCTAssertEqual(probe.toneCurvePoint(for: .green), points[2])
        XCTAssertEqual(probe.toneCurvePoint(for: .blue), points[3])
    }
}
