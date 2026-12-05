import CoreGraphics
import Foundation

public final class ViewportTileCache {
    public let byteBudget: Int
    public let maxCount: Int

    public private(set) var tiles: [PhotoDetailTileKey: PhotoDetailOverlay] = [:]
    public private(set) var lru: [PhotoDetailTileKey] = []
    public private(set) var totalBytes: Int = 0
    public private(set) var frameID: UUID?

    public init(byteBudget: Int = 112 * 1024 * 1024, maxCount: Int = 36) {
        self.byteBudget = max(0, byteBudget)
        self.maxCount = max(0, maxCount)
    }

    public static func estimatedBytes(for overlay: PhotoDetailOverlay) -> Int {
        var bytes: Int
        if let cgImage = overlay.cgImage {
            bytes = cgImage.width * cgImage.height * 4
        } else {
            let w = max(0, Int(overlay.pixelSize.width.rounded()))
            let h = max(0, Int(overlay.pixelSize.height.rounded()))
            bytes = w * h * 4
        }
        if let before = overlay.beforeCGImage, before !== overlay.cgImage {
            bytes += before.width * before.height * 4
        }
        return bytes
    }

    @discardableResult
    public func resetIfFrameChanged(_ newFrameID: UUID?) -> Bool {
        guard frameID != newFrameID else { return false }
        tiles.removeAll()
        lru.removeAll()
        totalBytes = 0
        frameID = newFrameID
        return true
    }

    public func touch(_ keys: [PhotoDetailTileKey]) {
        for key in keys where tiles[key] != nil {
            if let idx = lru.firstIndex(of: key) {
                lru.remove(at: idx)
            }
            lru.append(key)
        }
    }

    @discardableResult
    public func store(
        _ overlay: PhotoDetailOverlay,
        keepKeys: Set<PhotoDetailTileKey> = []
    ) -> [PhotoDetailTileKey] {
        _ = resetIfFrameChanged(overlay.renderID)
        guard let key = overlay.tileKey else { return [] }
        if let old = tiles.removeValue(forKey: key) {
            totalBytes = max(0, totalBytes - Self.estimatedBytes(for: old))
        }
        if let idx = lru.firstIndex(of: key) {
            lru.remove(at: idx)
        }
        tiles[key] = overlay
        lru.append(key)
        totalBytes += Self.estimatedBytes(for: overlay)

        var evictedKeys: [PhotoDetailTileKey] = []
        while (totalBytes > byteBudget || tiles.count > maxCount), !lru.isEmpty {
            let victimIdx = lru.firstIndex(where: { !keepKeys.contains($0) }) ?? 0
            let victim = lru.remove(at: victimIdx)
            if let removed = tiles.removeValue(forKey: victim) {
                totalBytes = max(0, totalBytes - Self.estimatedBytes(for: removed))
                evictedKeys.append(victim)
            }
        }
        return evictedKeys
    }

    public func activeTiles(
        allSpecs: [PhotoDetailTileSpec],
        visibleSpecs: [PhotoDetailTileSpec]
    ) -> [PhotoDetailOverlay] {
        var selected: [PhotoDetailTileKey: PhotoDetailOverlay] = [:]
        for spec in allSpecs {
            if let tile = tiles[spec.key] {
                selected[spec.key] = tile
            }
        }
        let uncachedVisible = visibleSpecs.filter { selected[$0.key] == nil }
        if !uncachedVisible.isEmpty {
            let targetLevel = visibleSpecs.first?.key.level ?? 0
            for (key, tile) in tiles where key.level > targetLevel && selected[key] == nil {
                if uncachedVisible.contains(where: { $0.normalizedRect.intersects(tile.normalizedRect) }) {
                    selected[key] = tile
                }
            }
        }
        return Self.sortedTiles(Array(selected.values))
    }

    public func reclaimMemory() {
        tiles.removeAll()
        lru.removeAll()
        totalBytes = 0
        frameID = nil
    }

    /// Creates an independent compact tile `CGImage` (`cropRect.width x cropRect.height`) so the parent
    /// full-resolution `CGImage` and its `CGDataProvider` are not pinned alive by cropped tile slices.
    public static func makeCompactTileImage(from fullCG: CGImage, cropRect: CGRect) -> CGImage? {
        let px0 = max(0, min(fullCG.width - 1, Int(cropRect.minX.rounded(.towardZero))))
        let py0 = max(0, min(fullCG.height - 1, Int(cropRect.minY.rounded(.towardZero))))
        let px1 = max(px0 + 1, min(fullCG.width, Int(cropRect.maxX.rounded(.towardZero))))
        let py1 = max(py0 + 1, min(fullCG.height, Int(cropRect.maxY.rounded(.towardZero))))
        let tileW = px1 - px0
        let tileH = py1 - py0
        guard tileW > 0, tileH > 0 else { return nil }

        let dstRowBytes = tileW * 4
        if fullCG.bitsPerComponent == 8,
           fullCG.bitsPerPixel == 32,
           let srcData = fullCG.dataProvider?.data,
           let srcBase = CFDataGetBytePtr(srcData) {
            let srcStride = fullCG.bytesPerRow
            let srcLength = CFDataGetLength(srcData)
            let lastRowEnd = (py1 - 1) * srcStride + px1 * 4
            if srcStride >= px1 * 4 && srcLength >= lastRowEnd {
                var tileBytes = Data(count: dstRowBytes * tileH)
                tileBytes.withUnsafeMutableBytes { rawDst in
                    guard let dstBase = rawDst.baseAddress else { return }
                    for row in 0..<tileH {
                        let srcOffset = (py0 + row) * srcStride + px0 * 4
                        memcpy(dstBase + row * dstRowBytes, srcBase + srcOffset, dstRowBytes)
                    }
                }
                if let provider = CGDataProvider(data: tileBytes as CFData),
                   let space = fullCG.colorSpace ?? CGColorSpace(name: CGColorSpace.sRGB),
                   let tile = CGImage(
                    width: tileW,
                    height: tileH,
                    bitsPerComponent: 8,
                    bitsPerPixel: 32,
                    bytesPerRow: dstRowBytes,
                    space: space,
                    bitmapInfo: fullCG.bitmapInfo,
                    provider: provider,
                    decode: nil,
                    shouldInterpolate: fullCG.shouldInterpolate,
                    intent: fullCG.renderingIntent
                   ) {
                    return tile
                }
            }
        }

        let space = fullCG.colorSpace ?? CGColorSpace(name: CGColorSpace.sRGB) ?? CGColorSpaceCreateDeviceRGB()
        guard let cropped = fullCG.cropping(to: CGRect(x: px0, y: py0, width: tileW, height: tileH)),
              let context = CGContext(
                data: nil,
                width: tileW,
                height: tileH,
                bitsPerComponent: 8,
                bytesPerRow: dstRowBytes,
                space: space,
                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue
              ) else {
            return nil
        }
        context.interpolationQuality = .none
        context.draw(cropped, in: CGRect(x: 0, y: 0, width: tileW, height: tileH))
        return context.makeImage()
    }

    public static func sortedTiles(_ tiles: [PhotoDetailOverlay]) -> [PhotoDetailOverlay] {
        tiles.sorted { a, b in
            let la = a.tileKey?.level ?? 0
            let lb = b.tileKey?.level ?? 0
            if la != lb { return la > lb }
            let ra = a.tileKey?.row ?? 0
            let rb = b.tileKey?.row ?? 0
            if ra != rb { return ra < rb }
            return (a.tileKey?.col ?? 0) < (b.tileKey?.col ?? 0)
        }
    }
}
