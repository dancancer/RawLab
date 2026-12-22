import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import SwiftUI
import UIKit

struct ZoomablePhoto: UIViewRepresentable {
    @Environment(\.locale) private var localizationLocale
    @Environment(\.displayScale) private var displayScale
    let image: UIImage?
    let surface: IOSurfaceFrame?
    let referenceImage: UIImage?
    let referenceSurface: IOSurfaceFrame?
    let label: String
    @Binding var viewing: PhotoViewingState
    @Binding var viewport: PhotoViewport
    var hslTarget: HSLTargetCanvasInput? = nil
    var hslTargetPoint: CGPoint? = nil
    var isDraft = false
    var overlayAvoidanceRect = CGRect.zero
    var interactionEnabled = true
    var onPreviewSizeChange: ((Int) -> Void)? = nil
    private let nativePixelSize: CGSize?
    private let previewSourceSize: CGSize?
    private let previewLongEdgeLimit: Int
    private let detailOverlay: PhotoDetailOverlay?
    private let detailTiles: [PhotoDetailOverlay]
    private let detailBacking: PhotoDetailBacking?
    var onDetailRequest: ((PhotoDetailRequest?) -> Void)? = nil
    var hdr: HDRDisplayImage? = nil
    var referenceHDR: HDRDisplayImage? = nil
    var hdrDisplay: HDRDisplayState? = nil
    var inspectionOverlay: InspectionOverlayMode = .none
    var inspectionProbeEnabled: Bool = false
    var inspectionPoint: CGPoint? = nil
    var inspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = []
    var focusPointProjection: FocusPointProjection? = nil
    var onInspectionPointChange: ((CGPoint) -> Void)? = nil
    var localMaskOverlayImage: UIImage? = nil
    var maskToolInput: MaskCanvasToolInput? = nil
    var maskRenderState: MaskCanvasRenderOverlayState = .init()
    var referenceLabel: String? = nil
    var activeLabel: String? = nil
    var isReferenceComparison: Bool = false
    var referenceInspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = []
    var referenceInspectionPoint: CGPoint? = nil
    var onReferenceInspectionPointChange: ((CGPoint) -> Void)? = nil
    var onActualZoomChange: ((CGFloat, CGFloat) -> Void)? = nil

    init(image: UIImage?, surface: IOSurfaceFrame? = nil, referenceImage: UIImage?, referenceSurface: IOSurfaceFrame? = nil, label: String,
         viewing: Binding<PhotoViewingState>, viewport: Binding<PhotoViewport>,
         isDraft: Bool = false, interactionEnabled: Bool = true, overlayAvoidanceRect: CGRect = .zero,
         onPreviewSizeChange: ((Int) -> Void)? = nil, hslTarget: HSLTargetCanvasInput? = nil, hslTargetPoint: CGPoint? = nil,
         nativePixelSize: CGSize? = nil, previewSourceSize: CGSize? = nil,
         previewLongEdgeLimit: Int = PhotoZoomGeometry.defaultPreviewLongEdge,
         detailOverlay: PhotoDetailOverlay? = nil, detailTiles: [PhotoDetailOverlay] = [],
         detailBacking: PhotoDetailBacking? = nil,
         onDetailRequest: ((PhotoDetailRequest?) -> Void)? = nil,
         hdr: HDRDisplayImage? = nil, referenceHDR: HDRDisplayImage? = nil, hdrDisplay: HDRDisplayState? = nil,
         inspectionOverlay: InspectionOverlayMode = .none,
         inspectionProbeEnabled: Bool = false,
         inspectionPoint: CGPoint? = nil,
         inspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = [],
         focusPointProjection: FocusPointProjection? = nil,
         onInspectionPointChange: ((CGPoint) -> Void)? = nil,
         localMaskOverlayImage: UIImage? = nil,
         maskToolInput: MaskCanvasToolInput? = nil,
         maskRenderState: MaskCanvasRenderOverlayState = .init(),
         referenceLabel: String? = nil,
         activeLabel: String? = nil,
         isReferenceComparison: Bool = false,
         referenceInspectionAnchors: [(index: Int, point: CGPoint, selected: Bool)] = [],
         referenceInspectionPoint: CGPoint? = nil,
         onReferenceInspectionPointChange: ((CGPoint) -> Void)? = nil,
         onActualZoomChange: ((CGFloat, CGFloat) -> Void)? = nil) {
        self.image = image
        self.surface = surface
        self.referenceImage = referenceImage
        self.referenceSurface = referenceSurface
        self.label = label
        _viewing = viewing
        _viewport = viewport
        self.isDraft = isDraft
        self.interactionEnabled = interactionEnabled
        self.overlayAvoidanceRect = overlayAvoidanceRect
        self.onPreviewSizeChange = onPreviewSizeChange
        self.nativePixelSize = nativePixelSize
        self.previewSourceSize = previewSourceSize
        self.previewLongEdgeLimit = previewLongEdgeLimit
        self.detailOverlay = detailOverlay
        self.detailTiles = detailTiles
        self.detailBacking = detailBacking
        self.onDetailRequest = onDetailRequest
        self.hslTarget = hslTarget; self.hslTargetPoint = hslTargetPoint
        self.hdr = hdr; self.referenceHDR = referenceHDR; self.hdrDisplay = hdrDisplay
        self.inspectionOverlay = inspectionOverlay
        self.inspectionProbeEnabled = inspectionProbeEnabled
        self.inspectionPoint = inspectionPoint
        self.inspectionAnchors = inspectionAnchors
        self.focusPointProjection = focusPointProjection
        self.onInspectionPointChange = onInspectionPointChange
        self.localMaskOverlayImage = localMaskOverlayImage
        self.maskToolInput = maskToolInput
        self.maskRenderState = maskRenderState
        self.referenceLabel = referenceLabel
        self.activeLabel = activeLabel
        self.isReferenceComparison = isReferenceComparison
        self.referenceInspectionAnchors = referenceInspectionAnchors
        self.referenceInspectionPoint = referenceInspectionPoint
        self.onReferenceInspectionPointChange = onReferenceInspectionPointChange
        self.onActualZoomChange = onActualZoomChange
    }

    init(image: UIImage, referenceImage: UIImage, label: String, onPreviewSizeChange: ((Int) -> Void)? = nil,
         hdr: HDRDisplayImage? = nil, referenceHDR: HDRDisplayImage? = nil, hdrDisplay: HDRDisplayState? = nil) {
        self.init(image: image, referenceImage: referenceImage, label: label,
                  viewing: .constant(PhotoViewingState()), viewport: .constant(PhotoViewport()),
                  interactionEnabled: false, onPreviewSizeChange: onPreviewSizeChange,
                  hdr: hdr, referenceHDR: referenceHDR, hdrDisplay: hdrDisplay)
    }

    func makeUIView(context: Context) -> PhotoCanvasView { PhotoCanvasView() }

    func updateUIView(_ view: PhotoCanvasView, context: Context) {
        let _ = localizationLocale
        view.onViewingChange = { viewing = $0 }
        view.onViewportChange = { viewport = $0 }
        view.onPreviewSizeChange = onPreviewSizeChange
        view.onDetailRequest = onDetailRequest
        view.onInspectionPointChange = onInspectionPointChange
        view.onReferenceInspectionPointChange = onReferenceInspectionPointChange
        view.onActualZoomChange = onActualZoomChange
        view.configure(image: image, surface: surface, reference: referenceImage, referenceSurface: referenceSurface, label: label, state: viewing,
                       viewport: viewport, displayScale: displayScale, overlayAvoidanceRect: overlayAvoidanceRect,
                       isDraft: isDraft, interactionEnabled: interactionEnabled, hslTarget: hslTarget, hslTargetPoint: hslTargetPoint,
                       nativePixelSize: nativePixelSize, previewSourceSize: previewSourceSize,
                       previewLongEdgeLimit: previewLongEdgeLimit, detailOverlay: detailOverlay, detailTiles: detailTiles,
                       detailBacking: detailBacking,
                       hdr: hdr, referenceHDR: referenceHDR, hdrDisplay: hdrDisplay,
                       inspectionOverlay: inspectionOverlay,
                       inspectionProbeEnabled: inspectionProbeEnabled,
                       inspectionPoint: inspectionPoint,
                       inspectionAnchors: inspectionAnchors,
                       localMaskOverlayImage: localMaskOverlayImage,
                       maskToolInput: maskToolInput,
                       maskRenderState: maskRenderState,
                       referenceLabel: referenceLabel,
                       activeLabel: activeLabel,
                       isReferenceComparison: isReferenceComparison,
                       referenceInspectionAnchors: referenceInspectionAnchors,
                       referenceInspectionPoint: referenceInspectionPoint,
                       focusPointProjection: focusPointProjection)
    }
}

