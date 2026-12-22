import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import SwiftUI
import UIKit

final class PhotoScrollView: UIScrollView, UIScrollViewDelegate, UIGestureRecognizerDelegate {
    let imageView = UIImageView()
    let localMaskOverlayView = UIImageView()
    let detailBackingLayer = CALayer()
    let detailTileContainer = UIView()
    let detailImageView = UIImageView()
    let beforeImageView = UIImageView()
    let beforeDetailBackingLayer = CALayer()
    let beforeDetailTileContainer = UIView()
    let beforeDetailImageView = UIImageView()
    let wipeMaskLayer = CAShapeLayer()
    var hdrHost: UIHostingController<HDRCanvas>?
    var beforeHDRHost: UIHostingController<HDRCanvas>?
    var detailHDRHost: UIHostingController<HDRCanvas>?
    var beforeDetailHDRHost: UIHostingController<HDRCanvas>?
    var sdrSurfaceView: SDRSurfaceUIContainerView?
    var beforeSDRSurfaceView: SDRSurfaceUIContainerView?
    var afterBackingCGImage: CGImage?
    var beforeBackingCGImage: CGImage?
    var lastDetailInputs: (
        afterCG: CGImage?,
        beforeCG: CGImage?,
        hdrID: ObjectIdentifier?,
        beforeHDRID: ObjectIdentifier?,
        normalizedRect: CGRect?,
        state: HDRDisplayState?
    )?
    private var lastAccessibilitySignature: (Bool, Bool, Bool)?
    var afterTileLayers: [PhotoDetailTileKey: (layer: CALayer, normalizedRect: CGRect, cgImage: CGImage)] = [:]
    var beforeTileLayers: [PhotoDetailTileKey: (layer: CALayer, normalizedRect: CGRect, cgImage: CGImage)] = [:]
    var detailOverlayTokens: [String: UInt64] = [:]
    var lastDetailOverlayCG: [String: (mode: InspectionOverlayMode, cg: CGImage)] = [:]

    var comparisonImage: UIImage? {
        didSet {
            if comparisonImage !== oldValue {
                beforeImageView.image = comparisonImage
                updateWipe()
            }
        }
    }
    var wipePosition: CGFloat = 0.5 {
        didSet {
            if abs(wipePosition - oldValue) > 1e-6 {
                updateWipe()
            }
        }
    }
    var pixels = CGSize.zero
    var previewNativeSize: CGSize?
    var previewLongEdgeLimit = PhotoZoomGeometry.defaultPreviewLongEdge
    var baseLongEdge = 0
    var maxDetailLongEdge = 2048
    var displayScale: CGFloat = 1
    var photoMargin = true
    var isReferenceComparison = false
    var canvasActionsEnabled = true
    var holdEnabled = true
    var previewOnly = false
    var detailNormalizedRect: CGRect?
    private var previousSize = CGSize.zero
    private var previousPixels = CGSize.zero
    private var previousDisplayScale: CGFloat = 0
    private var previousMargin = true
    private var updatingGeometry = false
    private var geometry: PhotoZoomGeometry?
    private var sharedViewport = PhotoViewport()
    private let doubleTap = UITapGestureRecognizer()
    var targetMode = false { didSet {
        panGestureRecognizer.minimumNumberOfTouches = targetMode ? 2 : 1
        doubleTap.isEnabled = !targetMode
    } }
    var onGestureCancel: (() -> Void)?
    private let singleTap = UITapGestureRecognizer()
    private let holding = PhotoHoldRecognizer()
    var onPreviewSizeChange: ((Int) -> Void)?
    var onDetailRequest: ((PhotoDetailRequest?) -> Void)?
    var onInteractiveViewportSync: ((PhotoViewport) -> Void)?
    var onViewportChange: ((PhotoViewport) -> Void)?
    var onActualZoomChange: ((CGFloat, CGFloat) -> Void)?
    var onCanvasTap: (() -> Void)?
    var onHoldingChange: ((Bool) -> Void)?
    private var reportedEdge: Int?
    private var lastDetailRequest: PhotoDetailRequest?
    private var lastReportedActualZoom: (scale: CGFloat, fit: CGFloat)?

    private var isGestureActive: Bool {
        isTracking || isDragging || isZooming || isDecelerating
    }

    init() {
        super.init(frame: .zero)
        delegate = self
        showsHorizontalScrollIndicator = false
        showsVerticalScrollIndicator = false
        contentInsetAdjustmentBehavior = .never
        bounces = false
        bouncesZoom = false
        imageView.contentMode = .scaleToFill
        imageView.layer.minificationFilter = .trilinear
        beforeImageView.contentMode = .scaleToFill
        beforeImageView.layer.minificationFilter = .trilinear
        for backingLayer in [detailBackingLayer, beforeDetailBackingLayer] {
            backingLayer.contentsGravity = .resize
            backingLayer.minificationFilter = .trilinear
            backingLayer.magnificationFilter = .linear
            backingLayer.isOpaque = true
            backingLayer.edgeAntialiasingMask = []
            backingLayer.isHidden = true
        }
        detailTileContainer.isUserInteractionEnabled = false
        detailTileContainer.clipsToBounds = true
        detailTileContainer.isHidden = true
        detailImageView.contentMode = .scaleToFill
        detailImageView.clipsToBounds = true
        detailImageView.isHidden = true
        beforeDetailTileContainer.isUserInteractionEnabled = false
        beforeDetailTileContainer.clipsToBounds = true
        beforeDetailTileContainer.isHidden = true
        beforeDetailImageView.contentMode = .scaleToFill
        beforeDetailImageView.clipsToBounds = true
        beforeDetailImageView.isHidden = true
        beforeImageView.layer.addSublayer(beforeDetailBackingLayer)
        beforeImageView.addSubview(beforeDetailTileContainer)
        beforeImageView.addSubview(beforeDetailImageView)
        imageView.layer.addSublayer(detailBackingLayer)
        imageView.addSubview(detailTileContainer)
        imageView.addSubview(detailImageView)
        localMaskOverlayView.contentMode = .scaleToFill
        localMaskOverlayView.isUserInteractionEnabled = false
        localMaskOverlayView.isHidden = true
        imageView.addSubview(localMaskOverlayView)
        imageView.addSubview(beforeImageView)
        addSubview(imageView)
        doubleTap.addTarget(self, action: #selector(toggleZoom(_:)))
        doubleTap.numberOfTapsRequired = 2
        addGestureRecognizer(doubleTap)
        singleTap.addTarget(self, action: #selector(tapCanvas))
        singleTap.require(toFail: doubleTap)
        singleTap.require(toFail: holding)
        singleTap.require(toFail: panGestureRecognizer)
        addGestureRecognizer(singleTap)
        holding.addTarget(self, action: #selector(holdCanvas(_:)))
        holding.delegate = self
        holding.numberOfTouchesRequired = 1
        addGestureRecognizer(holding)
        isAccessibilityElement = true
        accessibilityIdentifier = "editor.photo"
        accessibilityTraits = [.image, .adjustable]
        refreshAccessibilityActionsIfNeeded()
    }

    func refreshAccessibilityActionsIfNeeded() {
        let signature = (canvasActionsEnabled, holdEnabled, previewOnly)
        if let prev = lastAccessibilitySignature, prev == signature {
            return
        }
        lastAccessibilitySignature = signature
        refreshAccessibilityActions()
    }

    func refreshAccessibilityActions() {
        var actions = [UIAccessibilityCustomAction(name: "100%", target: self, selector: #selector(showActualPixels)),
                       UIAccessibilityCustomAction(name: L10n.text("适合窗口"), target: self, selector: #selector(showFit))]
        if canvasActionsEnabled {
            actions.append(UIAccessibilityCustomAction(name: L10n.text(previewOnly ? "退出纯预览" : "进入纯预览"), target: self, selector: #selector(accessibilityPreview)))
        }
        if holdEnabled {
            actions.append(UIAccessibilityCustomAction(name: L10n.text("查看调整前"), target: self, selector: #selector(accessibilityBefore)))
            actions.append(UIAccessibilityCustomAction(name: L10n.text("返回调整后"), target: self, selector: #selector(accessibilityAfter)))
        }
        accessibilityCustomActions = actions
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) has not been implemented") }

    override func layoutSubviews() {
        super.layoutSubviews()
        guard bounds.width > 0, bounds.height > 0, pixels.width > 0, pixels.height > 0 else { return }
        guard previousSize != bounds.size || previousPixels != pixels || previousDisplayScale != displayScale || previousMargin != photoMargin || geometry == nil else {
            if !isGestureActive {
                updateWipe()
            } else {
                updateDetailLayout()
            }
            return
        }
        let saved = sharedViewport
        updatingGeometry = true
        let next = PhotoZoomGeometry(pixels: pixels, viewport: bounds.size, displayScale: displayScale, margin: photoMargin ? PhotoZoomGeometry.defaultMargin : 0)
        geometry = next
        previousSize = bounds.size
        previousPixels = pixels
        previousDisplayScale = displayScale
        previousMargin = photoMargin
        setZoomScale(1, animated: false)
        imageView.frame = CGRect(origin: .zero, size: next.imageSize)
        contentSize = next.imageSize
        maximumZoomScale = next.maximumScale
        minimumZoomScale = next.minimumScale
        updatingGeometry = false
        applyViewport(saved)
    }

    func applyViewport(_ viewport: PhotoViewport) {
        guard let geometry else { sharedViewport = viewport; return }
        updatingGeometry = true
        sharedViewport = viewport
        let scale = viewport.scale(in: geometry)
        setZoomScale(scale, animated: false)
        centerImage()
        let offset = CGPoint(x: viewport.focus.x * geometry.imageSize.width * scale - bounds.width / 2,
                             y: viewport.focus.y * geometry.imageSize.height * scale - bounds.height / 2)
        setContentOffset(constrainedOffset(offset), animated: false)
        updateWipe()
        updateAccessibilityValue()
        updatingGeometry = false
        reportActualZoom()
        reportPreviewSize()
        reportDetailRequest()
    }

    func visiblePhotoRect(in view: UIView) -> CGRect { imageView.convert(imageView.bounds, to: view).intersection(convert(bounds, to: view)) }
    func viewForZooming(in scrollView: UIScrollView) -> UIView? { imageView }
    func scrollViewDidScroll(_ scrollView: UIScrollView) {
        publishViewport()
        reportDetailRequest()
    }
    func scrollViewDidZoom(_ scrollView: UIScrollView) {
        centerImage()
        if !isZooming || UIAccessibility.isVoiceOverRunning {
            updateAccessibilityValue()
        }
        reportPreviewSize()
        publishViewport()
        reportDetailRequest()
    }
    func scrollViewDidEndDragging(_ scrollView: UIScrollView, willDecelerate decelerate: Bool) {
        if !decelerate {
            publishViewport(forceCommit: true)
            updateAccessibilityValue()
        }
    }
    func scrollViewDidEndDecelerating(_ scrollView: UIScrollView) {
        publishViewport(forceCommit: true)
        updateAccessibilityValue()
    }
    func scrollViewDidEndZooming(_ scrollView: UIScrollView, with view: UIView?, atScale scale: CGFloat) {
        if !isDragging && !isDecelerating {
            publishViewport(forceCommit: true)
        }
        updateAccessibilityValue()
    }
    func scrollViewWillBeginDragging(_ scrollView: UIScrollView) { cancelCanvasGestures() }
    func scrollViewWillBeginZooming(_ scrollView: UIScrollView, with view: UIView?) { cancelCanvasGestures() }

    private func publishViewport(forceCommit: Bool = false) {
        guard !updatingGeometry, previousSize == bounds.size, let geometry, geometry.fitScale > 0, zoomScale > 0 else { return }
        sharedViewport = PhotoViewport(relativeScale: zoomScale / geometry.fitScale,
                                      focus: CGPoint(x: (contentOffset.x + bounds.width / 2) / (geometry.imageSize.width * zoomScale),
                                                     y: (contentOffset.y + bounds.height / 2) / (geometry.imageSize.height * zoomScale)))
        if forceCommit || !isGestureActive {
            onViewportChange?(sharedViewport)
        } else {
            onInteractiveViewportSync?(sharedViewport)
        }
        reportActualZoom()
    }

    private func reportActualZoom() {
        guard let geometry, geometry.fitScale > 0, zoomScale.isFinite, zoomScale > 0 else { return }
        if let prev = lastReportedActualZoom,
           abs(prev.scale - zoomScale) < 0.001,
           abs(prev.fit - geometry.fitScale) < 0.001 {
            return
        }
        lastReportedActualZoom = (zoomScale, geometry.fitScale)
        let currentZoom = zoomScale
        let currentFit = geometry.fitScale
        DispatchQueue.main.async { [weak self] in
            self?.onActualZoomChange?(currentZoom, currentFit)
        }
    }

    private func updateWipe() {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }

        if comparisonImage != nil {
            beforeImageView.contentMode = isReferenceComparison ? .scaleAspectFit : .scaleToFill
            beforeImageView.backgroundColor = isReferenceComparison ? .black : .clear
            beforeImageView.frame = imageView.bounds
            beforeImageView.isHidden = false
            let maskRect = CGRect(x: 0, y: 0, width: imageView.bounds.width * wipePosition, height: imageView.bounds.height)
            if beforeImageView.layer.mask !== wipeMaskLayer {
                beforeImageView.layer.mask = wipeMaskLayer
            }
            wipeMaskLayer.frame = beforeImageView.bounds
            wipeMaskLayer.path = CGPath(rect: maskRect, transform: nil)
        } else {
            beforeImageView.isHidden = true
            if beforeImageView.layer.mask != nil {
                beforeImageView.layer.mask = nil
            }
        }
        updateDetailLayout()
    }

    func updateDetailLayout() {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }

        let bounds = imageView.bounds
        detailBackingLayer.frame = bounds
        if localMaskOverlayView.frame != bounds {
            localMaskOverlayView.frame = bounds
        }
        beforeDetailBackingLayer.frame = beforeImageView.bounds
        if detailTileContainer.frame != bounds {
            detailTileContainer.frame = bounds
        }
        if beforeDetailTileContainer.frame != beforeImageView.bounds {
            beforeDetailTileContainer.frame = beforeImageView.bounds
        }
        if bounds.width > 0, bounds.height > 0 {
            for (_, entry) in afterTileLayers {
                let rect = entry.normalizedRect
                let frame = CGRect(
                    x: rect.minX * bounds.width,
                    y: rect.minY * bounds.height,
                    width: rect.width * bounds.width,
                    height: rect.height * bounds.height
                )
                if entry.layer.frame != frame { entry.layer.frame = frame }
            }
            let bBounds = beforeImageView.bounds
            if bBounds.width > 0, bBounds.height > 0 {
                for (_, entry) in beforeTileLayers {
                    let rect = entry.normalizedRect
                    let frame = CGRect(
                        x: rect.minX * bBounds.width,
                        y: rect.minY * bBounds.height,
                        width: rect.width * bBounds.width,
                        height: rect.height * bBounds.height
                    )
                    if entry.layer.frame != frame { entry.layer.frame = frame }
                }
            }
        }
        detailTileContainer.isHidden = afterTileLayers.isEmpty
        beforeDetailTileContainer.isHidden = beforeImageView.isHidden || beforeTileLayers.isEmpty

        guard let rect = detailNormalizedRect,
              rect.width > 0, rect.height > 0,
              bounds.width > 0, bounds.height > 0 else {
            detailImageView.isHidden = true
            beforeDetailImageView.isHidden = true
            return
        }
        let frame = CGRect(
            x: rect.minX * bounds.width,
            y: rect.minY * bounds.height,
            width: rect.width * bounds.width,
            height: rect.height * bounds.height
        )
        detailImageView.frame = frame
        detailHDRHost?.view.frame = detailImageView.bounds
        detailImageView.isHidden = detailImageView.image == nil && detailHDRHost == nil
        if !beforeImageView.isHidden {
            beforeDetailImageView.frame = frame
            beforeDetailHDRHost?.view.frame = beforeDetailImageView.bounds
            beforeDetailImageView.isHidden = beforeDetailImageView.image == nil && beforeDetailHDRHost == nil
        } else {
            beforeDetailImageView.isHidden = true
        }
    }

    func reportDetailRequestIfNeeded() {
        reportDetailRequest()
    }

    private func reportDetailRequest() {
        guard !updatingGeometry, previousSize == bounds.size, onDetailRequest != nil, let geometry else { return }
        let request = geometry.detailRegion(
            contentOffset: contentOffset,
            boundsSize: bounds.size,
            zoomScale: zoomScale,
            baseLongEdge: baseLongEdge,
            maxOutputLongEdge: maxDetailLongEdge,
            active: lastDetailRequest != nil
        ).map {
            PhotoDetailRequest(
                visibleRect: $0.visibleRect,
                overscanRect: $0.overscanRect,
                zoomScale: $0.zoomScale,
                baseScale: $0.baseScale,
                maxOutputLongEdge: $0.maxOutputLongEdge
            )
        }
        guard lastDetailRequest != request else { return }
        lastDetailRequest = request
        DispatchQueue.main.async { [weak self] in self?.onDetailRequest?(request) }
    }
    private func reportPreviewSize() {
        guard !updatingGeometry, onPreviewSizeChange != nil, let geometry else { return }
        if previewNativeSize == nil && onDetailRequest != nil && previewLongEdgeLimit <= PhotoZoomGeometry.defaultPreviewLongEdge {
            let edge = min(previewLongEdgeLimit, max(1, Int(geometry.pixelEdge.rounded())))
            guard reportedEdge != edge else { return }
            reportedEdge = edge
            DispatchQueue.main.async { [weak self] in self?.onPreviewSizeChange?(edge) }
            return
        }
        let edge = previewNativeSize.map { pixels in
            let native = PhotoZoomGeometry(pixels: pixels, viewport: bounds.size, displayScale: displayScale,
                                           margin: photoMargin ? PhotoZoomGeometry.defaultMargin : 0)
            let relativeScale = max(1, zoomScale / geometry.fitScale)
            return native.previewLongEdge(scale: native.fitScale * relativeScale, limit: previewLongEdgeLimit)
        } ?? geometry.previewLongEdge(scale: zoomScale, limit: previewLongEdgeLimit)
        guard reportedEdge != edge else { return }
        reportedEdge = edge
        DispatchQueue.main.async { [weak self] in self?.onPreviewSizeChange?(edge) }
    }
    private func centerImage() {
        contentInset = UIEdgeInsets(top: max(0, (bounds.height - contentSize.height) / 2),
                                   left: max(0, (bounds.width - contentSize.width) / 2),
                                   bottom: max(0, (bounds.height - contentSize.height) / 2),
                                   right: max(0, (bounds.width - contentSize.width) / 2))
    }
    private func constrainedOffset(_ point: CGPoint) -> CGPoint {
        CGPoint(x: min(max(point.x, -contentInset.left), max(-contentInset.left, contentSize.width - bounds.width + contentInset.right)),
                y: min(max(point.y, -contentInset.top), max(-contentInset.top, contentSize.height - bounds.height + contentInset.bottom)))
    }
    @objc private func toggleZoom(_ gesture: UITapGestureRecognizer) {
        guard let geometry else { return }
        cancelCanvasGestures()
        let imagePoint = gesture.location(in: imageView)
        let point = gesture.location(in: self)
        let viewportPoint = CGPoint(x: point.x - bounds.minX, y: point.y - bounds.minY)
        let target = geometry.doubleTapScale(from: zoomScale)
        setZoomScale(target, animated: false)
        centerImage()
        setContentOffset(constrainedOffset(CGPoint(x: imagePoint.x * target - viewportPoint.x,
                                                   y: imagePoint.y * target - viewportPoint.y)), animated: false)
    }
    @objc private func tapCanvas() { if canvasActionsEnabled { onCanvasTap?() } }
    @objc private func holdCanvas(_ gesture: UILongPressGestureRecognizer) {
        onHoldingChange?(holdEnabled && (gesture.state == .began || gesture.state == .changed))
    }
    func cancelCanvasGestures() {
        onGestureCancel?()
        onHoldingChange?(false)
        holding.isEnabled = false
        holding.isEnabled = true
    }
    override func gestureRecognizerShouldBegin(_ gestureRecognizer: UIGestureRecognizer) -> Bool {
        gestureRecognizer !== holding || (holdEnabled && panGestureRecognizer.numberOfTouches <= 1 && !isDragging && !isZooming)
    }
    func gestureRecognizer(_ gestureRecognizer: UIGestureRecognizer, shouldRecognizeSimultaneouslyWith other: UIGestureRecognizer) -> Bool {
        gestureRecognizer === holding && (other === panGestureRecognizer || other === pinchGestureRecognizer)
    }
    @objc private func accessibilityPreview() -> Bool { onCanvasTap?(); return true }
    @objc private func accessibilityBefore() -> Bool { onHoldingChange?(true); return true }
    @objc private func accessibilityAfter() -> Bool { onHoldingChange?(false); return true }
    @objc private func showActualPixels() -> Bool { setZoomScale(1, animated: false); return true }
    @objc private func showFit() -> Bool {
        guard let geometry else { return false }
        setZoomScale(geometry.fitScale, animated: false)
        return true
    }
    override func accessibilityIncrement() { setZoomScale(min(maximumZoomScale, zoomScale * 1.5), animated: false) }
    override func accessibilityDecrement() { setZoomScale(max(minimumZoomScale, zoomScale / 1.5), animated: false) }
    private func updateAccessibilityValue() {
        let percent = "\(Int((zoomScale * 100).rounded()))%"
        accessibilityValue = geometry?.isFit(zoomScale) == true ? L10n.format("Fit %@", percent) : percent
    }
}
