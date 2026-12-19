import Foundation
import XCTest
@testable import RawLabKit

final class BatchPipelineTests: XCTestCase {
    private var temporaryRoot: URL!

    override func setUpWithError() throws {
        temporaryRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("RawLabKitBatchPipeline-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: temporaryRoot, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let temporaryRoot {
            try? FileManager.default.removeItem(at: temporaryRoot)
        }
    }

    private func makeInputFiles(count: Int, sameStem: Bool = false) throws -> [URL] {
        var urls: [URL] = []
        for i in 0..<count {
            let dir = sameStem
                ? temporaryRoot.appendingPathComponent("src-\(i)", isDirectory: true)
                : temporaryRoot!
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            let url = dir.appendingPathComponent(sameStem ? "photo.dng" : "photo-\(i).dng")
            try Data("raw-\(i)".utf8).write(to: url)
            urls.append(url)
        }
        return urls
    }

    func testBatchExportRunnerOverlapsThreeStagesWithinBudget() throws {
        let inputs = try makeInputFiles(count: 6)
        let source = BatchSourceSnapshot(
            identity: PhotoIdentity(resourceIdentifier: "src"),
            sourceFile: .externallyManaged(inputs[0]),
            displayName: inputs[0].lastPathComponent,
            sourceKind: .raw,
            settings: RawSettings.default,
            lookName: "Neutral"
        )
        let targets = inputs.enumerated().map { idx, url in
            BatchTarget(
                identity: PhotoIdentity(resourceIdentifier: "t-\(idx)"),
                sourceURL: url,
                displayName: url.lastPathComponent,
                outputName: "out-\(idx).jpg"
            )
        }
        let job = BatchExportJob(source: source, targets: targets)
        let journal = try BatchJournalStore(directory: temporaryRoot.appendingPathComponent("journal", isDirectory: true))

        let lock = NSLock()
        var activeStage1 = 0
        var activeStage2 = 0
        var activeStage3 = 0
        var maxStage1 = 0
        var maxStage2 = 0
        var maxStage3 = 0
        var observedConcurrentStages = false

        let budget = BatchPipelineBudget(
            stage1Concurrency: 2,
            stage2Concurrency: 1,
            stage3Concurrency: 1,
            maxInFlight: 3
        )

        let stage1OverlapSem = DispatchSemaphore(value: 0)
        let stage2OverlapSem = DispatchSemaphore(value: 0)
        var firstStage1Wait = true
        var firstStage2Wait = true

        let completed = try BatchExportRunner.run(
            job: job,
            journalStore: journal,
            budget: budget,
            prepare: { _, _ in
                let waitOverlap: Bool = lock.withLock {
                    activeStage1 += 1
                    maxStage1 = max(maxStage1, activeStage1)
                    if activeStage2 > 0 || activeStage3 > 0 { observedConcurrentStages = true }
                    let shouldWait = firstStage1Wait
                    firstStage1Wait = false
                    return shouldWait
                }
                if waitOverlap {
                    _ = stage1OverlapSem.wait(timeout: .now() + 0.05)
                } else {
                    stage1OverlapSem.signal()
                }
                Thread.sleep(forTimeInterval: 0.01)
                lock.withLock { activeStage1 -= 1 }
            },
            render: { target, _ in
                let waitOverlap: Bool = lock.withLock {
                    activeStage2 += 1
                    maxStage2 = max(maxStage2, activeStage2)
                    if activeStage1 > 0 || activeStage3 > 0 { observedConcurrentStages = true }
                    let shouldWait = firstStage2Wait
                    firstStage2Wait = false
                    return shouldWait
                }
                if waitOverlap {
                    _ = stage2OverlapSem.wait(timeout: .now() + 0.05)
                } else {
                    stage2OverlapSem.signal()
                }
                Thread.sleep(forTimeInterval: 0.02)
                lock.withLock { activeStage2 -= 1 }
                return Data("jpeg-\(target.id)".utf8)
            },
            write: { data, name, _, checkpoint in
                lock.withLock {
                    activeStage3 += 1
                    maxStage3 = max(maxStage3, activeStage3)
                    if activeStage1 > 0 || activeStage2 > 0 { observedConcurrentStages = true }
                }
                Thread.sleep(forTimeInterval: 0.02)
                let dest = self.temporaryRoot.appendingPathComponent(name)
                try data.write(to: dest)
                try checkpoint("file:\(dest.path)")
                lock.withLock { activeStage3 -= 1 }
            }
        )

        XCTAssertEqual(completed.status, .completed)
        XCTAssertEqual(completed.targets.filter { $0.status == .succeeded }.count, 6)
        XCTAssertLessThanOrEqual(maxStage1, budget.stage1Concurrency)
        XCTAssertLessThanOrEqual(maxStage2, budget.stage2Concurrency)
        XCTAssertLessThanOrEqual(maxStage3, budget.stage3Concurrency)
        XCTAssertTrue(observedConcurrentStages, "3-stage pipeline must overlap stages across items")
    }

    func testMacBatchExportRunnerConcurrentPublishReservesUniqueNamesAndCancelsCleanly() throws {
        let inputs = try makeInputFiles(count: 5, sameStem: true)
        let outputDir = temporaryRoot.appendingPathComponent("mac-out", isDirectory: true)
        try FileManager.default.createDirectory(at: outputDir, withIntermediateDirectories: true)
        let journal = MacBatchJournal(directory: temporaryRoot.appendingPathComponent("mac-journal", isDirectory: true))

        var job = MacBatchExportJob(source: inputs[0], settings: Adjustments(), look: nil, lookName: "Classic")
        job.outputDirectory = outputDir
        job.items = try inputs.map { try MacBatchExportItem(url: $0) }
        for i in job.items.indices { job.items[i].selected = true }

        let budget = BatchPipelineBudget(
            stage1Concurrency: 2,
            stage2Concurrency: 2,
            stage3Concurrency: 2,
            maxInFlight: 4
        )
        try MacBatchExportRunner.runSnapshots(
            job: &job,
            journal: journal,
            scope: .unfinished,
            budget: budget,
            shouldCancel: { false }
        ) { input, _, temp in
            try Data("rendered-\(input.path)".utf8).write(to: temp)
        }

        XCTAssertEqual(job.succeededCount, 5)
        let outputs = job.items.compactMap(\.output)
        XCTAssertEqual(outputs.count, 5)
        XCTAssertEqual(Set(outputs.map(\.lastPathComponent)).count, 5, "Concurrent Stage 3 publish must allocate distinct filenames")
        for url in outputs {
            XCTAssertTrue(FileManager.default.fileExists(atPath: url.path))
        }

        // Mid-queue cancellation: clean temp files and deterministic journal recovery
        let cancelInputs = try makeInputFiles(count: 6)
        let cancelOutDir = temporaryRoot.appendingPathComponent("mac-cancel-out", isDirectory: true)
        try FileManager.default.createDirectory(at: cancelOutDir, withIntermediateDirectories: true)
        let cancelJournal = MacBatchJournal(directory: temporaryRoot.appendingPathComponent("mac-cancel-journal", isDirectory: true))

        var cancelJob = MacBatchExportJob(source: cancelInputs[0], settings: Adjustments(), look: nil, lookName: "Classic")
        cancelJob.outputDirectory = cancelOutDir
        cancelJob.items = try cancelInputs.map { try MacBatchExportItem(url: $0) }
        for i in cancelJob.items.indices { cancelJob.items[i].selected = true }

        let cancelLock = NSLock()
        var rendered = 0
        var shouldStop = false
        try MacBatchExportRunner.runSnapshots(
            job: &cancelJob,
            journal: cancelJournal,
            scope: .unfinished,
            budget: BatchPipelineBudget(stage1Concurrency: 2, stage2Concurrency: 1, stage3Concurrency: 1, maxInFlight: 3),
            shouldCancel: { cancelLock.withLock { shouldStop } }
        ) { _, _, temp in
            try Data("ok".utf8).write(to: temp)
            cancelLock.withLock {
                rendered += 1
                if rendered >= 2 {
                    shouldStop = true
                }
            }
        }

        XCTAssertTrue(cancelJob.cancelled)
        XCTAssertLessThan(cancelJob.succeededCount, 6)
        let leftoverTemps = try FileManager.default.contentsOfDirectory(at: cancelOutDir, includingPropertiesForKeys: nil)
            .filter { $0.lastPathComponent.hasPrefix(".rawlab-") }
        XCTAssertTrue(leftoverTemps.isEmpty, "Mid-queue cancellation must clean up all temporary staging files")
    }

    func testIOSurfaceDisplaySupportBGRA8RoundTrip() throws {
        let width = 8
        let height = 4
        let frame = try XCTUnwrap(IOSurfaceDisplaySupport.makeSurfaceFrame(
            width: width,
            height: height,
            pixelFormatCode: IOSurfaceDisplaySupport.bgra8PixelFormatCode,
            corePixelFormat: 3
        ))
        let ioSurface = unsafeBitCast(frame.surface, to: IOSurfaceRef.self)
        IOSurfaceLock(ioSurface, [], nil)
        let stride = IOSurfaceGetBytesPerRow(ioSurface)
        let base = IOSurfaceGetBaseAddress(ioSurface).assumingMemoryBound(to: UInt8.self)
        for y in 0..<height {
            for x in 0..<width {
                let o = y * stride + x * 4
                // BGRA layout: B, G, R, A
                base[o + 0] = UInt8(30 + x)
                base[o + 1] = UInt8(60 + y)
                base[o + 2] = UInt8(200 + x)
                base[o + 3] = 255
            }
        }
        IOSurfaceUnlock(ioSurface, [], nil)

        let cgImage = try XCTUnwrap(IOSurfaceDisplaySupport.makeCGImage(from: frame))
        XCTAssertEqual(cgImage.width, width)
        XCTAssertEqual(cgImage.height, height)
        let data = try XCTUnwrap(cgImage.dataProvider?.data as Data?)
        // Output CGImage is RGBA8: verify pixel (2, 1) -> R=202, G=61, B=32, A=255
        let outOffset = (1 * width + 2) * 4
        XCTAssertEqual(data[outOffset + 0], 202)
        XCTAssertEqual(data[outOffset + 1], 61)
        XCTAssertEqual(data[outOffset + 2], 32)
        XCTAssertEqual(data[outOffset + 3], 255)
    }

    func testBatchExportRunnerOnlyIDsCancellationDoesNotOverwriteUnrelatedTargets() throws {
        let inputs = try makeInputFiles(count: 3)
        let source = BatchSourceSnapshot(
            identity: PhotoIdentity(resourceIdentifier: "src"),
            sourceFile: .externallyManaged(inputs[0]),
            displayName: inputs[0].lastPathComponent,
            sourceKind: .raw,
            settings: RawSettings.default,
            lookName: "Neutral"
        )
        let targets = [
            BatchTarget(
                identity: PhotoIdentity(resourceIdentifier: "t-0"),
                sourceURL: inputs[0],
                displayName: inputs[0].lastPathComponent,
                status: .pending,
                outputName: "out-0.jpg"
            ),
            BatchTarget(
                identity: PhotoIdentity(resourceIdentifier: "t-1"),
                sourceURL: inputs[1],
                displayName: inputs[1].lastPathComponent,
                status: .succeeded,
                outputName: "out-1.jpg"
            ),
            BatchTarget(
                identity: PhotoIdentity(resourceIdentifier: "t-2"),
                sourceURL: inputs[2],
                displayName: inputs[2].lastPathComponent,
                status: .failed,
                errorMessage: "prior failure",
                outputName: "out-2.jpg"
            )
        ]
        let job = BatchExportJob(source: source, targets: targets)

        let result = try BatchExportRunner.run(
            job: job,
            journalStore: nil,
            render: { target, _ in
                XCTFail("Cancelled run must not render \(target.id)")
                return Data()
            },
            write: { _, _, _, _ in
                XCTFail("Cancelled run must not write")
            },
            shouldCancel: { true },
            onlyIDs: Set([targets[0].id])
        )

        XCTAssertEqual(result.status, .cancelled)
        XCTAssertEqual(result.targets[0].status, .cancelled)
        XCTAssertEqual(result.targets[1].status, .succeeded)
        XCTAssertEqual(result.targets[2].status, .failed)
        XCTAssertEqual(result.targets[2].errorMessage, "prior failure")
    }
}
