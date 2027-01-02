import RawLabKit
import RawLabNative
import AppKit
import SwiftUI

extension EditorModel {
    var adjustmentNavigation: EditorAdjustmentNavigation {
        get { toolState.adjustmentNavigation }
        set {
            let oldValue = toolState.adjustmentNavigation
            toolState.adjustmentNavigation = newValue
            if quickPresetsVisible && (newValue.expandedGroup != .looks || oldValue.tool != newValue.tool) { closeQuickPresets(restoreExpansion: false) }
            if oldValue.tool != newValue.tool || oldValue.expandedGroup != newValue.expandedGroup {
                refreshScopesIfNeeded()
            }
        }
    }
    var inspectorExpansion: DesktopInspectorExpansionState {
        get { toolState.inspectorExpansion }
        set { toolState.inspectorExpansion = newValue }
    }
    var inspectorExpansionMode: InspectorExpansionMode {
        toolState.inspectorExpansion.mode
    }
    var collapsedExclusiveTool: EditorAdjustmentTool? {
        get { toolState.collapsedExclusiveTool }
        set {
            let oldValue = toolState.collapsedExclusiveTool
            toolState.collapsedExclusiveTool = newValue
            if oldValue != newValue {
                refreshScopesIfNeeded()
            }
        }
    }
    var localGroupExpanded: Bool {
        get { toolState.localGroupExpanded }
        set { toolState.localGroupExpanded = newValue }
    }
    var lastActiveLocalEditMode: MacLocalEditMode {
        get { toolState.lastActiveLocalEditMode }
        set { toolState.lastActiveLocalEditMode = newValue }
    }
    var macLightExposureExpanded: Bool {
        get { toolState.macLightExposureExpanded }
        set { toolState.macLightExposureExpanded = newValue }
    }
    var macLightTonesExpanded: Bool {
        get { toolState.macLightTonesExpanded }
        set { toolState.macLightTonesExpanded = newValue }
    }
    var inModalInspectorMode: Bool {
        localGroupExpanded || localEditMode != .none || geometryDraft != nil || quickPresetsVisible
    }
    var hasActiveInteractiveCurveOrGrading: Bool {
        isAdjustmentToolExpanded(.colorGrading) || isAdjustmentToolExpanded(.toneCurve)
    }
    func isAdjustmentGroupExpanded(_ group: EditorAdjustmentGroup) -> Bool {
        if group == .geometry {
            return !localGroupExpanded && localEditMode == .none && !quickPresetsVisible &&
                (geometryDraft != nil || (inspectorExpansion.mode == .exclusive && adjustmentNavigation.expandedGroup == .geometry))
        }
        return inspectorExpansion.isGroupExpanded(group, navigation: adjustmentNavigation, inModalMode: inModalInspectorMode)
    }
    func isAdjustmentToolExpanded(_ tool: EditorAdjustmentTool) -> Bool {
        if tool.isInlineSingleParameter {
            return isAdjustmentGroupExpanded(tool.group)
        }
        return inspectorExpansion.isToolExpanded(
            tool,
            navigation: adjustmentNavigation,
            collapsedTool: collapsedExclusiveTool,
            inModalMode: inModalInspectorMode
        )
    }
    func setInspectorExpansionMode(_ next: InspectorExpansionMode, persist: Bool = true) {
        let currentMode = toolState.inspectorExpansion.mode
        if persist {
            UserDefaults.standard.set(next.rawValue, forKey: InspectorExpansionMode.preferenceKey)
        }
        guard currentMode != next else { return }
        if !currentMode.allowsToolCoExpansion && next.allowsToolCoExpansion {
            let activeTool = toolState.adjustmentNavigation.tool
            let collapsed = collapsedExclusiveTool
            if toolState.adjustmentNavigation.expandedGroup == .light {
                macLightExposureExpanded = true
                macLightTonesExpanded = true
                if collapsed != nil && [.exposure, .contrast].contains(activeTool) {
                    macLightExposureExpanded = false
                }
            } else {
                macLightExposureExpanded = true
                macLightTonesExpanded = true
            }
        }
        var nav = toolState.adjustmentNavigation
        toolState.inspectorExpansion.setMode(
            next,
            navigation: &nav,
            inModalMode: inModalInspectorMode,
            collapsedTool: collapsedExclusiveTool,
            isHDREditing: settings.isHDREditing
        )
        toolState.adjustmentNavigation = nav
        if next.allowsToolCoExpansion {
            collapsedExclusiveTool = nil
        }
        cancelInactiveCanvasProbes()
        refreshScopesIfNeeded()
    }

    func deactivateOtherCanvasProbes(keeping active: CanvasProbeKind) {
        if active != .inspectionPin && toolState.inspection.pinModeEnabled {
            toolState.inspection.pinModeEnabled = false
        }
        if active != .hsl && toolState.hslTargetEnabled {
            cancelHSLTarget()
            toolState.hslTargetEnabled = false
        }
        if active != .curve && toolState.curveTargetEnabled {
            cancelCurveTarget()
            toolState.curveTargetEnabled = false
        }
        if active != .whiteBalance && toolState.wbEyedropperEnabled {
            cancelWBProbe()
            toolState.wbEyedropperEnabled = false
        }
        if active != .pointColor && toolState.pointColorEyedropperEnabled {
            cancelPointColorEyedropper()
        }
        if active != .maskRange && toolState.maskRangeEyedropperEnabled {
            cancelMaskRangeEyedropper()
        }
        if active != .object { closeObjectSelect() }
    }

    var hslTargetEnabled: Bool {
        get { toolState.hslTargetEnabled }
        set {
            let wasEnabled = toolState.hslTargetEnabled
            toolState.hslTargetEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .hsl) }
        }
    }
    var hslTargetAxis: HSLAxis {
        get { toolState.hslTargetAxis }
        set { toolState.hslTargetAxis = newValue }
    }
    var hslTargetInteraction: HSLTargetInteraction {
        get { toolState.hslTargetInteraction }
        set { toolState.hslTargetInteraction = newValue }
    }
    var hslTargetPoint: CGPoint? {
        get { toolState.hslTargetPoint }
        set { toolState.hslTargetPoint = newValue }
    }
    var hslTargetNotice: HSLTargetAvailability? {
        get { toolState.hslTargetNotice }
        set { toolState.hslTargetNotice = newValue }
    }
    var inspection: InspectionSessionState {
        get { toolState.inspection }
        set {
            let oldValue = toolState.inspection
            toolState.inspection = newValue
            if !oldValue.pinModeEnabled && newValue.pinModeEnabled {
                deactivateOtherCanvasProbes(keeping: .inspectionPin)
            }
            if oldValue.anchors != newValue.anchors ||
               oldValue.liveOutputPoint != newValue.liveOutputPoint ||
               oldValue.monitorEnabled != newValue.monitorEnabled ||
               oldValue.selectedAnchorID != newValue.selectedAnchorID {
                refreshScopesIfNeeded()
            }
        }
    }
    var wbEyedropperEnabled: Bool {
        get { toolState.wbEyedropperEnabled }
        set {
            let wasEnabled = toolState.wbEyedropperEnabled
            toolState.wbEyedropperEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .whiteBalance) }
        }
    }
    var wbProbeSampling: Bool {
        get { toolState.wbProbeSampling }
        set { toolState.wbProbeSampling = newValue }
    }
    var wbProbeNotice: WBProbeNotice? {
        get { toolState.wbProbeNotice }
        set { toolState.wbProbeNotice = newValue }
    }
    var pointColorEyedropperEnabled: Bool {
        get { toolState.pointColorEyedropperEnabled }
        set {
            let wasEnabled = toolState.pointColorEyedropperEnabled
            toolState.pointColorEyedropperEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .pointColor) }
        }
    }
    var selectedPointColorSwatchIndex: Int {
        get { settingsState.selectedPointColorSwatchIndex }
        set { settingsState.selectedPointColorSwatchIndex = newValue }
    }
    var selectedSelectiveColorBandIndex: Int {
        get { settingsState.selectedSelectiveColorBandIndex }
        set { settingsState.selectedSelectiveColorBandIndex = newValue }
    }
    var curveTargetEnabled: Bool {
        get { toolState.curveTargetEnabled }
        set {
            let wasEnabled = toolState.curveTargetEnabled
            toolState.curveTargetEnabled = newValue
            if newValue && !wasEnabled { deactivateOtherCanvasProbes(keeping: .curve) }
        }
    }
    var curveTargetChannel: ToneCurveChannel {
        get { toolState.curveTargetChannel }
        set { toolState.curveTargetChannel = newValue }
    }
    var curveTargetParametric: Bool {
        get { toolState.curveTargetParametric }
        set { toolState.curveTargetParametric = newValue }
    }
    var curveTargetInteraction: CurveTargetInteraction {
        get { toolState.curveTargetInteraction }
        set { toolState.curveTargetInteraction = newValue }
    }
    var curveTargetPoint: CGPoint? {
        get { toolState.curveTargetPoint }
        set { toolState.curveTargetPoint = newValue }
    }
    var curveTargetNotice: HSLTargetAvailability? {
        get { toolState.curveTargetNotice }
        set { toolState.curveTargetNotice = newValue }
    }
}
