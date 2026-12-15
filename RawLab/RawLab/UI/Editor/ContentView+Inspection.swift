import RawLabKit
import RawLabNative
import CoreGraphics
import SwiftUI

extension ContentView {
    var effectiveInspectionSourceSize: CGSize? {
        if let src = viewModel.sourceNativeSize { return src }
        if let native = viewModel.nativeImageSize {
            return GeometryCoordinateMapper.inferSourceSize(outputSize: native, geometry: settings.geometrySettings)
        }
        guard let image = viewModel.previewImage?.cgImage ?? viewModel.hdrPresentation?.sdrImage else { return nil }
        return GeometryCoordinateMapper.inferSourceSize(
            outputSize: CGSize(width: image.width, height: image.height),
            geometry: settings.geometrySettings
        )
    }

    var inspectionAfterCGImage: CGImage? {
        viewModel.hdrPresentation?.sdrImage ?? viewModel.previewImage?.cgImage
    }

    var inspectionBeforeCGImage: CGImage? {
        viewModel.hdrReference?.sdrImage ?? viewModel.basePreviewImage?.cgImage
    }

    var inspectionReferenceCGImage: CGImage? {
        viewModel.referenceHDRPresentation?.sdrImage ?? viewModel.referencePreviewImage?.cgImage
    }

    var isReferenceComparisonActive: Bool {
        viewModel.referenceSource != nil && photoViewing.enabled
    }

    func sampleInspectionAfter(atOutputPoint point: CGPoint) -> InspectionColorSample? {
        if !geometrySelected {
            for tile in viewModel.detailTiles.sorted(by: { ($0.tileKey?.level ?? 0) < ($1.tileKey?.level ?? 0) }) {
                if tile.normalizedRect.contains(point), tile.normalizedRect.width > 0, tile.normalizedRect.height > 0,
                   let cg = tile.cgImage ?? tile.hdr?.sdrImage {
                    let local = CGPoint(
                        x: (point.x - tile.normalizedRect.minX) / tile.normalizedRect.width,
                        y: (point.y - tile.normalizedRect.minY) / tile.normalizedRect.height
                    )
                    return InspectionSamplerCache.shared.sample(cg, atNormalized: local, radiusPixels: 1)
                }
            }
            if let overlay = viewModel.detailOverlay,
               overlay.normalizedRect.contains(point), overlay.normalizedRect.width > 0, overlay.normalizedRect.height > 0,
               let cg = overlay.cgImage ?? overlay.hdr?.sdrImage {
                let local = CGPoint(
                    x: (point.x - overlay.normalizedRect.minX) / overlay.normalizedRect.width,
                    y: (point.y - overlay.normalizedRect.minY) / overlay.normalizedRect.height
                )
                return InspectionSamplerCache.shared.sample(cg, atNormalized: local, radiusPixels: 1)
            }
            if let backing = viewModel.detailBacking?.cgImage {
                return InspectionSamplerCache.shared.sample(backing, atNormalized: point, radiusPixels: 1)
            }
        }
        guard let base = inspectionAfterCGImage else { return nil }
        return InspectionSamplerCache.shared.sample(base, atNormalized: point, radiusPixels: 1)
    }

    func sampleInspectionBefore(atOutputPoint point: CGPoint) -> InspectionColorSample? {
        if !geometrySelected {
            for tile in viewModel.detailTiles.sorted(by: { ($0.tileKey?.level ?? 0) < ($1.tileKey?.level ?? 0) }) {
                if tile.normalizedRect.contains(point), tile.normalizedRect.width > 0, tile.normalizedRect.height > 0,
                   let cg = tile.beforeCGImage ?? tile.beforeHDR?.sdrImage {
                    let local = CGPoint(
                        x: (point.x - tile.normalizedRect.minX) / tile.normalizedRect.width,
                        y: (point.y - tile.normalizedRect.minY) / tile.normalizedRect.height
                    )
                    return InspectionSamplerCache.shared.sample(cg, atNormalized: local, radiusPixels: 1)
                }
            }
            if let overlay = viewModel.detailOverlay,
               overlay.normalizedRect.contains(point), overlay.normalizedRect.width > 0, overlay.normalizedRect.height > 0,
               let cg = overlay.beforeCGImage ?? overlay.beforeHDR?.sdrImage {
                let local = CGPoint(
                    x: (point.x - overlay.normalizedRect.minX) / overlay.normalizedRect.width,
                    y: (point.y - overlay.normalizedRect.minY) / overlay.normalizedRect.height
                )
                return InspectionSamplerCache.shared.sample(cg, atNormalized: local, radiusPixels: 1)
            }
            if let backing = viewModel.detailBacking?.beforeCGImage {
                return InspectionSamplerCache.shared.sample(backing, atNormalized: point, radiusPixels: 1)
            }
        }
        guard let base = inspectionBeforeCGImage else { return nil }
        return InspectionSamplerCache.shared.sample(base, atNormalized: point, radiusPixels: 1)
    }

    func sampleInspectionReference(atOutputPoint point: CGPoint) -> InspectionColorSample? {
        guard let refCG = inspectionReferenceCGImage else { return nil }
        return InspectionSamplerCache.shared.sample(refCG, atNormalized: point, radiusPixels: 1)
    }

    func inspectionReferenceOutputPoint(forActiveOutputPoint point: CGPoint) -> CGPoint? {
        if case .snapshot = viewModel.referenceSource,
           let sourceSize = effectiveInspectionSourceSize {
            let refSourceSize = viewModel.referenceSourceSize ?? sourceSize
            let refGeometry = viewModel.referenceGeometrySettings ?? settings.geometrySettings
            if let sourcePoint = GeometryCoordinateMapper.outputNormToSourceNorm(
                point,
                sourceSize: sourceSize,
                geometry: settings.geometrySettings
            ) {
                return GeometryCoordinateMapper.sourceNormToOutputNorm(
                    sourcePoint,
                    sourceSize: refSourceSize,
                    geometry: refGeometry
                )
            }
            return nil
        }
        return point
    }

    func activeOutputPoint(forReferenceOutputPoint point: CGPoint) -> CGPoint? {
        if case .snapshot = viewModel.referenceSource,
           let sourceSize = effectiveInspectionSourceSize {
            let refSourceSize = viewModel.referenceSourceSize ?? sourceSize
            let refGeometry = viewModel.referenceGeometrySettings ?? settings.geometrySettings
            guard let sourcePoint = GeometryCoordinateMapper.outputNormToSourceNorm(
                point,
                sourceSize: refSourceSize,
                geometry: refGeometry
            ) else {
                return nil
            }
            return GeometryCoordinateMapper.sourceNormToOutputNorm(
                sourcePoint,
                sourceSize: sourceSize,
                geometry: settings.geometrySettings
            )
        }
        return point
    }

    var inspectionReferenceLiveOutputPoint: CGPoint? {
        guard isReferenceComparisonActive, !geometrySelected else { return nil }
        let point = coordinator.inspection.liveOutputPoint
            ?? (coordinator.inspection.monitorEnabled ? CGPoint(x: 0.5, y: 0.5) : nil)
        if let point {
            return inspectionReferenceOutputPoint(forActiveOutputPoint: point)
        }
        if let selectedID = coordinator.inspection.selectedAnchorID,
           let anchor = coordinator.inspection.anchors.first(where: { $0.id == selectedID }) {
            return inspectionReferenceDisplayPoint(for: anchor)
        }
        return nil
    }

    func inspectionReferenceDisplayPoint(for anchor: InspectionAnchor) -> CGPoint? {
        if case .snapshot = viewModel.referenceSource {
            guard let sourceSize = viewModel.referenceSourceSize ?? effectiveInspectionSourceSize else {
                return nil
            }
            return GeometryCoordinateMapper.sourceNormToOutputNorm(
                anchor.sourcePoint,
                sourceSize: sourceSize,
                geometry: viewModel.referenceGeometrySettings ?? settings.geometrySettings
            )
        }
        return inspectionDisplayPoint(for: anchor)
    }

    @discardableResult
    func pinInspectionAnchor(atOutputPoint point: CGPoint? = nil) -> InspectionAnchor? {
        guard let sourceSize = effectiveInspectionSourceSize else { return nil }
        let out = point ?? coordinator.inspection.liveOutputPoint ?? CGPoint(x: 0.5, y: 0.5)
        guard let src = GeometryCoordinateMapper.outputNormToSourceNorm(
            out,
            sourceSize: sourceSize,
            geometry: settings.geometrySettings
        ) else { return nil }
        return coordinator.inspection.pinAnchor(atSourcePoint: src)
    }

    func inspectionDisplayPoint(for anchor: InspectionAnchor) -> CGPoint? {
        guard let sourceSize = effectiveInspectionSourceSize else { return nil }
        return GeometryCoordinateMapper.sourceNormToOutputNorm(
            anchor.sourcePoint,
            sourceSize: sourceSize,
            geometry: settings.geometrySettings
        )
    }

    var inspectionMarkerPoints: [(index: Int, point: CGPoint, selected: Bool)] {
        guard !geometrySelected else { return [] }
        return coordinator.inspection.anchors.enumerated().compactMap { idx, anchor in
            guard let pt = inspectionDisplayPoint(for: anchor) else { return nil }
            return (idx + 1, pt, coordinator.inspection.selectedAnchorID == anchor.id)
        }
    }

    var referenceInspectionMarkerPoints: [(index: Int, point: CGPoint, selected: Bool)] {
        guard isReferenceComparisonActive, !geometrySelected else { return [] }
        return coordinator.inspection.anchors.enumerated().compactMap { idx, anchor in
            guard let pt = inspectionReferenceDisplayPoint(for: anchor) else { return nil }
            return (idx + 1, pt, coordinator.inspection.selectedAnchorID == anchor.id)
        }
    }

    var inspectionLiveSample: InspectionColorSample? {
        guard !geometrySelected else { return nil }
        let point = coordinator.inspection.liveOutputPoint
            ?? (coordinator.inspection.monitorEnabled ? CGPoint(x: 0.5, y: 0.5) : nil)
        if let point {
            if isReferenceComparisonActive {
                return sampleInspectionAfter(atOutputPoint: point)
            }
            return showingBefore ? sampleInspectionBefore(atOutputPoint: point) : sampleInspectionAfter(atOutputPoint: point)
        }
        if let selectedID = coordinator.inspection.selectedAnchorID,
           let anchor = coordinator.inspection.anchors.first(where: { $0.id == selectedID }),
           let out = inspectionDisplayPoint(for: anchor) {
            if isReferenceComparisonActive {
                return sampleInspectionAfter(atOutputPoint: out)
            }
            return showingBefore ? sampleInspectionBefore(atOutputPoint: out) : sampleInspectionAfter(atOutputPoint: out)
        }
        return nil
    }

    var inspectionReferenceLiveSample: InspectionColorSample? {
        guard isReferenceComparisonActive, !geometrySelected else { return nil }
        let point = coordinator.inspection.liveOutputPoint
            ?? (coordinator.inspection.monitorEnabled ? CGPoint(x: 0.5, y: 0.5) : nil)
        if let point, let refOut = inspectionReferenceOutputPoint(forActiveOutputPoint: point) {
            return sampleInspectionReference(atOutputPoint: refOut)
        }
        if let selectedID = coordinator.inspection.selectedAnchorID,
           let anchor = coordinator.inspection.anchors.first(where: { $0.id == selectedID }),
           let refOut = inspectionReferenceDisplayPoint(for: anchor) {
            return sampleInspectionReference(atOutputPoint: refOut)
        }
        return nil
    }

    var inspectionLuminanceCursor: Double? {
        inspectionLiveSample?.luminance
    }

    var inspectionReferenceLuminanceCursor: Double? {
        inspectionReferenceLiveSample?.luminance
    }

    // MARK: - Transient RAW Focus Point Inspection & Projection

    func setFocusPointOverlayEnabled(_ enabled: Bool) {
        coordinator.inspection.focusPointOverlayEnabled = enabled
        if enabled {
            loadFocusPointInfoIfNeeded()
        }
    }

    func loadFocusPointInfoIfNeeded() {
        guard viewModel.hasImage else {
            coordinator.clearFocusPointCache()
            return
        }
        let expectedRevision = viewModel.sourceRevision
        if coordinator.focusPointSourceRevision == expectedRevision, coordinator.focusPointInfo != nil {
            return
        }
        if coordinator.focusPointLoading && coordinator.focusPointSourceRevision == expectedRevision {
            return
        }
        guard let expectedSourceFile = viewModel.sourceFile else {
            coordinator.focusPointSourceRevision = expectedRevision
            coordinator.focusPointInfo = FocusPointInfo(
                available: false,
                status: viewModel.sourceKind == .raster ? .notRaw : .unavailable,
                source: .none,
                focusMode: .unknown
            )
            coordinator.focusPointLoading = false
            return
        }

        coordinator.focusPointGeneration &+= 1
        let generation = coordinator.focusPointGeneration
        coordinator.focusPointSourceRevision = expectedRevision
        coordinator.focusPointInfo = nil
        coordinator.focusPointLoading = true

        let expectedIdentity = viewModel.sourceIdentity
        let expectedKind = viewModel.sourceKind
        let coordinatorRef = coordinator
        let viewModelRef = viewModel
        DispatchQueue.global(qos: .userInitiated).async { [weak coordinatorRef, weak viewModelRef] in
            let inspected: FocusPointInfo = expectedSourceFile.withReadAccess { url in
                FocusPointNative.inspect(url: url)
            }
            DispatchQueue.main.async { [weak coordinatorRef, weak viewModelRef] in
                guard let coordinatorRef,
                      let viewModelRef,
                      coordinatorRef.focusPointGeneration == generation,
                      viewModelRef.sourceRevision == expectedRevision,
                      viewModelRef.sourceFile == expectedSourceFile,
                      viewModelRef.sourceIdentity == expectedIdentity else {
                    return
                }
                coordinatorRef.focusPointSourceRevision = expectedRevision
                if expectedKind == .raster && !inspected.available && inspected.status == .unavailable {
                    coordinatorRef.focusPointInfo = FocusPointInfo(
                        available: false,
                        status: .notRaw,
                        source: .none,
                        focusMode: .unknown
                    )
                } else {
                    coordinatorRef.focusPointInfo = inspected
                }
                coordinatorRef.focusPointLoading = false
            }
        }
    }

    var activeFocusPointProjection: FocusPointProjection? {
        guard coordinator.inspection.focusPointOverlayEnabled,
              viewModel.hasImage,
              !geometrySelected,
              coordinator.inspection.overlay != .neutralGray50,
              coordinator.focusPointSourceRevision == viewModel.sourceRevision,
              let info = coordinator.focusPointInfo,
              info.available else {
            return nil
        }
        return viewModel.projectFocusPoint(info, geometry: workingSettings.geometrySettings)
    }

    var focusPointUnavailableStatus: FocusPointStatus? {
        guard coordinator.inspection.focusPointOverlayEnabled,
              viewModel.hasImage,
              !geometrySelected,
              coordinator.inspection.overlay != .neutralGray50,
              coordinator.focusPointSourceRevision == viewModel.sourceRevision,
              !coordinator.focusPointLoading,
              let info = coordinator.focusPointInfo else {
            return nil
        }
        if !info.available {
            return info.status == .available ? .unavailable : info.status
        }
        if let projection = activeFocusPointProjection, !projection.visible {
            return .outsideCrop
        }
        return nil
    }

    @ViewBuilder
    var iosInspectionHUD: some View {
        let state = coordinator.inspection
        let unavailableStatus = focusPointUnavailableStatus
        let showPanel = state.monitorEnabled || !state.anchors.isEmpty || state.overlay != .none || unavailableStatus != nil
        if viewModel.hasImage && !photoViewing.previewOnly && !geometrySelected && showPanel {
            let live = inspectionLiveSample
            VStack(alignment: .leading, spacing: 6) {
                if let unavailableStatus {
                    HStack(spacing: 6) {
                        Image(systemName: "exclamationmark.triangle")
                            .foregroundStyle(.yellow)
                            .font(.caption)
                        Text(L10n.text(unavailableStatus.unavailableReasonKey ?? "对焦点不可用"))
                            .font(.caption.weight(.medium))
                            .lineLimit(2)
                    }
                    .accessibilityElement(children: .combine)
                    .accessibilityIdentifier("inspection.focusPoint.unavailable")
                }
                if state.overlay != .none {
                    HStack(spacing: 8) {
                        Text(L10n.text(state.overlay.titleKey))
                            .font(.caption.weight(.semibold))
                        Button {
                            coordinator.inspection.selectOverlay(.none)
                        } label: {
                            Label(L10n.text("关闭观察层"), systemImage: "xmark.circle.fill")
                                .font(.caption2)
                        }
                        .buttonStyle(.bordered)
                        .controlSize(.mini)
                        .accessibilityIdentifier("inspection.overlay.clear")
                    }
                }
                if state.monitorEnabled || !state.anchors.isEmpty {
                    let refComparing = isReferenceComparisonActive
                    let refLive = refComparing ? inspectionReferenceLiveSample : nil
                    if refComparing {
                        HStack(spacing: 8) {
                            if let refLive {
                                Circle()
                                    .fill(Color(red: Double(refLive.r) / 255.0, green: Double(refLive.g) / 255.0, blue: Double(refLive.b) / 255.0))
                                    .frame(width: 10, height: 10)
                                Text("\(L10n.text("参考")) \(refLive.rgbText) · \(refLive.hsbText)")
                                    .font(.caption2.monospacedDigit())
                                    .lineLimit(1)
                                    .accessibilityIdentifier("inspection.hud.referenceLive")
                            } else {
                                Text("\(L10n.text("参考")) -- · --° --% --%")
                                    .font(.caption2.monospacedDigit())
                                    .accessibilityIdentifier("inspection.hud.referenceLive")
                            }
                        }
                    }
                    HStack(spacing: 8) {
                        if let live {
                            Circle()
                                .fill(Color(red: Double(live.r) / 255.0, green: Double(live.g) / 255.0, blue: Double(live.b) / 255.0))
                                .frame(width: 10, height: 10)
                            Text(refComparing ? "\(L10n.text("当前")) \(live.rgbText) · \(live.hsbText)" : "RGB \(live.rgbText) · \(live.hsbText)")
                                .font(.caption2.monospacedDigit())
                                .lineLimit(1)
                                .accessibilityIdentifier("inspection.hud.activeLive")
                        } else {
                            Text(refComparing ? "\(L10n.text("当前")) -- · --° --% --%" : "RGB -- · --° --% --%")
                                .font(.caption2.monospacedDigit())
                                .accessibilityIdentifier("inspection.hud.activeLive")
                        }
                        Button {
                            _ = pinInspectionAnchor()
                        } label: {
                            Image(systemName: "mappin.and.ellipse")
                                .frame(minWidth: 28, minHeight: 28)
                        }
                        .disabled(!state.canPinMore)
                        .accessibilityLabel(L10n.text("添加锚点"))
                        .accessibilityIdentifier("inspection.pinNow")

                        if !state.anchors.isEmpty {
                            Button {
                                coordinator.inspection.clearAnchors()
                            } label: {
                                Image(systemName: "trash")
                                    .frame(minWidth: 28, minHeight: 28)
                            }
                            .accessibilityLabel(L10n.text("清除锚点"))
                            .accessibilityIdentifier("inspection.clearAnchors")
                        }
                    }

                    ForEach(Array(state.anchors.enumerated()), id: \.element.id) { idx, anchor in
                        let pt = inspectionDisplayPoint(for: anchor)
                        let refPt = refComparing ? inspectionReferenceDisplayPoint(for: anchor) : pt
                        let leftSample = refComparing
                            ? refPt.flatMap { sampleInspectionReference(atOutputPoint: $0) }
                            : pt.flatMap { sampleInspectionBefore(atOutputPoint: $0) }
                        let rightSample = pt.flatMap { sampleInspectionAfter(atOutputPoint: $0) }
                        let leftTitle = L10n.text(refComparing ? "参考" : "调整前")
                        let rightTitle = L10n.text(refComparing ? "当前" : "调整后")
                        HStack(spacing: 6) {
                            Text("#\(idx + 1)")
                                .font(.caption2.weight(.bold).monospacedDigit())
                                .foregroundStyle(state.selectedAnchorID == anchor.id ? .yellow : .white)
                            Text("\(leftTitle) \(leftSample.map { "\($0.rgbText) \($0.hsbText)" } ?? "--") | \(rightTitle) \(rightSample.map { "\($0.rgbText) \($0.hsbText)" } ?? "--")")
                                .font(.system(size: 10, design: .monospaced))
                                .lineLimit(1)
                                .accessibilityIdentifier("inspection.hud.anchor.\(idx + 1)")
                            Button {
                                coordinator.inspection.removeAnchor(id: anchor.id)
                            } label: {
                                Image(systemName: "xmark")
                                    .font(.system(size: 9, weight: .bold))
                            }
                            .accessibilityLabel(L10n.text("移除"))
                        }
                        .contentShape(Rectangle())
                        .onTapGesture { coordinator.inspection.selectedAnchorID = anchor.id }
                    }
                }
            }
            .foregroundStyle(.white)
            .padding(.horizontal, 10)
            .padding(.vertical, 8)
            .background(.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 8))
            .overlay { RoundedRectangle(cornerRadius: 8).strokeBorder(.white.opacity(0.14), lineWidth: 1) }
            .accessibilityElement(children: .contain)
            .accessibilityIdentifier("inspection.hud")
        }
    }
}
