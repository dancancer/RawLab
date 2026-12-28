import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import SwiftUI
import UIKit


final class PhotoCanvasView: UIView {
    let result = PhotoScrollView()
    let reference = PhotoScrollView()
    let beforeLabel = UILabel()
    let afterLabel = UILabel()
    let divider = PhotoSplitControl()
    var state = PhotoViewingState()
    private var viewport = PhotoViewport()
    private var lastPublishedViewport: PhotoViewport?
    private var syncingViewport = false
    var isDraft = false
    var overlayAvoidanceRect = CGRect.zero
    var interactionEnabled = true
    private var touchMonitor: PhotoTouchMonitor?
    var hslTarget: HSLTargetCanvasInput?
    var hslTargetPoint: CGPoint?
    var targetOrigin: CGPoint?
    var targetImage: UIImage?
    private var lastLayoutBounds = CGSize.zero
    private var lastLayoutSide: Bool?
    private var needsViewportApply = true
    let targetRecognizer = PhotoHSLTargetRecognizer()
    let inspectionRecognizer = PhotoHSLTargetRecognizer()
    let maskToolRecognizer = PhotoMaskToolRecognizer()
    let maskCanvasOverlayView = MaskOverlayCanvasView()
    let focusPointOverlay = FocusPointOverlayView()
    let sampleLoupe = PhotoSampleLoupe(frame: CGRect(x: 0, y: 0, width: 88, height: 88))
    let sampleMarker = UIView()
    let inspectionCrosshair = InspectionReticleView()
    let referenceInspectionCrosshair = InspectionReticleView()
    var inspectionPinLabels: [UILabel] = []
    var referencePinLabels: [UILabel] = []
    var inspectionOverlay: InspectionOverlayMode = .none
    var inspectionProbeEnabled = false
    var inspectionPoint: CGPoint?
    var referenceInspectionPoint: CGPoint?
    var inspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = []
    var referenceInspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = []
    var focusPointProjection: FocusPointProjection?
    var isReferenceComparison = false
    var maskToolInput: MaskCanvasToolInput?
    var maskRenderState: MaskCanvasRenderOverlayState = .init()
    private var localMaskOverlayImage: UIImage?
    var unmaskedSampleImage: UIImage?
    var referenceSampleImage: UIImage?
    var inspectionDragging = false
    var inspectionDragSourceIsReference = false
    private var overlayTokens: [String: UInt64] = [:]
    private var lastOverlayImages: [String: (mode: InspectionOverlayMode, image: UIImage)] = [:]
    var onInspectionPointChange: ((CGPoint) -> Void)?
    var onReferenceInspectionPointChange: ((CGPoint) -> Void)?
    var onViewingChange: ((PhotoViewingState) -> Void)?
    var onViewportChange: ((PhotoViewport) -> Void)?
    var onActualZoomChange: ((CGFloat, CGFloat) -> Void)?
    var onPreviewSizeChange: ((Int) -> Void)?
    var onDetailRequest: ((PhotoDetailRequest?) -> Void)?

    static let neutralGray50UIImage: UIImage = {
        let renderer = UIGraphicsImageRenderer(size: CGSize(width: 2, height: 2))
        return renderer.image { ctx in
            UIColor(red: 128.0 / 255.0, green: 128.0 / 255.0, blue: 128.0 / 255.0, alpha: 1.0).setFill()
            ctx.fill(CGRect(x: 0, y: 0, width: 2, height: 2))
        }
    }()

    private func displayImage(
        for image: UIImage?,
        hdr: HDRDisplayImage?,
        overlay: InspectionOverlayMode,
        slot: String,
        apply: @escaping (UIImage) -> Void
    ) -> UIImage? {
        guard overlay != .none else {
            overlayTokens[slot] = (overlayTokens[slot] ?? 0) &+ 1
            lastOverlayImages.removeValue(forKey: slot)
            return image
        }
        if overlay == .neutralGray50 {
            overlayTokens[slot] = (overlayTokens[slot] ?? 0) &+ 1
            return Self.neutralGray50UIImage
        }
        guard let cg = hdr?.sdrImage ?? image?.cgImage else { return image }
        if let cached = InspectionOverlayRenderer.shared.cached(cg, mode: overlay) {
            let ui = UIImage(cgImage: cached, scale: 1, orientation: .up)
            lastOverlayImages[slot] = (overlay, ui)
            return ui
        }
        let token = (overlayTokens[slot] ?? 0) &+ 1
        overlayTokens[slot] = token
        InspectionOverlayRenderer.shared.renderAsync(cg, mode: overlay) { [weak self] rendered in
            DispatchQueue.main.async {
                guard let self, self.overlayTokens[slot] == token, let rendered else { return }
                let ui = UIImage(cgImage: rendered, scale: 1, orientation: .up)
                self.lastOverlayImages[slot] = (overlay, ui)
                apply(ui)
            }
        }
        if let prev = lastOverlayImages[slot], prev.mode == overlay {
            return prev.image
        }
        return image
    }

    override init(frame: CGRect) {
        super.init(frame: frame)
        clipsToBounds = true
        addSubview(reference)
        addSubview(result)
        targetRecognizer.addTarget(self, action: #selector(targeted(_:)))
        targetRecognizer.isEnabled = false
        targetRecognizer.canBegin = { [weak self] point in
            guard let self else { return false }
            guard self.targetCoordinate(point) != nil else { self.hslTarget?.reject(); return false }
            return true
        }
        addGestureRecognizer(targetRecognizer)
        inspectionRecognizer.addTarget(self, action: #selector(inspectionDragged(_:)))
        inspectionRecognizer.isEnabled = false
        inspectionRecognizer.canBegin = { [weak self] point in
            guard let self else { return false }
            return self.inspectionCoordinate(point) != nil
        }
        addGestureRecognizer(inspectionRecognizer)
        maskToolRecognizer.addTarget(self, action: #selector(maskToolGestured(_:)))
        maskToolRecognizer.isEnabled = false
        maskToolRecognizer.canBegin = { [weak self] point in
            self?.canBeginMaskTool(at: point) == true
        }
        addGestureRecognizer(maskToolRecognizer)
        maskCanvasOverlayView.isUserInteractionEnabled = false
        maskCanvasOverlayView.backgroundColor = .clear
        sampleLoupe.isHidden = true
        sampleMarker.isHidden = true; sampleMarker.isUserInteractionEnabled = false
        sampleMarker.layer.cornerRadius = 9; sampleMarker.layer.borderWidth = 2
        sampleMarker.layer.borderColor = UIColor.white.cgColor
        sampleMarker.layer.shadowColor = UIColor.black.cgColor; sampleMarker.layer.shadowOpacity = 1
        sampleMarker.layer.shadowRadius = 1; sampleMarker.layer.shadowOffset = .zero
        inspectionCrosshair.isHidden = true; inspectionCrosshair.isUserInteractionEnabled = false
        inspectionCrosshair.accessibilityIdentifier = "inspection.crosshair"
        referenceInspectionCrosshair.isHidden = true; referenceInspectionCrosshair.isUserInteractionEnabled = false
        referenceInspectionCrosshair.accessibilityIdentifier = "inspection.referenceCrosshair"
        for idx in 1...InspectionAnchor.maxCount {
            let badge = UILabel(frame: CGRect(x: 0, y: 0, width: 22, height: 22))
            badge.font = .systemFont(ofSize: 10, weight: .bold)
            badge.textAlignment = .center
            badge.layer.cornerRadius = 11
            badge.layer.masksToBounds = true
            badge.layer.borderWidth = 1.5
            badge.text = "\(idx)"
            badge.isHidden = true
            badge.isUserInteractionEnabled = false
            inspectionPinLabels.append(badge)

            let refBadge = UILabel(frame: CGRect(x: 0, y: 0, width: 22, height: 22))
            refBadge.font = .systemFont(ofSize: 10, weight: .bold)
            refBadge.textAlignment = .center
            refBadge.layer.cornerRadius = 11
            refBadge.layer.masksToBounds = true
            refBadge.layer.borderWidth = 1.5
            refBadge.text = "\(idx)"
            refBadge.isHidden = true
            refBadge.isUserInteractionEnabled = false
            referencePinLabels.append(refBadge)
        }
        for label in [beforeLabel, afterLabel] {
            label.font = .preferredFont(forTextStyle: .caption1)
            label.adjustsFontForContentSizeCategory = false
            label.textColor = .white
            label.backgroundColor = UIColor.black.withAlphaComponent(0.65)
            label.isUserInteractionEnabled = false
            addSubview(label)
        }
        beforeLabel.accessibilityIdentifier = "editor.compare.before"
        afterLabel.accessibilityIdentifier = "editor.compare.after"
        addSubview(divider)
        addSubview(maskCanvasOverlayView)
        focusPointOverlay.isHidden = true
        focusPointOverlay.isUserInteractionEnabled = false
        focusPointOverlay.accessibilityIdentifier = "editor.focusPoint.overlay"
        insertSubview(focusPointOverlay, belowSubview: beforeLabel)
        addSubview(inspectionCrosshair)
        addSubview(referenceInspectionCrosshair)
        inspectionPinLabels.forEach { addSubview($0) }
        referencePinLabels.forEach { addSubview($0) }
        addSubview(sampleMarker); addSubview(sampleLoupe)
        divider.onChange = { [weak self] value in
            guard let self, self.state.enabled, self.state.preferredMode == .wipe else { return }
            self.cancelTargetInput()
            self.cancelMaskToolInput()
            self.state.setSplit(value)
            self.divider.position = self.state.split
            self.result.wipePosition = self.state.split
            self.onViewingChange?(self.state)
            self.layoutOverlays()
        }
        let handleScrollViewport: (PhotoScrollView, PhotoViewport, Bool) -> Void = { [weak self] scroll, value, commitToSwiftUI in
            guard let self, !self.syncingViewport else { return }
            self.cancelTargetInput()
            self.cancelMaskToolInput()
            self.viewport = value
            self.needsViewportApply = false
            self.syncingViewport = true
            (scroll === self.result ? self.reference : self.result).applyViewport(value)
            self.syncingViewport = false
            self.layoutOverlays()
            if commitToSwiftUI {
                self.lastPublishedViewport = value
                self.onViewportChange?(value)
            }
        }
        for scroll in [result, reference] {
            scroll.onGestureCancel = { [weak self] in
                self?.cancelTargetInput()
                self?.cancelMaskToolInput()
            }
            scroll.onInteractiveViewportSync = { [weak scroll] value in
                guard let scroll else { return }
                handleScrollViewport(scroll, value, false)
            }
            scroll.onViewportChange = { [weak scroll] value in
                guard let scroll else { return }
                handleScrollViewport(scroll, value, true)
            }
            scroll.onCanvasTap = { [weak self] in
                guard let self, self.interactionEnabled else { return }
                self.state.togglePreview(isDraft: self.isDraft)
                self.onViewingChange?(self.state)
            }
            scroll.onHoldingChange = { [weak self] holding in
                guard let self else { return }
                if holding && self.interactionEnabled { self.state.beginHolding(isDraft: self.isDraft) }
                else { self.state.endTemporaryViewing() }
                self.onViewingChange?(self.state)
            }
        }
        result.onPreviewSizeChange = { [weak self] edge in self?.onPreviewSizeChange?(edge) }
        result.onDetailRequest = { [weak self] request in self?.onDetailRequest?(request) }
        result.onActualZoomChange = { [weak self] scale, fit in self?.onActualZoomChange?(scale, fit) }
        NotificationCenter.default.addObserver(self, selector: #selector(cancelTemporaryViewing),
                                               name: UIApplication.willResignActiveNotification, object: nil)
    }

    convenience init() { self.init(frame: .zero) }
    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    private struct ConfigureContext {
        let displayState: PhotoViewingState
        let pixels: CGSize
        let referencePixels: CGSize
        let renderedPixels: CGSize
        let sideBySide: Bool
        let wipeActive: Bool
        let compareBeforeNeeded: Bool
        let activeOverlay: InspectionOverlayMode
        let activeSurface: IOSurfaceFrame?
        let activeBeforeSurface: IOSurfaceFrame?
        let resolvedFallbackResultImage: UIImage?
        let resolvedFallbackBeforeImage: UIImage?
        let nextResultImage: UIImage?
        let nextBeforeImage: UIImage?
        let nextAvoidance: CGRect
        let externalViewportChange: Bool
    }

    private static func renderedPixelSize(image: UIImage?, surface: IOSurfaceFrame?) -> CGSize {
        if let image {
            return CGSize(width: image.size.width * image.scale, height: image.size.height * image.scale)
        }
        if let surface {
            return CGSize(width: surface.width, height: surface.height)
        }
        return .zero
    }

    private static func fallbackUIImage(image: UIImage?, surface: IOSurfaceFrame?) -> UIImage? {
        if let image { return image }
        if let surface, let cg = IOSurfaceDisplaySupport.makeCGImage(from: surface) {
            return UIImage(cgImage: cg, scale: 1, orientation: .up)
        }
        return nil
    }

    func configure(image: UIImage?, surface: IOSurfaceFrame? = nil, reference imageBefore: UIImage?, referenceSurface surfaceBefore: IOSurfaceFrame? = nil, label: String,
                   state: PhotoViewingState, viewport: PhotoViewport, displayScale: CGFloat, overlayAvoidanceRect: CGRect = .zero,
                   isDraft: Bool, interactionEnabled: Bool, hslTarget: HSLTargetCanvasInput? = nil,
                   hslTargetPoint: CGPoint? = nil, nativePixelSize: CGSize? = nil, previewSourceSize: CGSize? = nil,
                   previewLongEdgeLimit: Int = PhotoZoomGeometry.defaultPreviewLongEdge,
                   detailOverlay: PhotoDetailOverlay? = nil, detailTiles: [PhotoDetailOverlay] = [],
                   detailBacking: PhotoDetailBacking? = nil, hdr: HDRDisplayImage? = nil,
                   referenceHDR: HDRDisplayImage? = nil, hdrDisplay: HDRDisplayState? = nil,
                   inspectionOverlay: InspectionOverlayMode = .none,
                   inspectionProbeEnabled: Bool = false,
                   inspectionPoint: CGPoint? = nil,
                   inspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = [],
                   localMaskOverlayImage: UIImage? = nil,
                   maskToolInput: MaskCanvasToolInput? = nil,
                   maskRenderState: MaskCanvasRenderOverlayState = .init(),
                   referenceLabel: String? = nil,
                   activeLabel: String? = nil,
                   isReferenceComparison: Bool = false,
                   referenceInspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = [],
                   referenceInspectionPoint: CGPoint? = nil,
                   focusPointProjection: FocusPointProjection? = nil) {
        let externalViewportChange = viewport != self.viewport && viewport != self.lastPublishedViewport
        if self.hslTarget?.scope != hslTarget?.scope || !interactionEnabled || isDraft || externalViewportChange {
            cancelTargetInput()
        }
        if self.maskToolInput?.scope != maskToolInput?.scope || !interactionEnabled || isDraft || externalViewportChange {
            cancelMaskToolInput()
            // 要在 maskToolInput 换掉之前关：reset() 靠旧的那份通知手指已离开，否则「完成」一直等。
            if self.maskToolInput?.scope != maskToolInput?.scope || !interactionEnabled || isDraft {
                maskToolRecognizer.isEnabled = false
            }
        }
        let ctx = buildConfigureContext(
            image: image, surface: surface, imageBefore: imageBefore, surfaceBefore: surfaceBefore,
            state: state, overlayAvoidanceRect: overlayAvoidanceRect, isDraft: isDraft,
            interactionEnabled: interactionEnabled, hslTarget: hslTarget, nativePixelSize: nativePixelSize,
            hdr: hdr, referenceHDR: referenceHDR, inspectionOverlay: inspectionOverlay,
            isReferenceComparison: isReferenceComparison, externalViewportChange: externalViewportChange
        )
        let layoutInputsChanged = applyConfigureState(
            ctx: ctx, imageBefore: imageBefore, surfaceBefore: surfaceBefore,
            viewport: viewport, displayScale: displayScale, isDraft: isDraft,
            interactionEnabled: interactionEnabled, hslTarget: hslTarget, hslTargetPoint: hslTargetPoint,
            nativePixelSize: nativePixelSize, previewSourceSize: previewSourceSize,
            previewLongEdgeLimit: previewLongEdgeLimit, hdr: hdr,
            inspectionProbeEnabled: inspectionProbeEnabled, inspectionPoint: inspectionPoint,
            inspectionAnchors: inspectionAnchors, localMaskOverlayImage: localMaskOverlayImage,
            maskToolInput: maskToolInput, maskRenderState: maskRenderState,
            isReferenceComparison: isReferenceComparison,
            referenceInspectionAnchors: referenceInspectionAnchors,
            referenceInspectionPoint: referenceInspectionPoint,
            focusPointProjection: focusPointProjection
        )
        applyConfigureLayers(
            ctx: ctx, label: label, isDraft: isDraft, detailOverlay: detailOverlay,
            detailTiles: detailTiles, detailBacking: detailBacking, hdr: hdr,
            referenceHDR: referenceHDR, hdrDisplay: hdrDisplay,
            localMaskOverlayImage: localMaskOverlayImage, referenceLabel: referenceLabel,
            activeLabel: activeLabel, isReferenceComparison: isReferenceComparison,
            layoutInputsChanged: layoutInputsChanged
        )
    }

    private func buildConfigureContext(
        image: UIImage?, surface: IOSurfaceFrame?, imageBefore: UIImage?, surfaceBefore: IOSurfaceFrame?,
        state: PhotoViewingState, overlayAvoidanceRect: CGRect, isDraft: Bool, interactionEnabled: Bool,
        hslTarget: HSLTargetCanvasInput?, nativePixelSize: CGSize?, hdr: HDRDisplayImage?,
        referenceHDR: HDRDisplayImage?, inspectionOverlay: InspectionOverlayMode,
        isReferenceComparison: Bool, externalViewportChange: Bool
    ) -> ConfigureContext {
        var displayState = state
        if interactionEnabled && !isDraft && hslTarget != nil { displayState.endTemporaryViewing() }
        if !isReferenceComparison && imageBefore == nil && surfaceBefore == nil {
            displayState.enabled = false
            displayState.endTemporaryViewing()
        }
        let renderedPixels = Self.renderedPixelSize(image: image, surface: surface)
        let pixels = nativePixelSize ?? renderedPixels
        let referenceRenderedPixels = Self.renderedPixelSize(image: imageBefore, surface: surfaceBefore)
        let referencePixels = (isReferenceComparison && referenceRenderedPixels != .zero) ? referenceRenderedPixels : pixels
        let sideBySide = displayState.enabled && displayState.preferredMode == .sideBySide && !isDraft
        let wipeActive = displayState.enabled && displayState.preferredMode == .wipe && !isDraft
        let compareBeforeNeeded = wipeActive || sideBySide || displayState.holdingBefore
        let activeOverlay: InspectionOverlayMode = isDraft ? .none : inspectionOverlay
        let activeSurface = (activeOverlay == .none && hdr == nil) ? (displayState.holdingBefore ? surfaceBefore : surface) : nil
        let activeBeforeSurface = (activeOverlay == .none && referenceHDR == nil && compareBeforeNeeded) ? surfaceBefore : nil
        let resolvedFallbackResultImage = Self.fallbackUIImage(image: image, surface: surface)
        let resolvedFallbackBeforeImage = Self.fallbackUIImage(image: imageBefore, surface: surfaceBefore)
        let rawResultImage: UIImage? = activeSurface == nil ? (displayState.holdingBefore ? resolvedFallbackBeforeImage : resolvedFallbackResultImage) : nil
        unmaskedSampleImage = rawResultImage ?? resolvedFallbackResultImage
        referenceSampleImage = resolvedFallbackBeforeImage
        let nextResultImage = activeSurface != nil ? nil : displayImage(
            for: rawResultImage, hdr: displayState.holdingBefore ? referenceHDR : hdr,
            overlay: activeOverlay, slot: "result"
        ) { [weak self] updated in
            guard let self, self.result.imageView.image !== updated else { return }
            self.result.imageView.image = updated
        }
        let nextBeforeImage: UIImage?
        if compareBeforeNeeded && activeBeforeSurface == nil {
            nextBeforeImage = displayImage(
                for: resolvedFallbackBeforeImage, hdr: referenceHDR, overlay: activeOverlay, slot: "before"
            ) { [weak self] updated in
                guard let self else { return }
                if self.reference.imageView.image !== updated { self.reference.imageView.image = updated }
                if self.state.enabled && self.state.preferredMode == .wipe && !self.isDraft {
                    self.result.comparisonImage = updated
                }
            }
        } else {
            overlayTokens["before"] = (overlayTokens["before"] ?? 0) &+ 1
            lastOverlayImages.removeValue(forKey: "before")
            nextBeforeImage = activeBeforeSurface != nil ? nil : resolvedFallbackBeforeImage
        }
        let nextAvoidance = displayState.enabled && !displayState.previewOnly && !isDraft ? overlayAvoidanceRect : .zero
        return ConfigureContext(
            displayState: displayState, pixels: pixels, referencePixels: referencePixels,
            renderedPixels: renderedPixels, sideBySide: sideBySide, wipeActive: wipeActive,
            compareBeforeNeeded: compareBeforeNeeded, activeOverlay: activeOverlay,
            activeSurface: activeSurface, activeBeforeSurface: activeBeforeSurface,
            resolvedFallbackResultImage: resolvedFallbackResultImage,
            resolvedFallbackBeforeImage: resolvedFallbackBeforeImage,
            nextResultImage: nextResultImage, nextBeforeImage: nextBeforeImage,
            nextAvoidance: nextAvoidance, externalViewportChange: externalViewportChange
        )
    }

    private func applyConfigureState(
        ctx: ConfigureContext, imageBefore: UIImage?, surfaceBefore: IOSurfaceFrame?,
        viewport: PhotoViewport, displayScale: CGFloat, isDraft: Bool, interactionEnabled: Bool,
        hslTarget: HSLTargetCanvasInput?, hslTargetPoint: CGPoint?, nativePixelSize: CGSize?,
        previewSourceSize: CGSize?, previewLongEdgeLimit: Int, hdr: HDRDisplayImage?,
        inspectionProbeEnabled: Bool, inspectionPoint: CGPoint?,
        inspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)],
        localMaskOverlayImage: UIImage?, maskToolInput: MaskCanvasToolInput?,
        maskRenderState: MaskCanvasRenderOverlayState, isReferenceComparison: Bool,
        referenceInspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)],
        referenceInspectionPoint: CGPoint?, focusPointProjection: FocusPointProjection?
    ) -> Bool {
        let anchorsChanged = self.inspectionAnchors.count != inspectionAnchors.count ||
            zip(self.inspectionAnchors, inspectionAnchors).contains { $0.0 != $1.0 || $0.1 != $1.1 || $0.2 != $1.2 }
        let refAnchorsChanged = self.referenceInspectionAnchors.count != referenceInspectionAnchors.count ||
            zip(self.referenceInspectionAnchors, referenceInspectionAnchors).contains { $0.0 != $1.0 || $0.1 != $1.1 || $0.2 != $1.2 }
        let viewportInputsChanged = ctx.externalViewportChange
            || result.pixels != ctx.pixels || reference.pixels != ctx.referencePixels
            || self.isReferenceComparison != isReferenceComparison
            || result.displayScale != displayScale || result.photoMargin != ctx.displayState.photoMargin
            || lastLayoutSide != ctx.sideBySide
        let layoutInputsChanged = viewportInputsChanged
            || self.state != ctx.displayState || self.isDraft != isDraft
            || self.overlayAvoidanceRect != ctx.nextAvoidance || self.hslTargetPoint != hslTargetPoint
            || self.inspectionOverlay != ctx.activeOverlay || self.inspectionProbeEnabled != inspectionProbeEnabled
            || self.inspectionPoint != inspectionPoint || self.referenceInspectionPoint != referenceInspectionPoint
            || anchorsChanged || refAnchorsChanged || self.focusPointProjection != focusPointProjection
            || self.maskRenderState != maskRenderState || self.localMaskOverlayImage !== localMaskOverlayImage
            || result.imageView.image !== ctx.nextResultImage || reference.imageView.image !== ctx.nextBeforeImage
            || (ctx.wipeActive && result.comparisonImage !== ctx.nextBeforeImage)
            || (!ctx.wipeActive && result.comparisonImage != nil)
        if viewportInputsChanged { needsViewportApply = true }
        self.hslTarget = interactionEnabled && !isDraft ? hslTarget : nil
        self.hslTargetPoint = hslTargetPoint
        targetRecognizer.isEnabled = self.hslTarget != nil
        self.maskToolInput = interactionEnabled && !isDraft ? maskToolInput : nil
        self.maskRenderState = maskRenderState
        self.localMaskOverlayImage = ctx.displayState.holdingBefore ? nil : localMaskOverlayImage
        maskToolRecognizer.touchSlop = self.maskToolInput?.touchSlop ?? 5.0
        maskToolRecognizer.allowsHoldCommit = self.maskToolInput?.allowsHoldCommit ?? true
        maskToolRecognizer.onTracking = { [weak self] in self?.maskToolInput?.tracking?($0) }
        maskToolRecognizer.isEnabled = self.maskToolInput != nil
        self.inspectionOverlay = ctx.activeOverlay
        self.inspectionProbeEnabled = inspectionProbeEnabled && interactionEnabled && !isDraft
            && self.hslTarget == nil && self.maskToolInput == nil && ctx.activeOverlay != .neutralGray50
        self.inspectionPoint = inspectionPoint
        self.referenceInspectionPoint = referenceInspectionPoint
        self.inspectionAnchors = inspectionAnchors
        self.referenceInspectionAnchors = referenceInspectionAnchors
        self.focusPointProjection = focusPointProjection
        self.isReferenceComparison = isReferenceComparison
        inspectionRecognizer.isEnabled = self.inspectionProbeEnabled
        self.state = ctx.displayState
        self.overlayAvoidanceRect = ctx.nextAvoidance
        if ctx.externalViewportChange || self.lastPublishedViewport == nil {
            self.viewport = viewport
            self.lastPublishedViewport = viewport
        }
        self.isDraft = isDraft
        self.interactionEnabled = interactionEnabled
        result.previewNativeSize = previewSourceSize ?? (hdr == nil ? nil : nativePixelSize)
        result.previewLongEdgeLimit = previewLongEdgeLimit
        result.pixels = ctx.pixels
        reference.pixels = ctx.referencePixels
        result.isReferenceComparison = isReferenceComparison
        reference.isReferenceComparison = isReferenceComparison
        for scroll in [result, reference] {
            scroll.displayScale = displayScale
            scroll.photoMargin = ctx.displayState.photoMargin
            let toolTargetActive = self.hslTarget != nil || self.inspectionProbeEnabled || self.maskToolInput != nil
            scroll.targetMode = toolTargetActive
            scroll.canvasActionsEnabled = interactionEnabled && !isDraft && !toolTargetActive
            scroll.holdEnabled = interactionEnabled && !isDraft && !ctx.displayState.enabled
                && !isReferenceComparison && (imageBefore != nil || surfaceBefore != nil) && !toolTargetActive
            scroll.previewOnly = ctx.displayState.previewOnly
            scroll.refreshAccessibilityActionsIfNeeded()
        }
        return layoutInputsChanged
    }

    private func applyConfigureLayers(
        ctx: ConfigureContext, label: String, isDraft: Bool, detailOverlay: PhotoDetailOverlay?,
        detailTiles: [PhotoDetailOverlay], detailBacking: PhotoDetailBacking?, hdr: HDRDisplayImage?,
        referenceHDR: HDRDisplayImage?, hdrDisplay: HDRDisplayState?, localMaskOverlayImage: UIImage?,
        referenceLabel: String?, activeLabel: String?, isReferenceComparison: Bool,
        layoutInputsChanged: Bool
    ) {
        let activeBacking = (isDraft || hdr != nil) ? nil : detailBacking
        let backingEdge = activeBacking.map { Int(max($0.pixelSize.width, $0.pixelSize.height).rounded()) } ?? 0
        let beforeBackingEdge = (activeBacking?.beforeCGImage != nil) ? backingEdge : 0
        let afterBaseEdge = max(Int(max(ctx.renderedPixels.width, ctx.renderedPixels.height).rounded()), backingEdge)
        let beforeBaseEdge: Int = if let imageBefore = ctx.resolvedFallbackBeforeImage {
            max(Int(max(imageBefore.size.width * imageBefore.scale, imageBefore.size.height * imageBefore.scale).rounded()), beforeBackingEdge)
        } else { afterBaseEdge }
        result.baseLongEdge = ctx.displayState.holdingBefore ? beforeBaseEdge : afterBaseEdge
        reference.baseLongEdge = beforeBaseEdge
        let maxDetailEdge = hdr == nil ? 2048 : 1280
        result.maxDetailLongEdge = maxDetailEdge
        reference.maxDetailLongEdge = maxDetailEdge
        result.setLocalMaskOverlay(ctx.displayState.holdingBefore ? nil : localMaskOverlayImage)
        let resultUsingMetalSurface = result.setSDRSurface(ctx.activeSurface, beforeSurface: ctx.wipeActive ? ctx.activeBeforeSurface : nil)
        let effectiveResultImage: UIImage? = resultUsingMetalSurface.after ? nil : (ctx.nextResultImage ?? ctx.resolvedFallbackResultImage)
        if result.imageView.image !== effectiveResultImage { result.imageView.image = effectiveResultImage }
        let nextComparison: UIImage? = (ctx.wipeActive && !resultUsingMetalSurface.before) ? (ctx.nextBeforeImage ?? ctx.resolvedFallbackBeforeImage) : nil
        if result.comparisonImage !== nextComparison { result.comparisonImage = nextComparison }
        if abs(result.wipePosition - ctx.displayState.split) > 1e-6 { result.wipePosition = ctx.displayState.split }
        result.setHDR(ctx.activeOverlay == .none ? (ctx.displayState.holdingBefore ? referenceHDR : hdr) : nil,
                      before: ctx.activeOverlay == .none && ctx.wipeActive ? referenceHDR : nil, state: hdrDisplay)
        let activeTiles = isDraft ? [] : detailTiles
        let useTiledSDR = !activeTiles.isEmpty && hdr == nil
        let activeDetail = (isDraft || useTiledSDR) ? nil : detailOverlay
        let afterDetailImage = activeDetail?.cgImage.flatMap { cg in
            result.resolveOverlayCG(cg, overlay: ctx.activeOverlay, slot: "detailAfter") { [weak self] updated in
                self?.result.detailImageView.image = UIImage(cgImage: updated, scale: 1, orientation: .up)
            }.map { UIImage(cgImage: $0, scale: 1, orientation: .up) }
        }
        let beforeDetailImage = ctx.compareBeforeNeeded ? activeDetail?.beforeCGImage.flatMap { cg in
            result.resolveOverlayCG(cg, overlay: ctx.activeOverlay, slot: "detailBefore") { [weak self] updated in
                guard let self else { return }
                let ui = UIImage(cgImage: updated, scale: 1, orientation: .up)
                if self.state.enabled && self.state.preferredMode == .wipe && !self.isDraft { self.result.beforeDetailImageView.image = ui }
                if self.state.enabled && self.state.preferredMode == .sideBySide && !self.isDraft { self.reference.detailImageView.image = ui }
            }.map { UIImage(cgImage: $0, scale: 1, orientation: .up) }
        } : nil
        let effectiveBeforeDetailImage = isReferenceComparison ? nil : beforeDetailImage
        let effectiveBeforeHDRDetail = isReferenceComparison ? nil : activeDetail?.beforeHDR
        result.setDetailBacking(activeBacking, showBefore: ctx.displayState.holdingBefore, wipeBefore: !isReferenceComparison && ctx.wipeActive, overlay: ctx.activeOverlay)
        result.setDetailTiles(useTiledSDR ? activeTiles : [], showBefore: ctx.displayState.holdingBefore, wipeBefore: !isReferenceComparison && ctx.wipeActive, overlay: ctx.activeOverlay)
        result.setDetail(image: ctx.displayState.holdingBefore ? effectiveBeforeDetailImage : afterDetailImage,
                         hdr: ctx.activeOverlay == .none ? (ctx.displayState.holdingBefore ? effectiveBeforeHDRDetail : activeDetail?.hdr) : nil,
                         beforeImage: (!isReferenceComparison && ctx.wipeActive) ? effectiveBeforeDetailImage : nil,
                         beforeHDR: (!isReferenceComparison && ctx.activeOverlay == .none && ctx.wipeActive) ? effectiveBeforeHDRDetail : nil,
                         normalizedRect: activeDetail?.normalizedRect, state: hdrDisplay)
        let resolvedRefLabel = referenceLabel ?? L10n.text("调整前")
        let resolvedActiveLabel = activeLabel ?? label
        let nextResultLabel = ctx.displayState.holdingBefore ? resolvedRefLabel : resolvedActiveLabel
        if result.accessibilityLabel != nextResultLabel { result.accessibilityLabel = nextResultLabel }
        let refUsingSurface = reference.setSDRSurface(ctx.sideBySide ? ctx.activeBeforeSurface : nil, beforeSurface: nil)
        let effectiveRefImage: UIImage? = refUsingSurface.after ? nil : (ctx.nextBeforeImage ?? (ctx.sideBySide ? ctx.resolvedFallbackBeforeImage : nil))
        if reference.imageView.image !== effectiveRefImage { reference.imageView.image = effectiveRefImage }
        reference.setHDR(ctx.activeOverlay == .none ? referenceHDR : nil, before: nil, state: hdrDisplay)
        reference.setDetailBacking(!isReferenceComparison && ctx.sideBySide ? activeBacking : nil, showBefore: true, wipeBefore: false, overlay: ctx.activeOverlay)
        reference.setDetailTiles(!isReferenceComparison && useTiledSDR && ctx.sideBySide ? activeTiles : [], showBefore: true, wipeBefore: false, overlay: ctx.activeOverlay)
        reference.setDetail(image: !isReferenceComparison && ctx.sideBySide ? effectiveBeforeDetailImage : nil,
                            hdr: ctx.activeOverlay == .none && !isReferenceComparison && ctx.sideBySide ? effectiveBeforeHDRDetail : nil,
                            beforeImage: nil, beforeHDR: nil,
                            normalizedRect: !isReferenceComparison && ctx.sideBySide ? activeDetail?.normalizedRect : nil,
                            state: hdrDisplay)
        reference.accessibilityLabel = resolvedRefLabel
        reference.accessibilityIdentifier = "editor.photo.before"
        reference.isHidden = !ctx.sideBySide
        beforeLabel.text = resolvedRefLabel
        afterLabel.text = resolvedActiveLabel
        divider.accessibilityLabel = L10n.text("分割位置")
        divider.position = ctx.displayState.split
        if ctx.displayState.previewOnly && window != nil { becomeFirstResponder() }
        if layoutInputsChanged || bounds.size != lastLayoutBounds || lastLayoutSide != ctx.sideBySide { setNeedsLayout() }
        result.reportDetailRequestIfNeeded()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        let side = state.enabled && state.preferredMode == .sideBySide && !isDraft
        let boundsChanged = lastLayoutBounds != bounds.size
        let sideChanged = lastLayoutSide != side
        lastLayoutBounds = bounds.size
        lastLayoutSide = side
        if boundsChanged || sideChanged, maskToolInput?.coversCanvas == true {
            cancelMaskToolInput()
            // 还没移动的手指也作废：它的起点是旧画布上的位置。
            maskToolRecognizer.isEnabled = false
            maskToolRecognizer.isEnabled = true
        }
        let layout = PhotoComparisonLayout(size: bounds.size, enabled: side)
        syncingViewport = true
        let refFrame = CGRect(origin: .zero, size: layout.paneSize)
        if reference.frame != refFrame {
            reference.frame = refFrame
        }
        let resFrame = side ? CGRect(origin: CGPoint(x: layout.horizontal ? layout.paneSize.width : 0,
                                                     y: layout.horizontal ? 0 : layout.paneSize.height), size: layout.paneSize) : bounds
        if result.frame != resFrame {
            result.frame = resFrame
        }
        for scroll in [result, reference] where !scroll.isHidden {
            if boundsChanged || sideChanged || needsViewportApply {
                scroll.setNeedsLayout()
                scroll.layoutIfNeeded()
            }
            let gestureActive = scroll.isTracking || scroll.isDragging || scroll.isZooming || scroll.isDecelerating
            if (boundsChanged || sideChanged || needsViewportApply) && !gestureActive {
                scroll.applyViewport(viewport)
            }
        }
        if !result.isTracking && !result.isDragging && !result.isZooming && !result.isDecelerating &&
           !reference.isTracking && !reference.isDragging && !reference.isZooming && !reference.isDecelerating {
            needsViewportApply = false
        }
        syncingViewport = false
        layoutOverlays()
    }


    func place(_ label: UILabel, in rect: CGRect, trailing: Bool, avoiding exclusion: CGRect = .zero) {
        guard !rect.isEmpty else { label.frame = .zero; return }
        let preferred = UIFont.preferredFont(forTextStyle: .caption1, compatibleWith: traitCollection)
        let pointSize = min(17, max(13, preferred.pointSize))
        var font = preferred.withSize(pointSize)
        let text = label.text ?? ""
        let naturalWidth = text.size(withAttributes: [.font: font]).width
        if naturalWidth > max(0, rect.width - 8), naturalWidth > 0 {
            font = font.withSize(max(13, pointSize * max(0, rect.width - 8) / naturalWidth))
        }
        label.font = font
        let size = text.size(withAttributes: [.font: font])
        let width = min(rect.width, ceil(size.width) + 8)
        let height = min(rect.height, ceil(font.lineHeight) + 4)
        label.frame = CGRect(x: trailing ? rect.maxX - width : rect.minX,
                             y: rect.maxY - height, width: width, height: height)
        if !exclusion.isEmpty && label.frame.intersects(exclusion) {
            let above = label.frame.offsetBy(dx: 0, dy: exclusion.minY - label.frame.maxY)
            let leading = label.frame.offsetBy(dx: exclusion.minX - label.frame.maxX, dy: 0)
            if rect.contains(above) { label.frame = above }
            else if rect.contains(leading) { label.frame = leading }
        }
        label.textAlignment = .center
        label.clipsToBounds = true
    }

    @objc private func cancelTemporaryViewing() {
        cancelTargetInput()
        cancelMaskToolInput()
        result.cancelCanvasGestures()
        reference.cancelCanvasGestures()
        state.endTemporaryViewing()
        onViewingChange?(state)
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if let touchMonitor { touchMonitor.view?.removeGestureRecognizer(touchMonitor) }
        touchMonitor = nil
        if let window {
            let monitor = PhotoTouchMonitor()
            monitor.onMultipleTouches = { [weak self] in self?.cancelTemporaryViewing() }
            window.addGestureRecognizer(monitor)
            touchMonitor = monitor
        } else { cancelTemporaryViewing() }
    }


    override var canBecomeFirstResponder: Bool { true }
    override var keyCommands: [UIKeyCommand]? {
        if hslTarget != nil {
            return [UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(cancelTargetKey)),
                    UIKeyCommand(input: UIKeyCommand.inputUpArrow, modifierFlags: [], action: #selector(increaseTargetKey)),
                    UIKeyCommand(input: UIKeyCommand.inputDownArrow, modifierFlags: [], action: #selector(decreaseTargetKey))]
        }
        return state.previewOnly ? [UIKeyCommand(input: UIKeyCommand.inputEscape, modifierFlags: [], action: #selector(exitPreview))] : nil
    }
    @objc private func cancelTargetKey() { cancelTargetInput() }
    @objc private func increaseTargetKey() { if targetOrigin == nil { hslTarget?.key(1) } }
    @objc private func decreaseTargetKey() { if targetOrigin == nil { hslTarget?.key(-1) } }
    @objc private func exitPreview() {
        if state.previewOnly { state.togglePreview(isDraft: false); onViewingChange?(state) }
    }
}
