import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import UIKit

extension PhotoCanvasView {
    func layoutOverlays() {
        let comparing = state.enabled && !isDraft
        let side = comparing && state.preferredMode == .sideBySide
        beforeLabel.isHidden = !comparing
        afterLabel.isHidden = !comparing
        let resultRect = result.visiblePhotoRect(in: self)
        let referenceRect = side ? reference.visiblePhotoRect(in: self) : resultRect
        place(beforeLabel, in: referenceRect, trailing: false)
        place(afterLabel, in: resultRect, trailing: !side, avoiding: overlayAvoidanceRect)
        if comparing && !side && beforeLabel.frame.intersects(afterLabel.frame) {
            var above = beforeLabel.frame
            above.origin.y = referenceRect.minY
            if referenceRect.contains(above) && !above.intersects(afterLabel.frame) && !above.intersects(overlayAvoidanceRect) {
                beforeLabel.frame = above
            }
        }
        let imageRect = result.imageView.convert(result.imageView.bounds, to: self)
        let x = imageRect.minX + imageRect.width * state.split
        divider.isHidden = !comparing || state.preferredMode != .wipe || resultRect.isEmpty || x < resultRect.minX || x > resultRect.maxX
        divider.imageRect = imageRect
        divider.frame = CGRect(x: max(resultRect.minX, min(x - 22, resultRect.maxX - min(44, resultRect.width))),
                               y: resultRect.minY, width: min(44, resultRect.width), height: resultRect.height)
        divider.lineX = x - divider.frame.minX
        divider.lineExclusionRects = [beforeLabel, afterLabel].filter { !$0.isHidden }
            .map { $0.convert($0.bounds, to: divider) }
        divider.setNeedsDisplay()
        sampleMarker.isHidden = hslTarget == nil || hslTargetPoint == nil
        if let point = hslTargetPoint {
            sampleMarker.frame = CGRect(x: imageRect.minX+point.x*imageRect.width-9,
                                        y: imageRect.minY+point.y*imageRect.height-9, width: 18, height: 18)
        }
        let showCrosshair = inspectionProbeEnabled && !isDraft && hslTarget == nil && inspectionOverlay != .neutralGray50
        inspectionCrosshair.isHidden = !showCrosshair
        if showCrosshair {
            let pt = inspectionPoint ?? CGPoint(x: 0.5, y: 0.5)
            inspectionCrosshair.frame = CGRect(
                x: imageRect.minX + pt.x * imageRect.width - 13,
                y: imageRect.minY + pt.y * imageRect.height - 13,
                width: 26,
                height: 26
            )
        }
        let refImageRect = side ? reference.imageView.convert(reference.imageView.bounds, to: self) : .zero
        let resolvedRefCrosshairPoint: CGPoint? = isReferenceComparison
            ? referenceInspectionPoint
            : (referenceInspectionPoint ?? inspectionPoint ?? CGPoint(x: 0.5, y: 0.5))
        if showCrosshair && side && !refImageRect.isEmpty, let refPt = resolvedRefCrosshairPoint {
            referenceInspectionCrosshair.isHidden = false
            referenceInspectionCrosshair.frame = CGRect(
                x: refImageRect.minX + refPt.x * refImageRect.width - 13,
                y: refImageRect.minY + refPt.y * refImageRect.height - 13,
                width: 26,
                height: 26
            )
        } else {
            referenceInspectionCrosshair.isHidden = true
        }
        let showPins = !isDraft && inspectionOverlay != .neutralGray50 && !imageRect.isEmpty
        for (slot, badge) in inspectionPinLabels.enumerated() {
            if showPins, let anchor = inspectionAnchors.first(where: { $0.index == slot + 1 }) {
                badge.isHidden = false
                badge.backgroundColor = anchor.selected ? UIColor.systemYellow : UIColor.black.withAlphaComponent(0.75)
                badge.textColor = anchor.selected ? .black : .white
                badge.layer.borderColor = (anchor.selected ? UIColor.black : UIColor.white).cgColor
                badge.center = CGPoint(
                    x: imageRect.minX + anchor.point.x * imageRect.width,
                    y: imageRect.minY + anchor.point.y * imageRect.height
                )
            } else {
                badge.isHidden = true
            }
        }
        let showRefPins = !isDraft && side && inspectionOverlay != .neutralGray50 && !refImageRect.isEmpty
        for (slot, badge) in referencePinLabels.enumerated() {
            if showRefPins, let anchor = referenceInspectionAnchors.first(where: { $0.index == slot + 1 }) {
                badge.isHidden = false
                badge.backgroundColor = anchor.selected ? UIColor.systemYellow : UIColor.black.withAlphaComponent(0.75)
                badge.textColor = anchor.selected ? .black : .white
                badge.layer.borderColor = (anchor.selected ? UIColor.black : UIColor.white).cgColor
                badge.center = CGPoint(
                    x: refImageRect.minX + anchor.point.x * refImageRect.width,
                    y: refImageRect.minY + anchor.point.y * refImageRect.height
                )
            } else {
                badge.isHidden = true
            }
        }
        let showMaskCanvas = !isDraft && !state.holdingBefore && (maskRenderState.isLocalMasksActive || maskRenderState.isSpotHealActive) && !imageRect.isEmpty
        maskCanvasOverlayView.isHidden = !showMaskCanvas
        if showMaskCanvas {
            maskCanvasOverlayView.frame = bounds
            maskCanvasOverlayView.imageRect = imageRect
            maskCanvasOverlayView.renderState = maskRenderState
            maskCanvasOverlayView.setNeedsDisplay()
        }
        let showFocusPoint = !isDraft &&
            inspectionOverlay != .neutralGray50 &&
            !state.holdingBefore &&
            !imageRect.isEmpty &&
            !resultRect.isEmpty &&
            (focusPointProjection?.visible == true) &&
            (focusPointProjection?.normX.isFinite == true) &&
            (focusPointProjection?.normY.isFinite == true)
        if showFocusPoint, let projection = focusPointProjection {
            let clipRect: CGRect
            if state.enabled && state.preferredMode == .wipe {
                let splitX = imageRect.minX + imageRect.width * state.split
                let activeHalf = CGRect(
                    x: splitX,
                    y: imageRect.minY,
                    width: max(0, imageRect.maxX - splitX),
                    height: imageRect.height
                )
                clipRect = resultRect.intersection(activeHalf)
            } else {
                clipRect = resultRect
            }
            if clipRect.isNull || clipRect.isEmpty {
                focusPointOverlay.isHidden = true
            } else {
                focusPointOverlay.isHidden = false
                focusPointOverlay.frame = clipRect
                focusPointOverlay.imageBounds = CGRect(
                    x: imageRect.minX - clipRect.minX,
                    y: imageRect.minY - clipRect.minY,
                    width: imageRect.width,
                    height: imageRect.height
                )
                focusPointOverlay.projection = projection
                focusPointOverlay.setNeedsDisplay()
            }
        } else {
            focusPointOverlay.isHidden = true
        }
    }


    func targetCoordinate(_ point: CGPoint) -> CGPoint? {
        guard hslTarget != nil, interactionEnabled, !isDraft, !state.holdingBefore,
              result.visiblePhotoRect(in: self).contains(point), !overlayAvoidanceRect.contains(point),
              ![beforeLabel, afterLabel].contains(where: { !$0.isHidden && $0.frame.contains(point) }),
              divider.isHidden || !divider.frame.contains(point) else { return nil }
        let imagePoint = result.imageView.convert(point, from: self)
        let rect = result.imageView.bounds
        guard rect.width > 0, rect.height > 0, rect.contains(imagePoint) else { return nil }
        let normalized = CGPoint(x: (imagePoint.x-rect.minX)/rect.width, y: (imagePoint.y-rect.minY)/rect.height)
        if state.enabled && state.preferredMode == .wipe && normalized.x <= state.split { return nil }
        return normalized
    }
    func cancelTargetInput(reset: Bool = true) {
        targetOrigin = nil; targetImage = nil
        if !inspectionDragging { sampleLoupe.isHidden = true }
        hslTarget?.cancel()
        if reset && (targetRecognizer.state == .began || targetRecognizer.state == .changed) {
            targetRecognizer.isEnabled = false; targetRecognizer.isEnabled = hslTarget != nil
        }
    }
    func canBeginMaskTool(at point: CGPoint) -> Bool {
        guard let maskToolInput, interactionEnabled, !isDraft, !state.holdingBefore,
              bounds.contains(point),
              !overlayAvoidanceRect.contains(point),
              ![beforeLabel, afterLabel].contains(where: { !$0.isHidden && $0.frame.contains(point) }),
              divider.isHidden || !divider.frame.contains(point) else { return false }
        let imageRect = result.imageView.convert(result.imageView.bounds, to: self)
        guard imageRect.width > 0, imageRect.height > 0 else { return false }
        if maskToolInput.coversCanvas {
            if state.enabled, state.preferredMode == .wipe || !result.frame.contains(point) { return false }
        } else {
            let hitZone = result.visiblePhotoRect(in: self).insetBy(dx: -28, dy: -28)
            guard hitZone.contains(point) else { return false }
        }
        return maskToolInput.canAcceptPoint(point, imageRect)
    }
    func cancelMaskToolInput() {
        _ = maskToolRecognizer.consumePendingBeginPoint()
        maskToolInput?.cancel()
        if maskToolRecognizer.state == .began || maskToolRecognizer.state == .changed {
            maskToolRecognizer.isEnabled = false
            maskToolRecognizer.isEnabled = maskToolInput != nil
        }
    }
    @objc func maskToolGestured(_ recognizer: PhotoMaskToolRecognizer) {
        handleMaskToolState(recognizer.state == .possible ? recognizer.lastAppliedState : recognizer.state)
    }

    func handleMaskToolState(_ resolvedState: UIGestureRecognizer.State) {
        guard let maskToolInput, interactionEnabled, !isDraft, !state.holdingBefore else {
            _ = maskToolRecognizer.consumePendingBeginPoint()
            maskToolInput?.cancel()
            return
        }
        let imageRect = result.imageView.convert(result.imageView.bounds, to: self)
        guard imageRect.width > 0, imageRect.height > 0,
              let outNorm = MaskCanvasGeometry.viewPointToOutputNorm(maskToolRecognizer.point, imageRect: imageRect) else {
            _ = maskToolRecognizer.consumePendingBeginPoint()
            if resolvedState == .cancelled { maskToolInput.cancel() }
            return
        }
        switch resolvedState {
        case .began:
            _ = maskToolRecognizer.consumePendingBeginPoint()
            maskToolInput.begin(maskToolRecognizer.point, outNorm, imageRect)
        case .changed:
            maskToolInput.change(maskToolRecognizer.point, outNorm, imageRect)
        case .ended:
            if let beginPoint = maskToolRecognizer.consumePendingBeginPoint() {
                let beginNorm = MaskCanvasGeometry.viewPointToOutputNorm(beginPoint, imageRect: imageRect) ?? outNorm
                maskToolInput.begin(beginPoint, beginNorm, imageRect)
            }
            if let endWithMovement = maskToolInput.endWithMovement {
                endWithMovement(maskToolRecognizer.point, outNorm, imageRect, maskToolRecognizer.didMovePastSlop)
            } else {
                maskToolInput.end(maskToolRecognizer.point, outNorm, imageRect)
            }
        case .cancelled, .failed:
            _ = maskToolRecognizer.consumePendingBeginPoint()
            maskToolInput.cancel()
        default:
            break
        }
    }
    func inspectionCoordinate(_ point: CGPoint, preferReference: Bool? = nil) -> (point: CGPoint, isReference: Bool)? {
        guard inspectionProbeEnabled, inspectionOverlay != .neutralGray50, interactionEnabled, !isDraft, !state.holdingBefore else { return nil }
        let useReference = preferReference ?? false
        if !useReference {
            let imagePoint = result.imageView.convert(point, from: self)
            let rect = result.imageView.bounds
            if rect.width > 0, rect.height > 0 {
                if inspectionDragging {
                    return (CGPoint(
                        x: min(1.0, max(0.0, (imagePoint.x - rect.minX) / rect.width)),
                        y: min(1.0, max(0.0, (imagePoint.y - rect.minY) / rect.height))
                    ), false)
                }
                if result.visiblePhotoRect(in: self).contains(point), !overlayAvoidanceRect.contains(point),
                   divider.isHidden || !divider.frame.contains(point),
                   rect.contains(imagePoint) {
                    return (CGPoint(
                        x: min(1.0, max(0.0, (imagePoint.x - rect.minX) / rect.width)),
                        y: min(1.0, max(0.0, (imagePoint.y - rect.minY) / rect.height))
                    ), false)
                }
            }
        }
        if state.enabled, state.preferredMode == .sideBySide, !reference.isHidden, preferReference != false {
            let refPoint = reference.imageView.convert(point, from: self)
            let refRect = reference.imageView.bounds
            if refRect.width > 0, refRect.height > 0 {
                if inspectionDragging {
                    return (CGPoint(
                        x: min(1.0, max(0.0, (refPoint.x - refRect.minX) / refRect.width)),
                        y: min(1.0, max(0.0, (refPoint.y - refRect.minY) / refRect.height))
                    ), true)
                }
                if reference.visiblePhotoRect(in: self).contains(point), !overlayAvoidanceRect.contains(point),
                   refRect.contains(refPoint) {
                    return (CGPoint(
                        x: min(1.0, max(0.0, (refPoint.x - refRect.minX) / refRect.width)),
                        y: min(1.0, max(0.0, (refPoint.y - refRect.minY) / refRect.height))
                    ), true)
                }
            }
        }
        return nil
    }
    @objc func inspectionDragged(_ recognizer: PhotoHSLTargetRecognizer) {
        if !inspectionProbeEnabled || inspectionOverlay == .neutralGray50 {
            inspectionDragging = false
            inspectionDragSourceIsReference = false
            sampleLoupe.isHidden = true
            return
        }
        switch recognizer.state {
        case .began:
            guard let hit = inspectionCoordinate(recognizer.point) else { return }
            inspectionDragging = true
            inspectionDragSourceIsReference = hit.isReference
            if hit.isReference, let onReferenceInspectionPointChange {
                referenceInspectionPoint = hit.point
                onReferenceInspectionPointChange(hit.point)
            } else {
                inspectionPoint = hit.point
                onInspectionPointChange?(hit.point)
            }
            updateInspectionLoupe(at: recognizer.point, normalized: hit.point, isReference: hit.isReference)
            layoutOverlays()
        case .changed:
            guard let hit = inspectionCoordinate(recognizer.point, preferReference: inspectionDragSourceIsReference) else { return }
            if hit.isReference, let onReferenceInspectionPointChange {
                referenceInspectionPoint = hit.point
                onReferenceInspectionPointChange(hit.point)
            } else {
                inspectionPoint = hit.point
                onInspectionPointChange?(hit.point)
            }
            updateInspectionLoupe(at: recognizer.point, normalized: hit.point, isReference: hit.isReference)
            layoutOverlays()
        case .ended, .cancelled, .failed:
            inspectionDragging = false
            inspectionDragSourceIsReference = false
            sampleLoupe.isHidden = true
        default:
            break
        }
    }
    func updateInspectionLoupe(at point: CGPoint, normalized: CGPoint, isReference: Bool = false) {
        let loupeImage = isReference ? referenceSampleImage : unmaskedSampleImage
        let targetScroll = isReference ? reference : result
        sampleLoupe.image = loupeImage
        sampleLoupe.normalizedPoint = normalized
        sampleLoupe.displayWidth = targetScroll.imageView.convert(targetScroll.imageView.bounds, to: self).width
        let x = min(max(44, point.x), max(44, bounds.width - 44))
        let desiredY = point.y >= 110 ? point.y - 72 : point.y + 72
        sampleLoupe.center = CGPoint(x: x, y: min(max(44, desiredY), max(44, bounds.height - 44)))
        sampleLoupe.isHidden = loupeImage == nil
        sampleLoupe.setNeedsDisplay()
    }
    @objc func targeted(_ recognizer: PhotoHSLTargetRecognizer) {
        switch recognizer.state {
        case .began:
            guard let point = targetCoordinate(recognizer.point) else { hslTarget?.reject(); return }
            targetOrigin = recognizer.point; hslTargetPoint = point; targetImage = result.imageView.image
            let shown = result.imageView.convert(result.imageView.bounds, to: self).size
            if let edge = PhotoZoomGeometry.displayedLongEdge(shown: shown, displayScale: result.displayScale) {
                hslTarget?.displayedLongEdge?(edge)
            }
            hslTarget?.begin(point); becomeFirstResponder(); updateLoupe(at: recognizer.point)
        case .changed:
            if let origin = targetOrigin { hslTarget?.change(Double(origin.y-recognizer.point.y)*0.5) }
            updateLoupe(at: recognizer.point)
        case .ended:
            if let origin = targetOrigin { hslTarget?.change(Double(origin.y-recognizer.point.y)*0.5) }
            targetOrigin = nil; targetImage = nil; sampleLoupe.isHidden = true; hslTarget?.end()
        case .cancelled: cancelTargetInput(reset: false)
        case .failed: if targetOrigin != nil { cancelTargetInput(reset: false) }
        default: break
        }
    }
    func updateLoupe(at point: CGPoint) {
        guard let target = hslTargetPoint, targetOrigin != nil else { return }
        sampleLoupe.image = targetImage; sampleLoupe.normalizedPoint = target
        sampleLoupe.displayWidth = result.imageView.convert(result.imageView.bounds, to: self).width
        let x = min(max(44, point.x), max(44, bounds.width-44))
        let desiredY = point.y >= 110 ? point.y-72 : point.y+72
        sampleLoupe.center = CGPoint(x: x, y: min(max(44, desiredY), max(44, bounds.height-44)))
        sampleLoupe.isHidden = false; sampleLoupe.setNeedsDisplay(); layoutOverlays()
    }

}
