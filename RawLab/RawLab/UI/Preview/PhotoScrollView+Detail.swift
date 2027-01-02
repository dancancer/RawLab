import RawLabKit
#if RAWLAB_INSPECTION_NATIVE_ONLY
import RawLabInspectionNative
#else
import RawLabNative
#endif
import SwiftUI
import UIKit

extension PhotoScrollView {
    func resolveOverlayCG(
        _ cgImage: CGImage,
        overlay: InspectionOverlayMode,
        slot: String,
        apply: @escaping (CGImage) -> Void
    ) -> CGImage? {
        if overlay == .none {
            detailOverlayTokens[slot] = (detailOverlayTokens[slot] ?? 0) &+ 1
            lastDetailOverlayCG.removeValue(forKey: slot)
            return cgImage
        }
        if overlay == .neutralGray50 {
            detailOverlayTokens[slot] = (detailOverlayTokens[slot] ?? 0) &+ 1
            return PhotoCanvasView.neutralGray50UIImage.cgImage ?? cgImage
        }
        if let cached = InspectionOverlayRenderer.shared.cached(cgImage, mode: overlay) {
            lastDetailOverlayCG[slot] = (overlay, cached)
            return cached
        }
        let token = (detailOverlayTokens[slot] ?? 0) &+ 1
        detailOverlayTokens[slot] = token
        InspectionOverlayRenderer.shared.renderAsync(cgImage, mode: overlay) { [weak self] rendered in
            DispatchQueue.main.async {
                guard let self, self.detailOverlayTokens[slot] == token, let rendered else { return }
                self.lastDetailOverlayCG[slot] = (overlay, rendered)
                apply(rendered)
            }
        }
        if let prev = lastDetailOverlayCG[slot], prev.mode == overlay {
            return prev.cg
        }
        return cgImage
    }

    var activeDetailTileCount: Int { afterTileLayers.count }
    var activeBeforeDetailTileCount: Int { beforeTileLayers.count }
    var currentWipeMaskLayer: CAShapeLayer { wipeMaskLayer }

    func detailTileLayer(for key: PhotoDetailTileKey) -> CALayer? { afterTileLayers[key]?.layer }

    private func updateHDRHost(_ host: inout UIHostingController<HDRCanvas>?, image: HDRDisplayImage?, state: HDRDisplayState?, container: UIImageView) {
        guard let image, let state else { host?.view.removeFromSuperview(); host = nil; return }
        if let host { host.rootView = HDRCanvas(presentation: image, state: state, boundedDrawable: true) }
        else {
            let next = UIHostingController(rootView: HDRCanvas(presentation: image, state: state, boundedDrawable: true))
            next.view.backgroundColor = .clear
            next.view.isUserInteractionEnabled = false
            next.view.frame = container.bounds
            next.view.autoresizingMask = [.flexibleWidth, .flexibleHeight]
            container.insertSubview(next.view, at: 0)
            host = next
        }
    }

    func setLocalMaskOverlay(_ image: UIImage?) {
        localMaskOverlayView.image = image
        localMaskOverlayView.isHidden = (image == nil)
        localMaskOverlayView.frame = imageView.bounds
    }

    func setHDR(_ presentation: HDRDisplayImage?, before: HDRDisplayImage?, state: HDRDisplayState?) {
        updateHDRHost(&hdrHost, image: presentation, state: state, container: imageView)
        updateHDRHost(&beforeHDRHost, image: before, state: state, container: beforeImageView)
    }

    @discardableResult
    func setSDRSurface(_ surface: IOSurfaceFrame?, beforeSurface: IOSurfaceFrame?) -> (after: Bool, before: Bool) {
        let afterActive = updateSDRSurfaceView(&sdrSurfaceView, surface: surface, container: imageView)
        let beforeActive = updateSDRSurfaceView(&beforeSDRSurfaceView, surface: beforeSurface, container: beforeImageView)
        return (afterActive, beforeActive)
    }

    private func updateSDRSurfaceView(
        _ viewRef: inout SDRSurfaceUIContainerView?,
        surface: IOSurfaceFrame?,
        container: UIImageView
    ) -> Bool {
        guard let surface else {
            if let existing = viewRef {
                existing.releaseResources()
                existing.removeFromSuperview()
                viewRef = nil
            }
            return false
        }
        if let existing = viewRef {
            existing.update(surface: surface)
            return true
        }
        guard let created = SDRSurfaceUIContainerView(surface: surface) else {
            return false
        }
        created.frame = container.bounds
        created.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        container.insertSubview(created, at: 0)
        viewRef = created
        return true
    }

    func setDetailBacking(_ backing: PhotoDetailBacking?, showBefore: Bool, wipeBefore: Bool, overlay: InspectionOverlayMode = .none) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }

        let nextAfter = backing.flatMap { b -> CGImage? in
            let src = showBefore ? (b.beforeCGImage ?? b.cgImage) : b.cgImage
            return resolveOverlayCG(src, overlay: overlay, slot: "backingAfter") { [weak self] updated in
                guard let self, !self.detailBackingLayer.isHidden else { return }
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                self.detailBackingLayer.contents = updated
                self.afterBackingCGImage = updated
                CATransaction.commit()
            }
        }
        let nextBefore = wipeBefore ? backing.flatMap { b -> CGImage? in
            let src = b.beforeCGImage ?? b.cgImage
            return resolveOverlayCG(src, overlay: overlay, slot: "backingBefore") { [weak self] updated in
                guard let self, !self.beforeDetailBackingLayer.isHidden else { return }
                CATransaction.begin()
                CATransaction.setDisableActions(true)
                self.beforeDetailBackingLayer.contents = updated
                self.beforeBackingCGImage = updated
                CATransaction.commit()
            }
        } : nil

        detailBackingLayer.frame = imageView.bounds
        if let nextAfter {
            let shouldFade = detailBackingLayer.isHidden || afterBackingCGImage !== nextAfter
            detailBackingLayer.isHidden = false
            if afterBackingCGImage !== nextAfter {
                detailBackingLayer.contents = nextAfter
                afterBackingCGImage = nextAfter
            }
            detailBackingLayer.opacity = 1
            if shouldFade && imageView.window != nil {
                let fade = CABasicAnimation(keyPath: "opacity")
                fade.fromValue = 0
                fade.toValue = 1
                fade.duration = 0.12
                fade.timingFunction = CAMediaTimingFunction(name: .easeOut)
                detailBackingLayer.add(fade, forKey: "rawlab.backing.fade")
            }
        } else {
            detailBackingLayer.isHidden = true
            lastDetailOverlayCG.removeValue(forKey: "backingAfter")
            if afterBackingCGImage != nil {
                detailBackingLayer.contents = nil
                afterBackingCGImage = nil
            }
        }

        beforeDetailBackingLayer.frame = beforeImageView.bounds
        if let nextBefore, !beforeImageView.isHidden {
            let shouldFade = beforeDetailBackingLayer.isHidden || beforeBackingCGImage !== nextBefore
            beforeDetailBackingLayer.isHidden = false
            if beforeBackingCGImage !== nextBefore {
                beforeDetailBackingLayer.contents = nextBefore
                beforeBackingCGImage = nextBefore
            }
            beforeDetailBackingLayer.opacity = 1
            if shouldFade && beforeImageView.window != nil {
                let fade = CABasicAnimation(keyPath: "opacity")
                fade.fromValue = 0
                fade.toValue = 1
                fade.duration = 0.12
                fade.timingFunction = CAMediaTimingFunction(name: .easeOut)
                beforeDetailBackingLayer.add(fade, forKey: "rawlab.backing.fade")
            }
        } else {
            beforeDetailBackingLayer.isHidden = true
            if beforeBackingCGImage != nil {
                beforeDetailBackingLayer.contents = nil
                beforeBackingCGImage = nil
            }
        }
    }

    func setDetail(
        image: UIImage?,
        hdr: HDRDisplayImage?,
        beforeImage: UIImage?,
        beforeHDR: HDRDisplayImage?,
        normalizedRect: CGRect?,
        state: HDRDisplayState?
    ) {
        let nextInputs = (
            afterCG: image?.cgImage,
            beforeCG: beforeImage?.cgImage,
            hdrID: hdr.map { ObjectIdentifier($0) },
            beforeHDRID: beforeHDR.map { ObjectIdentifier($0) },
            normalizedRect: normalizedRect,
            state: state
        )
        if let prev = lastDetailInputs,
           prev.afterCG === nextInputs.afterCG,
           prev.beforeCG === nextInputs.beforeCG,
           prev.hdrID == nextInputs.hdrID,
           prev.beforeHDRID == nextInputs.beforeHDRID,
           prev.normalizedRect == nextInputs.normalizedRect,
           prev.state === nextInputs.state {
            return
        }
        lastDetailInputs = nextInputs
        detailNormalizedRect = normalizedRect
        detailImageView.image = image
        beforeDetailImageView.image = beforeImage
        updateHDRHost(&detailHDRHost, image: hdr, state: state, container: detailImageView)
        updateHDRHost(&beforeDetailHDRHost, image: beforeHDR, state: state, container: beforeDetailImageView)
        updateDetailLayout()
    }

    func setDetailTiles(_ tiles: [PhotoDetailOverlay], showBefore: Bool, wipeBefore: Bool, overlay: InspectionOverlayMode = .none) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }

        let bounds = imageView.bounds
        if detailTileContainer.frame != bounds {
            detailTileContainer.frame = bounds
        }
        if beforeDetailTileContainer.frame != beforeImageView.bounds {
            beforeDetailTileContainer.frame = beforeImageView.bounds
        }

        var desiredAfter: [PhotoDetailTileKey: (PhotoDetailOverlay, CGImage)] = [:]
        var desiredBefore: [PhotoDetailTileKey: (PhotoDetailOverlay, CGImage)] = [:]
        for tile in tiles {
            guard let key = tile.tileKey else { continue }
            if let afterRaw = showBefore ? (tile.beforeCGImage ?? tile.cgImage) : tile.cgImage,
               let afterCG = resolveOverlayCG(afterRaw, overlay: overlay, slot: "tileAfter:\(key.level):\(key.col):\(key.row)", apply: { [weak self] updated in
                   guard let self, var entry = self.afterTileLayers[key] else { return }
                   CATransaction.begin()
                   CATransaction.setDisableActions(true)
                   entry.layer.contents = updated
                   entry.cgImage = updated
                   self.afterTileLayers[key] = entry
                   CATransaction.commit()
               }) {
                desiredAfter[key] = (tile, afterCG)
            }
            if wipeBefore,
               let beforeRaw = tile.beforeCGImage ?? tile.cgImage,
               let beforeCG = resolveOverlayCG(beforeRaw, overlay: overlay, slot: "tileBefore:\(key.level):\(key.col):\(key.row)", apply: { [weak self] updated in
                   guard let self, var entry = self.beforeTileLayers[key] else { return }
                   CATransaction.begin()
                   CATransaction.setDisableActions(true)
                   entry.layer.contents = updated
                   entry.cgImage = updated
                   self.beforeTileLayers[key] = entry
                   CATransaction.commit()
               }) {
                desiredBefore[key] = (tile, beforeCG)
            }
        }

        syncTileLayers(&afterTileLayers, in: detailTileContainer, desired: desiredAfter, bounds: bounds)
        syncTileLayers(&beforeTileLayers, in: beforeDetailTileContainer, desired: desiredBefore, bounds: beforeImageView.bounds)
        if desiredAfter.isEmpty {
            lastDetailOverlayCG = lastDetailOverlayCG.filter { !$0.key.hasPrefix("tileAfter:") }
        }
        detailTileContainer.isHidden = afterTileLayers.isEmpty
        beforeDetailTileContainer.isHidden = beforeImageView.isHidden || beforeTileLayers.isEmpty
    }

    private func syncTileLayers(
        _ pool: inout [PhotoDetailTileKey: (layer: CALayer, normalizedRect: CGRect, cgImage: CGImage)],
        in container: UIView,
        desired: [PhotoDetailTileKey: (PhotoDetailOverlay, CGImage)],
        bounds: CGRect
    ) {
        for key in Array(pool.keys) where desired[key] == nil {
            pool.removeValue(forKey: key)?.layer.removeFromSuperlayer()
        }
        guard bounds.width > 0, bounds.height > 0 else { return }
        let visibleInImage = container.window != nil ? convert(self.bounds, to: imageView) : .null
        for (key, (tile, cg)) in desired {
            let rect = tile.normalizedRect
            let frame = CGRect(
                x: rect.minX * bounds.width,
                y: rect.minY * bounds.height,
                width: rect.width * bounds.width,
                height: rect.height * bounds.height
            )
            if var entry = pool[key] {
                if entry.cgImage !== cg {
                    entry.layer.contents = cg
                    entry.cgImage = cg
                }
                if entry.layer.frame != frame {
                    entry.layer.frame = frame
                }
                entry.normalizedRect = rect
                pool[key] = entry
            } else {
                let layer = CALayer()
                layer.contentsGravity = .resize
                layer.minificationFilter = .trilinear
                layer.magnificationFilter = .linear
                layer.isOpaque = true
                layer.edgeAntialiasingMask = []
                layer.zPosition = CGFloat(100 - key.level)
                layer.contents = cg
                layer.frame = frame
                layer.opacity = 1
                container.layer.addSublayer(layer)
                if !visibleInImage.isNull && !visibleInImage.isEmpty && frame.intersects(visibleInImage) {
                    let fade = CABasicAnimation(keyPath: "opacity")
                    fade.fromValue = 0
                    fade.toValue = 1
                    fade.duration = 0.10
                    fade.timingFunction = CAMediaTimingFunction(name: .easeOut)
                    layer.add(fade, forKey: "rawlab.tile.fade")
                }
                pool[key] = (layer: layer, normalizedRect: rect, cgImage: cg)
            }
        }
    }

}
