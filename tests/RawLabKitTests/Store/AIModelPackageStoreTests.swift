#if os(macOS)
import Combine
import CryptoKit
import Darwin
import Foundation
import XCTest
import zlib
@testable import RawLabKit

final class AIModelPackageStoreTests: XCTestCase {
    private var tempRoot: URL!

    override func setUpWithError() throws {
        tempRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("RawLabAIModelStoreTests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempRoot, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let tempRoot {
            try? FileManager.default.removeItem(at: tempRoot)
        }
    }


    func testShippedCatalogLoadsAndValidatesBothPlatforms() throws {
        let catalogURL = RawLabKitTestSupport.repoRoot.appendingPathComponent("Shared/ai-models/catalog.json")
        let catalog = try AIModelCatalog.load(from: catalogURL)
        XCTAssertEqual(catalog.schemaVersion, 1)

        let mac = try catalog.descriptor(for: AIModelCatalog.macOSArm64Platform)
        XCTAssertEqual(mac.archiveName, "rawlab-ai-macos-arm64-03eb83b91343.tar.gz")
        XCTAssertEqual(mac.url, "https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-macos-arm64-03eb83b91343.tar.gz")
        XCTAssertEqual(mac.archiveBytes, 123_823_298)
        XCTAssertEqual(mac.unpackedBytes, 135_375_107)
        XCTAssertEqual(mac.archiveSha256, "03eb83b9134304f0795d9b6ac5ddf970f0cea20c7dbd4f6378a166574e0516ec")
        XCTAssertEqual(mac.manifestSha256, "01f7402acd3d4e40e707257a904fd24e8753d46fba9b59deba83476a4efbe0b4")
        XCTAssertEqual(mac.entries.count, 39)

        let win = try catalog.descriptor(for: AIModelCatalog.windowsX64Platform)
        XCTAssertEqual(win.archiveName, "rawlab-ai-windows-x64-1b821f236e91.tar.gz")
        XCTAssertEqual(win.url, "https://github.com/dancancer/RawLab/releases/download/assets-v1/rawlab-ai-windows-x64-1b821f236e91.tar.gz")
        XCTAssertEqual(win.archiveBytes, 248_803_849)
        XCTAssertEqual(win.unpackedBytes, 269_209_881)
        XCTAssertEqual(win.entries.count, 9)
    }

    func testHTTPSOnlyEnforcement() throws {
        let fixture = try makeSyntheticArchive(label: "https-check")
        let loopbackDesc = fixture.descriptor(url: "http://127.0.0.1:8080/model.tar.gz")
        XCTAssertThrowsError(try loopbackDesc.validatedDownloadURL(allowLoopbackHTTP: false)) { error in
            XCTAssertEqual(error as? AIModelPackageError, .insecureURL)
        }
        XCTAssertNoThrow(try loopbackDesc.validatedDownloadURL(allowLoopbackHTTP: true))

        let remoteHTTP = fixture.descriptor(url: "http://example.com/model.tar.gz")
        XCTAssertThrowsError(try remoteHTTP.validatedDownloadURL(allowLoopbackHTTP: true)) { error in
            XCTAssertEqual(error as? AIModelPackageError, .insecureURL)
        }

        let fileURL = fixture.descriptor(url: "file:///tmp/model.tar.gz")
        XCTAssertThrowsError(try fileURL.validatedDownloadURL(allowLoopbackHTTP: true)) { error in
            XCTAssertEqual(error as? AIModelPackageError, .insecureURL)
        }
    }


    func testDownloadInstallRestartAndRemove() async throws {
        let fixture = try makeSyntheticArchive(label: "valid-v1")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store", isDirectory: true)
        let desc = fixture.descriptor(url: server.url(path: "/\(fixture.archiveName)"))
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: desc,
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        XCTAssertNil(store.installedPackageURL())

        final class PhaseRecorder: @unchecked Sendable {
            private let lock = NSLock()
            private var values: [String] = []
            func append(_ value: String) { lock.lock(); values.append(value); lock.unlock() }
            var snapshot: [String] { lock.lock(); defer { lock.unlock() }; return values }
        }
        let phases = PhaseRecorder()
        let installed = try await store.downloadAndInstall { phase in
            switch phase {
            case .downloading: phases.append("downloading")
            case .verifying: phases.append("verifying")
            case .installing: phases.append("installing")
            }
        }

        XCTAssertEqual(installed.standardizedFileURL, storage.appendingPathComponent(desc.manifestSha256, isDirectory: true).standardizedFileURL)
        XCTAssertTrue(phases.snapshot.contains("downloading"))
        XCTAssertTrue(phases.snapshot.contains("verifying"))
        XCTAssertTrue(phases.snapshot.contains("installing"))
        XCTAssertEqual(store.installedPackageURL()?.standardizedFileURL, installed.standardizedFileURL)
        try assertNoStrayTempFiles(in: storage)

        var fileStat = stat()
        XCTAssertEqual(Darwin.lstat(installed.appendingPathComponent("manifest.json").path, &fileStat), 0)
        XCTAssertEqual(fileStat.st_mode & 0o777, 0o644)
        var dirStat = stat()
        XCTAssertEqual(Darwin.lstat(installed.appendingPathComponent("raw.mlmodelc").path, &dirStat), 0)
        XCTAssertEqual(dirStat.st_mode & 0o777, 0o755)

        let restartedStore = AIModelPackageStore(
            storageRoot: storage,
            descriptor: desc,
            allowLoopbackHTTP: false
        )
        XCTAssertEqual(restartedStore.installedPackageURL()?.standardizedFileURL, installed.standardizedFileURL)

        try restartedStore.removeInstalledPackages()
        XCTAssertNil(restartedStore.installedPackageURL())
        XCTAssertFalse(FileManager.default.fileExists(atPath: installed.path))
    }

    func testStaleCrashTempFilesCleanedUpAtStartOfInstall() async throws {
        let fixture = try makeSyntheticArchive(label: "stale-cleanup")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-stale", isDirectory: true)
        try FileManager.default.createDirectory(at: storage, withIntermediateDirectories: true)
        let stalePart = storage.appendingPathComponent(".download-crashed.part")
        let staleStaging = storage.appendingPathComponent(".staging-crashed", isDirectory: true)
        try Data("leftover".utf8).write(to: stalePart)
        try FileManager.default.createDirectory(at: staleStaging, withIntermediateDirectories: true)
        try Data("leftover".utf8).write(to: staleStaging.appendingPathComponent("junk.bin"))

        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        let installed = try await store.downloadAndInstall()
        XCTAssertEqual(store.installedPackageURL()?.standardizedFileURL, installed.standardizedFileURL)
        XCTAssertFalse(FileManager.default.fileExists(atPath: stalePart.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: staleStaging.path))
        try assertNoStrayTempFiles(in: storage)
    }

    func testSecondDigestCountsAsNotInstalledAndRemovesOlderAfterInstall() async throws {
        let first = try makeSyntheticArchive(label: "v1", manifestExtra: "v1")
        let second = try makeSyntheticArchive(label: "v2", manifestExtra: "v2")
        XCTAssertNotEqual(first.manifestSha256, second.manifestSha256)

        let storage = tempRoot.appendingPathComponent("store-upgrade", isDirectory: true)
        let server1 = try LoopbackHTTPServer(mode: .file(first.archiveURL))
        defer { server1.stop() }
        let store1 = AIModelPackageStore(
            storageRoot: storage,
            descriptor: first.descriptor(url: server1.url(path: "/v1.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        let dir1 = try await store1.downloadAndInstall()
        XCTAssertTrue(FileManager.default.fileExists(atPath: dir1.path))

        let server2 = try LoopbackHTTPServer(mode: .file(second.archiveURL))
        defer { server2.stop() }
        let store2 = AIModelPackageStore(
            storageRoot: storage,
            descriptor: second.descriptor(url: server2.url(path: "/v2.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        XCTAssertNil(store2.installedPackageURL())

        let dir2 = try await store2.downloadAndInstall()
        XCTAssertEqual(store2.installedPackageURL()?.standardizedFileURL, dir2.standardizedFileURL)
        XCTAssertTrue(FileManager.default.fileExists(atPath: dir2.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: dir1.path))
        try assertNoStrayTempFiles(in: storage)
    }

    func testResolutionOrderOverrideThenDownloadedThenBundled() async throws {
        let fixture = try makeSyntheticArchive(label: "order")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-order", isDirectory: true)
        let overrideDir = tempRoot.appendingPathComponent("override", isDirectory: true)
        let bundledDir = tempRoot.appendingPathComponent("bundled", isDirectory: true)
        try FileManager.default.createDirectory(at: overrideDir, withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: bundledDir, withIntermediateDirectories: true)
        try Data("{}".utf8).write(to: bundledDir.appendingPathComponent("manifest.json"))

        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )

        XCTAssertEqual(store.resolveModelDirectory(override: overrideDir, bundled: bundledDir), .override(overrideDir))
        XCTAssertEqual(store.resolveModelDirectory(override: nil, bundled: bundledDir), .bundled(bundledDir))
        XCTAssertNil(store.resolveModelDirectory(override: nil, bundled: nil))

        let downloadedDir = try await store.downloadAndInstall()
        XCTAssertEqual(store.resolveModelDirectory(override: overrideDir, bundled: bundledDir), .override(overrideDir))
        XCTAssertEqual(store.resolveModelDirectory(override: nil, bundled: bundledDir), .downloaded(downloadedDir))

        try store.removeInstalledPackages()
        XCTAssertEqual(store.resolveModelDirectory(override: nil, bundled: bundledDir), .bundled(bundledDir))
    }


    func testWrongArchiveSizeRejectedWithoutParsing() async throws {
        let fixture = try makeSyntheticArchive(label: "wrong-size")
        let truncated = tempRoot.appendingPathComponent("truncated.bin")
        let original = try Data(contentsOf: fixture.archiveURL)
        try original.prefix(max(1, original.count - 5)).write(to: truncated)

        let server = try LoopbackHTTPServer(mode: .file(truncated))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-size", isDirectory: true)
        var unpackCalled = false
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024,
            onBeforeUnpack: { unpackCalled = true }
        )

        do {
            _ = try await store.downloadAndInstall()
            XCTFail("Expected archiveSizeMismatch")
        } catch let error as AIModelPackageError {
            if case .archiveSizeMismatch = error {
            } else {
                XCTFail("Unexpected error: \(error)")
            }
        }
        XCTAssertFalse(unpackCalled, "Must not decompress or parse when archive size is wrong")
        try assertNothingInstalledOrLeftOver(store: store, in: storage)
    }

    func testDeclaredContentLengthMatchingButShortBodyFailsCleanly() async throws {
        let fixture = try makeSyntheticArchive(label: "short-body")
        let original = try Data(contentsOf: fixture.archiveURL)
        let shortBody = original.prefix(max(1, original.count / 2))

        let server = try LoopbackHTTPServer(mode: .customResponse(
            declaredLength: Int(fixture.archiveBytes),
            body: Data(shortBody)
        ))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-short-body", isDirectory: true)
        var unpackCalled = false
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024,
            onBeforeUnpack: { unpackCalled = true }
        )

        do {
            _ = try await store.downloadAndInstall()
            XCTFail("Expected failure when body is shorter than declared Content-Length")
        } catch is AIModelPackageError {
        }
        XCTAssertFalse(unpackCalled, "Must not unpack a short body")
        try assertNothingInstalledOrLeftOver(store: store, in: storage)
    }

    func testBodyLongerThanDescribedFailsCleanly() async throws {
        let fixture = try makeSyntheticArchive(label: "long-body")
        let original = try Data(contentsOf: fixture.archiveURL)
        var longerBody = original
        longerBody.append(Data(repeating: 0xEE, count: 256))

        let server = try LoopbackHTTPServer(mode: .customResponse(
            declaredLength: nil,
            body: longerBody
        ))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-long-body", isDirectory: true)
        var unpackCalled = false
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024,
            onBeforeUnpack: { unpackCalled = true }
        )

        do {
            _ = try await store.downloadAndInstall()
            XCTFail("Expected archiveSizeMismatch when streamed body exceeds described size")
        } catch let error as AIModelPackageError {
            if case .archiveSizeMismatch = error {
            } else {
                XCTFail("Unexpected error: \(error)")
            }
        }
        XCTAssertFalse(unpackCalled, "Must not unpack an oversized body")
        try assertNothingInstalledOrLeftOver(store: store, in: storage)
    }

    func testWrongArchiveDigestRejectedWithoutParsing() async throws {
        let fixture = try makeSyntheticArchive(label: "wrong-digest")
        let garbage = tempRoot.appendingPathComponent("garbage.bin")
        try Data(repeating: 0x5A, count: Int(fixture.archiveBytes)).write(to: garbage)

        let server = try LoopbackHTTPServer(mode: .file(garbage))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-digest", isDirectory: true)
        var unpackCalled = false
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024,
            onBeforeUnpack: { unpackCalled = true }
        )

        do {
            _ = try await store.downloadAndInstall()
            XCTFail("Expected archiveDigestMismatch")
        } catch let error as AIModelPackageError {
            if case .archiveDigestMismatch = error {
            } else {
                XCTFail("Unexpected error: \(error)")
            }
        }
        XCTAssertFalse(unpackCalled, "Must not decompress or parse when archive SHA-256 is wrong")
        try assertNothingInstalledOrLeftOver(store: store, in: storage)
    }


    func testHostileArchivePathTraversalBlocked() async throws {
        let storageParent = tempRoot.appendingPathComponent("traversal-parent", isDirectory: true)
        try FileManager.default.createDirectory(at: storageParent, withIntermediateDirectories: true)
        let storage = storageParent.appendingPathComponent("store", isDirectory: true)
        let escapeOneLevel = storage.appendingPathComponent("escaped-traversal.txt")
        let escapeTwoLevels = storageParent.appendingPathComponent("escaped-traversal.txt")

        let hostile = try makeHostileArchive(kind: .pathTraversal("../escaped-traversal.txt"))
        try await assertHostileArchiveRejected(hostile, storage: storage)
        XCTAssertFalse(FileManager.default.fileExists(atPath: escapeOneLevel.path))
        XCTAssertFalse(FileManager.default.fileExists(atPath: escapeTwoLevels.path))
    }

    func testHostileArchiveAbsolutePathBlocked() async throws {
        let storage = tempRoot.appendingPathComponent("store-abs", isDirectory: true)
        let absTarget = tempRoot.appendingPathComponent("escaped-absolute.txt")
        let hostile = try makeHostileArchive(kind: .absolutePath(absTarget.path))
        try await assertHostileArchiveRejected(hostile, storage: storage)
        XCTAssertFalse(FileManager.default.fileExists(atPath: absTarget.path))
    }

    func testHostileArchiveSymlinkBlocked() async throws {
        let storage = tempRoot.appendingPathComponent("store-symlink", isDirectory: true)
        let hostile = try makeHostileArchive(kind: .symlinkAtDescribedPath)
        try await assertHostileArchiveRejected(hostile, storage: storage)
    }

    func testHostileArchiveSymlinkWriteThroughBlocked() async throws {
        let storage = tempRoot.appendingPathComponent("store-sym-escape", isDirectory: true)
        let escapeTarget = tempRoot.appendingPathComponent("sym-escaped.txt")
        let hostile = try makeHostileArchive(kind: .symlinkWriteThrough(targetDir: tempRoot.path, fileName: "sym-escaped.txt"))
        try await assertHostileArchiveRejected(hostile, storage: storage)
        XCTAssertFalse(FileManager.default.fileExists(atPath: escapeTarget.path))
    }

    func testHostileArchiveHardLinkAtDescribedPathBlocked() async throws {
        let storage = tempRoot.appendingPathComponent("store-hardlink", isDirectory: true)
        let hostile = try makeHostileArchive(kind: .hardLinkAtDescribedPath)
        let error = try await assertHostileArchiveRejected(hostile, storage: storage)
        if case .memberVerificationFailed(let detail) = error {
            XCTAssertTrue(detail.contains("hard link"), "Expected hard link rejection, got: \(detail)")
        } else {
            XCTFail("Expected memberVerificationFailed for hard link, got: \(error)")
        }
    }

    func testHostileArchiveExtraMemberBlocked() async throws {
        let storage = tempRoot.appendingPathComponent("store-extra", isDirectory: true)
        let hostile = try makeHostileArchive(kind: .extraMember)
        try await assertHostileArchiveRejected(hostile, storage: storage)
    }

    func testHostileArchiveWrongMemberSizeBlocked() async throws {
        let storage = tempRoot.appendingPathComponent("store-wrong-member-size", isDirectory: true)
        let hostile = try makeHostileArchive(kind: .wrongMemberSize)
        try await assertHostileArchiveRejected(hostile, storage: storage)
    }

    func testStagingTreeVerificationDefenseInDepth() throws {
        let fixture = try makeSyntheticArchive(label: "defense")
        let desc = fixture.descriptor(url: "https://example.com/m.tar.gz")
        let store = AIModelPackageStore(storageRoot: tempRoot.appendingPathComponent("s"), descriptor: desc)

        func makeCleanStaging() throws -> URL {
            let dir = tempRoot.appendingPathComponent("staging-\(UUID().uuidString)", isDirectory: true)
            try FileManager.default.createDirectory(at: dir.appendingPathComponent("raw.mlmodelc/weights"), withIntermediateDirectories: true)
            for (rel, content) in fixture.fileContents {
                try content.write(to: dir.appendingPathComponent(rel))
            }
            return dir
        }

        let clean = try makeCleanStaging()
        XCTAssertNoThrow(try store.verifyAndNormalizeStagingTree(at: clean, descriptor: desc, cancellation: AIModelInstallCancellation()))

        let extra = try makeCleanStaging()
        try Data("surprise".utf8).write(to: extra.appendingPathComponent("extra.txt"))
        XCTAssertThrowsError(try store.verifyAndNormalizeStagingTree(at: extra, descriptor: desc, cancellation: AIModelInstallCancellation()))

        let symlinked = try makeCleanStaging()
        let lic = symlinked.appendingPathComponent("DualDn-LICENSE.txt")
        try FileManager.default.removeItem(at: lic)
        try FileManager.default.createSymbolicLink(at: lic, withDestinationURL: symlinked.appendingPathComponent("manifest.json"))
        XCTAssertThrowsError(try store.verifyAndNormalizeStagingTree(at: symlinked, descriptor: desc, cancellation: AIModelInstallCancellation()))

        let hardlinked = try makeCleanStaging()
        let target = hardlinked.appendingPathComponent("DualDn-LICENSE.txt")
        let externalLink = tempRoot.appendingPathComponent("external-hardlink-\(UUID().uuidString)")
        try FileManager.default.linkItem(at: target, to: externalLink)
        XCTAssertThrowsError(try store.verifyAndNormalizeStagingTree(at: hardlinked, descriptor: desc, cancellation: AIModelInstallCancellation()))

        let tampered = try makeCleanStaging()
        let manifestURL = tampered.appendingPathComponent("manifest.json")
        var bytes = try Data(contentsOf: manifestURL)
        bytes[0] ^= 0xFF
        try bytes.write(to: manifestURL)
        XCTAssertThrowsError(try store.verifyAndNormalizeStagingTree(at: tampered, descriptor: desc, cancellation: AIModelInstallCancellation()))
    }


    func testCancelMidDownloadLeavesNoPartialOrTempFiles() async throws {
        let fixture = try makeSyntheticArchive(label: "cancel")
        let server = try LoopbackHTTPServer(mode: .stalledFile(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-cancel", isDirectory: true)
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )

        let cancellation = AIModelInstallCancellation()
        final class WriteSignal: @unchecked Sendable {
            private let lock = NSLock()
            private var signaled = false
            private var writtenBytes: UInt64 = 0
            let semaphore = DispatchSemaphore(value: 0)
            func record(_ bytes: UInt64) {
                guard bytes > 0 else { return }
                lock.lock()
                writtenBytes = max(writtenBytes, bytes)
                let shouldSignal = !signaled
                signaled = true
                lock.unlock()
                if shouldSignal { semaphore.signal() }
            }
            var maxWritten: UInt64 { lock.lock(); defer { lock.unlock() }; return writtenBytes }
        }
        let signal = WriteSignal()

        let task = Task {
            try await store.downloadAndInstall(cancellation: cancellation) { phase in
                if case .downloading(let completed, _) = phase {
                    signal.record(completed)
                }
            }
        }

        XCTAssertEqual(signal.semaphore.wait(timeout: .now() + 5), .success, "Client should write non-zero bytes before cancel")
        XCTAssertGreaterThan(signal.maxWritten, 0)
        cancellation.cancel()

        do {
            _ = try await task.value
            XCTFail("Expected cancelled")
        } catch let error as AIModelPackageError {
            XCTAssertEqual(error, .cancelled)
        }
        try assertNothingInstalledOrLeftOver(store: store, in: storage)
    }

    func testCancelDuringFinalCommitShowsTruthfulInstalledState() throws {
        let fixture = try makeSyntheticArchive(label: "cancel-commit")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-cancel-commit", isDirectory: true)
        let desc = fixture.descriptor(url: server.url(path: "/m.tar.gz"))

        final class ManagerBox: @unchecked Sendable {
            var manager: AIModelPackageManager?
        }
        let box = ManagerBox()

        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: desc,
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024,
            onBeforeCommit: {
                DispatchQueue.main.sync {
                    box.manager?.cancelDownload()
                }
            }
        )

        let manager = AIModelPackageManager(store: store, isRuntimeSupported: { true })
        box.manager = manager

        var changeCallbacks = 0
        let settled = expectation(description: "Manager settles on truthful installed state after commit-window cancel")
        var cancellable: AnyCancellable?
        manager.onInstallStateChanged = { changeCallbacks += 1 }
        cancellable = manager.$state.dropFirst().sink { state in
            if state.isDownloadedInstalled {
                settled.fulfill()
            }
        }
        defer { cancellable?.cancel() }

        manager.startDownload()
        wait(for: [settled], timeout: 5)

        XCTAssertTrue(manager.state.isDownloadedInstalled)
        XCTAssertNotNil(store.installedPackageURL())
        XCTAssertEqual(changeCallbacks, 1, "Install listeners must be notified exactly once")
        try assertNoStrayTempFiles(in: storage)
    }

    func testDiskSpaceRefusalStopsBeforeNetworkRequest() async throws {
        let fixture = try makeSyntheticArchive(label: "disk-full")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-disk", isDirectory: true)
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024,
            availableSpaceProvider: { _ in 100 }
        )

        do {
            _ = try await store.downloadAndInstall()
            XCTFail("Expected insufficientDiskSpace")
        } catch let error as AIModelPackageError {
            if case .insufficientDiskSpace = error {
            } else {
                XCTFail("Unexpected error: \(error)")
            }
        }
        XCTAssertEqual(server.requestCount, 0, "Disk space refusal must occur before any network request")
        XCTAssertNil(store.installedPackageURL())
        XCTAssertFalse(FileManager.default.fileExists(atPath: storage.path))
    }

    func testHTTP404AndInsecureRedirectHandledCleanly() async throws {
        let fixture = try makeSyntheticArchive(label: "http-errors")

        let server404 = try LoopbackHTTPServer(mode: .status(404))
        defer { server404.stop() }
        let storage = tempRoot.appendingPathComponent("store-404", isDirectory: true)
        let store404 = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: server404.url(path: "/missing.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        do {
            _ = try await store404.downloadAndInstall()
            XCTFail("Expected httpNotFound")
        } catch let error as AIModelPackageError {
            XCTAssertEqual(error, .httpNotFound)
            XCTAssertTrue(error.localizedDescription.contains("404"))
        }
        try assertNoStrayTempFiles(in: storage)

        let serverRedirect = try LoopbackHTTPServer(mode: .redirect("http://example.com/downgrade.tar.gz"))
        defer { serverRedirect.stop() }
        let storeRedirect = AIModelPackageStore(
            storageRoot: storage,
            descriptor: fixture.descriptor(url: serverRedirect.url(path: "/redirect.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        do {
            _ = try await storeRedirect.downloadAndInstall()
            XCTFail("Expected insecureURL on non-loopback HTTP redirect")
        } catch let error as AIModelPackageError {
            XCTAssertEqual(error, .insecureURL)
        }
        try assertNoStrayTempFiles(in: storage)
    }

    /// The Mac and its hotspot users rely on this default: only iOS asks before mobile data.
    func testManagerDownloadsOverExpensiveNetworksUnlessToldOtherwise() throws {
        let fixture = try makeSyntheticArchive(label: "expensive-default")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }
        let store = AIModelPackageStore(
            storageRoot: tempRoot.appendingPathComponent("store-expensive-default", isDirectory: true),
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        let started = expectation(description: "session configured")
        store.configureDownloadSession = { config in
            XCTAssertTrue(config.allowsExpensiveNetworkAccess)
            started.fulfill()
        }
        let manager = AIModelPackageManager(store: store, isRuntimeSupported: { true })
        let installed = expectation(description: "installed")
        let cancellable = manager.$state.dropFirst().sink { if $0.isDownloadedInstalled { installed.fulfill() } }
        defer { cancellable.cancel() }
        manager.startDownload()
        wait(for: [started, installed], timeout: 5)
    }

    func testManagerStateMachineDoesNotAutoDownloadAndSupportsRetryAndRemove() throws {
        let fixture = try makeSyntheticArchive(label: "manager")
        let server = try LoopbackHTTPServer(mode: .status(503))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-manager", isDirectory: true)
        let desc = fixture.descriptor(url: server.url(path: "/m.tar.gz"))
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: desc,
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )

        let manager = AIModelPackageManager(store: store, isRuntimeSupported: { true })
        XCTAssertEqual(manager.state, .notInstalled(downloadBytes: desc.archiveBytes, unpackedBytes: desc.unpackedBytes))
        XCTAssertEqual(server.requestCount, 0, "Manager init must never start a network request")

        var changeCallbacks = 0
        manager.onInstallStateChanged = { changeCallbacks += 1 }

        let failedExp = expectation(description: "Manager reaches failed state")
        let installedExp = expectation(description: "Manager reaches installed state")
        let cancellable = manager.$state.dropFirst().sink { state in
            if case .failed = state {
                failedExp.fulfill()
            } else if state.isDownloadedInstalled {
                installedExp.fulfill()
            }
        }
        defer { cancellable.cancel() }

        manager.startDownload()
        wait(for: [failedExp], timeout: 5)
        guard case .failed = manager.state else {
            return XCTFail("Expected failed state after HTTP 503, got \(manager.state)")
        }
        XCTAssertEqual(server.requestCount, 1)
        XCTAssertEqual(changeCallbacks, 0, "A failed download must not report an install change")
        try assertNoStrayTempFiles(in: storage)

        server.setMode(.file(fixture.archiveURL))
        manager.startDownload()
        wait(for: [installedExp], timeout: 5)
        XCTAssertEqual(server.requestCount, 2)

        XCTAssertTrue(manager.state.isDownloadedInstalled, "Expected downloaded installed state, got \(manager.state)")
        XCTAssertEqual(changeCallbacks, 1)

        manager.removeDownloadedModel()
        XCTAssertEqual(manager.state, .notInstalled(downloadBytes: desc.archiveBytes, unpackedBytes: desc.unpackedBytes))
        XCTAssertEqual(changeCallbacks, 2)

        let unsupported = AIModelPackageManager(store: store, isRuntimeSupported: { false })
        XCTAssertEqual(unsupported.state, .unavailable)
    }

    @MainActor
    func testHardwareUnavailableHidesDownloadButKeepsInstalledRemovable() async throws {
        let fixture = try makeSyntheticArchive(label: "hw-gate")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-hw-gate", isDirectory: true)
        let desc = fixture.descriptor(url: server.url(path: "/m.tar.gz"))
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: desc,
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )

        let noHardware = AIModelPackageManager(
            store: store,
            isRuntimeSupported: { true },
            isHardwareAvailable: { false }
        )
        XCTAssertEqual(noHardware.state, .unavailable)
        noHardware.startDownload()
        XCTAssertEqual(noHardware.state, .unavailable)
        XCTAssertEqual(server.requestCount, 0)

        let installed = try await store.downloadAndInstall()
        XCTAssertEqual(server.requestCount, 1)

        var hardwareAvailable = false
        let installedNoHardware = AIModelPackageManager(
            store: store,
            isRuntimeSupported: { true },
            isHardwareAvailable: { hardwareAvailable }
        )
        XCTAssertEqual(
            installedNoHardware.state,
            .installed(.downloaded(installed), unpackedBytes: desc.unpackedBytes, removeError: nil)
        )
        installedNoHardware.startDownload()
        XCTAssertEqual(server.requestCount, 1, "startDownload must refuse when already installed")

        installedNoHardware.removeDownloadedModel()
        XCTAssertEqual(installedNoHardware.state, .unavailable)
        XCTAssertNil(store.installedPackageURL())

        hardwareAvailable = true
        installedNoHardware.refresh()
        XCTAssertEqual(
            installedNoHardware.state,
            .notInstalled(downloadBytes: desc.archiveBytes, unpackedBytes: desc.unpackedBytes)
        )
    }

    func testRemoveInstalledPackagesRenamesAtomicallyBeforeDeletingAndSweepsRemovingDirs() async throws {
        let fixture = try makeSyntheticArchive(label: "atomic-remove")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-atomic-remove", isDirectory: true)
        let desc = fixture.descriptor(url: server.url(path: "/m.tar.gz"))
        let installStore = AIModelPackageStore(
            storageRoot: storage,
            descriptor: desc,
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        let installed = try await installStore.downloadAndInstall()
        XCTAssertTrue(FileManager.default.fileExists(atPath: installed.path))

        let externalTarget = tempRoot.appendingPathComponent("symlink-target", isDirectory: true)
        try FileManager.default.createDirectory(at: externalTarget, withIntermediateDirectories: true)
        let sentinelFile = externalTarget.appendingPathComponent("keep.txt")
        try Data("keep".utf8).write(to: sentinelFile)
        let straySymlink = storage.appendingPathComponent("stray-link")
        try FileManager.default.createSymbolicLink(at: straySymlink, withDestinationURL: externalTarget)

        var removedPaths: [URL] = []
        let failingDeleteStore = AIModelPackageStore(
            storageRoot: storage,
            descriptor: desc,
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024,
            removeItemHandler: { url in
                removedPaths.append(url)
                if url.lastPathComponent.hasPrefix(".removing-") {
                    XCTAssertFalse(FileManager.default.fileExists(atPath: installed.path))
                    throw NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY), userInfo: [NSLocalizedDescriptionKey: "Simulated busy"])
                }
                try FileManager.default.removeItem(at: url)
            }
        )

        XCTAssertThrowsError(try failingDeleteStore.removeInstalledPackages()) { error in
            guard case AIModelPackageError.removeFailed = error else {
                return XCTFail("Expected removeFailed, got \(error)")
            }
        }
        XCTAssertTrue(removedPaths.contains { $0.lastPathComponent.hasPrefix(".removing-") },
                      "Installed directory must be atomically renamed to .removing-* before deletion")
        XCTAssertFalse(FileManager.default.fileExists(atPath: installed.path),
                       "Installed path must already be gone even if deleting .removing-* fails")
        XCTAssertNil(failingDeleteStore.installedPackageURL())
        XCTAssertTrue(FileManager.default.fileExists(atPath: sentinelFile.path),
                      "Symlink removal must never delete through to external target")

        let leftoverBefore = try FileManager.default.contentsOfDirectory(at: storage, includingPropertiesForKeys: nil)
        XCTAssertTrue(leftoverBefore.contains { $0.lastPathComponent.hasPrefix(".removing-") })
        installStore.cleanupStaleTempItems()
        let leftoverAfter = try FileManager.default.contentsOfDirectory(at: storage, includingPropertiesForKeys: nil)
        XCTAssertFalse(leftoverAfter.contains { $0.lastPathComponent.hasPrefix(".removing-") })
    }

    @MainActor
    func testFailedRemovalPreservesInstalledStateAndRefusesDownload() async throws {
        let fixture = try makeSyntheticArchive(label: "remove-failed")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        let storage = tempRoot.appendingPathComponent("store-remove-failed", isDirectory: true)
        let desc = fixture.descriptor(url: server.url(path: "/m.tar.gz"))
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: desc,
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        let installed = try await store.downloadAndInstall()
        XCTAssertEqual(server.requestCount, 1)

        let manager = AIModelPackageManager(store: store, isRuntimeSupported: { true })
        var changeCallbacks = 0
        manager.onInstallStateChanged = { changeCallbacks += 1 }
        XCTAssertEqual(
            manager.state,
            .installed(.downloaded(installed), unpackedBytes: desc.unpackedBytes, removeError: nil)
        )

        XCTAssertEqual(Darwin.chmod(storage.path, 0o555), 0)
        defer { _ = Darwin.chmod(storage.path, 0o755) }

        manager.removeDownloadedModel()
        guard case .installed(.downloaded(let stillInstalled), let bytes, let removeError) = manager.state else {
            return XCTFail("Failed removal must keep .installed state with removeError, got \(manager.state)")
        }
        XCTAssertEqual(stillInstalled.standardizedFileURL, installed.standardizedFileURL)
        XCTAssertEqual(bytes, desc.unpackedBytes)
        if case .removeFailed = removeError {
        } else {
            XCTFail("Expected .removeFailed error on installed state, got \(String(describing: removeError))")
        }
        XCTAssertEqual(changeCallbacks, 0, "Failed removal with package still on disk must not notify install change")
        XCTAssertEqual(store.installedPackageURL()?.standardizedFileURL, installed.standardizedFileURL)

        manager.startDownload()
        XCTAssertEqual(server.requestCount, 1, "startDownload must not download when package is still installed")

        XCTAssertEqual(Darwin.chmod(storage.path, 0o755), 0)
        manager.removeDownloadedModel()
        XCTAssertEqual(manager.state, .notInstalled(downloadBytes: desc.archiveBytes, unpackedBytes: desc.unpackedBytes))
        XCTAssertEqual(changeCallbacks, 1)
        XCTAssertNil(store.installedPackageURL())
    }

    func testAccessTrackerRefCountsReadersAndPublishesTransitions() {
        let tracker = AIModelAccessTracker()
        var notifications = 0
        let cancellable = tracker.didChange.sink { notifications += 1 }
        defer { cancellable.cancel() }

        XCTAssertFalse(tracker.hasActiveReaders)
        let first = tracker.beginReader()
        XCTAssertTrue(tracker.hasActiveReaders)
        XCTAssertEqual(tracker.activeReaderCount, 1)
        XCTAssertEqual(notifications, 1)

        let second = tracker.beginReader()
        XCTAssertEqual(tracker.activeReaderCount, 2)
        XCTAssertEqual(notifications, 1, "Only 0->1 and 1->0 transitions need to notify UI")

        first.end()
        first.end()
        XCTAssertTrue(tracker.hasActiveReaders)
        XCTAssertEqual(tracker.activeReaderCount, 1)
        XCTAssertEqual(notifications, 1)

        second.end()
        XCTAssertFalse(tracker.hasActiveReaders)
        XCTAssertEqual(tracker.activeReaderCount, 0)
        XCTAssertEqual(notifications, 2)
    }

    func testArchiveUnpackStopsImmediatelyOnCancellationAndMapsDiskFull() throws {
        let fixture = try makeSyntheticArchive(label: "archive-guards")

        // 1. Mid-unpack cancellation stops streaming immediately without finishing remaining files.
        let cancelStaging = tempRoot.appendingPathComponent("cancel-staging", isDirectory: true)
        try FileManager.default.createDirectory(at: cancelStaging, withIntermediateDirectories: true)
        let cancellation = AIModelInstallCancellation()
        var chunksSeen = 0
        XCTAssertThrowsError(
            try AIModelPackageArchive.extract(
                at: fixture.archiveURL,
                to: cancelStaging,
                maxUnpackedBytes: fixture.unpackedBytes,
                cancellation: cancellation
            ) { _, _ in
                chunksSeen += 1
                cancellation.cancel()
            }
        ) { error in
            XCTAssertEqual(error as? AIModelPackageError, .cancelled)
        }
        XCTAssertEqual(chunksSeen, 1, "Unpacker must stop after cancellation without writing further entries")

        // 2. ENOSPC during streaming write maps cleanly to .diskFull.
        let fullStaging = tempRoot.appendingPathComponent("full-staging", isDirectory: true)
        try FileManager.default.createDirectory(at: fullStaging, withIntermediateDirectories: true)
        XCTAssertThrowsError(
            try AIModelPackageArchive.extract(
                at: fixture.archiveURL,
                to: fullStaging,
                maxUnpackedBytes: fixture.unpackedBytes,
                cancellation: AIModelInstallCancellation()
            ) { _, _ in
                throw AIModelPackageStore.mapPosixErrno(ENOSPC)
            }
        ) { error in
            XCTAssertEqual(error as? AIModelPackageError, .diskFull)
        }
    }

    func testStreamingArchiveRejectsCutOffSecondMemberLinksAndOversizedPayload() throws {
        let fixture = try makeSyntheticArchive(label: "archive-edges")
        let validBytes = try Data(contentsOf: fixture.archiveURL)

        // 1. Cut-off / truncated gzip stream.
        for cut in [10, validBytes.count / 2, validBytes.count - 3] where cut > 0 && cut < validBytes.count {
            let cutURL = tempRoot.appendingPathComponent("cutoff-\(cut).tar.gz")
            try validBytes.prefix(cut).write(to: cutURL)
            let staging = tempRoot.appendingPathComponent("staging-cut-\(cut)", isDirectory: true)
            try FileManager.default.createDirectory(at: staging, withIntermediateDirectories: true)
            XCTAssertThrowsError(
                try AIModelPackageArchive.extract(
                    at: cutURL,
                    to: staging,
                    maxUnpackedBytes: fixture.unpackedBytes,
                    cancellation: AIModelInstallCancellation()
                ),
                "Cut-off archive at \(cut) bytes must fail"
            )
        }

        // 2. Second concatenated gzip member and trailing bytes.
        for (suffixName, extra) in [("second-member", validBytes), ("trailing-junk", Data([0x42, 0x00]))] {
            let multiURL = tempRoot.appendingPathComponent("\(suffixName).tar.gz")
            var combined = validBytes
            combined.append(extra)
            try combined.write(to: multiURL)
            let staging = tempRoot.appendingPathComponent("staging-\(suffixName)", isDirectory: true)
            try FileManager.default.createDirectory(at: staging, withIntermediateDirectories: true)
            XCTAssertThrowsError(
                try AIModelPackageArchive.extract(
                    at: multiURL,
                    to: staging,
                    maxUnpackedBytes: fixture.unpackedBytes * 4,
                    cancellation: AIModelInstallCancellation()
                )
            ) { error in
                guard case .memberVerificationFailed = error as? AIModelPackageError else {
                    return XCTFail("Expected memberVerificationFailed for \(suffixName), got \(error)")
                }
            }
        }

        // 3. Too long: unpacked bytes exceed catalog limit by even 1 byte.
        let tooLongStaging = tempRoot.appendingPathComponent("staging-toolong", isDirectory: true)
        try FileManager.default.createDirectory(at: tooLongStaging, withIntermediateDirectories: true)
        XCTAssertThrowsError(
            try AIModelPackageArchive.extract(
                at: fixture.archiveURL,
                to: tooLongStaging,
                maxUnpackedBytes: fixture.unpackedBytes - 1,
                cancellation: AIModelInstallCancellation()
            )
        ) { error in
            guard case .memberVerificationFailed = error as? AIModelPackageError else {
                return XCTFail("Expected memberVerificationFailed when exceeding maxUnpackedBytes, got \(error)")
            }
        }

        // 4. Direct archive-level rejection of symlink and hard link before verifyAndNormalizeStagingTree.
        for kind in [HostileKind.symlinkAtDescribedPath, .hardLinkAtDescribedPath] {
            let hostile = try makeHostileArchive(kind: kind)
            let staging = tempRoot.appendingPathComponent("staging-link-\(UUID().uuidString)", isDirectory: true)
            try FileManager.default.createDirectory(at: staging, withIntermediateDirectories: true)
            XCTAssertThrowsError(
                try AIModelPackageArchive.extract(
                    at: hostile.archiveURL,
                    to: staging,
                    maxUnpackedBytes: hostile.unpackedBytes + 4096,
                    cancellation: AIModelInstallCancellation()
                )
            ) { error in
                guard case .memberVerificationFailed = error as? AIModelPackageError else {
                    return XCTFail("Expected memberVerificationFailed for link archive, got \(error)")
                }
            }
        }
    }

    func testRealModelPackagesMatchSystemTarBitForBit() throws {
        let repoRoot = URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .deletingLastPathComponent()
        var sharedRoots: [URL] = [repoRoot.appendingPathComponent(".cache/shared")]
        let gitProc = Process()
        let gitPipe = Pipe()
        gitProc.executableURL = URL(fileURLWithPath: "/usr/bin/git")
        gitProc.arguments = ["-C", repoRoot.path, "rev-parse", "--path-format=absolute", "--git-common-dir"]
        gitProc.standardOutput = gitPipe
        if (try? gitProc.run()) != nil {
            gitProc.waitUntilExit()
            let text = String(decoding: gitPipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
                .trimmingCharacters(in: .whitespacesAndNewlines)
            if !text.isEmpty {
                let commonRoot = URL(fileURLWithPath: text).deletingLastPathComponent()
                sharedRoots.insert(commonRoot.appendingPathComponent(".cache/shared"), at: 0)
            }
        }
        let syntheticFixture = try makeSyntheticArchive(label: "tar-parity")
        var candidates: [(String, URL)] = [("synthetic", syntheticFixture.archiveURL)]
        for (label, rel) in [
            ("object-coreml", "sam21/object/archives/rawlab-ai-object-mask-coreml-c5877e89e410.tar.gz"),
            ("mac-denoise", "ai-models/archives/rawlab-ai-macos-arm64-049e6acf5d19.tar.gz"),
        ] {
            if let found = sharedRoots.map({ $0.appendingPathComponent(rel) }).first(where: { FileManager.default.isReadableFile(atPath: $0.path) }) {
                candidates.append((label, found))
            }
        }

        func snapshotTree(_ root: URL) throws -> [String: String] {
            var out: [String: String] = [:]
            let fm = FileManager.default
            guard let enumerator = fm.enumerator(at: root, includingPropertiesForKeys: [.isDirectoryKey, .isRegularFileKey]) else {
                return out
            }
            for case let item as URL in enumerator {
                let rel = String(item.path.dropFirst(root.path.count + 1))
                let vals = try item.resourceValues(forKeys: [.isDirectoryKey, .isRegularFileKey])
                if vals.isDirectory == true {
                    out[rel] = "dir"
                } else if vals.isRegularFile == true {
                    let digest = try AIModelPackageStore.sha256File(at: item, cancellation: AIModelInstallCancellation())
                    out[rel] = "file:\(digest)"
                }
            }
            return out
        }

        for (label, archiveURL) in candidates where FileManager.default.isReadableFile(atPath: archiveURL.path) {
            let streamDir = tempRoot.appendingPathComponent("real-stream-\(label)", isDirectory: true)
            let tarDir = tempRoot.appendingPathComponent("real-tar-\(label)", isDirectory: true)
            try FileManager.default.createDirectory(at: streamDir, withIntermediateDirectories: true)
            try FileManager.default.createDirectory(at: tarDir, withIntermediateDirectories: true)

            try AIModelPackageArchive.extract(
                at: archiveURL,
                to: streamDir,
                maxUnpackedBytes: 1024 * 1024 * 1024,
                maxEntries: 4096,
                cancellation: AIModelInstallCancellation()
            )

            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
            proc.arguments = ["-xzf", archiveURL.path, "-C", tarDir.path]
            try proc.run()
            proc.waitUntilExit()
            XCTAssertEqual(proc.terminationStatus, 0, "Reference /usr/bin/tar failed on \(label)")

            let streamSnap = try snapshotTree(streamDir)
            let tarSnap = try snapshotTree(tarDir)
            XCTAssertFalse(streamSnap.isEmpty, "Extracted tree for \(label) must not be empty")
            XCTAssertEqual(streamSnap, tarSnap, "Streaming unpacker must match /usr/bin/tar bit-for-bit on \(label)")
        }
        print("tar parity compared: \(candidates.map(\.0).joined(separator: ", "))")
    }

    func testDirectUnpackerGuardsRejectMalformedAndHostileArchives() throws {
        // 1. Unsafe paths (../ and absolute) with generous size limit must fail specifically on path check.
        for (idx, unsafe) in ["../escape.txt", "/etc/passwd"].enumerated() {
            let url = tempRoot.appendingPathComponent("direct-unsafe-\(idx).tar.gz")
            try writeRawUstarGz(to: url, entries: [(name: unsafe, payload: Data("x".utf8))])
            let stage = tempRoot.appendingPathComponent("direct-unsafe-stage-\(idx)", isDirectory: true)
            try FileManager.default.createDirectory(at: stage, withIntermediateDirectories: true)
            XCTAssertThrowsError(try AIModelPackageArchive.extract(at: url, to: stage, maxUnpackedBytes: 1_000_000, maxEntries: 16, cancellation: AIModelInstallCancellation())) { err in
                guard case AIModelPackageError.memberVerificationFailed(let msg) = err else {
                    XCTFail("Expected memberVerificationFailed for \(unsafe), got \(err)"); return
                }
                XCTAssertTrue(msg.contains("Unsafe archive entry path"), "Unexpected detail: \(msg)")
            }
        }

        // 2. Bad header checksum.
        let badChk = tempRoot.appendingPathComponent("direct-badchk.tar.gz")
        try writeRawUstarGz(to: badChk, entries: [(name: "a.txt", payload: Data("hello".utf8))], corruptChecksum: true)
        let badChkStage = tempRoot.appendingPathComponent("direct-badchk-stage", isDirectory: true)
        try FileManager.default.createDirectory(at: badChkStage, withIntermediateDirectories: true)
        XCTAssertThrowsError(try AIModelPackageArchive.extract(at: badChk, to: badChkStage, maxUnpackedBytes: 1_000_000, maxEntries: 16, cancellation: AIModelInstallCancellation())) { err in
            XCTAssertEqual(err as? AIModelPackageError, .archiveExtractionFailed(1))
        }

        // 3. Missing end-of-archive zero marker & non-zero block after end marker.
        let noEnd = tempRoot.appendingPathComponent("direct-noend.tar.gz")
        try writeRawUstarGz(to: noEnd, entries: [(name: "a.txt", payload: Data("hello".utf8))], includeEndMarker: false)
        let noEndStage = tempRoot.appendingPathComponent("direct-noend-stage", isDirectory: true)
        try FileManager.default.createDirectory(at: noEndStage, withIntermediateDirectories: true)
        XCTAssertThrowsError(try AIModelPackageArchive.extract(at: noEnd, to: noEndStage, maxUnpackedBytes: 1_000_000, maxEntries: 16, cancellation: AIModelInstallCancellation())) { err in
            XCTAssertEqual(err as? AIModelPackageError, .archiveExtractionFailed(1))
        }

        let afterEnd = tempRoot.appendingPathComponent("direct-afterend.tar.gz")
        try writeRawUstarGz(to: afterEnd, entries: [(name: "a.txt", payload: Data("hello".utf8))], includeEndMarker: true, trailingNonZeroAfterEnd: true)
        let afterEndStage = tempRoot.appendingPathComponent("direct-afterend-stage", isDirectory: true)
        try FileManager.default.createDirectory(at: afterEndStage, withIntermediateDirectories: true)
        XCTAssertThrowsError(try AIModelPackageArchive.extract(at: afterEnd, to: afterEndStage, maxUnpackedBytes: 1_000_000, maxEntries: 16, cancellation: AIModelInstallCancellation())) { err in
            guard case AIModelPackageError.memberVerificationFailed(let msg) = err else {
                XCTFail("Expected memberVerificationFailed for trailing non-zero block, got \(err)"); return
            }
            XCTAssertTrue(msg.contains("Non-zero tar block"), "Unexpected detail: \(msg)")
        }

        // 4. Number of entries exceeding entry cap (maxEntries = 1 -> entryCap = 64; 65 files must fail).
        let manyEntries = (0..<65).map { (name: "f\($0).txt", payload: Data("x".utf8)) }
        let tooMany = tempRoot.appendingPathComponent("direct-toomany.tar.gz")
        try writeRawUstarGz(to: tooMany, entries: manyEntries)
        let tooManyStage = tempRoot.appendingPathComponent("direct-toomany-stage", isDirectory: true)
        try FileManager.default.createDirectory(at: tooManyStage, withIntermediateDirectories: true)
        XCTAssertThrowsError(try AIModelPackageArchive.extract(at: tooMany, to: tooManyStage, maxUnpackedBytes: 1_000_000, maxEntries: 1, cancellation: AIModelInstallCancellation())) { err in
            guard case AIModelPackageError.memberVerificationFailed(let msg) = err else {
                XCTFail("Expected memberVerificationFailed for entry cap, got \(err)"); return
            }
            XCTAssertTrue(msg.contains("Archive entry count exceeds catalog limit"), "Unexpected detail: \(msg)")
        }

        // 5. Second file of the same name must fail (O_EXCL refuses overwrite).
        let dupURL = tempRoot.appendingPathComponent("direct-dup.tar.gz")
        try writeRawUstarGz(to: dupURL, entries: [(name: "same.txt", payload: Data("first".utf8)), (name: "same.txt", payload: Data("second".utf8))])
        let dupStage = tempRoot.appendingPathComponent("direct-dup-stage", isDirectory: true)
        try FileManager.default.createDirectory(at: dupStage, withIntermediateDirectories: true)
        XCTAssertThrowsError(try AIModelPackageArchive.extract(at: dupURL, to: dupStage, maxUnpackedBytes: 1_000_000, maxEntries: 16, cancellation: AIModelInstallCancellation()))

        // 6. Unpacked size limit AND inflated stream cap (huge trailing zero padding bomb).
        let overFile = tempRoot.appendingPathComponent("direct-overfile.tar.gz")
        try writeRawUstarGz(to: overFile, entries: [(name: "big.bin", payload: Data(repeating: 0x42, count: 4096))])
        let overFileStage = tempRoot.appendingPathComponent("direct-overfile-stage", isDirectory: true)
        try FileManager.default.createDirectory(at: overFileStage, withIntermediateDirectories: true)
        XCTAssertThrowsError(try AIModelPackageArchive.extract(at: overFile, to: overFileStage, maxUnpackedBytes: 1024, maxEntries: 16, cancellation: AIModelInstallCancellation())) { err in
            guard case AIModelPackageError.memberVerificationFailed(let msg) = err else {
                XCTFail("Expected memberVerificationFailed for file size cap, got \(err)"); return
            }
            XCTAssertTrue(msg.contains("Unpacked size exceeds catalog limit"), "Unexpected detail: \(msg)")
        }

        // Stream cap check: 300 KB of zero blocks compresses tiny in gzip but exceeds headerAllowance (~196 KB) for maxUnpackedBytes=128, maxEntries=1.
        let paddedTar = Data(count: 300 * 1024)
        var z = z_stream()
        XCTAssertEqual(deflateInit2_(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY, ZLIB_VERSION, Int32(MemoryLayout<z_stream>.size)), Z_OK)
        defer { deflateEnd(&z) }
        var zOut = Data(count: 32768)
        var zProd = 0
        paddedTar.withUnsafeBytes { src in
            zOut.withUnsafeMutableBytes { dst in
                z.next_in = UnsafeMutablePointer(mutating: src.bindMemory(to: Bytef.self).baseAddress!)
                z.avail_in = uInt(paddedTar.count)
                z.next_out = dst.bindMemory(to: Bytef.self).baseAddress!
                z.avail_out = uInt(dst.count)
                XCTAssertEqual(deflate(&z, Z_FINISH), Z_STREAM_END)
                zProd = Int(z.total_out)
            }
        }
        let bombURL = tempRoot.appendingPathComponent("direct-streambomb.tar.gz")
        try zOut.prefix(zProd).write(to: bombURL)
        let bombStage = tempRoot.appendingPathComponent("direct-streambomb-stage", isDirectory: true)
        try FileManager.default.createDirectory(at: bombStage, withIntermediateDirectories: true)
        XCTAssertThrowsError(try AIModelPackageArchive.extract(at: bombURL, to: bombStage, maxUnpackedBytes: 128, maxEntries: 1, cancellation: AIModelInstallCancellation())) { err in
            guard case AIModelPackageError.memberVerificationFailed(let msg) = err else {
                XCTFail("Expected memberVerificationFailed for stream cap, got \(err)"); return
            }
            XCTAssertTrue(msg.contains("Decompressed tar exceeds catalog size bounds"), "Unexpected detail: \(msg)")
        }
    }

    func testCombiningCharacterTraversalPathsAreRejectedDirectly() throws {
        // B8: '/' followed by combining marks (U+0301, U+FE0F, U+200D) merges with '/' in Swift Character grapheme
        // clustering, so String.split(separator: "/") fails to isolate "..". UTF-8 byte splitting at 0x2F must reject all three.
        let evilPaths = [
            "../\u{0301}evil",
            "../\u{FE0F}evil",
            "../\u{200D}evil",
            "a/../\u{0301}b",
            "./\u{0301}a",
        ]
        for path in evilPaths {
            XCTAssertFalse(AIModelPackageDescriptor.isSafeRelativePath(path), "Must reject unsafe UTF-8 path: \(path.debugDescription)")
        }
        XCTAssertTrue(AIModelPackageDescriptor.isSafeRelativePath("ok/é/file"))

        for (idx, evilPath) in evilPaths.prefix(3).enumerated() {
            let archiveURL = tempRoot.appendingPathComponent("combining-\(idx).tar.gz")
            try writeRawUstarGz(to: archiveURL, entries: [(name: evilPath, payload: Data("pwned".utf8))])
            let parentDir = tempRoot.appendingPathComponent("combining-stage-\(idx)", isDirectory: true)
            let stagingDir = parentDir.appendingPathComponent("staging", isDirectory: true)
            try FileManager.default.createDirectory(at: stagingDir, withIntermediateDirectories: true)
            XCTAssertThrowsError(
                try AIModelPackageArchive.extract(
                    at: archiveURL,
                    to: stagingDir,
                    maxUnpackedBytes: 1_000_000,
                    maxEntries: 16,
                    cancellation: AIModelInstallCancellation()
                )
            ) { error in
                guard case AIModelPackageError.memberVerificationFailed(let detail) = error else {
                    XCTFail("Expected memberVerificationFailed for \(evilPath.debugDescription), got \(error)")
                    return
                }
                XCTAssertTrue(detail.contains("Unsafe archive entry path"), "Unexpected detail: \(detail)")
            }
            let parentEntries = try FileManager.default.contentsOfDirectory(atPath: parentDir.path)
            XCTAssertEqual(parentEntries, ["staging"], "No escaped file may be written beside staging for \(evilPath.debugDescription)")
        }
    }

    private func writeRawUstarGz(
        to url: URL,
        entries: [(name: String, payload: Data)],
        corruptChecksum: Bool = false,
        includeEndMarker: Bool = true,
        trailingNonZeroAfterEnd: Bool = false
    ) throws {
        var tar = Data()
        for entry in entries {
            var header = Data(count: 512)
            let nameBytes = Array(entry.name.utf8)
            precondition(nameBytes.count <= 100)
            header.replaceSubrange(0..<nameBytes.count, with: nameBytes)
            header.replaceSubrange(100..<108, with: Data("0000644\0".utf8))
            header.replaceSubrange(108..<116, with: Data("0000000\0".utf8))
            header.replaceSubrange(116..<124, with: Data("0000000\0".utf8))
            header.replaceSubrange(124..<136, with: Data(String(format: "%011o\0", entry.payload.count).utf8))
            header.replaceSubrange(136..<148, with: Data("00000000000\0".utf8))
            header.replaceSubrange(148..<156, with: Data(repeating: 0x20, count: 8))
            header[156] = 0x30
            header.replaceSubrange(257..<263, with: Data("ustar\0".utf8))
            header.replaceSubrange(263..<265, with: Data("00".utf8))
            var checksum = header.reduce(0) { $0 + Int($1) }
            if corruptChecksum { checksum += 7 }
            header.replaceSubrange(148..<156, with: Data(String(format: "%06o\0 ", checksum).utf8))
            tar.append(header)
            tar.append(entry.payload)
            let rem = entry.payload.count % 512
            if rem != 0 { tar.append(Data(count: 512 - rem)) }
        }
        if includeEndMarker {
            tar.append(Data(count: 1024))
        }
        if trailingNonZeroAfterEnd {
            var junk = Data(count: 512)
            junk[0] = 0x41
            tar.append(junk)
        }
        var stream = z_stream()
        XCTAssertEqual(deflateInit2_(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY, ZLIB_VERSION, Int32(MemoryLayout<z_stream>.size)), Z_OK)
        defer { deflateEnd(&stream) }
        var out = Data(count: tar.count + 1024)
        var produced = 0
        tar.withUnsafeBytes { src in
            out.withUnsafeMutableBytes { dst in
                stream.next_in = UnsafeMutablePointer(mutating: src.bindMemory(to: Bytef.self).baseAddress!)
                stream.avail_in = uInt(tar.count)
                stream.next_out = dst.bindMemory(to: Bytef.self).baseAddress!
                stream.avail_out = uInt(dst.count)
                XCTAssertEqual(deflate(&stream, Z_FINISH), Z_STREAM_END)
                produced = Int(stream.total_out)
            }
        }
        try out.prefix(produced).write(to: url)
    }

    func testUnpackAndSha256DoNotRetainAutoreleasedReadChunks() throws {
        // B7: Reading chunks via FileHandle.read(upToCount:) without an inner autoreleasepool retains every byte
        // in the enclosing autorelease pool until it drains. Measure live malloc bytes inside an outer pool!
        let payloadBytes = 24 * 1024 * 1024
        var state: UInt64 = 0xD1B54A32D192ED03
        var raw = Data(count: payloadBytes)
        raw.withUnsafeMutableBytes { buf in
            let ptr = buf.bindMemory(to: UInt64.self)
            for i in 0..<ptr.count {
                state = state &* 6364136223846793005 &+ 1442695040888963407
                ptr[i] = state
            }
        }
        let rawFile = tempRoot.appendingPathComponent("big-random.bin")
        try raw.write(to: rawFile)
        raw = Data()

        let archiveURL = tempRoot.appendingPathComponent("big-random.tar.gz")
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
        proc.arguments = ["-czf", archiveURL.path, "-C", tempRoot.path, "big-random.bin"]
        try proc.run()
        proc.waitUntilExit()
        XCTAssertEqual(proc.terminationStatus, 0)

        let extractDir = tempRoot.appendingPathComponent("big-extract", isDirectory: true)
        try FileManager.default.createDirectory(at: extractDir, withIntermediateDirectories: true)

        func liveMallocBytes() -> Int64 {
            var stats = malloc_statistics_t()
            malloc_zone_statistics(nil, &stats)
            return Int64(stats.size_in_use)
        }

        // Measure live bytes retained INSIDE the outer autoreleasepool immediately after sha256File + extract!
        var shaLiveDelta: Int64 = 0
        var extractLiveDelta: Int64 = 0
        try autoreleasepool {
            let beforeSha = liveMallocBytes()
            _ = try AIModelPackageStore.sha256File(at: archiveURL, cancellation: AIModelInstallCancellation())
            shaLiveDelta = liveMallocBytes() - beforeSha
        }
        try autoreleasepool {
            let beforeExtract = liveMallocBytes()
            try AIModelPackageArchive.extract(
                at: archiveURL,
                to: extractDir,
                maxUnpackedBytes: UInt64(payloadBytes + 4096),
                maxEntries: 8,
                cancellation: AIModelInstallCancellation()
            )
            extractLiveDelta = liveMallocBytes() - beforeExtract
        }
        XCTAssertLessThan(shaLiveDelta, 8 * 1024 * 1024,
                          "sha256File retained \(shaLiveDelta / (1024 * 1024)) MB of autoreleased chunks in outer pool")
        XCTAssertLessThan(extractLiveDelta, 8 * 1024 * 1024,
                          "AIModelPackageArchive.extract retained \(extractLiveDelta / (1024 * 1024)) MB of autoreleased chunks in outer pool")
    }

    @MainActor
    func testExcludeFromBackupMarkedBeforeFirstByteAndObjectCatalogLoads() async throws {
        // 1. Verify bundledDescriptor loads object-mask-coreml from Shared/ai-models/catalog.json and makeConfigured sets backup mark, partial resume, and warmup.
        XCTAssertTrue(ObjectMaskModelPackage.defaultStorageRoot.path.hasSuffix("RawLab/AI/ObjectMask"))
        let objectDesc = AIModelCatalog.bundledDescriptor(platform: "object-mask-coreml")
        XCTAssertNotNil(objectDesc, "object-mask-coreml must load from Shared/ai-models/catalog.json")
        let configuredPkg = ObjectMaskModelPackage.makeConfigured(
            storageRoot: tempRoot.appendingPathComponent("RawLab/AI/ObjectMask", isDirectory: true),
            descriptor: objectDesc,
            postInstallWarmup: { _, _ in }
        )
        XCTAssertTrue(configuredPkg.manager.store.excludeFromBackup)
        XCTAssertTrue(configuredPkg.manager.store.resumePartialDownloads)
        XCTAssertTrue(configuredPkg.manager.hasPostInstallWarmup)

        // 2. Verify storageRoot is marked isExcludedFromBackup=true BEFORE the first byte is downloaded (checked while download is stalled at 64 bytes).
        let fixture = try makeSyntheticArchive(label: "backup-flag")
        let server = try LoopbackHTTPServer(mode: .stalledFile(fixture.archiveURL))
        defer { server.stop() }
        let objectRoot = tempRoot.appendingPathComponent("RawLab/AI/ObjectMask", isDirectory: true)
        let store = AIModelPackageStore(
            storageRoot: objectRoot,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            resumePartialDownloads: true,
            excludeFromBackup: true,
            diskSpaceMarginBytes: 1024
        )
        let cancellation = AIModelInstallCancellation()
        var excludedAtFirstProgress = false
        let task = Task {
            try await store.downloadAndInstall(cancellation: cancellation) { phase in
                if case .downloading(let done, _) = phase, done == 0 {
                    let vals = try? objectRoot.resourceValues(forKeys: [.isExcludedFromBackupKey])
                    excludedAtFirstProgress = (vals?.isExcludedFromBackup == true)
                    cancellation.cancel()
                }
            }
        }
        _ = try? await task.value
        XCTAssertTrue(excludedAtFirstProgress, "ObjectMask storageRoot must be marked isExcludedFromBackup=true before the first byte is written")
        let finalVals = try objectRoot.resourceValues(forKeys: [.isExcludedFromBackupKey])
        XCTAssertEqual(finalVals.isExcludedFromBackup, true)

        // 3. Shared hint/notice/error texts are accessible from RawLabKit.
        XCTAssertFalse(ObjectSelectState.Hint.draw.text(modelState: .unavailable).isEmpty)
        XCTAssertFalse(ObjectSelectState.Notice.outOfMemory.text.isEmpty)
        XCTAssertFalse(AIModelPackageError.diskFull.localizedMessage.isEmpty)
    }

    @MainActor
    func testPostInstallWarmupRunsOffMainThreadWhileInstallingAndFailureStillCounts() async throws {
        let fixture = try makeSyntheticArchive(label: "warmup-ok")
        let server = try LoopbackHTTPServer(mode: .file(fixture.archiveURL))
        defer { server.stop() }

        // 1. Warmup runs on background queue after files are committed, while manager.state stays .installing.
        let storage1 = tempRoot.appendingPathComponent("warmup-store-1", isDirectory: true)
        let store1 = AIModelPackageStore(
            storageRoot: storage1,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        let enteredWarmup = DispatchSemaphore(value: 0)
        let releaseWarmup = DispatchSemaphore(value: 0)
        var warmupWasOffMainThread = false
        var filesExistedDuringWarmup = false
        var readerLeaseHeldDuringWarmup = false

        let manager1 = AIModelPackageManager(
            store: store1,
            isRuntimeSupported: { true },
            postInstallWarmup: { dir, _ in
                warmupWasOffMainThread = !Thread.isMainThread
                filesExistedDuringWarmup = FileManager.default.fileExists(atPath: dir.appendingPathComponent("manifest.json").path)
                readerLeaseHeldDuringWarmup = AIModelAccessTracker.shared.hasActiveReaders
                enteredWarmup.signal()
                _ = releaseWarmup.wait(timeout: .now() + 5)
            }
        )
        var installedCallbackCount = 0
        manager1.onInstallStateChanged = { installedCallbackCount += 1 }
        manager1.startDownload()

        while enteredWarmup.wait(timeout: .now() + 0.01) == .timedOut {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        XCTAssertEqual(manager1.state, .installing, "State must stay .installing while first-run warmup executes")
        XCTAssertTrue(warmupWasOffMainThread, "First-run warmup must never run on the main thread")
        XCTAssertTrue(filesExistedDuringWarmup, "Installed files must already be in place during warmup")
        XCTAssertTrue(readerLeaseHeldDuringWarmup, "Reader lease must guard model directory during warmup")

        releaseWarmup.signal()
        for _ in 0..<200 where !manager1.state.isInstalled {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        XCTAssertTrue(manager1.state.isInstalled)
        XCTAssertEqual(installedCallbackCount, 1)

        // 2. If warmup throws (e.g. low memory or backgrounded GPU error), installation still counts.
        let storage2 = tempRoot.appendingPathComponent("warmup-store-2", isDirectory: true)
        let store2 = AIModelPackageStore(
            storageRoot: storage2,
            descriptor: fixture.descriptor(url: server.url(path: "/m.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        let manager2 = AIModelPackageManager(
            store: store2,
            isRuntimeSupported: { true },
            postInstallWarmup: { _, _ in
                throw ObjectMaskFailure.outOfMemory
            }
        )
        manager2.startDownload()
        for _ in 0..<200 where !manager2.state.isInstalled {
            try await Task.sleep(nanoseconds: 10_000_000)
        }
        XCTAssertTrue(manager2.state.isInstalled, "Warmup failure must not invalidate a verified installation")
        XCTAssertNotNil(store2.installedPackageURL())
    }


    @discardableResult
    private func assertHostileArchiveRejected(
        _ hostile: SyntheticArchive,
        storage: URL
    ) async throws -> AIModelPackageError {
        let server = try LoopbackHTTPServer(mode: .file(hostile.archiveURL))
        defer { server.stop() }
        let store = AIModelPackageStore(
            storageRoot: storage,
            descriptor: hostile.descriptor(url: server.url(path: "/hostile.tar.gz")),
            allowLoopbackHTTP: true,
            diskSpaceMarginBytes: 1024
        )
        let caught: AIModelPackageError
        do {
            _ = try await store.downloadAndInstall()
            XCTFail("Hostile archive unexpectedly succeeded")
            return .cancelled
        } catch let error as AIModelPackageError {
            caught = error
        }
        try assertNothingInstalledOrLeftOver(store: store, in: storage)
        return caught
    }

    private func assertNothingInstalledOrLeftOver(store: AIModelPackageStore, in storage: URL) throws {
        XCTAssertNil(store.installedPackageURL())
        try assertNoStrayTempFiles(in: storage)
        if FileManager.default.fileExists(atPath: storage.path) {
            let items = try FileManager.default.contentsOfDirectory(at: storage, includingPropertiesForKeys: nil)
            XCTAssertEqual(items, [], "Nothing should remain under storageRoot after failed install: \(items)")
        }
    }

    private func assertNoStrayTempFiles(in directory: URL) throws {
        guard FileManager.default.fileExists(atPath: directory.path) else { return }
        let items = try FileManager.default.contentsOfDirectory(at: directory, includingPropertiesForKeys: nil)
        for item in items {
            let name = item.lastPathComponent
            XCTAssertFalse(name.hasPrefix(".download-"), "Stray .part file left behind: \(name)")
            XCTAssertFalse(name.hasPrefix(".staging-"), "Stray staging dir left behind: \(name)")
            XCTAssertFalse(name.hasPrefix(".replacing-"), "Stray backup dir left behind: \(name)")
        }
    }

    private struct SyntheticArchive {
        let archiveURL: URL
        let archiveName: String
        let archiveBytes: UInt64
        let archiveSha256: String
        let manifestSha256: String
        let unpackedBytes: UInt64
        let entries: [AIModelArchiveEntry]
        let fileContents: [String: Data]

        func descriptor(url: String) -> AIModelPackageDescriptor {
            AIModelPackageDescriptor(
                platform: AIModelCatalog.macOSArm64Platform,
                url: url,
                archiveName: archiveName,
                archiveSha256: archiveSha256,
                archiveBytes: archiveBytes,
                manifestSha256: manifestSha256,
                unpackedBytes: unpackedBytes,
                entries: entries
            )
        }
    }

    private enum HostileKind {
        case pathTraversal(String)
        case absolutePath(String)
        case symlinkAtDescribedPath
        case symlinkWriteThrough(targetDir: String, fileName: String)
        case hardLinkAtDescribedPath
        case extraMember
        case wrongMemberSize
    }

    private func makeSyntheticArchive(label: String, manifestExtra: String = "v1") throws -> SyntheticArchive {
        let files: [String: Data] = [
            "DualDn-LICENSE.txt": Data("CC BY-NC 4.0 license text\n".utf8),
            "Restormer-LICENSE.txt": Data("Academic Public License text\n".utf8),
            "manifest.json": Data("{\"version\":1,\"tag\":\"\(manifestExtra)\"}\n".utf8),
            "raw.mlmodelc/weights/weight.bin": Data(repeating: 0x2A, count: 4096),
        ]
        let dirs = ["raw.mlmodelc", "raw.mlmodelc/weights"]
        let archiveName = "synthetic-\(label).tar.gz"
        let archiveURL = tempRoot.appendingPathComponent(archiveName)

        let entries = buildEntries(files: files, dirs: dirs)
        try writeTarGz(to: archiveURL, files: files, dirs: dirs, hostile: nil)
        let archiveData = try Data(contentsOf: archiveURL)
        return SyntheticArchive(
            archiveURL: archiveURL,
            archiveName: archiveName,
            archiveBytes: UInt64(archiveData.count),
            archiveSha256: sha256Hex(archiveData),
            manifestSha256: sha256Hex(files["manifest.json"]!),
            unpackedBytes: entries.reduce(0) { $0 + $1.bytes },
            entries: entries,
            fileContents: files
        )
    }

    private func makeHostileArchive(kind: HostileKind) throws -> SyntheticArchive {
        let manifestData = Data("{\"version\":1,\"hostile\":true}\n".utf8)
        let dualDnLicenseData: Data
        if case .hardLinkAtDescribedPath = kind {
            dualDnLicenseData = manifestData
        } else {
            dualDnLicenseData = Data("CC BY-NC 4.0 license text\n".utf8)
        }
        let files: [String: Data] = [
            "DualDn-LICENSE.txt": dualDnLicenseData,
            "Restormer-LICENSE.txt": Data("Academic Public License text\n".utf8),
            "manifest.json": manifestData,
            "raw.mlmodelc/weights/weight.bin": Data(repeating: 0x3B, count: 512),
        ]
        let dirs = ["raw.mlmodelc", "raw.mlmodelc/weights"]
        let archiveName = "hostile-\(UUID().uuidString).tar.gz"
        let archiveURL = tempRoot.appendingPathComponent(archiveName)

        let entries = buildEntries(files: files, dirs: dirs)
        try writeTarGz(to: archiveURL, files: files, dirs: dirs, hostile: kind)
        let archiveData = try Data(contentsOf: archiveURL)
        return SyntheticArchive(
            archiveURL: archiveURL,
            archiveName: archiveName,
            archiveBytes: UInt64(archiveData.count),
            archiveSha256: sha256Hex(archiveData),
            manifestSha256: sha256Hex(manifestData),
            unpackedBytes: entries.reduce(0) { $0 + $1.bytes },
            entries: entries,
            fileContents: files
        )
    }

    private func buildEntries(files: [String: Data], dirs: [String]) -> [AIModelArchiveEntry] {
        var result: [AIModelArchiveEntry] = []
        for dir in dirs {
            result.append(AIModelArchiveEntry(path: dir, kind: .directory, bytes: 0, sha256: nil))
        }
        for (path, data) in files {
            result.append(AIModelArchiveEntry(path: path, kind: .file, bytes: UInt64(data.count), sha256: sha256Hex(data)))
        }
        return result.sorted { $0.path < $1.path }
    }

    private func writeTarGz(to url: URL, files: [String: Data], dirs: [String], hostile: HostileKind?) throws {
        var spec: [String: Any] = [
            "output": url.path,
            "dirs": dirs.sorted(),
            "files": files.mapValues { $0.base64EncodedString() },
        ]
        if let hostile {
            switch hostile {
            case .pathTraversal(let path):
                spec["hostile"] = ["kind": "extra_path", "path": path]
            case .absolutePath(let path):
                spec["hostile"] = ["kind": "extra_path", "path": path]
            case .symlinkAtDescribedPath:
                spec["hostile"] = ["kind": "replace_with_symlink", "path": "DualDn-LICENSE.txt", "target": "/etc/hosts"]
            case .symlinkWriteThrough(let targetDir, let fileName):
                spec["hostile"] = ["kind": "symlink_write_through", "targetDir": targetDir, "fileName": fileName]
            case .hardLinkAtDescribedPath:
                spec["hostile"] = ["kind": "replace_with_hardlink", "path": "DualDn-LICENSE.txt", "target": "manifest.json"]
            case .extraMember:
                spec["hostile"] = ["kind": "extra_path", "path": "extra.txt"]
            case .wrongMemberSize:
                spec["hostile"] = ["kind": "wrong_size", "path": "raw.mlmodelc/weights/weight.bin"]
            }
        }
        let specData = try JSONSerialization.data(withJSONObject: spec)
        let script = """
        import base64, io, json, sys, tarfile
        spec = json.loads(sys.stdin.read())
        files = {k: base64.b64decode(v) for k, v in spec["files"].items()}
        dirs = list(spec["dirs"])
        hostile = spec.get("hostile")
        if hostile and hostile["kind"] == "wrong_size":
            files[hostile["path"]] = files[hostile["path"]] + b"EXTRA_BYTES"
        replaced_path = None
        if hostile and hostile["kind"] in ("replace_with_symlink", "replace_with_hardlink"):
            replaced_path = hostile["path"]
            files.pop(replaced_path, None)
        with tarfile.open(spec["output"], "w:gz") as tf:
            for d in sorted(dirs):
                ti = tarfile.TarInfo(d)
                ti.type = tarfile.DIRTYPE
                ti.mode = 0o755
                ti.mtime = 0
                tf.addfile(ti)
            for p in sorted(files):
                data = files[p]
                ti = tarfile.TarInfo(p)
                ti.type = tarfile.REGTYPE
                ti.size = len(data)
                ti.mode = 0o644
                ti.mtime = 0
                tf.addfile(ti, io.BytesIO(data))
            if hostile:
                kind = hostile["kind"]
                if kind == "extra_path":
                    payload = b"hostile"
                    ti = tarfile.TarInfo(hostile["path"])
                    ti.type = tarfile.REGTYPE
                    ti.size = len(payload)
                    ti.mode = 0o644
                    ti.mtime = 0
                    tf.addfile(ti, io.BytesIO(payload))
                elif kind == "replace_with_symlink":
                    ti = tarfile.TarInfo(hostile["path"])
                    ti.type = tarfile.SYMTYPE
                    ti.linkname = hostile["target"]
                    ti.mtime = 0
                    tf.addfile(ti)
                elif kind == "replace_with_hardlink":
                    ti = tarfile.TarInfo(hostile["path"])
                    ti.type = tarfile.LNKTYPE
                    ti.linkname = hostile["target"]
                    ti.mtime = 0
                    tf.addfile(ti)
                elif kind == "symlink_write_through":
                    ti = tarfile.TarInfo("escape_dir")
                    ti.type = tarfile.SYMTYPE
                    ti.linkname = hostile["targetDir"]
                    ti.mtime = 0
                    tf.addfile(ti)
                    payload = b"escaped-via-symlink"
                    ti2 = tarfile.TarInfo("escape_dir/" + hostile["fileName"])
                    ti2.type = tarfile.REGTYPE
                    ti2.size = len(payload)
                    ti2.mode = 0o644
                    ti2.mtime = 0
                    tf.addfile(ti2, io.BytesIO(payload))
        """
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/python3")
        process.arguments = ["-c", script]
        let stdinPipe = Pipe()
        let stderrPipe = Pipe()
        process.standardInput = stdinPipe
        process.standardError = stderrPipe
        try process.run()
        stdinPipe.fileHandleForWriting.write(specData)
        try stdinPipe.fileHandleForWriting.close()
        let errData = stderrPipe.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        if process.terminationStatus != 0 {
            let msg = String(data: errData, encoding: .utf8) ?? ""
            throw NSError(domain: "AIModelPackageStoreTests", code: Int(process.terminationStatus), userInfo: [NSLocalizedDescriptionKey: msg])
        }
    }

    private func sha256Hex(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }
}


private final class LoopbackHTTPServer: @unchecked Sendable {
    enum Mode {
        case file(URL)
        case stalledFile(URL)
        case customResponse(declaredLength: Int?, body: Data)
        case status(Int)
        case redirect(String)
    }

    private let listenFD: Int32
    let port: UInt16
    private var _mode: Mode
    private let lock = NSLock()
    private let stopSignal = DispatchSemaphore(value: 0)
    private var stopped = false
    private var _requestCount = 0
    private var thread: Thread?

    var requestCount: Int {
        lock.lock()
        defer { lock.unlock() }
        return _requestCount
    }

    func setMode(_ mode: Mode) {
        lock.lock()
        defer { lock.unlock() }
        _mode = mode
    }

    init(mode: Mode) throws {
        self._mode = mode
        let fd = Darwin.socket(AF_INET, SOCK_STREAM, 0)
        guard fd >= 0 else { throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
        var reuse: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, socklen_t(MemoryLayout<Int32>.size))

        var addr = sockaddr_in()
        addr.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        addr.sin_family = sa_family_t(AF_INET)
        addr.sin_port = 0
        addr.sin_addr = in_addr(s_addr: inet_addr("127.0.0.1"))

        let bindResult = withUnsafePointer(to: &addr) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.bind(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size))
            }
        }
        guard bindResult == 0, Darwin.listen(fd, 8) == 0 else {
            Darwin.close(fd)
            throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
        }

        var bound = sockaddr_in()
        var len = socklen_t(MemoryLayout<sockaddr_in>.size)
        let nameResult = withUnsafeMutablePointer(to: &bound) {
            $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                Darwin.getsockname(fd, $0, &len)
            }
        }
        guard nameResult == 0 else {
            Darwin.close(fd)
            throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
        }
        self.listenFD = fd
        self.port = UInt16(bigEndian: bound.sin_port)

        let serverThread = Thread { [weak self] in
            self?.serveLoop()
        }
        self.thread = serverThread
        serverThread.start()
    }

    func url(path: String) -> String {
        "http://127.0.0.1:\(port)\(path)"
    }

    func stop() {
        lock.lock()
        if stopped {
            lock.unlock()
            return
        }
        stopped = true
        lock.unlock()
        stopSignal.signal()
        Darwin.shutdown(listenFD, SHUT_RDWR)
        Darwin.close(listenFD)
    }

    private func isStopped() -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return stopped
    }

    private func serveLoop() {
        while !isStopped() {
            var clientAddr = sockaddr_in()
            var clientLen = socklen_t(MemoryLayout<sockaddr_in>.size)
            let clientFD = withUnsafeMutablePointer(to: &clientAddr) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                    Darwin.accept(listenFD, $0, &clientLen)
                }
            }
            if clientFD < 0 { break }
            lock.lock()
            _requestCount += 1
            lock.unlock()
            DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                self?.handleClient(clientFD)
            }
        }
    }

    private func handleClient(_ fd: Int32) {
        defer { Darwin.close(fd) }
        var noSigPipe: Int32 = 1
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, socklen_t(MemoryLayout<Int32>.size))

        var buffer = [UInt8](repeating: 0, count: 4096)
        _ = Darwin.read(fd, &buffer, buffer.count)

        lock.lock()
        let mode = _mode
        lock.unlock()
        switch mode {
        case .status(let code):
            let response = "HTTP/1.1 \(code) Error\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
            sendAll(fd, Data(response.utf8))
        case .redirect(let location):
            let response = "HTTP/1.1 302 Found\r\nLocation: \(location)\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
            sendAll(fd, Data(response.utf8))
        case .file(let url):
            guard let data = try? Data(contentsOf: url) else { return }
            let header = "HTTP/1.1 200 OK\r\nContent-Type: application/gzip\r\nContent-Length: \(data.count)\r\nConnection: close\r\n\r\n"
            sendAll(fd, Data(header.utf8))
            sendAll(fd, data)
        case .customResponse(let declaredLength, let body):
            var header = "HTTP/1.1 200 OK\r\nContent-Type: application/gzip\r\n"
            if let declaredLength {
                header += "Content-Length: \(declaredLength)\r\n"
            }
            header += "Connection: close\r\n\r\n"
            sendAll(fd, Data(header.utf8))
            sendAll(fd, body)
        case .stalledFile(let url):
            guard let data = try? Data(contentsOf: url) else { return }
            let header = "HTTP/1.1 200 OK\r\nContent-Type: application/gzip\r\nContent-Length: \(data.count)\r\nConnection: close\r\n\r\n"
            sendAll(fd, Data(header.utf8))
            let firstLen = max(1, min(64, data.count / 2))
            sendAll(fd, data.prefix(firstLen))
            _ = stopSignal.wait(timeout: .now() + 5)
        }
    }

    private func sendAll(_ fd: Int32, _ data: Data) {
        data.withUnsafeBytes { raw in
            guard let base = raw.baseAddress else { return }
            var offset = 0
            while offset < data.count {
                let written = Darwin.send(fd, base.advanced(by: offset), data.count - offset, 0)
                if written <= 0 { break }
                offset += written
            }
        }
    }
}
#endif
