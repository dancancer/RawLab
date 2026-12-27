import RawLabInspectionNative
import RawLabKit
import SwiftUI

struct PhotoCanvas: View {
    let frame: RenderedImage
    @Binding var viewport: PhotoViewport
    let sourceWidth: Int
    let clipping: Bool
    var margins = false
    var beforeFrame: RenderedImage? = nil
    var split: Binding<Double>? = nil
    var comparisonLabel: String? = nil
    var activeComparisonLabel: String? = nil
    var comparisonActionTitle: String? = nil
    var comparisonAction: (() -> Void)? = nil
    var comparisonActionDisabled = false
    var comparisonActionIdentifier: String? = nil
    var hslTarget: HSLTargetCanvasInput? = nil
    var hslTargetPoint: CGPoint? = nil
    var canHold = false
    var spacePanActive = false
    var onHold: (Bool) -> Void = { _ in }
    var onSingleClickPoint: ((CGPoint?) -> Void)? = nil
    var onDoubleClick: () -> Void = {}
    var onDoubleClickPoint: ((CGPoint?) -> Void)? = nil
    var onSpacePanActivity: () -> Void = {}
    var contextMenuProvider: ((CGPoint?) -> NSMenu?)? = nil
    var sourceHeight: Int? = nil
    var onPreviewSizeChange: ((Int) -> Void)? = nil
    var onActualToFitRatioChange: ((CGFloat) -> Void)? = nil
    var cropSettings: GeometrySettings? = nil
    var pendingGeometry: GeometrySettings? = nil
    var cropAspectRatio: Double? = nil
    var cropGrid = true
    var onCropChange: ((GeometrySettings) -> Void)? = nil
    var onCropEditingChanged: ((Bool) -> Void)? = nil
    var prepareCropInteraction: (GeometrySettings) -> Bool = { _ in true }
    var hdrDisplay: HDRDisplayState? = nil
    var inspectionOverlay: InspectionOverlayMode = .none
    var inspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = []
    var inspectionPinMode: Bool = false
    var focusPointProjection: FocusPointProjection? = nil
    var onInspectionHover: ((CGPoint?) -> Void)? = nil
    var onInspectionPin: ((CGPoint) -> Void)? = nil
    var onInspectionAnchorTap: ((Int, Bool) -> Void)? = nil
    var sharpenMaskOverlay: CGImage? = nil
    var detailTiles: [PhotoDetailOverlay] = []
    var onDetailRequest: ((PhotoDetailRequest?) -> Void)? = nil
    var maskOverlayImage: CGImage? = nil
    var localEditOverlay: ((_ imageRect: CGRect,
                             _ onPan: @escaping (CGSize) -> Void,
                             _ onPanEnd: @escaping () -> Void,
                             _ onMagnify: @escaping (CGFloat, CGPoint) -> Void,
                             _ onScrollPan: @escaping (CGSize) -> Void) -> AnyView)? = nil
    @Environment(\.displayScale) private var displayScale
    @State private var dragOrigin: CGPoint?
    @State private var labelRects: [CGRect] = []
    @State private var hoveringWipe = false
    @FocusState private var wipeSplitFocused: Bool

    var body: some View {
        GeometryReader { geometry in
            let rendered = CGSize(width: frame.pixelWidth, height: frame.pixelHeight)
            let native = CGSize(width: CGFloat(sourceWidth), height: sourceHeight.map(CGFloat.init) ??
                CGFloat(sourceWidth) * rendered.height / max(1, rendered.width))
            let displayedGeometry = cropSettings ?? pendingGeometry
            let straighten = MacStraightenPreview(source: native, degrees: displayedGeometry?.straightenDegrees ?? 0)
            let safeRendered = straighten.safeRenderedSize(rendered)
            let selection = pendingGeometry.map {
                MacCropInteraction.selectionBounds(crop: MacCropInteraction.rect(from: $0),
                    imageBounds: CGRect(origin: .zero, size: safeRendered))
            }
            let fitted = selection?.size ?? straighten.rotatedSize(rendered)
            let margin: CGFloat = margins ? 12 : 0
            let fit = max(0.001, min((geometry.size.width - 2 * margin) / fitted.width,
                                     (geometry.size.height - 2 * margin) / fitted.height))
            let factor = viewport.factor(fit: fit, displayScale: displayScale,
                                         sourceWidth: CGFloat(sourceWidth), renderedWidth: CGFloat(frame.pixelWidth))
            let pixelFactor = CGFloat(sourceWidth) / max(1, CGFloat(frame.pixelWidth)) / max(1, displayScale)
            let actualToFitRatio = pixelFactor / fit
            let previewEdge = viewport.previewLongEdge(canvas: geometry.size, displayScale: displayScale,
                source: CGSize(width: CGFloat(sourceWidth), height: sourceHeight.map(CGFloat.init) ??
                    CGFloat(sourceWidth) * CGFloat(frame.pixelHeight) / CGFloat(max(1, frame.pixelWidth))), margin: margin)
            let displayedSize = CGSize(width: safeRendered.width * factor, height: safeRendered.height * factor)
            let visibleDisplayedSize = CGSize(
                width: (selection?.width ?? safeRendered.width) * factor,
                height: (selection?.height ?? safeRendered.height) * factor
            )
            let pan = viewport.clampedPan(
                displayed: displayedSize,
                visibleDisplayed: visibleDisplayedSize,
                canvas: geometry.size
            )
            let displayPan = CGSize(width: pan.width + (safeRendered.width / 2 - (selection?.midX ?? safeRendered.width / 2)) * factor,
                                    height: pan.height + (safeRendered.height / 2 - (selection?.midY ?? safeRendered.height / 2)) * factor)
            let imageBounds = MacCropInteraction.imageBounds(canvasSize: geometry.size,
                renderedSize: safeRendered, factor: factor, pan: displayPan)
            let sourceBounds = MacCropInteraction.imageBounds(canvasSize: geometry.size,
                renderedSize: rendered, factor: factor, pan: displayPan)
            let visibleImage = sourceBounds.intersection(CGRect(origin: .zero, size: geometry.size))
            let detailRequest = computeDetailRequest(
                viewport: viewport,
                factor: factor,
                fit: fit,
                sourceBounds: sourceBounds,
                visibleImage: visibleImage,
                canvasSize: geometry.size,
                displayScale: displayScale
            )
            ZStack {
                Color.clear
                photo(frame)
                    .overlay {
                        if !detailTiles.isEmpty && frame.hdr == nil && inspectionOverlay == .none && sharpenMaskOverlay == nil {
                            ForEach(Array(detailTiles.enumerated()), id: \.offset) { _, tile in
                                if Self.detailTileMatchesFrame(tile, frame: frame), let cg = tile.cgImage {
                                    Image(decorative: cg, scale: 1)
                                        .resizable()
                                        .interpolation(viewport.pixelMode ? .none : .high)
                                        .frame(
                                            width: tile.normalizedRect.width * CGFloat(frame.pixelWidth) * factor,
                                            height: tile.normalizedRect.height * CGFloat(frame.pixelHeight) * factor
                                        )
                                        .position(
                                            x: tile.normalizedRect.midX * CGFloat(frame.pixelWidth) * factor,
                                            y: tile.normalizedRect.midY * CGFloat(frame.pixelHeight) * factor
                                        )
                                }
                            }
                            .allowsHitTesting(false)
                        }
                    }
                    .frame(width: CGFloat(frame.pixelWidth) * factor, height: CGFloat(frame.pixelHeight) * factor)
                    .overlay(alignment: .leading) {
                        if let beforeFrame, let split {
                            Group {
                                if beforeFrame.pixelWidth == frame.pixelWidth && beforeFrame.pixelHeight == frame.pixelHeight {
                                    photo(beforeFrame)
                                } else {
                                    photo(beforeFrame)
                                        .aspectRatio(
                                            CGSize(width: max(1, beforeFrame.pixelWidth), height: max(1, beforeFrame.pixelHeight)),
                                            contentMode: .fit
                                        )
                                        .frame(
                                            width: CGFloat(frame.pixelWidth) * factor,
                                            height: CGFloat(frame.pixelHeight) * factor
                                        )
                                }
                            }
                            .mask(alignment: .leading) { Rectangle().frame(width: rendered.width * factor * split.wrappedValue) }
                        }
                    }
                    .overlay {
                        if let maskOverlayImage {
                            Image(decorative: maskOverlayImage, scale: 1)
                                .resizable()
                                .allowsHitTesting(false)
                        }
                        if let sharpenMaskOverlay { Image(decorative: sharpenMaskOverlay, scale: 1).resizable() }
                        else if clipping, let mask = frame.clipping { Image(decorative: mask, scale: 1).resizable().interpolation(.none) }
                    }.rotationEffect(.degrees(straighten.angle)).offset(x: displayPan.width, y: displayPan.height)
                if let cropSettings {
                    MacCropOverlay(settings: cropSettings, imageBounds: imageBounds, canvasSize: straighten.safeCanvas,
                        previewIdentity: ObjectIdentifier(frame.storageIdentity), aspectRatio: cropAspectRatio, showsGrid: cropGrid,
                        imageOutline: straighten.outline(in: sourceBounds),
                        onChange: onCropChange, onEditingChanged: onCropEditingChanged,
                        prepareInteraction: prepareCropInteraction)
                        .frame(width: geometry.size.width, height: geometry.size.height)
                }
            }.frame(width: geometry.size.width, height: geometry.size.height)
                .mask {
                    if let selection {
                        Rectangle().frame(width: selection.width * factor, height: selection.height * factor)
                            .offset(x: pan.width, y: pan.height)
                    } else { Rectangle() }
                }
                .clipped().contentShape(Rectangle())
                .overlay {
                    if onCropChange == nil {
                        let zoomed = viewport.isZoomed(fitRatio: actualToFitRatio)
                        let panHandler: (CGSize) -> Void = { translation in
                            guard viewport.isZoomed(fitRatio: actualToFitRatio) else { return }
                            let startFocus = dragOrigin ?? viewport.clampedFocus(displayed: displayedSize, canvas: geometry.size)
                            if dragOrigin == nil { dragOrigin = startFocus }
                            viewport.moveFocus(from: startFocus, translation: translation, displayed: displayedSize, canvas: geometry.size)
                        }
                        let panEndHandler: () -> Void = { dragOrigin = nil }
                        let magnifyHandler: (CGFloat, CGPoint) -> Void = { multiplier, location in
                            let anchor: CGPoint
                            if sourceBounds.width > 0 && sourceBounds.height > 0 {
                                anchor = CGPoint(
                                    x: min(1, max(0, (location.x - sourceBounds.minX) / sourceBounds.width)),
                                    y: min(1, max(0, (location.y - sourceBounds.minY) / sourceBounds.height))
                                )
                            } else {
                                anchor = CGPoint(x: 0.5, y: 0.5)
                            }
                            let oldEffective = max(0.001, viewport.effectiveZoom(fitRatio: actualToFitRatio))
                            viewport.focus = viewport.clampedFocus(displayed: displayedSize, canvas: geometry.size)
                            viewport.zoomClampedToFit(by: multiplier, anchor: anchor, fitRatio: actualToFitRatio)
                            if viewport.isZoomed(fitRatio: actualToFitRatio) {
                                let ratio = viewport.effectiveZoom(fitRatio: actualToFitRatio) / oldEffective
                                let nextDisplayed = CGSize(width: displayedSize.width * ratio, height: displayedSize.height * ratio)
                                viewport.focus = viewport.clampedFocus(displayed: nextDisplayed, canvas: geometry.size)
                            }
                        }
                        let scrollPanHandler: (CGSize) -> Void = { delta in
                            if viewport.isZoomed(fitRatio: actualToFitRatio) {
                                viewport.panBy(delta: delta, displayed: displayedSize, canvas: geometry.size)
                            }
                        }
                        if let localEditOverlay, hslTarget == nil, !inspectionPinMode {
                            localEditOverlay(sourceBounds, panHandler, panEndHandler, magnifyHandler, scrollPanHandler)
                        } else {
                            let wipeExcludedRects: [CGRect] = if beforeFrame != nil, let splitValue = split?.wrappedValue {
                                [CGRect(
                                    x: sourceBounds.minX + sourceBounds.width * splitValue - 14,
                                    y: sourceBounds.minY,
                                    width: 28,
                                    height: sourceBounds.height
                                )]
                            } else {
                                []
                            }
                            MacCanvasInput(imageRect: sourceBounds,
                                excludedRects: labelRects + wipeExcludedRects,
                                target: hslTarget, pinMode: inspectionPinMode,
                                isZoomed: zoomed, spacePanActive: spacePanActive,
                                canHold: canHold, onHold: onHold,
                                onPan: panHandler, onPanEnd: panEndHandler,
                                onSingleClickPoint: onSingleClickPoint,
                                onDoubleClick: onDoubleClick,
                                onDoubleClickPoint: onDoubleClickPoint,
                                onSpacePanActivity: onSpacePanActivity,
                                onMagnify: magnifyHandler,
                                onScrollPan: scrollPanHandler,
                                onHover: onInspectionHover, onPin: onInspectionPin,
                                contextMenuProvider: contextMenuProvider)
                        }
                    }
                }
                .overlay {
                    if let split, beforeFrame != nil, !visibleImage.isNull {
                        let x = sourceBounds.minX + sourceBounds.width * split.wrappedValue
                        Rectangle().fill(.black.opacity(0.65)).frame(width: 3, height: visibleImage.height)
                            .position(x: x, y: visibleImage.midY).allowsHitTesting(false)
                        Rectangle().fill(.white).frame(width: 1.5, height: visibleImage.height)
                            .position(x: x, y: visibleImage.midY).allowsHitTesting(false)
                        ZStack {
                            Circle()
                                .fill(.black.opacity(0.75))
                                .frame(width: 30, height: 30)
                            Circle()
                                .stroke(.white, lineWidth: 1.5)
                                .frame(width: 30, height: 30)
                            HStack(spacing: 3) {
                                Image(systemName: "chevron.left")
                                Image(systemName: "chevron.right")
                            }
                            .font(.system(size: 8, weight: .bold))
                            .foregroundStyle(.white)
                        }
                        .position(x: x, y: visibleImage.midY)
                        .allowsHitTesting(false)
                        .accessibilityHidden(true)
                        Color.clear.frame(width: 28, height: visibleImage.height).contentShape(Rectangle())
                            .position(x: x, y: visibleImage.midY)
                            .onHover { inside in
                                if inside && !hoveringWipe {
                                    hoveringWipe = true
                                    NSCursor.resizeLeftRight.push()
                                } else if !inside && hoveringWipe {
                                    hoveringWipe = false
                                    NSCursor.pop()
                                }
                            }
                            .onDisappear {
                                if hoveringWipe {
                                    hoveringWipe = false
                                    NSCursor.pop()
                                }
                            }
                            .gesture(DragGesture(minimumDistance: 0, coordinateSpace: .named("photoCanvas"))
                                .onChanged {
                                    wipeSplitFocused = true
                                    hslTarget?.cancel()
                                    split.wrappedValue = min(1, max(0, ($0.location.x - sourceBounds.minX) / max(1, sourceBounds.width)))
                                })
                            .focusable()
                            .focused($wipeSplitFocused)
                            .onKeyPress { key in
                                if key.key == .leftArrow { split.wrappedValue = max(0, split.wrappedValue - 0.01); return .handled }
                                if key.key == .rightArrow { split.wrappedValue = min(1, split.wrappedValue + 0.01); return .handled }
                                if key.key == .home { split.wrappedValue = 0.5; return .handled }
                                return .ignored
                            }
                            .accessibilityElement().accessibilityLabel(L10n.text("分割位置"))
                            .accessibilityValue(String(format: "%.0f%%", split.wrappedValue * 100))
                            .accessibilityAdjustableAction { direction in
                                split.wrappedValue = min(1, max(0, split.wrappedValue + (direction == .increment ? 0.01 : -0.01)))
                            }
                            .accessibilityAction(named: Text(L10n.text("重置分割线"))) { split.wrappedValue = 0.5 }
                            .accessibilityIdentifier("compare.split")
                    }
                }
                .overlay { comparisonOverlay(visibleImage: visibleImage) }
                .overlay {
                    if hslTarget != nil, let point = hslTargetPoint {
                        Circle().stroke(.black, lineWidth: 4).overlay { Circle().stroke(.white, lineWidth: 2) }
                            .frame(width: 18, height: 18)
                            .position(x: sourceBounds.minX + point.x * sourceBounds.width,
                                      y: sourceBounds.minY + point.y * sourceBounds.height)
                            .allowsHitTesting(false).accessibilityHidden(true)
                    }
                    if cropSettings == nil, inspectionOverlay != .neutralGray50 {
                        if let focusPoint = focusPointProjection,
                           focusPoint.visible,
                           pendingGeometry == nil,
                           beforeFrame == nil,
                           sourceBounds.width > 0,
                           sourceBounds.height > 0 {
                            FocusPointOverlayView(projection: focusPoint, sourceBounds: sourceBounds)
                                .frame(width: geometry.size.width, height: geometry.size.height)
                                .mask {
                                    Rectangle()
                                        .frame(width: sourceBounds.width, height: sourceBounds.height)
                                        .position(x: sourceBounds.midX, y: sourceBounds.midY)
                                }
                                .allowsHitTesting(false)
                                .accessibilityHidden(true)
                        }
                        ForEach(inspectionAnchors, id: \.index) { marker in
                            let x = sourceBounds.minX + marker.point.x * sourceBounds.width
                            let y = sourceBounds.minY + marker.point.y * sourceBounds.height
                            let badge = ZStack {
                                Circle()
                                    .fill(marker.selected ? Color.yellow : Color.black.opacity(0.75))
                                    .frame(width: 20, height: 20)
                                Circle()
                                    .stroke(marker.selected ? Color.black : Color.white, lineWidth: 1.5)
                                    .frame(width: 20, height: 20)
                                Text("\(marker.index)")
                                    .font(.system(size: 10, weight: .bold))
                                    .foregroundStyle(marker.selected ? Color.black : Color.white)
                            }
                            .contentShape(Circle())
                            if let onInspectionAnchorTap {
                                badge
                                    .onTapGesture {
                                        let optionHeld = NSEvent.modifierFlags.contains(.option)
                                        onInspectionAnchorTap(marker.index, optionHeld)
                                    }
                                    .position(x: x, y: y)
                                    .accessibilityLabel(L10n.format("颜色锚点 %d", marker.index))
                                    .accessibilityIdentifier("canvas.anchor.\(marker.index)")
                            } else {
                                badge
                                    .position(x: x, y: y)
                                    .allowsHitTesting(false)
                                    .accessibilityHidden(true)
                            }
                        }
                    }
                }
                .coordinateSpace(name: "photoCanvas")
                .onPreferenceChange(PhotoLabelBounds.self) { labelRects = $0 }
                .onChange(of: viewport) { _, _ in hslTarget?.cancel() }
                .onChange(of: previewEdge, initial: true) { _, edge in onPreviewSizeChange?(edge) }
                .onChange(of: actualToFitRatio, initial: true) { _, ratio in onActualToFitRatioChange?(ratio) }
                .onChange(of: detailRequest, initial: true) { _, req in onDetailRequest?(req) }
        }
    }

    static func detailTileMatchesFrame(_ tile: PhotoDetailOverlay, frame: RenderedImage) -> Bool {
        let expectedWidth = CGFloat(frame.nativeWidth ?? frame.pixelWidth)
        let expectedHeight = CGFloat(frame.nativeHeight ?? frame.pixelHeight)
        guard expectedWidth > 0, expectedHeight > 0,
              tile.fullNativeSize.width > 0, tile.fullNativeSize.height > 0 else {
            return false
        }
        return abs(tile.fullNativeSize.width - expectedWidth) <= 1.0 &&
               abs(tile.fullNativeSize.height - expectedHeight) <= 1.0
    }

    private func computeDetailRequest(
        viewport: PhotoViewport,
        factor: CGFloat,
        fit: CGFloat,
        sourceBounds: CGRect,
        visibleImage: CGRect,
        canvasSize: CGSize,
        displayScale: CGFloat
    ) -> PhotoDetailRequest? {
        let nativeLong = max(frame.nativeWidth ?? frame.pixelWidth, frame.nativeHeight ?? frame.pixelHeight)
        let baseLong = max(frame.pixelWidth, frame.pixelHeight)
        guard nativeLong > baseLong, baseLong > 0 else { return nil }
        let baseScale = CGFloat(baseLong) / CGFloat(nativeLong)
        let backingZoomScale = factor * max(1, displayScale) * baseScale
        let effectiveZoomScale = viewport.pixelMode ? max(1.0, backingZoomScale) : backingZoomScale
        guard (viewport.pixelMode || min(1.0, effectiveZoomScale) > baseScale * 1.05),
              frame.hdr == nil,
              cropSettings == nil,
              inspectionOverlay == .none,
              sharpenMaskOverlay == nil,
              sourceBounds.width > 0, sourceBounds.height > 0,
              !visibleImage.isNull, visibleImage.width > 0, visibleImage.height > 0 else {
            return nil
        }
        let unit = CGRect(x: 0, y: 0, width: 1, height: 1)
        let normVisible = CGRect(
            x: (visibleImage.minX - sourceBounds.minX) / sourceBounds.width,
            y: (visibleImage.minY - sourceBounds.minY) / sourceBounds.height,
            width: visibleImage.width / sourceBounds.width,
            height: visibleImage.height / sourceBounds.height
        ).intersection(unit)
        guard !normVisible.isNull, normVisible.width > 0, normVisible.height > 0 else { return nil }
        let overscan = normVisible.insetBy(dx: -normVisible.width * 0.25, dy: -normVisible.height * 0.25).intersection(unit)
        let maxEdge = min(2048, max(512, Int(ceil(max(canvasSize.width, canvasSize.height) * max(1, displayScale)))))
        return PhotoDetailRequest(
            visibleRect: normVisible,
            overscanRect: overscan.isNull ? normVisible : overscan,
            zoomScale: effectiveZoomScale,
            baseScale: baseScale,
            maxOutputLongEdge: maxEdge
        )
    }

    @ViewBuilder private func photo(_ frame: RenderedImage) -> some View {
        if inspectionOverlay == .neutralGray50 {
            Color(red: 128.0 / 255.0, green: 128.0 / 255.0, blue: 128.0 / 255.0)
        } else if inspectionOverlay != .none {
            InspectionOverlayPhotoView(base: frame.hdr?.sdrImage ?? frame.image, mode: inspectionOverlay)
        } else if let presentation = frame.hdr, let hdrDisplay {
            HDRCanvas(presentation: presentation, state: hdrDisplay)
        } else if let surface = frame.gpuSurface {
            SDRSurfaceCanvas(surface: surface, fallbackImage: { frame.image })
        } else {
            Image(decorative: frame.image, scale: 1).resizable().interpolation(.high)
        }
    }
    @ViewBuilder
    private func comparisonOverlay(visibleImage: CGRect) -> some View {
        if !visibleImage.isNull {
            HStack(spacing: 6) {
                if let comparisonLabel {
                    photoLabel(comparisonLabel).allowsHitTesting(false)
                }
                if let comparisonActionTitle, let comparisonAction {
                    Button(action: comparisonAction) {
                        Text(comparisonActionTitle)
                            .font(.system(size: 11, weight: .semibold))
                            .foregroundStyle(comparisonActionDisabled ? Color.secondary : Color.yellow)
                            .padding(.horizontal, 8)
                            .padding(.vertical, 4)
                            .background(.black.opacity(0.72), in: RoundedRectangle(cornerRadius: 4))
                            .overlay {
                                RoundedRectangle(cornerRadius: 4)
                                    .strokeBorder(
                                        comparisonActionDisabled ? Color.white.opacity(0.14) : Color.yellow.opacity(0.45),
                                        lineWidth: 1
                                    )
                            }
                    }
                    .buttonStyle(.plain)
                    .disabled(comparisonActionDisabled)
                    .accessibilityIdentifier(comparisonActionIdentifier ?? "compare.reference.action")
                }
                Spacer(minLength: 8)
                if beforeFrame != nil {
                    photoLabel(activeComparisonLabel ?? L10n.text("调整后")).allowsHitTesting(false)
                }
            }
            .padding(8)
            .frame(width: visibleImage.width, height: visibleImage.height, alignment: .bottom)
            .position(x: visibleImage.midX, y: visibleImage.midY)
        }
    }

    private func photoLabel(_ text: String) -> some View {
        Text(text).font(.system(size: 11, weight: .medium)).padding(.horizontal, 7).padding(.vertical, 4)
            .background(.black.opacity(0.65), in: RoundedRectangle(cornerRadius: 4))
            .background { GeometryReader { geometry in
                Color.clear.preference(key: PhotoLabelBounds.self, value: [geometry.frame(in: .named("photoCanvas"))])
            } }
    }
}

private struct FocusPointOverlayView: View {
    let projection: FocusPointProjection
    let sourceBounds: CGRect

    var body: some View {
        Canvas { context, _ in
            let cx = sourceBounds.minX + CGFloat(projection.normX) * sourceBounds.width
            let cy = sourceBounds.minY + CGFloat(projection.normY) * sourceBounds.height
            guard cx.isFinite, cy.isFinite else { return }

            let afColor = Color(red: 0.24, green: 0.92, blue: 0.45)
            let haloColor = Color.black.opacity(0.72)

            if projection.hasBox, projection.normWidth > 0, projection.normHeight > 0 {
                let w = max(14, CGFloat(projection.normWidth) * sourceBounds.width)
                let h = max(14, CGFloat(projection.normHeight) * sourceBounds.height)
                let rect = CGRect(x: cx - w * 0.5, y: cy - h * 0.5, width: w, height: h)
                let corner = max(4, min(14, min(w, h) * 0.28))

                var boxPath = Path()
                boxPath.addRect(rect)
                context.stroke(boxPath, with: .color(haloColor), lineWidth: 2.5)
                context.stroke(boxPath, with: .color(afColor.opacity(0.65)), lineWidth: 1.0)

                var brackets = cornerBracketsPath(for: rect, leg: corner)
                let crossHalf = min(4.0, min(w, h) * 0.2)
                brackets.move(to: CGPoint(x: cx - crossHalf, y: cy))
                brackets.addLine(to: CGPoint(x: cx + crossHalf, y: cy))
                brackets.move(to: CGPoint(x: cx, y: cy - crossHalf))
                brackets.addLine(to: CGPoint(x: cx, y: cy + crossHalf))
                context.stroke(brackets, with: .color(haloColor), lineWidth: 3.5)
                context.stroke(brackets, with: .color(afColor), lineWidth: 1.75)
            } else {
                let side: CGFloat = 22
                let rect = CGRect(x: cx - side * 0.5, y: cy - side * 0.5, width: side, height: side)
                var reticle = cornerBracketsPath(for: rect, leg: 6)
                reticle.move(to: CGPoint(x: cx - 5, y: cy))
                reticle.addLine(to: CGPoint(x: cx + 5, y: cy))
                reticle.move(to: CGPoint(x: cx, y: cy - 5))
                reticle.addLine(to: CGPoint(x: cx, y: cy + 5))
                context.stroke(reticle, with: .color(haloColor), lineWidth: 3.5)
                context.stroke(reticle, with: .color(afColor), lineWidth: 1.75)

                let dotRect = CGRect(x: cx - 1.75, y: cy - 1.75, width: 3.5, height: 3.5)
                context.fill(Path(ellipseIn: dotRect), with: .color(afColor))
            }
        }
    }

    private func cornerBracketsPath(for rect: CGRect, leg: CGFloat) -> Path {
        var p = Path()
        p.move(to: CGPoint(x: rect.minX, y: rect.minY + leg))
        p.addLine(to: CGPoint(x: rect.minX, y: rect.minY))
        p.addLine(to: CGPoint(x: rect.minX + leg, y: rect.minY))
        p.move(to: CGPoint(x: rect.maxX - leg, y: rect.minY))
        p.addLine(to: CGPoint(x: rect.maxX, y: rect.minY))
        p.addLine(to: CGPoint(x: rect.maxX, y: rect.minY + leg))
        p.move(to: CGPoint(x: rect.maxX, y: rect.maxY - leg))
        p.addLine(to: CGPoint(x: rect.maxX, y: rect.maxY))
        p.addLine(to: CGPoint(x: rect.maxX - leg, y: rect.maxY))
        p.move(to: CGPoint(x: rect.minX + leg, y: rect.maxY))
        p.addLine(to: CGPoint(x: rect.minX, y: rect.maxY))
        p.addLine(to: CGPoint(x: rect.minX, y: rect.maxY - leg))
        return p
    }
}

private struct InspectionOverlayPhotoView: View {
    let base: CGImage
    let mode: InspectionOverlayMode
    @State private var rendered: (sourceID: ObjectIdentifier, mode: InspectionOverlayMode, image: CGImage)?

    private struct RenderKey: Equatable {
        let sourceID: ObjectIdentifier
        let mode: InspectionOverlayMode
    }

    var body: some View {
        let cached = InspectionOverlayRenderer.shared.cached(base, mode: mode)
        let display = cached
            ?? (rendered?.mode == mode ? rendered?.image : nil)
            ?? base
        Image(decorative: display, scale: 1)
            .resizable()
            .interpolation(.high)
            .task(id: RenderKey(sourceID: ObjectIdentifier(base), mode: mode)) {
                if let hit = InspectionOverlayRenderer.shared.cached(base, mode: mode) {
                    rendered = (ObjectIdentifier(base), mode, hit)
                    return
                }
                let result = await withCheckedContinuation { continuation in
                    InspectionOverlayRenderer.shared.renderAsync(base, mode: mode) { output in
                        continuation.resume(returning: output)
                    }
                }
                guard !Task.isCancelled, let result else { return }
                rendered = (ObjectIdentifier(base), mode, result)
            }
    }
}

private struct PhotoLabelBounds: PreferenceKey {
    static var defaultValue: [CGRect] = []
    static func reduce(value: inout [CGRect], nextValue: () -> [CGRect]) { value.append(contentsOf: nextValue()) }
}

struct HistogramView: View {
    @Environment(\.locale) private var localizationLocale
    let bins: [[Double]]
    var luminanceCursor: Double? = nil

    var body: some View {
        let presentation = HistogramPresentation(bins: bins)
        Canvas { context, size in
            var grid = Path()
            for index in 1...3 {
                let x = size.width * Double(index) / 4
                grid.move(to: CGPoint(x: x, y: 0)); grid.addLine(to: CGPoint(x: x, y: size.height))
            }
            context.stroke(grid, with: .color(.white.opacity(0.1)), lineWidth: 1)
            let barWidth = size.width / CGFloat(HistogramPresentation.binCount)
            for index in 0..<HistogramPresentation.binCount {
                let x = CGFloat(index) * barWidth
                for segment in presentation.segments(at: index) {
                    let height = CGFloat(segment.upper - segment.lower) * size.height
                    guard height > 0 else { continue }
                    let y = size.height - CGFloat(segment.upper) * size.height
                    let rect = CGRect(x: x, y: y, width: barWidth + 0.5, height: height)
                    context.fill(Path(rect), with: .color(color(for: segment.fill).opacity(0.82)))
                }
            }
            if let cursor = luminanceCursor, cursor.isFinite {
                let x = min(1.0, max(0.0, cursor)) * size.width
                var line = Path()
                line.move(to: CGPoint(x: x, y: 0))
                line.addLine(to: CGPoint(x: x, y: size.height))
                context.stroke(line, with: .color(.black.opacity(0.9)), lineWidth: 3)
                context.stroke(line, with: .color(.white), lineWidth: 1.2)
                var marker = Path()
                marker.move(to: CGPoint(x: x, y: 5))
                marker.addLine(to: CGPoint(x: x - 4, y: 0))
                marker.addLine(to: CGPoint(x: x + 4, y: 0))
                marker.closeSubpath()
                context.fill(marker, with: .color(.yellow))
            }
        }.accessibilityLabel(L10n.text("RGB 输出直方图"))
    }

    private func color(for fill: HistogramFill) -> Color {
        switch fill {
        case .red: return .red
        case .green: return .green
        case .blue: return .blue
        case .cyan: return .cyan
        case .magenta: return Color(red: 1, green: 0, blue: 1)
        case .yellow: return .yellow
        case .neutralGray: return .gray
        }
    }
}
