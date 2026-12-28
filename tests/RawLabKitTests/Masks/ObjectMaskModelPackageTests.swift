#if os(macOS)
import CryptoKit
import Darwin
import Foundation
import XCTest
@testable import RawLabKit

final class ObjectMaskModelPackageTests: XCTestCase {
    private var root: URL!

    override func setUpWithError() throws {
        root = FileManager.default.temporaryDirectory.appendingPathComponent("object-model-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        try? FileManager.default.removeItem(at: root)
    }

    private func sha(_ data: Data) -> String { SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined() }

    private func makePackage(weights: Data) throws -> (ObjectMaskModelPackage, URL) {
        let manifest = Data("{}".utf8)
        let entries = [AIModelArchiveEntry(path: "encoder", kind: .directory, bytes: 0),
                       AIModelArchiveEntry(path: "encoder/weight.bin", kind: .file, bytes: UInt64(weights.count), sha256: sha(weights)),
                       AIModelArchiveEntry(path: "manifest.json", kind: .file, bytes: UInt64(manifest.count), sha256: sha(manifest))]
        let descriptor = AIModelPackageDescriptor(
            schemaVersion: 1, platform: "object-mask-coreml", url: "https://example.com/model.tar.gz", archiveName: "model.tar.gz",
            archiveSha256: String(repeating: "a", count: 64), archiveBytes: 10, manifestSha256: sha(manifest),
            unpackedBytes: UInt64(weights.count + manifest.count), entries: entries)
        let directory = root.appendingPathComponent(descriptor.manifestSha256, isDirectory: true)
        try FileManager.default.createDirectory(at: directory.appendingPathComponent("encoder"), withIntermediateDirectories: true)
        try weights.write(to: directory.appendingPathComponent("encoder/weight.bin"))
        try manifest.write(to: directory.appendingPathComponent("manifest.json"))
        let store = AIModelPackageStore(storageRoot: root, descriptor: descriptor, resumePartialDownloads: true)
        return (ObjectMaskModelPackage(manager: AIModelPackageManager(store: store, isRuntimeSupported: { true })), directory)
    }

    private struct ArchiveFixture {
        let archiveData: Data
        let descriptor: (String) -> AIModelPackageDescriptor
    }

    private func makeArchiveFixture(label: String, weightSize: Int = 64 * 1024) throws -> ArchiveFixture {
        let src = root.appendingPathComponent("src-\(label)", isDirectory: true)
        try FileManager.default.createDirectory(at: src.appendingPathComponent("encoder"), withIntermediateDirectories: true)
        var weights = Data(count: weightSize)
        weights.withUnsafeMutableBytes { (buf: UnsafeMutableRawBufferPointer) in
            var rng: UInt64 = 0x1234_5678_9ABC_DEF0
            for i in 0..<weightSize {
                rng = rng &* 6364136223846793005 &+ 1442695040888963407
                buf[i] = UInt8((rng >> 33) & 0xFF)
            }
        }
        let manifest = Data("{\"label\":\"\(label)\"}".utf8)
        try weights.write(to: src.appendingPathComponent("encoder/weight.bin"))
        try manifest.write(to: src.appendingPathComponent("manifest.json"))

        let archiveURL = root.appendingPathComponent("\(label).tar.gz")
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
        proc.arguments = ["-czf", archiveURL.path, "-C", src.path, "encoder", "manifest.json"]
        proc.environment = ["COPYFILE_DISABLE": "1", "PATH": "/usr/bin:/bin"]
        try proc.run()
        proc.waitUntilExit()
        XCTAssertEqual(proc.terminationStatus, 0)

        let archiveData = try Data(contentsOf: archiveURL)
        let archiveDigest = sha(archiveData)
        let manifestDigest = sha(manifest)
        let entries = [
            AIModelArchiveEntry(path: "encoder", kind: .directory, bytes: 0),
            AIModelArchiveEntry(path: "encoder/weight.bin", kind: .file, bytes: UInt64(weights.count), sha256: sha(weights)),
            AIModelArchiveEntry(path: "manifest.json", kind: .file, bytes: UInt64(manifest.count), sha256: manifestDigest),
        ]
        return ArchiveFixture(archiveData: archiveData) { url in
            AIModelPackageDescriptor(
                schemaVersion: 1,
                platform: "object-mask-coreml",
                url: url,
                archiveName: "\(label).tar.gz",
                archiveSha256: archiveDigest,
                archiveBytes: UInt64(archiveData.count),
                manifestSha256: manifestDigest,
                unpackedBytes: UInt64(weights.count + manifest.count),
                entries: entries
            )
        }
    }

    func testDamagedWeightsAreDeletedBeforeTheyAreLoaded() throws {
        let (package, directory) = try makePackage(weights: Data(repeating: 7, count: 3_000_000))
        XCTAssertTrue(package.manager.state.isInstalled)
        // 大小不变、内容全是 0：平时只看大小的检查发现不了。
        try Data(count: 3_000_000).write(to: directory.appendingPathComponent("encoder/weight.bin"))
        XCTAssertNotNil(package.manager.store.installedPackageURL())
        XCTAssertThrowsError(try package.directory()) { XCTAssertEqual($0 as? ObjectMaskFailure, .modelMissing) }
        let told = expectation(description: "main thread")
        DispatchQueue.main.async { told.fulfill() }
        wait(for: [told], timeout: 5)
        guard case .failed(.memberVerificationFailed, _, _) = package.manager.state else { return XCTFail("\(package.manager.state)") }
        XCTAssertFalse(FileManager.default.fileExists(atPath: directory.path))
        XCTAssertThrowsError(try package.directory()) { XCTAssertEqual($0 as? ObjectMaskFailure, .modelMissing) }
    }

    func testAnIntactPackageIsReadOnlyOnce() throws {
        let (package, directory) = try makePackage(weights: Data(repeating: 7, count: 1000))
        XCTAssertEqual(try package.directory().standardizedFileURL, directory.standardizedFileURL)
        try Data(count: 1000).write(to: directory.appendingPathComponent("encoder/weight.bin"))
        XCTAssertNoThrow(try package.directory(), "checked once after each launch")
        try FileManager.default.removeItem(at: directory)
        XCTAssertThrowsError(try package.directory(), "a package that is gone is noticed every time")
    }

    func testRemovedAndReinstalledPackageIsVerifiedAgain() throws {
        let (package, directory) = try makePackage(weights: Data(repeating: 7, count: 2048))
        XCTAssertEqual(try package.directory().standardizedFileURL, directory.standardizedFileURL)
        package.manager.removeDownloadedModel()
        XCTAssertFalse(package.manager.state.isInstalled)
        // 模拟重新放回一份损坏的包：必须重新校验而不是沿用上次结果。
        try FileManager.default.createDirectory(at: directory.appendingPathComponent("encoder"), withIntermediateDirectories: true)
        try Data(count: 2048).write(to: directory.appendingPathComponent("encoder/weight.bin"))
        try Data("{}".utf8).write(to: directory.appendingPathComponent("manifest.json"))
        XCTAssertThrowsError(try package.directory()) { XCTAssertEqual($0 as? ObjectMaskFailure, .modelMissing) }
    }

    func testAMissingPackageIsMissing() {
        let store = AIModelPackageStore(storageRoot: root, descriptor: nil)
        let package = ObjectMaskModelPackage(manager: AIModelPackageManager(store: store, isRuntimeSupported: { true }))
        XCTAssertThrowsError(try package.directory()) { XCTAssertEqual($0 as? ObjectMaskFailure, .modelMissing) }
    }

    func testTheShippedCatalogHasTheModel() throws {
        let catalog = try AIModelCatalog.load(from: RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/ai-models/catalog.json"))
        let descriptor = try catalog.descriptor(for: "object-mask-coreml")
        XCTAssertTrue(descriptor.entries.contains { $0.path == "encoder.mlmodelc/weights/weight.bin" })
    }

    func testResumableDownloadContinuesAfterDisconnect() async throws {
        let fixture = try makeArchiveFixture(label: "resume-ok")
        let split = fixture.archiveData.count / 2
        let server = try RangeLoopbackServer(data: fixture.archiveData, mode: .dropAfter(split))
        defer { server.stop() }

        let storage = root.appendingPathComponent("store-resume", isDirectory: true)
        let desc = fixture.descriptor(server.url)
        let store = AIModelPackageStore(storageRoot: storage, descriptor: desc, allowLoopbackHTTP: true,
                                        resumePartialDownloads: true, diskSpaceMarginBytes: 1024)

        do {
            _ = try await store.downloadAndInstall()
            XCTFail("first attempt should fail on server disconnect")
        } catch let error as AIModelPackageError {
            XCTAssertTrue(AIModelPackageStore.canResumeAfter(error), "got \(error)")
        }

        let partial = storage.appendingPathComponent("partial-\(desc.archiveSha256)")
        XCTAssertTrue(FileManager.default.fileExists(atPath: partial.path), "partial file kept for resume")
        let keptSize = try Data(contentsOf: partial).count
        XCTAssertEqual(keptSize, split)

        server.mode = .supportRange
        let installed = try await store.downloadAndInstall()
        XCTAssertEqual(store.installedPackageURL()?.standardizedFileURL, installed.standardizedFileURL)
        XCTAssertFalse(FileManager.default.fileExists(atPath: partial.path), "partial removed after install")
        XCTAssertEqual(server.receivedRanges.last, "bytes=\(split)-")
    }

    func testResumableDownloadFallsBackWhenServerIgnoresRange() async throws {
        let fixture = try makeArchiveFixture(label: "resume-200")
        let storage = root.appendingPathComponent("store-200", isDirectory: true)
        try FileManager.default.createDirectory(at: storage, withIntermediateDirectories: true)
        let server = try RangeLoopbackServer(data: fixture.archiveData, mode: .ignoreRangeReturn200)
        defer { server.stop() }

        let desc = fixture.descriptor(server.url)
        let partial = storage.appendingPathComponent("partial-\(desc.archiveSha256)")
        try fixture.archiveData.prefix(1024).write(to: partial)

        let store = AIModelPackageStore(storageRoot: storage, descriptor: desc, allowLoopbackHTTP: true,
                                        resumePartialDownloads: true, diskSpaceMarginBytes: 1024)
        let installed = try await store.downloadAndInstall()
        XCTAssertEqual(store.installedPackageURL()?.standardizedFileURL, installed.standardizedFileURL)
        XCTAssertFalse(FileManager.default.fileExists(atPath: partial.path))
        XCTAssertEqual(server.receivedRanges.last, "bytes=1024-")
    }

    func testResumableDownloadDropsPartialOnBadRangeOrDigest() async throws {
        let fixture = try makeArchiveFixture(label: "resume-bad")
        let storage = root.appendingPathComponent("store-bad", isDirectory: true)
        try FileManager.default.createDirectory(at: storage, withIntermediateDirectories: true)
        let server = try RangeLoopbackServer(data: fixture.archiveData, mode: .return416)
        defer { server.stop() }

        let desc = fixture.descriptor(server.url)
        let partial = storage.appendingPathComponent("partial-\(desc.archiveSha256)")
        try fixture.archiveData.prefix(2048).write(to: partial)

        let store = AIModelPackageStore(storageRoot: storage, descriptor: desc, allowLoopbackHTTP: true,
                                        resumePartialDownloads: true, diskSpaceMarginBytes: 1024)
        do {
            _ = try await store.downloadAndInstall()
            XCTFail("416 must fail")
        } catch let error as AIModelPackageError {
            guard case .archiveSizeMismatch = error else { return XCTFail("unexpected \(error)") }
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: partial.path), "unusable partial dropped")

        // 校验失败的断点文件也必须删除，避免反复命中坏文件。
        var corrupted = fixture.archiveData
        corrupted[0] ^= 0xFF
        try corrupted.write(to: partial)
        do {
            _ = try await store.downloadAndInstall()
            XCTFail("corrupted partial must fail digest")
        } catch let error as AIModelPackageError {
            guard case .archiveDigestMismatch = error else { return XCTFail("unexpected \(error)") }
        }
        XCTAssertFalse(FileManager.default.fileExists(atPath: partial.path), "bad digest partial dropped")
    }

    func testRemoveInstalledPackagesAlsoCleansPartialDownloads() throws {
        let (package, _) = try makePackage(weights: Data(repeating: 3, count: 1024))
        let partial = root.appendingPathComponent("partial-\(String(repeating: "b", count: 64))")
        try Data(repeating: 1, count: 512).write(to: partial)
        try package.manager.store.removeInstalledPackages()
        XCTAssertFalse(FileManager.default.fileExists(atPath: partial.path))
    }

    func testResumableDownloadDropsOversizedOrSymlinkPartial() async throws {
        let fixture = try makeArchiveFixture(label: "resume-unusable")
        let storage = root.appendingPathComponent("store-unusable", isDirectory: true)
        try FileManager.default.createDirectory(at: storage, withIntermediateDirectories: true)
        let server = try RangeLoopbackServer(data: fixture.archiveData, mode: .supportRange)
        defer { server.stop() }
        let desc = fixture.descriptor(server.url)
        let partial = storage.appendingPathComponent("partial-\(desc.archiveSha256)")

        // 比整包还大：必须删掉从头下。
        try Data(repeating: 9, count: fixture.archiveData.count + 16).write(to: partial)
        let store = AIModelPackageStore(storageRoot: storage, descriptor: desc, allowLoopbackHTTP: true,
                                        resumePartialDownloads: true, diskSpaceMarginBytes: 1024)
        _ = try await store.downloadAndInstall()
        XCTAssertNil(server.receivedRanges.last ?? nil, "oversized partial must download from scratch")

        // 符号链接：必须删掉从头下。
        try store.removeInstalledPackages()
        let decoy = root.appendingPathComponent("decoy.bin")
        try fixture.archiveData.prefix(512).write(to: decoy)
        try FileManager.default.createSymbolicLink(at: partial, withDestinationURL: decoy)
        _ = try await store.downloadAndInstall()
        XCTAssertNil(server.receivedRanges.last ?? nil, "symlink partial must download from scratch")
        XCTAssertEqual(try Data(contentsOf: decoy).count, 512, "symlink target untouched")
    }
}

/// 最小本机 HTTP 服务器，测试断点续传的 206 / 200 / 416 / 中途断开。
private final class RangeLoopbackServer: @unchecked Sendable {
    enum Mode { case supportRange, dropAfter(Int), ignoreRangeReturn200, return416 }

    private let data: Data
    private let listenFD: Int32
    private let lock = NSLock()
    private var _mode: Mode
    private var _ranges: [String?] = []
    private var stopped = false
    let port: UInt16

    var mode: Mode {
        get { lock.withLock { _mode } }
        set { lock.withLock { _mode = newValue } }
    }
    var receivedRanges: [String?] { lock.withLock { _ranges } }
    var url: String { "http://127.0.0.1:\(port)/model.tar.gz" }

    init(data: Data, mode: Mode) throws {
        self.data = data
        self._mode = mode
        let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw POSIXError(.EIO) }
        var yes: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, socklen_t(MemoryLayout<Int32>.size))
        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_addr.s_addr = inet_addr("127.0.0.1")
        addr.sin_port = 0
        let bound = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) }
        }
        guard bound == 0, Darwin.listen(fd, 8) == 0 else { Darwin.close(fd); throw POSIXError(.EADDRINUSE) }
        var assigned = sockaddr_in()
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        _ = withUnsafeMutablePointer(to: &assigned) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.getsockname(fd, $0, &len) }
        }
        listenFD = fd
        port = UInt16(bigEndian: assigned.sin_port)
        DispatchQueue.global(qos: .utility).async { [weak self] in self?.acceptLoop() }
    }

    func stop() {
        lock.withLock { stopped = true }
        Darwin.shutdown(listenFD, SHUT_RDWR)
        Darwin.close(listenFD)
    }

    private func acceptLoop() {
        while !lock.withLock({ stopped }) {
            let client = Darwin.accept(listenFD, nil, nil)
            if client < 0 { break }
            handle(client)
            Darwin.close(client)
        }
    }

    private func handle(_ fd: Int32) {
        var buffer = [UInt8](repeating: 0, count: 4096)
        let n = Darwin.read(fd, &buffer, buffer.count)
        guard n > 0 else { return }
        let request = String(decoding: buffer[0..<n], as: UTF8.self)
        var rangeHeader: String?
        for line in request.split(separator: "\r\n") {
            if line.lowercased().hasPrefix("range:") {
                rangeHeader = line.dropFirst(6).trimmingCharacters(in: .whitespaces)
            }
        }
        let currentMode: Mode = lock.withLock {
            _ranges.append(rangeHeader)
            return _mode
        }
        switch currentMode {
        case .dropAfter(let limit):
            let header = "HTTP/1.1 200 OK\r\nContent-Length: \(data.count)\r\nConnection: close\r\n\r\n"
            sendAll(fd, Data(header.utf8))
            sendAll(fd, data.prefix(limit))
            usleep(50_000)
        case .ignoreRangeReturn200:
            let header = "HTTP/1.1 200 OK\r\nContent-Length: \(data.count)\r\nConnection: close\r\n\r\n"
            sendAll(fd, Data(header.utf8))
            sendAll(fd, data)
        case .return416:
            let header = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
            sendAll(fd, Data(header.utf8))
        case .supportRange:
            if let rangeHeader, rangeHeader.hasPrefix("bytes="), let dash = rangeHeader.firstIndex(of: "-"),
               let start = Int(rangeHeader[rangeHeader.index(rangeHeader.startIndex, offsetBy: 6)..<dash]),
               start >= 0, start < data.count {
                let slice = data.suffix(from: start)
                let header = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes \(start)-\(data.count - 1)/\(data.count)\r\nContent-Length: \(slice.count)\r\nConnection: close\r\n\r\n"
                sendAll(fd, Data(header.utf8))
                sendAll(fd, slice)
            } else {
                let header = "HTTP/1.1 200 OK\r\nContent-Length: \(data.count)\r\nConnection: close\r\n\r\n"
                sendAll(fd, Data(header.utf8))
                sendAll(fd, data)
            }
        }
    }

    private func sendAll(_ fd: Int32, _ bytes: Data) {
        bytes.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return }
            var sent = 0
            while sent < bytes.count {
                let w = Darwin.write(fd, base.advanced(by: sent), bytes.count - sent)
                if w <= 0 { break }
                sent += w
            }
        }
    }
}
#endif
