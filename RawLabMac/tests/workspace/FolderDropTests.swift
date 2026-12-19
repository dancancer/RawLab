import AppKit
import Foundation
import RawLabKit

@main
@MainActor struct FolderDropTests {
    struct Failure: Error, CustomStringConvertible {
        let description: String
    }
    static var checks = 0
    static func check(_ condition: Bool, _ message: String) throws {
        guard condition else { throw Failure(description: message) }
        checks += 1
        print("PASS: \(message)")
    }

    static func main() async {
        do { try await run() }
        catch { fputs("FAIL: \(error)\n", stderr); exit(1) }
    }

    static func run() async throws {
        RawLabCoreBackends.fileDetect = CoreFileDetectBackendImpl()
        let fm = FileManager.default
        let temporary = fm.temporaryDirectory.resolvingSymlinksInPath()
            .appendingPathComponent("rawlab-folder-drop-\(UUID().uuidString)", isDirectory: true)
        let domain = "com.rawtools.tests.folder-drop.\(UUID().uuidString)"
        let defaults = UserDefaults(suiteName: domain)!
        try fm.createDirectory(at: temporary, withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: temporary); defaults.removePersistentDomain(forName: domain) }
        let first = temporary.appendingPathComponent("first photos", isDirectory: true)
        let second = temporary.appendingPathComponent("second", isDirectory: true)
        let empty = temporary.appendingPathComponent("empty", isDirectory: true)
        let package = temporary.appendingPathComponent("not-a-photo-folder.app", isDirectory: true)
        for url in [first, second, empty, package] {
            try fm.createDirectory(at: url, withIntermediateDirectories: true)
        }
        let photo = first.appendingPathComponent("private.DNG")
        try Data([1, 2, 3]).write(to: photo)
        let jpeg = first.appendingPathComponent("second.JPG")
        try Data([4, 5, 6]).write(to: jpeg)
        let unsupported = first.appendingPathComponent("not-a-photo.gif")
        try Data([7]).write(to: unsupported)
        try check(DirectoryContents.photoURLs(from: [photo]) == [photo],
                  "A single supported file reaches the editor route")
        try check(DirectoryContents.photoURLs(from: [photo, jpeg, photo]) == [photo, jpeg],
                  "A multi-photo request retains every unique supported file in input order")
        try check(DirectoryContents.photoURLs(from: [first, unsupported, URL(string: "https://example.com/a.jpg")!,
                                                    first.appendingPathComponent("missing.dng")]).isEmpty,
                  "Directories, unsupported formats, remote URLs and missing paths cannot enter photo routes")
        let photoAlias = temporary.appendingPathComponent("linked.DNG")
        try fm.createSymbolicLink(at: photoAlias, withDestinationURL: photo)
        try check(DirectoryContents.photoURLs(from: [photoAlias]) == [photo],
                  "A photo symlink is resolved before regular-file validation")
        try check(DirectoryContents.photoURLs(from: [photoAlias, photo]) == [photo],
                  "Symlink and source share one canonical collection entry")
        try fm.removeItem(at: jpeg)
        let alias = temporary.appendingPathComponent("first-link")
        try fm.createSymbolicLink(at: alias, withDestinationURL: first)
        let library = PhotoLibrary(defaults: defaults)
        try check(library.roots.isEmpty, "The isolated library starts empty")
        try check(library.addDirectories([first]), "A dropped directory is accepted")
        try check(library.roots.map(\.url) == [first] && library.roots[0].expanded,
                  "A dropped directory appears as an expanded root (actual=\(library.roots.map { $0.url.absoluteString }), expected=\(first.absoluteString), expanded=\(library.roots.first?.expanded ?? false))")
        let originalRoot = library.roots[0]
        for _ in 0..<100 where originalRoot.loading { try await Task.sleep(for: .milliseconds(20)) }
        let loadedPhotos = originalRoot.photos.map { $0.standardizedFileURL.resolvingSymlinksInPath() }
        try check(!originalRoot.loading && originalRoot.error == nil && loadedPhotos == [photo.resolvingSymlinksInPath()],
                  "The dropped directory loads its RAW children through the existing folder path (loading=\(originalRoot.loading), error=\(originalRoot.error ?? "none"), photos=\(originalRoot.photos), expected=\(photo))")
        originalRoot.expanded = false
        try check(library.addDirectories([alias, first.appendingPathComponent(".")]),
                  "A duplicate or symlink directory remains an accepted drop")
        try check(library.roots.count == 1 && library.roots[0] === originalRoot && originalRoot.expanded,
                  "Canonical duplicate roots are expanded without duplication or replacement")
        try check(library.addDirectories([second, empty, first]), "Multiple directory URLs are accepted together")
        try check(library.roots.map(\.url) == [first, second, empty],
                  "New roots retain drop order and an empty directory is supported")
        let before = library.roots.map(\.url)
        let invalid = [photo, package, temporary.appendingPathComponent("missing"), URL(string: "https://example.com/photos")!]
        try check(!library.addDirectories(invalid), "Files, packages, missing paths and remote URLs are rejected")
        try check(!library.addDirectories([]) && library.roots.map(\.url) == before,
                  "Rejected and empty drops leave existing roots unchanged")

        // Content-based classification for extensionless DNG and JPEG named .DNG.
        let contentDir = temporary.appendingPathComponent("content-detect", isDirectory: true)
        try fm.createDirectory(at: contentDir, withIntermediateDirectories: true)
        let extensionlessDng = contentDir.appendingPathComponent("10009876")
        let dngHeader: [UInt8] = [
            0x49, 0x49, 42, 0, 8, 0, 0, 0, 1, 0,
            0x12, 0xc6, 1, 0, 4, 0, 0, 0, 1, 4, 0, 0, 0, 0, 0, 0,
        ]
        try Data(dngHeader).write(to: extensionlessDng)
        let jpegNamedDng = contentDir.appendingPathComponent("disguised.DNG")
        let jpegBytes: [UInt8] = [0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01]
        try Data(jpegBytes).write(to: jpegNamedDng)
        let plainTextNoExt = contentDir.appendingPathComponent("README")
        try Data("not a photo".utf8).write(to: plainTextNoExt)

        let resolvedDrop = DirectoryContents.photoURLs(from: [extensionlessDng, jpegNamedDng, plainTextNoExt])
        try check(resolvedDrop == [extensionlessDng.resolvingSymlinksInPath(), jpegNamedDng.resolvingSymlinksInPath()],
                  "Extensionless DNG is accepted and extensionless text is rejected via core file_detect")
        try check(!PhotoInputClassification.isRasterInput(extensionlessDng),
                  "Extensionless DNG classifies as RAW, not raster")
        try check(PhotoInputClassification.isRasterInput(jpegNamedDng),
                  "JPEG named .DNG classifies as raster, not RAW")
        let dirContents = try DirectoryContents.read(contentDir)
        let listed = dirContents.photos.map { $0.standardizedFileURL.resolvingSymlinksInPath() }
        try check(listed.contains(extensionlessDng.resolvingSymlinksInPath()) &&
                  listed.contains(jpegNamedDng.resolvingSymlinksInPath()) &&
                  !listed.contains(plainTextNoExt.resolvingSymlinksInPath()),
                  "DirectoryContents.read includes extensionless DNG and excludes extensionless non-image")
        let third = temporary.appendingPathComponent("third", isDirectory: true)
        try fm.createDirectory(at: third, withIntermediateDirectories: true)
        try check(library.addDirectories(invalid + [third]) && library.roots.map(\.url) == before + [third],
                  "A mixed drop adds only valid directories")
        let restored = PhotoLibrary(defaults: defaults)
        try check(restored.roots.map(\.url) == before + [third], "Dropped directory roots persist for reopening")
        try check(try Data(contentsOf: photo) == Data([1, 2, 3]), "Adding directories never modifies the source file")
        print("PASS: \(checks) folder-drop ingestion checks; no desktop drag was simulated")
    }
}
