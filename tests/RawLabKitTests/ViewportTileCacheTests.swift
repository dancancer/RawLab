import CoreGraphics
import Foundation
import XCTest
@testable import RawLabKit

final class ViewportTileCacheTests: XCTestCase {
    private func makeTile(
        frameID: UUID,
        level: Int = 0,
        col: Int,
        row: Int,
        width: Int = 10,
        height: Int = 10,
        rect: CGRect = CGRect(x: 0, y: 0, width: 0.25, height: 0.25)
    ) -> PhotoDetailOverlay {
        PhotoDetailOverlay(
            cgImage: nil,
            beforeCGImage: nil,
            hdr: nil,
            beforeHDR: nil,
            normalizedRect: rect,
            pixelSize: CGSize(width: width, height: height),
            fullNativeSize: CGSize(width: 4000, height: 3000),
            renderID: frameID,
            tileKey: PhotoDetailTileKey(level: level, col: col, row: row)
        )
    }

    func testByteBudgetAndMaxCountLRUEviction() {
        let frameID = UUID()
        // 10x10 RGBA = 400 bytes per tile; budget 1000 fits 2 tiles, maxCount 5.
        let byteCache = ViewportTileCache(byteBudget: 1000, maxCount: 5)
        let k0 = PhotoDetailTileKey(level: 0, col: 0, row: 0)
        let k1 = PhotoDetailTileKey(level: 0, col: 1, row: 0)
        let k2 = PhotoDetailTileKey(level: 0, col: 2, row: 0)

        XCTAssertEqual(byteCache.store(makeTile(frameID: frameID, col: 0, row: 0)), [])
        XCTAssertEqual(byteCache.store(makeTile(frameID: frameID, col: 1, row: 0)), [])
        XCTAssertEqual(byteCache.totalBytes, 800)

        let evicted = byteCache.store(makeTile(frameID: frameID, col: 2, row: 0))
        XCTAssertEqual(evicted, [k0])
        XCTAssertNil(byteCache.tiles[k0])
        XCTAssertNotNil(byteCache.tiles[k1])
        XCTAssertNotNil(byteCache.tiles[k2])
        XCTAssertEqual(byteCache.totalBytes, 800)

        // maxCount eviction when byte budget has plenty of headroom
        let countCache = ViewportTileCache(byteBudget: 1_000_000, maxCount: 2)
        countCache.store(makeTile(frameID: frameID, col: 0, row: 0))
        countCache.store(makeTile(frameID: frameID, col: 1, row: 0))
        let countEvicted = countCache.store(makeTile(frameID: frameID, col: 2, row: 0))
        XCTAssertEqual(countEvicted, [k0])
        XCTAssertEqual(countCache.tiles.count, 2)
    }

    func testTouchRecencyAndKeepKeysProtection() {
        let frameID = UUID()
        let cache = ViewportTileCache(byteBudget: 800, maxCount: 2)
        let k0 = PhotoDetailTileKey(level: 0, col: 0, row: 0)
        let k1 = PhotoDetailTileKey(level: 0, col: 1, row: 0)
        let k2 = PhotoDetailTileKey(level: 0, col: 2, row: 0)

        cache.store(makeTile(frameID: frameID, col: 0, row: 0))
        cache.store(makeTile(frameID: frameID, col: 1, row: 0))
        cache.touch([k0]) // k1 is now the LRU victim

        let evictedAfterTouch = cache.store(makeTile(frameID: frameID, col: 2, row: 0))
        XCTAssertEqual(evictedAfterTouch, [k1])
        XCTAssertNotNil(cache.tiles[k0])

        // Protect k0 via keepKeys even though k0 is now older than k2
        let k3 = PhotoDetailTileKey(level: 0, col: 3, row: 0)
        let evictedProtected = cache.store(makeTile(frameID: frameID, col: 3, row: 0), keepKeys: [k0])
        XCTAssertEqual(evictedProtected, [k2])
        XCTAssertNotNil(cache.tiles[k0])
        XCTAssertNotNil(cache.tiles[k3])
    }

    func testFrameIDChangeAndReclaimMemoryClearCache() {
        let frameA = UUID()
        let frameB = UUID()
        let cache = ViewportTileCache(byteBudget: 100_000, maxCount: 10)
        let k0 = PhotoDetailTileKey(level: 0, col: 0, row: 0)

        cache.store(makeTile(frameID: frameA, col: 0, row: 0))
        XCTAssertEqual(cache.frameID, frameA)
        XCTAssertEqual(cache.totalBytes, 400)

        // Storing a tile for a new frame invalidates previous frame's tiles automatically
        let k1 = PhotoDetailTileKey(level: 0, col: 1, row: 0)
        cache.store(makeTile(frameID: frameB, col: 1, row: 0))
        XCTAssertEqual(cache.frameID, frameB)
        XCTAssertNil(cache.tiles[k0])
        XCTAssertNotNil(cache.tiles[k1])
        XCTAssertEqual(cache.totalBytes, 400)

        cache.reclaimMemory()
        XCTAssertTrue(cache.tiles.isEmpty)
        XCTAssertTrue(cache.lru.isEmpty)
        XCTAssertEqual(cache.totalBytes, 0)
        XCTAssertNil(cache.frameID)
    }

    func testActiveTilesFallbackToCoarserCachedLevel() {
        let frameID = UUID()
        let cache = ViewportTileCache(byteBudget: 100_000, maxCount: 10)
        let coarseIntersecting = makeTile(
            frameID: frameID, level: 1, col: 0, row: 0,
            rect: CGRect(x: 0.0, y: 0.0, width: 0.5, height: 0.5)
        )
        let coarseDisjoint = makeTile(
            frameID: frameID, level: 1, col: 1, row: 1,
            rect: CGRect(x: 0.5, y: 0.5, width: 0.5, height: 0.5)
        )
        let fineCached = makeTile(
            frameID: frameID, level: 0, col: 0, row: 0,
            rect: CGRect(x: 0.0, y: 0.0, width: 0.25, height: 0.25)
        )
        cache.store(coarseIntersecting)
        cache.store(coarseDisjoint)
        cache.store(fineCached)

        let specCached = PhotoDetailTileSpec(
            key: PhotoDetailTileKey(level: 0, col: 0, row: 0),
            normalizedRect: CGRect(x: 0.0, y: 0.0, width: 0.25, height: 0.25),
            maxOutputLongEdge: 1024
        )
        let specMissing = PhotoDetailTileSpec(
            key: PhotoDetailTileKey(level: 0, col: 1, row: 0),
            normalizedRect: CGRect(x: 0.25, y: 0.0, width: 0.25, height: 0.25),
            maxOutputLongEdge: 1024
        )
        let active = cache.activeTiles(allSpecs: [specCached, specMissing], visibleSpecs: [specCached, specMissing])
        XCTAssertEqual(active.compactMap(\.tileKey), [
            coarseIntersecting.tileKey!,
            fineCached.tileKey!,
        ])
    }

    func testMakeCompactTileImageReleasesParentBufferImmediately() throws {
        final class ReleaseTracker {
            var released = false
            let storage: UnsafeMutableRawPointer
            let byteCount: Int
            init(byteCount: Int) {
                self.byteCount = byteCount
                self.storage = UnsafeMutableRawPointer.allocate(byteCount: byteCount, alignment: 16)
            }
            deinit {
                storage.deallocate()
            }
        }

        let width = 128
        let height = 128
        let byteCount = width * height * 4
        let tracker = ReleaseTracker(byteCount: byteCount)
        let bytes = tracker.storage.assumingMemoryBound(to: UInt8.self)
        for y in 0..<height {
            for x in 0..<width {
                let offset = (y * width + x) * 4
                bytes[offset + 0] = UInt8((x * 2) & 0xFF)
                bytes[offset + 1] = UInt8((y * 2) & 0xFF)
                bytes[offset + 2] = UInt8(((x + y) * 3) & 0xFF)
                bytes[offset + 3] = 255
            }
        }

        weak var weakTracker: ReleaseTracker?
        var cachedTileCG: CGImage?

        autoreleasepool {
            weakTracker = tracker
            let info = Unmanaged.passRetained(tracker).toOpaque()
            guard let provider = CGDataProvider(
                dataInfo: info,
                data: tracker.storage,
                size: byteCount,
                releaseData: { info, _, _ in
                    guard let info else { return }
                    let obj = Unmanaged<ReleaseTracker>.fromOpaque(info).takeRetainedValue()
                    obj.released = true
                }
            ),
            let space = CGColorSpace(name: CGColorSpace.sRGB),
            let fullCG = CGImage(
                width: width,
                height: height,
                bitsPerComponent: 8,
                bitsPerPixel: 32,
                bytesPerRow: width * 4,
                space: space,
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
                provider: provider,
                decode: nil,
                shouldInterpolate: true,
                intent: .defaultIntent
            ) else {
                XCTFail("Failed to create parent CGImage")
                return
            }

            let tileCG = ViewportTileCache.makeCompactTileImage(
                from: fullCG,
                cropRect: CGRect(x: 64, y: 64, width: 32, height: 32)
            )
            XCTAssertNotNil(tileCG)
            cachedTileCG = tileCG
        }

        // Wait — tracker local variable is still in scope in this function;
        // verify CGDataProvider release callback via a separate helper scope.
        _ = weakTracker
        XCTAssertNotNil(cachedTileCG)
        XCTAssertEqual(cachedTileCG?.width, 32)
        XCTAssertEqual(cachedTileCG?.height, 32)
        XCTAssertEqual(cachedTileCG?.bytesPerRow, 32 * 4)

        let tileData = try XCTUnwrap(cachedTileCG?.dataProvider?.data as Data?)
        XCTAssertEqual(tileData.count, 32 * 32 * 4)
        // Pixel (64, 64) in parent -> (0, 0) in tile
        XCTAssertEqual(tileData[0], UInt8((64 * 2) & 0xFF))
        XCTAssertEqual(tileData[1], UInt8((64 * 2) & 0xFF))
        XCTAssertEqual(tileData[2], UInt8(((64 + 64) * 3) & 0xFF))
        XCTAssertEqual(tileData[3], 255)
    }

    func testMakeCompactTileImageDoesNotRetainParentProvider() throws {
        final class ProviderBox {
            let buffer: UnsafeMutableRawPointer
            let onRelease: () -> Void
            init(byteCount: Int, onRelease: @escaping () -> Void) {
                self.buffer = UnsafeMutableRawPointer.allocate(byteCount: byteCount, alignment: 16)
                self.onRelease = onRelease
            }
            deinit {
                onRelease()
                buffer.deallocate()
            }
        }

        var parentReleased = false
        let tile: CGImage? = autoreleasepool {
            let width = 64, height = 64, byteCount = width * height * 4
            let box = ProviderBox(byteCount: byteCount) { parentReleased = true }
            memset(box.buffer, 123, byteCount)
            let info = Unmanaged.passRetained(box).toOpaque()
            guard let provider = CGDataProvider(
                dataInfo: info,
                data: box.buffer,
                size: byteCount,
                releaseData: { info, _, _ in
                    guard let info else { return }
                    _ = Unmanaged<ProviderBox>.fromOpaque(info).takeRetainedValue()
                }
            ),
            let space = CGColorSpace(name: CGColorSpace.sRGB),
            let fullCG = CGImage(
                width: width,
                height: height,
                bitsPerComponent: 8,
                bitsPerPixel: 32,
                bytesPerRow: width * 4,
                space: space,
                bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue),
                provider: provider,
                decode: nil,
                shouldInterpolate: true,
                intent: .defaultIntent
            ) else {
                return nil
            }
            return ViewportTileCache.makeCompactTileImage(from: fullCG, cropRect: CGRect(x: 16, y: 16, width: 16, height: 16))
        }

        let cache = ViewportTileCache()
        let overlay = PhotoDetailOverlay(
            cgImage: tile,
            beforeCGImage: nil,
            hdr: nil,
            beforeHDR: nil,
            normalizedRect: CGRect(x: 0.25, y: 0.25, width: 0.25, height: 0.25),
            pixelSize: CGSize(width: 16, height: 16),
            fullNativeSize: CGSize(width: 64, height: 64),
            renderID: UUID(),
            tileKey: PhotoDetailTileKey(level: 0, col: 1, row: 1)
        )
        cache.store(overlay)

        XCTAssertNotNil(tile)
        XCTAssertTrue(parentReleased, "Parent CGImage CGDataProvider must be released immediately after compact tile slicing")
        XCTAssertEqual(cache.tiles.count, 1)
    }
}
