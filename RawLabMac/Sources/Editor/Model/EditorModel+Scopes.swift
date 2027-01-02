import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative

extension EditorModel {
    var scopesSnapshot: ScopesSnapshot? {
        get { canvasState.scopesSnapshot }
        set { canvasState.scopesSnapshot = newValue }
    }

    var scopesTraceImages: ScopesTraceImages? {
        get { canvasState.scopesTraceImages }
        set { canvasState.scopesTraceImages = newValue }
    }

    var scopesPreferences: ScopeCardPreferences {
        get { toolState.scopesPreferences }
        set {
            guard toolState.scopesPreferences != newValue else { return }
            toolState.scopesPreferences = newValue
            newValue.save(defaults: scopesPreferencesDefaults)
        }
    }

    var scopesPanelExpanded: Bool {
        scopesPreferences.panelExpanded
    }

    var scopesComparisonSide: ScopeComparisonSide {
        scopesPreferences.side
    }

    var orderedScopeCards: [ScopeCardKind] {
        ScopeCardPreferences.normalizedOrder(scopesPreferences.order)
    }

    var scopesCanShowBefore: Bool {
        inspectionBeforeImage != nil
    }

    var scopesActiveImage: CGImage? {
        switch scopesComparisonSide {
        case .before:
            return inspectionBeforeImage ?? inspectionAfterImage
        case .after:
            return inspectionAfterImage
        }
    }

    var effectiveScopesSide: ScopeComparisonSide {
        if scopesComparisonSide == .before && inspectionBeforeImage != nil {
            return .before
        }
        return .after
    }

    func isScopeCardCollapsed(_ kind: ScopeCardKind) -> Bool {
        scopesPreferences.isCollapsed(kind)
    }

    func configureScopesPreferencesDefaults(_ defaults: UserDefaults) {
        scopesPreferencesDefaults = defaults
        toolState.scopesPreferences = ScopeCardPreferences.load(defaults: defaults)
        refreshScopesIfNeeded()
    }

    func setScopesPanelExpanded(_ expanded: Bool) {
        guard scopesPreferences.panelExpanded != expanded else { return }
        var next = scopesPreferences
        next.panelExpanded = expanded
        scopesPreferences = next
        if expanded {
            refreshScopesIfNeeded()
        } else if !shouldComputeToneCurveLociOnly {
            scopesCoordinator.cancelAll(purgeCaches: false)
            scopesTraceImages = nil
        } else {
            refreshScopesIfNeeded()
        }
    }

    func setScopesComparisonSide(_ side: ScopeComparisonSide) {
        guard scopesPreferences.side != side else { return }
        var next = scopesPreferences
        next.side = side
        scopesPreferences = next
        refreshScopesIfNeeded()
    }

    func toggleScopeCardCollapsed(_ kind: ScopeCardKind) {
        var next = scopesPreferences
        next.toggleCollapsed(kind)
        scopesPreferences = next
        refreshScopesIfNeeded()
    }

    func moveScopeCard(_ kind: ScopeCardKind, offset: Int) {
        var next = scopesPreferences
        next.move(kind, offset: offset)
        scopesPreferences = next
    }

    func moveScopeCard(_ kind: ScopeCardKind, before target: ScopeCardKind) {
        var next = scopesPreferences
        next.move(kind: kind, before: target)
        scopesPreferences = next
    }

    private var shouldComputeToneCurveLociOnly: Bool {
        !scopesPanelExpanded
            && isAdjustmentToolExpanded(.toneCurve)
            && (!inspection.anchors.isEmpty || inspection.liveOutputPoint != nil)
    }

    var toneCurveScopeLoci: [ToneCurveScopeLocus] {
        guard geometryDraft == nil,
              let snapshot = scopesSnapshot else {
            return []
        }
        var loci: [ToneCurveScopeLocus] = []
        for (idx, anchor) in inspection.anchors.enumerated() {
            guard snapshot.anchors.indices.contains(idx) else { continue }
            let probe = snapshot.anchors[idx]
            guard probe.valid else { continue }
            loci.append(
                ToneCurveScopeLocus(
                    id: "anchor-\(anchor.id.uuidString)",
                    badgeText: "\(idx + 1)",
                    isLive: false,
                    isSelected: inspection.selectedAnchorID == anchor.id,
                    probe: probe
                )
            )
        }
        if inspection.liveOutputPoint != nil, let live = snapshot.liveProbe, live.valid {
            loci.append(
                ToneCurveScopeLocus(
                    id: "live",
                    badgeText: "",
                    isLive: true,
                    isSelected: false,
                    probe: live
                )
            )
        }
        return loci
    }

    func scopeAnchorDisplayInfo() -> [(index: Int, id: UUID, selected: Bool, probe: ScopeProbeLocus?)] {
        inspection.anchors.enumerated().map { idx, anchor in
            let probe = (scopesSnapshot?.anchors.indices.contains(idx) == true) ? scopesSnapshot?.anchors[idx] : nil
            return (idx + 1, anchor.id, inspection.selectedAnchorID == anchor.id, probe)
        }
    }

    func clearScopesCache() {
        scopesCoordinator.cancelAll(purgeCaches: true)
        scopesSnapshot = nil
        scopesTraceImages = nil
    }

    func refreshScopesIfNeeded(force: Bool = false) {
        let needFull = scopesPanelExpanded
        let needCurveOnly = shouldComputeToneCurveLociOnly
        guard geometryDraft == nil, force || needFull || needCurveOnly else {
            scopesCoordinator.cancelAll(purgeCaches: false)
            if scopesSnapshot != nil { scopesSnapshot = nil }
            if scopesTraceImages != nil { scopesTraceImages = nil }
            return
        }
        guard let image = scopesActiveImage else {
            scopesCoordinator.cancelAll(purgeCaches: false)
            if scopesSnapshot != nil { scopesSnapshot = nil }
            if scopesTraceImages != nil { scopesTraceImages = nil }
            return
        }

        let activeSide = effectiveScopesSide
        let options = ScopesComputeOptions(
            includeLumaWaveform: needFull && !scopesPreferences.isCollapsed(.lumaWaveform),
            includeWaveformStats: needFull && !scopesPreferences.isCollapsed(.lumaWaveform),
            includeRGBParade: needFull && !scopesPreferences.isCollapsed(.rgbParade),
            includeVectorscope: needFull && !scopesPreferences.isCollapsed(.vectorscope),
            waveformCols: 256,
            waveformRows: 128,
            paradeCols: 160,
            paradeRows: 128,
            vectorscopeSize: 192,
            sampleStride: 0,
            side: activeSide
        )

        let anchorQueries: [ScopeProbeQuery] = inspection.anchors.map { anchor in
            guard let pt = inspectionDisplayPoint(for: anchor),
                  pt.x.isFinite, pt.y.isFinite,
                  (0.0...1.0).contains(pt.x), (0.0...1.0).contains(pt.y) else {
                return ScopeProbeQuery(normX: 0.5, normY: 0.5, radiusPx: 1, active: false)
            }
            return ScopeProbeQuery(point: pt, radiusPx: 1, active: true)
        }

        let liveQuery: ScopeProbeQuery? = {
            guard let pt = inspection.liveOutputPoint,
                  pt.x.isFinite, pt.y.isFinite,
                  (0.0...1.0).contains(pt.x), (0.0...1.0).contains(pt.y) else {
                return nil
            }
            return ScopeProbeQuery(point: pt, radiusPx: 1, active: true)
        }()

        let curveForProjection: ToneCurveSettings? = activeSide == .after ? settings.editingCurveSettings : nil
        let legacyForProjection: Float = (activeSide == .after && !settings.isHDREditing) ? Float(settings.toneCurve) : 0
        let expectedRevision = sourceRevision

        let request = ScopesComputeCoordinator.Request(
            image: image,
            options: options,
            toneCurve: curveForProjection,
            legacySCurve: legacyForProjection,
            toneCurveSampleMode: .sampleIsOutput,
            anchors: anchorQueries,
            liveProbe: liveQuery
        )

        scopesCoordinator.scheduleWithTraces(request) { [weak self] result in
            guard let self,
                  self.sourceRevision == expectedRevision,
                  self.geometryDraft == nil else {
                return
            }
            self.scopesSnapshot = result?.snapshot
            self.scopesTraceImages = result?.traceImages
        }
    }
}
