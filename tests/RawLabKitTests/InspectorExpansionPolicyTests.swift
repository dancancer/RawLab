import Foundation
import XCTest
@testable import RawLabKit

final class InspectorExpansionPolicyTests: XCTestCase {
    func testModeParsingDefaultsToExclusive() {
        XCTAssertEqual(InspectorExpansionMode.parse(nil), .exclusive)
        XCTAssertEqual(InspectorExpansionMode.parse(""), .exclusive)
        XCTAssertEqual(InspectorExpansionMode.parse("   "), .exclusive)
        XCTAssertEqual(InspectorExpansionMode.parse("unknown"), .exclusive)
        XCTAssertEqual(InspectorExpansionMode.parse("exclusive"), .exclusive)
        XCTAssertEqual(InspectorExpansionMode.parse("EXCLUSIVE"), .exclusive)
        XCTAssertEqual(InspectorExpansionMode.parse("groupExclusive"), .groupExclusive)
        XCTAssertEqual(InspectorExpansionMode.parse("GROUP_EXCLUSIVE"), .groupExclusive)
        XCTAssertEqual(InspectorExpansionMode.parse(" group "), .groupExclusive)
        XCTAssertEqual(InspectorExpansionMode.parse("multiByType"), .multiByType)
        XCTAssertEqual(InspectorExpansionMode.parse("MULTIBYTYPE"), .multiByType)
        XCTAssertEqual(InspectorExpansionMode.parse(" multi_by_type "), .multiByType)
    }

    func testGroupExclusiveKeepsSingleMajorGroupWhileCoExpandingNestedTools() {
        var nav = EditorAdjustmentNavigation(expandedGroup: .color, tool: .whiteBalance)
        var state = DesktopInspectorExpansionState.seeded(mode: .groupExclusive, navigation: nav)

        XCTAssertEqual(state.expandedGroups, [.color])
        XCTAssertEqual(state.expandedTools, [.whiteBalance])

        // Multiple sub-items co-expand inside Color.
        XCTAssertTrue(state.toggleTool(.hsl, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.colorGrading, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.isToolExpanded(.whiteBalance, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.hsl, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.colorGrading, navigation: nav))
        XCTAssertEqual(state.expandedGroups, [.color])

        // Switching major group to Effects hides Color (returning hidden Color tools so probes cancel)
        // while keeping Effects as the sole expanded group.
        let hiddenColorTools = state.toggleGroup(.effects, navigation: &nav, isHDREditing: false)
        XCTAssertEqual(hiddenColorTools, [.whiteBalance, .hsl, .colorGrading])
        XCTAssertEqual(state.expandedGroups, [.effects])
        XCTAssertFalse(state.isGroupExpanded(.color, navigation: nav))
        XCTAssertFalse(state.isToolExpanded(.hsl, navigation: nav))
        XCTAssertTrue(state.isGroupExpanded(.effects, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.clarity, navigation: nav))
        XCTAssertTrue(state.toggleTool(.halation, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.isToolExpanded(.halation, navigation: nav))

        // Switching back to Color restores the user's co-expanded Color sub-items.
        let hiddenEffectTools = state.toggleGroup(.color, navigation: &nav, isHDREditing: false)
        XCTAssertEqual(hiddenEffectTools, [.clarity, .halation])
        XCTAssertEqual(state.expandedGroups, [.color])
        XCTAssertTrue(state.isToolExpanded(.whiteBalance, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.hsl, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.colorGrading, navigation: nav))

        // Toggling the active major group collapses it.
        let collapsedColor = state.toggleGroup(.color, navigation: &nav, isHDREditing: false)
        XCTAssertEqual(collapsedColor, [.whiteBalance, .hsl, .colorGrading])
        XCTAssertTrue(state.expandedGroups.isEmpty)
        XCTAssertNil(nav.expandedGroup)

        // Re-expanding Color brings back its co-expanded tools, and switching to multiByType keeps only Color's tools live.
        _ = state.toggleGroup(.color, navigation: &nav, isHDREditing: false)
        state.setMode(.multiByType, navigation: &nav, inModalMode: false, isHDREditing: false)
        XCTAssertEqual(state.expandedGroups, [.color])
        XCTAssertEqual(state.expandedTools, [.whiteBalance, .hsl, .colorGrading])

        // Co-expanding Light in multiByType and switching back to groupExclusive narrows to primary group only.
        _ = state.toggleGroup(.light, navigation: &nav, isHDREditing: false)
        XCTAssertTrue(state.toggleTool(.toneCurve, navigation: &nav, isHDREditing: false))
        state.setMode(.groupExclusive, navigation: &nav, inModalMode: false, isHDREditing: false)
        XCTAssertEqual(state.expandedGroups, [.light])
        XCTAssertEqual(state.expandedTools, [.exposure, .toneCurve])
    }

    func testAdjustmentGroupAndToolClassification() {
        let coExpandable: [EditorAdjustmentGroup] = [.looks, .light, .color, .effects, .detail, .hdrRendition]
        for group in coExpandable {
            XCTAssertEqual(group.expansionCategory, .coExpandable, "\(group.rawValue) should co-expand")
            XCTAssertTrue(group.isCoExpandable)
        }
        XCTAssertEqual(EditorAdjustmentGroup.geometry.expansionCategory, .modalExclusive)
        XCTAssertFalse(EditorAdjustmentGroup.geometry.isCoExpandable)

        let probeTools: Set<EditorAdjustmentTool> = [.whiteBalance, .pointColor, .hsl, .toneCurve]
        for tool in EditorAdjustmentTool.allCases {
            XCTAssertEqual(tool.usesCanvasProbe, probeTools.contains(tool), "Probe classification mismatch for \(tool.rawValue)")
        }
    }

    func testDefaultExclusiveModePreservesLegacySingleGroupBehavior() {
        let state = DesktopInspectorExpansionState()
        XCTAssertEqual(state.mode, .exclusive)
        var nav = EditorAdjustmentNavigation(expandedGroup: .light, tool: .toneCurve)
        XCTAssertTrue(state.isGroupExpanded(.light, navigation: nav))
        XCTAssertFalse(state.isGroupExpanded(.color, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.toneCurve, navigation: nav))
        XCTAssertFalse(state.isToolExpanded(.toneCurve, navigation: nav, collapsedTool: .toneCurve))
        XCTAssertEqual(state.orderedExpandedGroups(visibleGroups: EditorAdjustmentGroup.visibleGroups(isHDREditing: false), navigation: nav), [.light])

        nav.selectGroup(.color)
        XCTAssertTrue(state.isGroupExpanded(.color, navigation: nav))
        XCTAssertFalse(state.isGroupExpanded(.light, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.whiteBalance, navigation: nav))
        XCTAssertFalse(state.isToolExpanded(.toneCurve, navigation: nav))
    }

    func testMultiByTypeAllowsCrossGroupAndNestedToolCoExpansion() {
        var nav = EditorAdjustmentNavigation(expandedGroup: .looks, tool: .film)
        var state = DesktopInspectorExpansionState.seeded(mode: .multiByType, navigation: nav)

        XCTAssertEqual(state.expandedGroups, [.looks])
        XCTAssertEqual(state.expandedTools, [.film])

        // Co-expand Looks (film + recipe) with Light, Color, Effects, and Detail.
        XCTAssertTrue(state.toggleTool(.recipe, navigation: &nav, isHDREditing: false))
        _ = state.toggleGroup(.light, navigation: &nav, isHDREditing: false)
        XCTAssertTrue(state.toggleTool(.toneCurve, navigation: &nav, isHDREditing: false))
        _ = state.toggleGroup(.color, navigation: &nav, isHDREditing: false)
        XCTAssertTrue(state.toggleTool(.hsl, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.colorGrading, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.pointColor, navigation: &nav, isHDREditing: false))
        _ = state.toggleGroup(.effects, navigation: &nav, isHDREditing: false)
        XCTAssertTrue(state.toggleTool(.vignette, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.grain, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.halation, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.bloom, navigation: &nav, isHDREditing: false))
        _ = state.toggleGroup(.detail, navigation: &nav, isHDREditing: false)
        XCTAssertTrue(state.toggleTool(.sharpening, navigation: &nav, isHDREditing: false))

        XCTAssertEqual(state.orderedExpandedGroups(visibleGroups: EditorAdjustmentGroup.visibleGroups(isHDREditing: false), navigation: nav),
                       [.looks, .light, .color, .effects, .detail])
        XCTAssertTrue(state.isToolExpanded(.film, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.recipe, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.toneCurve, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.whiteBalance, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.hsl, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.colorGrading, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.pointColor, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.vignette, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.grain, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.halation, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.bloom, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.denoise, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.sharpening, navigation: nav))

        // Modal-exclusive group cannot be toggled directly into co-expanded set.
        _ = state.toggleGroup(.geometry, navigation: &nav, isHDREditing: false)
        XCTAssertFalse(state.expandedGroups.contains(.geometry))

        // Collapsing a single nested tool leaves siblings and other groups open.
        XCTAssertFalse(state.toggleTool(.hsl, navigation: &nav, isHDREditing: false))
        XCTAssertFalse(state.isToolExpanded(.hsl, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.whiteBalance, navigation: nav))
        XCTAssertTrue(state.isToolExpanded(.colorGrading, navigation: nav))

        // Collapsing one group returns its previously open tools (so caller can cancel probes) and keeps others.
        let closedColorTools = state.toggleGroup(.color, navigation: &nav, isHDREditing: false)
        XCTAssertEqual(closedColorTools, [.whiteBalance, .colorGrading, .pointColor])
        XCTAssertFalse(state.expandedGroups.contains(.color))
        XCTAssertTrue(state.expandedGroups.contains(.looks))
        XCTAssertTrue(state.expandedGroups.contains(.light))
        XCTAssertTrue(state.expandedGroups.contains(.effects))
        XCTAssertTrue(state.expandedGroups.contains(.detail))
    }

    func testModalSuspendAndChainedModalSwitchRestoresOriginalSnapshot() {
        var nav = EditorAdjustmentNavigation(expandedGroup: .light, tool: .exposure)
        var state = DesktopInspectorExpansionState.seeded(mode: .multiByType, navigation: nav)
        XCTAssertTrue(state.toggleTool(.toneCurve, navigation: &nav, isHDREditing: false))
        _ = state.toggleGroup(.color, navigation: &nav, isHDREditing: false)
        XCTAssertTrue(state.toggleTool(.hsl, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.halation, navigation: &nav, isHDREditing: false))

        // Enter first modal (e.g. Local Masks)
        state.suspendForModal(navigation: nav)
        XCTAssertNotNil(state.suspendedSnapshot)
        XCTAssertFalse(state.isGroupExpanded(.light, navigation: nav, inModalMode: true))
        XCTAssertFalse(state.isToolExpanded(.hsl, navigation: nav, inModalMode: true))

        // Chain into second modal (e.g. Spot Heal -> Geometry): must NOT overwrite original snapshot.
        nav.selectTool(.geometry)
        state.suspendForModal(navigation: nav)
        XCTAssertEqual(state.suspendedSnapshot?.groups, [.light, .color, .effects])
        XCTAssertEqual(state.suspendedSnapshot?.tools, [.exposure, .toneCurve, .whiteBalance, .hsl, .halation])

        // Exiting modal restores original multi-expand state.
        XCTAssertTrue(state.restoreFromModal(navigation: &nav, isHDREditing: false))
        XCTAssertNil(state.suspendedSnapshot)
        XCTAssertEqual(state.expandedGroups, [.light, .color, .effects])
        XCTAssertEqual(state.expandedTools, [.exposure, .toneCurve, .whiteBalance, .hsl, .halation])

        // Entering modal again and exiting via clicking a new co-expandable group restores snapshot + ensures new group.
        state.suspendForModal(navigation: nav)
        state.restoreFromModalAndEnsureGroup(.detail, navigation: &nav, isHDREditing: false)
        XCTAssertEqual(state.expandedGroups, [.light, .color, .effects, .detail])
        XCTAssertTrue(state.expandedTools.contains(.denoise))
        XCTAssertEqual(nav.expandedGroup, .detail)
    }

    func testHDRNormalizationPrunesLiveAndSuspendedStates() {
        var nav = EditorAdjustmentNavigation(expandedGroup: .hdrRendition, tool: .hdrPeakLimit)
        var state = DesktopInspectorExpansionState.seeded(mode: .multiByType, navigation: nav, isHDREditing: true)
        XCTAssertEqual(state.expandedGroups, [.hdrRendition])

        // Leaving HDR when only hdrRendition was open falls back cleanly to light/exposure.
        state.normalize(navigation: &nav, isHDREditing: false)
        XCTAssertEqual(state.expandedGroups, [.light])
        XCTAssertEqual(state.expandedTools, [.exposure])
        XCTAssertEqual(nav.expandedGroup, .light)
        XCTAssertEqual(nav.tool, .exposure)

        // When entering HDR, SDR-only tools and film optics are pruned from live and suspended states.
        _ = state.toggleGroup(.color, navigation: &nav, isHDREditing: false)
        XCTAssertTrue(state.toggleTool(.pointColor, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.hsl, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.bloom, navigation: &nav, isHDREditing: false))
        state.suspendForModal(navigation: nav)
        state.normalize(navigation: &nav, isHDREditing: true)

        XCTAssertFalse(state.expandedTools.contains(.pointColor))
        XCTAssertFalse(state.expandedTools.contains(.bloom))
        XCTAssertTrue(state.expandedTools.contains(.hsl))
        XCTAssertEqual(state.suspendedSnapshot?.tools.contains(.pointColor), false)
        XCTAssertEqual(state.suspendedSnapshot?.tools.contains(.bloom), false)
        XCTAssertEqual(state.suspendedSnapshot?.tools.contains(.hsl), true)

        // Suspended hdrRendition-only snapshot also normalizes when leaving HDR before modal exit.
        var hdrNav = EditorAdjustmentNavigation(expandedGroup: .hdrRendition, tool: .hdrSDRExposure)
        var hdrState = DesktopInspectorExpansionState.seeded(mode: .multiByType, navigation: hdrNav, isHDREditing: true)
        hdrState.suspendForModal(navigation: hdrNav)
        hdrState.normalize(navigation: &hdrNav, isHDREditing: false)
        XCTAssertEqual(hdrState.suspendedSnapshot?.groups, [.light])
        XCTAssertEqual(hdrState.suspendedSnapshot?.tools, [.exposure])
        XCTAssertTrue(hdrState.restoreFromModal(navigation: &hdrNav, isHDREditing: false))
        XCTAssertEqual(hdrState.expandedGroups, [.light])
        XCTAssertEqual(hdrNav.tool, .exposure)
    }

    func testSwitchingMultiBackToExclusiveCollapsesToPrimaryGroupAndTool() {
        var nav = EditorAdjustmentNavigation(expandedGroup: .light, tool: .exposure)
        var state = DesktopInspectorExpansionState.seeded(mode: .multiByType, navigation: nav)
        _ = state.toggleGroup(.color, navigation: &nav, isHDREditing: false)
        XCTAssertTrue(state.toggleTool(.colorGrading, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.halation, navigation: &nav, isHDREditing: false))
        XCTAssertTrue(state.toggleTool(.bloom, navigation: &nav, isHDREditing: false))

        state.setMode(.exclusive, navigation: &nav, inModalMode: false, isHDREditing: false)
        XCTAssertEqual(state.mode, .exclusive)
        XCTAssertTrue(state.expandedGroups.isEmpty)
        XCTAssertTrue(state.expandedTools.isEmpty)
        XCTAssertNil(state.suspendedSnapshot)
        XCTAssertEqual(nav.expandedGroup, .effects)
        XCTAssertEqual(nav.tool, .bloom)
    }

    func testHalationAndBloomResetAndSummaryAreFirstClassTools() {
        let ctx = EditorAdjustmentContext(isRaw: true, defaultExposureMode: .preview, cameraTemperature: 5500, cameraTint: 0, neutralFilmID: "", analogAvailable: true)
        var settings = Adjustments.default
        settings.exposureMode = .preview
        settings.temperature = 5500
        settings.filmOptics = FilmOpticsSettings(halationAmount: 32, bloomAmount: 18)
        let snap = PhotoEditState(settings: settings, filmID: "")

        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .tool(.halation), snapshot: snap, context: ctx))
        XCTAssertTrue(EditorAdjustmentRules.isModified(scope: .tool(.bloom), snapshot: snap, context: ctx))
        XCTAssertFalse(EditorAdjustmentRules.isModified(scope: .tool(.grain), snapshot: snap, context: ctx))
        XCTAssertEqual(EditorAdjustmentRules.collapsedSummary(for: .halation, snapshot: snap, context: ctx), "+32")
        XCTAssertEqual(EditorAdjustmentRules.collapsedSummary(for: .bloom, snapshot: snap, context: ctx), "+18")
        XCTAssertNil(EditorAdjustmentRules.collapsedSummary(for: .grain, snapshot: snap, context: ctx))

        if case .candidate(let afterHalation) = EditorAdjustmentRules.prepareReset(scope: .tool(.halation), snapshot: snap, context: ctx) {
            XCTAssertTrue(afterHalation.settings.filmOpticsSettings.isHalationDefault)
            XCTAssertEqual(afterHalation.settings.filmOpticsSettings.bloomAmount, 18)
        } else {
            XCTFail("Expected halation reset candidate")
        }
    }

    func testUserDefaultsPreferenceKeyRoundTrip() {
        let suiteName = "rawlab.inspector.expansion.test.\(UUID().uuidString)"
        guard let defaults = UserDefaults(suiteName: suiteName) else {
            return XCTFail("Failed to allocate isolated UserDefaults suite")
        }
        defer { defaults.removePersistentDomain(forName: suiteName) }

        XCTAssertEqual(InspectorExpansionMode.parse(defaults.string(forKey: InspectorExpansionMode.preferenceKey)), .exclusive)
        defaults.set(InspectorExpansionMode.multiByType.rawValue, forKey: InspectorExpansionMode.preferenceKey)
        XCTAssertEqual(InspectorExpansionMode.parse(defaults.string(forKey: InspectorExpansionMode.preferenceKey)), .multiByType)
        defaults.set("corrupt-mode", forKey: InspectorExpansionMode.preferenceKey)
        XCTAssertEqual(InspectorExpansionMode.parse(defaults.string(forKey: InspectorExpansionMode.preferenceKey)), .exclusive)
    }

    func testPrimaryGroupAndToolStayAlignedAcrossHdrSeedNormalizeAndLastToolCollapse() {
        // 1. Seeding multiByType while inside a modal in HDR with looks active keeps primaryTool in .looks.
        var hdrLooksNav = EditorAdjustmentNavigation(expandedGroup: .looks, tool: .film)
        var modalSeed = DesktopInspectorExpansionState(mode: .exclusive)
        modalSeed.setMode(.multiByType, navigation: &hdrLooksNav, inModalMode: true, isHDREditing: true)
        XCTAssertEqual(modalSeed.suspendedSnapshot?.primaryGroup, .looks)
        XCTAssertEqual(modalSeed.suspendedSnapshot?.primaryTool.group, .looks)
        XCTAssertEqual(modalSeed.suspendedSnapshot?.tools, [])

        // 2. Leaving HDR when both .looks and .hdrRendition were open aligns navigation.tool & snap.primaryTool with .looks.
        var mixedNav = EditorAdjustmentNavigation(expandedGroup: .looks, tool: .film)
        var mixed = DesktopInspectorExpansionState.seeded(mode: .multiByType, navigation: mixedNav, isHDREditing: true)
        _ = mixed.toggleGroup(.hdrRendition, navigation: &mixedNav, isHDREditing: true)
        XCTAssertEqual(mixedNav.tool, .hdrPeakLimit)
        mixed.suspendForModal(navigation: mixedNav)
        mixed.normalize(navigation: &mixedNav, isHDREditing: false)
        XCTAssertEqual(mixed.expandedGroups, [.looks])
        XCTAssertEqual(mixedNav.expandedGroup, .looks)
        XCTAssertEqual(mixedNav.tool.group, .looks)
        XCTAssertEqual(mixed.suspendedSnapshot?.primaryGroup, .looks)
        XCTAssertEqual(mixed.suspendedSnapshot?.primaryTool.group, .looks)

        // 3. Collapsing the last open tool in a group shifts navigation to another open group/tool.
        var shiftNav = EditorAdjustmentNavigation(expandedGroup: .light, tool: .exposure)
        var shift = DesktopInspectorExpansionState.seeded(mode: .multiByType, navigation: shiftNav)
        _ = shift.toggleGroup(.color, navigation: &shiftNav, isHDREditing: false)
        XCTAssertEqual(shiftNav.expandedGroup, .color)
        XCTAssertEqual(shiftNav.tool, .whiteBalance)
        XCTAssertFalse(shift.toggleTool(.whiteBalance, navigation: &shiftNav, isHDREditing: false))
        XCTAssertEqual(shiftNav.expandedGroup, .light)
        XCTAssertEqual(shiftNav.tool, .exposure)
    }
}
