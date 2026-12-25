import AppKit
import CryptoKit
import Foundation
import ImageIO

/// 松鸦缩略图加载器：走带 Bearer 令牌的 `PinejayClient`，内存与磁盘双层缓存均有容量上限，
/// 滑出视口时自动取消在途请求，不拉看不见的小图。
final class PinejayThumbnailCache: @unchecked Sendable {
    static var defaultDirectory: URL {
        FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("RawLab/PinejayThumbnails", isDirectory: true)
    }

    private let memory = NSCache<NSString, NSImage>()
    private let diskDirectory: URL
    private let diskLimitBytes: Int64
    private let lock = NSLock()
    private var inFlight: [String: Task<NSImage?, Never>] = [:]
    private var diskWritesSinceTrim = 0

    init(
        directory: URL = PinejayThumbnailCache.defaultDirectory,
        memoryCostLimit: Int = 48 * 1024 * 1024,
        memoryCountLimit: Int = 400,
        diskLimitBytes: Int64 = 256 * 1024 * 1024
    ) {
        self.diskDirectory = directory
        self.diskLimitBytes = max(1, diskLimitBytes)
        memory.totalCostLimit = max(1, memoryCostLimit)
        memory.countLimit = max(1, memoryCountLimit)
    }

    func cachedImage(libraryID: String, thumbURL: String) -> NSImage? {
        let key = cacheKey(libraryID: libraryID, thumbURL: thumbURL)
        return memory.object(forKey: key as NSString)
    }

    func image(libraryID: String, thumbURL: String, client: PinejayClient) async -> NSImage? {
        if Task.isCancelled { return nil }
        let key = cacheKey(libraryID: libraryID, thumbURL: thumbURL)
        if let hit = memory.object(forKey: key as NSString) {
            return hit
        }

        let diskURL = diskFileURL(libraryID: libraryID, thumbURL: thumbURL)
        if let diskData = try? Data(contentsOf: diskURL),
           let decoded = Self.decodeImage(diskData) {
            storeInMemory(decoded, key: key)
            touchDiskFile(diskURL)
            return decoded
        }

        let task: Task<NSImage?, Never> = lock.withLock {
            if let existing = inFlight[key] {
                return existing
            }
            let created = Task<NSImage?, Never>(priority: .utility) { [weak self] in
                guard let self else { return nil }
                defer {
                    _ = self.lock.withLock { self.inFlight.removeValue(forKey: key) }
                }
                guard !Task.isCancelled else { return nil }
                guard let data = try? await client.fetchImageData(relativeOrAbsoluteURL: thumbURL),
                      !Task.isCancelled,
                      let image = Self.decodeImage(data) else {
                    return nil
                }
                self.storeInMemory(image, key: key)
                self.storeOnDisk(data, at: diskURL)
                return image
            }
            inFlight[key] = created
            return created
        }

        return await withTaskCancellationHandler {
            await task.value
        } onCancel: {
            task.cancel()
        }
    }

    func clearAll() {
        lock.withLock {
            for task in inFlight.values { task.cancel() }
            inFlight.removeAll()
        }
        memory.removeAllObjects()
        try? FileManager.default.removeItem(at: diskDirectory)
    }

    private func cacheKey(libraryID: String, thumbURL: String) -> String {
        "\(libraryID)|\(thumbURL)"
    }

    private func diskFileURL(libraryID: String, thumbURL: String) -> URL {
        let digest = SHA256.hash(data: Data(thumbURL.utf8)).map { String(format: "%02x", $0) }.joined()
        let safeLib = String(libraryID.unicodeScalars.map {
            CharacterSet.alphanumerics.union(CharacterSet(charactersIn: "-_")).contains($0) ? Character($0) : "_"
        })
        return diskDirectory
            .appendingPathComponent(safeLib.isEmpty ? "default" : safeLib, isDirectory: true)
            .appendingPathComponent("\(digest).img")
    }

    private func storeInMemory(_ image: NSImage, key: String) {
        let cost = PhotoThumbnails.imageCost(image)
        memory.setObject(image, forKey: key as NSString, cost: cost)
    }

    private func touchDiskFile(_ url: URL) {
        try? FileManager.default.setAttributes([.modificationDate: Date()], ofItemAtPath: url.path)
    }

    private func storeOnDisk(_ data: Data, at url: URL) {
        let fm = FileManager.default
        try? fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? data.write(to: url, options: .atomic)
        let shouldTrim: Bool = lock.withLock {
            diskWritesSinceTrim += 1
            if diskWritesSinceTrim >= 32 {
                diskWritesSinceTrim = 0
                return true
            }
            return false
        }
        if shouldTrim {
            trimDiskCache()
        }
    }

    func trimDiskCache() {
        let fm = FileManager.default
        guard let enumerator = fm.enumerator(
            at: diskDirectory,
            includingPropertiesForKeys: [.isRegularFileKey, .fileSizeKey, .contentModificationDateKey],
            options: [.skipsHiddenFiles]
        ) else { return }

        var files: [(url: URL, size: Int64, modified: Date)] = []
        var total: Int64 = 0
        for case let url as URL in enumerator {
            guard let vals = try? url.resourceValues(forKeys: [.isRegularFileKey, .fileSizeKey, .contentModificationDateKey]),
                  vals.isRegularFile == true else { continue }
            let size = Int64(vals.fileSize ?? 0)
            let modified = vals.contentModificationDate ?? .distantPast
            files.append((url, size, modified))
            total += size
        }
        guard total > diskLimitBytes else { return }
        files.sort { $0.modified < $1.modified }
        for item in files {
            guard total > diskLimitBytes else { break }
            try? fm.removeItem(at: item.url)
            total -= item.size
        }
    }

    private static func decodeImage(_ data: Data) -> NSImage? {
        guard let source = CGImageSourceCreateWithData(data as CFData, nil),
              let cg = CGImageSourceCreateImageAtIndex(source, 0, nil) else {
            return nil
        }
        return NSImage(cgImage: cg, size: NSSize(width: cg.width, height: cg.height))
    }
}
