import RawLabKit
import Foundation

enum HDRCameraProfileAssetStore {
    @discardableResult static func url(for profile: HDRCameraProfile) throws -> URL { fatalError("unexpected native camera profile") }
}

@main
struct BatchExportTests {
    static func check(_ condition: @autoclosure () -> Bool, _ message: String) {
        guard condition() else { fatalError(message) }
        print("PASS: \(message)")
    }

    static func require(_ condition: @autoclosure () -> Bool, _ message: String) throws {
        guard condition() else {
            throw NSError(domain: "DNGPublicationRegression", code: 1,
                          userInfo: [NSLocalizedDescriptionKey: message])
        }
        print("PASS: \(message)")
    }

    static func checkSettingsSummary() {
        UserDefaults.standard.register(defaults: [L10n.preferenceKey: "de"])
        defer { UserDefaults.standard.register(defaults: [L10n.preferenceKey: "system"]) }
        var settings = RawSettings.default
        settings.exposure = 0.5
        settings.blackPoint = -30; settings.whitePoint = 40; settings.vibrance = 20
        settings.whiteBalanceMode = .custom
        let rows = BatchSettingsSummary.headline(settings, isRaw: true) + BatchSettingsSummary.details(settings, isRaw: true)
        let titles = rows.map(\.title)
        func value(_ key: String) -> String? { rows.first { $0.title == L10n.text(key) }?.value }
        check(Set(titles).count == titles.count, "batch summary lists each setting once: \(titles)")
        check(!rows.contains { $0.title == $0.value }, "batch summary values do not repeat their names")
        check(value("曝光") == "+0,50 EV", "batch exposure uses the editor name and interface number format")
        check(value("黑场") == "-30 %" && value("白场") == "+40 %" && value("鲜艳度") == "+20 %",
              "batch summary includes each tone value in the editor units")
        check(value("降噪") != nil && value("粗色斑抑制") != nil,
              "batch denoise rows use the editor's toggle and parameter names")
        settings.curveSettings = .identity.inserting(x: 0.25123456789, y: 0.456789)
        let curveRows = BatchSettingsSummary.details(settings, isRaw: true)
        check(curveRows.contains { $0.value == "0,25 → 0,46" }, "Batch curve summary limits localized coordinates to two decimals")
        check(settings.curveSettings.points[1].x == 0.25123456789, "Formatting a summary preserves curve precision")
        check(value("降噪") == L10n.text("停用") && value("畸变矫正") == L10n.text("停用"),
              "switched-off settings read Off rather than the Close button's label")
        var hdr=RawSettings.default; hdr.exposure = -2; hdr.hdr=HDRSettings(); hdr.hdr?.exposure=1
        hdr.hdr?.temperature=8000
        let hdrRows=BatchSettingsSummary.headline(hdr, isRaw: false)+BatchSettingsSummary.details(hdr, isRaw: false)
        check(hdrRows.first { $0.title==L10n.text("曝光") }?.value==AdjustmentKind.exposure.displayValue(1),
            "HDR batch summary displays the active exposure instead of dormant SDR settings")
        check(!hdrRows.contains { $0.title=="HSL" || $0.title==L10n.text("降噪") },
            "HDR batch summary excludes inactive unsupported tools")
        var rasterV5 = RawSettings.default
        rasterV5.processing = .v5
        rasterV5.whiteBalanceMode = .camera
        rasterV5.temperature = DisplayV5RelativeWhiteBalance.kelvinFromSlider(37)
        rasterV5.tint = 130
        let rasterV5Rows = BatchSettingsSummary.details(rasterV5, isRaw: false)
        check(rasterV5Rows.first { $0.title == L10n.text("色温") }?.value == "+37" &&
              rasterV5Rows.first { $0.title == L10n.text("色调") }?.value == "+100",
              "iOS batch summary formats v5 ordinary photo WB on -100..100 scale instead of Per Photo")
    }

    static func main() throws {
        guard let profile = ProcessInfo.processInfo.environment["RAWLAB_TEST_PROFILE"] else {
            throw NSError(domain: "BatchTestIsolation", code: 1,
                          userInfo: [NSLocalizedDescriptionKey: "Run with the batch-export.sh private profile"])
        }
        check(BatchFileOutputStore.root().standardizedFileURL.path.hasPrefix(profile + "/"),
              "batch file publication stays inside the test's private profile")
        check(ExportSize.isValid(nil), "native export size is valid")
        check(ExportSize.presets == [2048, 3000, 4096], "standard export sizes are available")
        checkSettingsSummary()
        check(BatchOutputFormat.hdrJPEG.publishesToPhotos && BatchOutputFormat.jpeg.publishesToPhotos
              && BatchOutputFormat.png.publishesToPhotos
              && !BatchOutputFormat.renderedDNG.publishesToPhotos,
              "HDR, SDR JPEG, and 16-bit PNG publication offer Photos confirmation; rendered DNG uses file reconciliation")
        var sharpenedJob = BatchExportJob(
            source: BatchSourceSnapshot(
                identity: PhotoIdentity(resourceIdentifier: "sharpen-src"),
                sourceFile: .externallyManaged(URL(fileURLWithPath: "/tmp/sharpen.ARW")),
                displayName: "sharpen.ARW",
                settings: .default
            ),
            targets: [BatchTarget(identity: PhotoIdentity(resourceIdentifier: "sharpen-dst"), sourceURL: URL(fileURLWithPath: "/tmp/sharpen.ARW"), displayName: "sharpen.ARW")],
            outputFormat: .png,
            outputSharpening: .standard
        )
        check(sharpenedJob.effectiveOutputSharpening == .standard && sharpenedJob.targets[0].outputName.hasSuffix(".png"),
              "iOS batch export supports 16-bit PNG targets and output sharpening")
        sharpenedJob.outputFormat = .renderedDNG
        check(sharpenedJob.effectiveOutputSharpening == .off,
              "iOS batch rendered DNG ignores/forces off output sharpening")
        check(ExportSize.isValid(1) && ExportSize.isValid(65500) && !ExportSize.isValid(0) && !ExportSize.isValid(65501),
              "custom export size enforces the 1-65500 range")
        let root = FileManager.default.temporaryDirectory
            .appendingPathComponent("rawlab-batch-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        try checkBatchSelection(root)
        defer { try? FileManager.default.removeItem(at: root) }
        try checkPerTargetSnapshots(root)
        try checkUniformBatchX3fTargetMode(root)
        try checkOrphanedJobDirectories(root)
        try checkCorruptJobIsolation(root)
        try checkJournalWriteAmplification(root)
        try checkFutureJournalRefusesQuarantine(root)
        try BatchSourceJournalTests.run(root: root.appendingPathComponent("source-journal"))

        let sourceURL = root.appendingPathComponent("source.ARW")
        try Data("source".utf8).write(to: sourceURL)
        var settings = RawSettings.default
        settings.applyMasterRecipe(MasterRecipe.allRecipes[0])
        settings.blackPoint = -32.75; settings.whitePoint = 46.5; settings.vibrance = 21.25
        settings.geometrySettings.cropX = 0.2
        settings.geometrySettings.cropWidth = 0.6
        settings.geometrySettings.quarterTurns = 3
        settings.geometrySettings.flipVertical = true
        settings.geometrySettings.straightenDegrees = 6
        settings.lutStrength = 0.5
        settings.denoise = RawDenoiseSettings(enabled: true, luma: 10, chroma: 72, coarse: 100)
        settings.effectSettings.vignetteMidpoint = 62
        settings.effectSettings.grainSize = 60
        settings.exposureMode = .sensor
        settings.hslSettings.set(.hue, channel: 3, value: 32)
        settings.lensCorrection = LensCorrectionSettings(distortion: true, tca: true)
        let source = BatchSourceSnapshot(identity: PhotoIdentity(resourceIdentifier: "source"),
                                          sourceFile: .externallyManaged(sourceURL), displayName: "source.ARW", settings: settings)
        var rasterSettings = settings
        rasterSettings.masterRecipeID = nil
        rasterSettings.whiteBalanceMode = .custom
        rasterSettings.exposureMode = .scene
        rasterSettings.temperature = 7200
        rasterSettings.tint = 18
        rasterSettings.lensCorrection = LensCorrectionSettings(distortion: true, tca: true)
        let rasterSource = BatchSourceSnapshot(identity: PhotoIdentity(resourceIdentifier: "raster-source"),
                                                sourceFile: .externallyManaged(root.appendingPathComponent("source.jpg")), displayName: "source.jpg", sourceKind: .raster,
                                                settings: rasterSettings)
        let rawTargetSettings = rasterSource.settings(for: .raw)
        check(rawTargetSettings.whiteBalanceMode == .camera && rawTargetSettings.temperature == 6500 &&
              rawTargetSettings.tint == 0 && rawTargetSettings.exposureMode == .previewDisplay &&
              rawTargetSettings.lensCorrection == nil,
              "mixed batch does not leak raster-only camera WB, exposure, or lens settings into RAW targets")
        check(rawTargetSettings.geometrySettings == rasterSettings.geometrySettings &&
              rawTargetSettings.hslSettings == rasterSettings.hslSettings &&
              rawTargetSettings.effectSettings == rasterSettings.effectSettings &&
              rawTargetSettings.denoise == rasterSettings.denoise && rawTargetSettings.toneSettings == rasterSettings.toneSettings,
              "mixed batch keeps raster style settings frozen while resolving target camera defaults")
        check(rasterSource.settings(for: .raster) == rasterSettings,
              "raster target keeps its frozen settings without mutating the batch source")
        // 拍摄时白平衡已填入相机色温/色调（无论是否带 asShotWhiteBalance）的 RAW 批量套用到普通照片时，必须回到 6500/0 as-shot。
        var rawAsShotSettings = Adjustments()
        rawAsShotSettings.resolveWhiteBalance(WhiteBalance(temperature: 5300, tint: 8))
        rawAsShotSettings.exposure = 0.4
        let rawAsShotSource = BatchSourceSnapshot(identity: PhotoIdentity(resourceIdentifier: "raw-as-shot"),
                                                  sourceFile: .externallyManaged(sourceURL), displayName: "as-shot.ARW",
                                                  sourceKind: .raw, settings: rawAsShotSettings)
        let rasterFromRaw = rawAsShotSource.settings(for: .raster)
        check(rasterFromRaw.whiteBalanceMode == .camera && rasterFromRaw.asShotWhiteBalance == nil &&
              rasterFromRaw.temperature == 6500 && rasterFromRaw.tint == 0 && rasterFromRaw.exposure == 0.4,
              "RAW with filled-in camera WB resets to 6500/0 as-shot on raster targets (got mode=\(rasterFromRaw.whiteBalanceMode) T=\(rasterFromRaw.temperature) tint=\(rasterFromRaw.tint))")
        var rawFilledNoCamera = Adjustments()
        rawFilledNoCamera.whiteBalanceMode = .camera
        rawFilledNoCamera.temperature = 5300
        rawFilledNoCamera.tint = 8
        let rawFilledSource = BatchSourceSnapshot(identity: PhotoIdentity(resourceIdentifier: "raw-filled"),
                                                  sourceFile: .externallyManaged(sourceURL), displayName: "filled.ARW",
                                                  sourceKind: .raw, settings: rawFilledNoCamera)
        let rasterFromFilled = rawFilledSource.settings(for: .raster).resolvedForRaster
        check(rasterFromFilled.whiteBalanceMode == .camera && rasterFromFilled.temperature == 6500 && rasterFromFilled.tint == 0,
              "RAW with filled-in numbers and nil camera WB resets to 6500/0 on raster targets (got T=\(rasterFromFilled.temperature) tint=\(rasterFromFilled.tint))")
        var rasterRelSettings = Adjustments()
        rasterRelSettings.whiteBalanceMode = .camera
        rasterRelSettings.temperature = 4000
        rasterRelSettings.tint = 18
        let rasterRelSource = BatchSourceSnapshot(identity: PhotoIdentity(resourceIdentifier: "raster-rel"),
                                                  sourceFile: .externallyManaged(root.appendingPathComponent("rel.jpg")),
                                                  displayName: "rel.jpg", sourceKind: .raster, settings: rasterRelSettings)
        check(rasterRelSource.settings(for: .raster).temperature == 4000 && rasterRelSource.settings(for: .raster).tint == 18,
              "ordinary photo to ordinary photo keeps relative WB values")
        let targets = (1...6).map { index in
            BatchTarget(identity: PhotoIdentity(resourceIdentifier: "target-\(index)"),
                        sourceURL: root.appendingPathComponent("target-\(index).ARW"),
                        displayName: "target-\(index).ARW")
        }
        for target in targets { try Data(target.id.utf8).write(to: target.sourceURL) }
        var job = BatchExportJob(source: source, targets: targets, longEdge: 3000)
        let journal = try BatchJournalStore(directory: root.appendingPathComponent("journal", isDirectory: true))
        try journal.save(job)
        let reopenedJob = try journal.load(id: job.id)
        let pendingJobs = try journal.pendingJobs()
        check(reopenedJob?.source.settings.geometrySettings == settings.geometrySettings, "journal freezes geometry settings")
        check(reopenedJob?.source.settings.toneSettings == settings.toneSettings, "journal freezes independent tone controls")
        check(reopenedJob?.targets.count == 6, "journal round-trips the selected rows")
        check(reopenedJob?.source.settings.lensCorrection == settings.lensCorrection &&
              reopenedJob?.source.settings.lensSettings.coreProfileID.isEmpty == true,
              "batch freezes automatic lens settings, not a resolved source lens")
        check(reopenedJob?.source.settings.masterRecipeID == settings.masterRecipeID && reopenedJob?.source.settings.lutStrength == 0.5,
              "journal freezes master recipe identity and strength without reinjecting defaults")
        check(reopenedJob?.longEdge == 3000, "journal freezes the selected export long edge")
        var oldJournal = try JSONSerialization.jsonObject(with: JSONEncoder().encode(job)) as! [String: Any]
        oldJournal.removeValue(forKey: "longEdge")
        let oldJob = try JSONDecoder().decode(BatchExportJob.self,
                                              from: JSONSerialization.data(withJSONObject: oldJournal))
        check(oldJob.longEdge == nil, "old journals default to native export size")
        check(reopenedJob?.source.settings.denoise == settings.denoise, "journal preserves denoise settings")
        check(reopenedJob?.source.settings.effectSettings == settings.effectSettings,
              "journal preserves photo effects auxiliary values")
        check(reopenedJob?.source.settings.hslSettings == settings.hslSettings && reopenedJob?.source.settings.exposureMode == .sensor,
              "journal preserves HSL and the exposure baseline")
        check(pendingJobs.contains(where: { $0.id == job.id }), "pending journal is recoverable after interruption")
        var legacyJSON = try JSONSerialization.jsonObject(with: JSONEncoder().encode(job)) as! [String: Any]
        legacyJSON.removeValue(forKey: "outputFormat")
        let legacyJPEG = try JSONDecoder().decode(BatchExportJob.self,
                                                  from: JSONSerialization.data(withJSONObject: legacyJSON))
        check(legacyJPEG.outputFormat == .jpeg, "legacy batch journals default to JPEG")
        var dngJob = BatchExportJob(source: source, targets: [targets[0]], outputFormat: .renderedDNG)
        check(dngJob.targets[0].outputName.hasSuffix(".dng"), "DNG batch names use the DNG suffix")
        let dngOutput = root.appendingPathComponent("persistent-output.dng")
        try Data("DNG".utf8).write(to: dngOutput)
        dngJob.status = .running
        dngJob.targets[0].status = .publishing
        dngJob.targets[0].outputFileURL = dngOutput
        let dngRecovered = dngJob.recovered()
        check(dngRecovered.targets[0].status == .succeeded, "DNG recovery verifies the output file without Photos")
        let durableDNG = BatchFileOutputStore.destination(jobID: dngJob.id, outputName: dngJob.targets[0].outputName)
        check(durableDNG.path.contains("/Exports/\(dngJob.id.uuidString)/") && !durableDNG.path.contains("/inputs/"),
              "DNG outputs live outside the journal-owned inputs directory")
        dngJob.targets[0].outputFileURL = nil
        let derivedRecovery = dngJob.recovered(fileExists: { $0 == durableDNG })
        check(derivedRecovery.targets[0].status == .succeeded, "DNG recovery derives and verifies its persistent path")
        var staleDNG = dngRecovered
        staleDNG.targets[0].outputFileURL = root.appendingPathComponent("old-container-output.dng")
        let staleRecovery = staleDNG.recovered(fileExists: { $0 == durableDNG })
        check(staleRecovery.targets[0].status == .succeeded && staleRecovery.targets[0].outputFileURL == durableDNG,
              "DNG recovery prefers the current persistent path over a stale container URL")
        let deletedDNG = dngRecovered.recovered(fileExists: { _ in false })
        check(deletedDNG.targets[0].status == .pending && deletedDNG.status == .interrupted,
              "missing completed DNG output becomes pending instead of a false completed job")
        var renderCount = 0
        var writeCount = 0
        var failedTarget: String?
        job = try BatchExportRunner.run(job: job, journalStore: journal,
                                        render: { target, settings in
                                            renderCount += 1
                                            check(settings.geometrySettings == source.settings.geometrySettings, "batch uses frozen geometry settings")
                                            check(settings.denoise == source.settings.denoise, "batch uses frozen denoise settings")
                                            check(settings.effectSettings == source.settings.effectSettings,
                                                  "batch uses frozen photo effects settings")
                                            check(settings.hslSettings == source.settings.hslSettings && settings.exposureMode == .sensor,
                                                  "batch uses frozen HSL and exposure baseline")
                                            return Data("\(target.id):\(settings.exposure)".utf8)
                                        }, write: { data, name, target, _ in
                                            writeCount += 1
                                            if target.id.hasSuffix("3") && failedTarget == nil {
                                                failedTarget = target.id
                                                throw BatchExportError.target("fixture failure")
                                            }
                                            try data.write(to: root.appendingPathComponent(name))
                                        })
        check(job.targets.filter { $0.status == .succeeded }.count == 5, "six selected targets produce five successes")
        check(job.targets.filter { $0.status == .failed }.count == 1, "individual failure does not stop the batch")
        check(renderCount == 6 && writeCount == 6, "each target is rendered and written once")
        let missingTarget = BatchTarget(identity: PhotoIdentity(resourceIdentifier: "missing-raw"),
                                        sourceURL: root.appendingPathComponent("missing.ARW"),
                                        displayName: "missing.ARW")
        var continuationWrites = 0
        let missingContinuation = try BatchExportRunner.run(
            job: BatchExportJob(source: source, targets: [missingTarget, targets[0]]),
            journalStore: nil,
            render: { target, _ in
                if target.id == missingTarget.id { throw BatchExportError.target("missing RAW") }
                return Data([1])
            },
            write: { data, name, _, _ in
                continuationWrites += 1
                try data.write(to: root.appendingPathComponent(name))
            })
        check(missingContinuation.targets[0].status == .failed &&
              missingContinuation.targets[1].status == .succeeded && continuationWrites == 1,
              "missing RAW remains a per-target failure and the batch continues")

        let successfulID = job.targets.first(where: { $0.status == .succeeded })!.id
        var cancelled = job
        cancelled.targets = targets.map { BatchTarget(identity: PhotoIdentity(resourceIdentifier: $0.id),
                                                      sourceURL: $0.sourceURL, displayName: $0.displayName) }
        var cancelledAfter = 0
        cancelled = try BatchExportRunner.run(job: cancelled, journalStore: nil,
                                               render: { _, _ in Data([1]) },
                                               write: { _, _, _, _ in
                                                   cancelledAfter += 1
                                               }, shouldCancel: { cancelledAfter >= 2 })
        check(cancelled.targets.filter { $0.status == .succeeded }.count == 2, "cancellation preserves completed rows")
        check(cancelled.targets.dropFirst(2).contains(where: { $0.status == .cancelled }), "cancellation marks remaining rows")

        var stoppedDuringRender = false
        var stoppedWrites = 0, cleanedPayloads = 0
        let stopped = try BatchExportRunner.run(job: BatchExportJob(source: source, targets: targets), journalStore: nil,
            render: { _, _ in stoppedDuringRender = true; return Data([1]) },
            write: { _, _, _, _ in stoppedWrites += 1 }, cleanup: { _ in cleanedPayloads += 1 },
            shouldCancel: { stoppedDuringRender })
        check(stopped.status == .cancelled && stopped.targets.allSatisfy { $0.status == .cancelled } &&
            stoppedWrites == 0 && cleanedPayloads == 1, "cancellation during render must clean payload before Photos publication")
        let interruptedRender: BatchExportJob = try BatchExportRunner.run(job: BatchExportJob(source: source, targets: targets), journalStore: nil,
            render: { _, _ -> Data in throw CancellationError() }, write: { _, _, _, _ in stoppedWrites += 1 })
        check(interruptedRender.status == .cancelled && interruptedRender.targets.allSatisfy { $0.status == .cancelled } && stoppedWrites == 0,
            "cancelled native export must not become a failed row or start later targets")

        var retry = job
        retry = try BatchExportRunner.retryFailed(job: retry, journalStore: journal,
                                                   render: { _, _ in Data([9]) },
                                                   write: { data, name, _, _ in try data.write(to: root.appendingPathComponent(name)) })
        check(retry.targets.filter { $0.status == .succeeded }.count == 6, "retry only reruns the failed row")
        check(retry.source.settings.geometrySettings == source.settings.geometrySettings, "retry retains frozen geometry settings")
        check(retry.longEdge == 3000, "retry retains the frozen export long edge")
        check(retry.targets.first(where: { $0.id == successfulID })?.status == .succeeded,
              "retry preserves the original successful row")
        check(Set(retry.targets.map(\.outputName)).count == 6, "output names remain collision free")
        let completedPendingJobs = try journal.pendingJobs()
        check(completedPendingJobs.isEmpty, "completed journal is not reported as pending")
        let completedDNG = dngRecovered
        try journal.save(completedDNG)
        let completedDNGPendingJobs = try journal.pendingJobs()
        check(completedDNGPendingJobs.contains(where: { $0.id == completedDNG.id }),
              "completed DNG journal remains recoverable until explicit discard")
        _ = try BatchFileOutputStore.directory(for: completedDNG.id)
        let exportedDNG = Data("durable DNG output".utf8)
        try exportedDNG.write(to: durableDNG)
        try journal.discard(id: completedDNG.id)
        let afterDiscardDNGJobs = try journal.pendingJobs()
        check(!afterDiscardDNGJobs.contains(where: { $0.id == completedDNG.id }),
              "explicit DNG discard removes the durable journal")
        let retainedDNG = try Data(contentsOf: durableDNG)
        check(retainedDNG == exportedDNG,
              "discarding a DNG journal preserves the exported image")
        try journal.save(cancelled)
        let resumableCancelled = try journal.pendingJobs()
        check(resumableCancelled.contains(where: { $0.id == cancelled.id }), "cancelled work remains accessible for resume")
        var interrupted = BatchExportJob(source: source, targets: targets)
        interrupted.status = .running
        interrupted.targets[0].status = .publishing
        interrupted.targets[0].outputAssetIdentifier = "saved-asset"
        interrupted.targets[1].status = .processing
        let reconciled = interrupted.recovered { $0 == "saved-asset" ? true : nil }
        check(reconciled.targets[0].status == .succeeded, "asset published before checkpoint is never repeated")
        check(reconciled.targets[1].status == .pending, "interrupted render is safe to rerun")
        let uncertain = interrupted.recovered { _ in nil }
        check(uncertain.targets[0].status == .needsConfirmation, "unreadable Photos publication requires confirmation before retry")
        var phases: [BatchTargetStatus] = []
        var publishingIdentifiers: [String] = []
        let observed = try BatchExportRunner.run(job: BatchExportJob(source: source, targets: [targets[0]]), journalStore: journal,
            render: { _, _ in Data([1]) }, write: { _, _, _, checkpoint in try checkpoint("asset-1") },
            didUpdate: {
                phases.append($0.targets[0].status)
                if $0.targets[0].status == .publishing, let identifier = $0.targets[0].outputAssetIdentifier {
                    publishingIdentifiers.append(identifier)
                }
            })
        check(phases.contains(.processing) && phases.contains(.publishing) && phases.last == .succeeded, "progress publishes per-phase updates")
        check(observed.targets[0].outputAssetIdentifier == "asset-1", "Photos identifier is journaled before completion")
        check(publishingIdentifiers == ["asset-1"], "checkpoint identity reaches model before final journal commit")
        let dngTemp = root.appendingPathComponent("rendered.dng")
        var dngCleaned = false
        let dngObserved = try BatchExportRunner.run(job: BatchExportJob(source: source, targets: [targets[0]], outputFormat: .renderedDNG),
            journalStore: nil,
            render: { _, _ in try Data("DNG".utf8).write(to: dngTemp); return dngTemp },
            write: { file, name, _, checkpoint in
                let destination = root.appendingPathComponent(name)
                try FileManager.default.moveItem(at: file, to: destination)
                try checkpoint("file:\(destination.path)")
            },
            cleanup: { _ in dngCleaned = true })
        check(dngObserved.targets[0].outputFileURL?.lastPathComponent == dngObserved.targets[0].outputName,
              "generic batch runner journals persistent file outputs")
        check(dngCleaned, "generic batch runner disposes URL payloads after publication")
        let failedDNGTemp = root.appendingPathComponent("failed-rendered.dng")
        var failedDNGCleaned = false
        let failedDNG = try BatchExportRunner.run(
            job: BatchExportJob(source: source, targets: [targets[0]], outputFormat: .renderedDNG),
            journalStore: nil,
            render: { _, _ in try Data("DNG".utf8).write(to: failedDNGTemp); return failedDNGTemp },
            write: { _, _, _, _ in throw BatchExportError.target("publication failed") },
            cleanup: { file in
                failedDNGCleaned = true
                try? FileManager.default.removeItem(at: file)
            })
        check(failedDNG.targets[0].status == .failed && failedDNGCleaned,
              "generic batch runner disposes URL payloads after write failures")
        let oldContainer = root.appendingPathComponent("old-container")
        let oldStore = try BatchJournalStore(directory: oldContainer)
        var moved = BatchExportJob(source: source, targets: [targets[0]])
        try BatchInputStore.prepare(&moved, look: MasterRecipe.allRecipes[0].legacyLutURL(), root: oldContainer)
        moved.targets[0].sourceURL = try BatchInputStore.copy(targets[0].sourceURL, identity: targets[0].identity, jobID: moved.id, root: oldContainer)
        let look = oldContainer.appendingPathComponent(moved.id.uuidString).appendingPathComponent("look.cube")
        try Data("look".utf8).write(to: look)
        moved.source.lookURL = look
        try oldStore.save(moved)
        let newContainer = root.appendingPathComponent("new-container")
        try FileManager.default.moveItem(at: oldContainer, to: newContainer)
        let movedStore = try BatchJournalStore(directory: newContainer)
        let relocated = try movedStore.load(id: moved.id)!
        check(FileManager.default.fileExists(atPath: relocated.source.sourceFile.withReadAccess({ $0 }).path), "source survives iOS data-container relocation")
        check(FileManager.default.fileExists(atPath: relocated.targets[0].sourceURL.path), "target survives iOS data-container relocation")
        check(FileManager.default.fileExists(atPath: relocated.source.lookURL!.path), "look survives iOS data-container relocation")
        let relocatedPending = try movedStore.pendingJobs()
        check(relocatedPending.first?.source.sourceFile.withReadAccess({ $0 }) == relocated.source.sourceFile.withReadAccess({ $0 }), "startup uses relocated owned paths")
        let outputRoot = BatchFileOutputStore.root()
        let hadOutputRoot = FileManager.default.fileExists(atPath: outputRoot.path)
        try FileManager.default.createDirectory(at: outputRoot, withIntermediateDirectories: true)
        defer {
            if !hadOutputRoot, (try? FileManager.default.contentsOfDirectory(atPath: outputRoot.path))?.isEmpty == true {
                try? FileManager.default.removeItem(at: outputRoot)
            }
        }
        try testDNGCheckpointFailure(source: source, targets: Array(targets.prefix(2)), root: root)
        try testDNGDirectoryFailures(source: source, targets: Array(targets.prefix(2)), root: root)
        try checkTiffAndWideGamutBatchModel(root: root, source: source, target: targets[0])
        print("PASS: batch export regression suite")
    }

    static func testDNGCheckpointFailure(source: BatchSourceSnapshot, targets: [BatchTarget], root: URL) throws {
        let job = BatchExportJob(source: source, targets: targets, outputFormat: .renderedDNG)
        let outputDirectory = BatchFileOutputStore.root().appendingPathComponent(job.id.uuidString)
        defer { try? FileManager.default.removeItem(at: outputDirectory) }
        let journalDirectory = root.appendingPathComponent("checkpoint-journal")
        let journal = try BatchJournalStore(directory: journalDirectory)
        let parkedDirectory = root.appendingPathComponent("checkpoint-journal-backup")
        var rendered: [String] = []
        let interrupted = try BatchExportRunner.run(job: job, journalStore: journal,
            render: { target, _ in
                rendered.append(target.id)
                let file = root.appendingPathComponent("checkpoint-\(UUID().uuidString).dng")
                try Data("published-\(target.id)".utf8).write(to: file)
                return file
            },
            write: { file, name, _, checkpoint in
                try BatchFileWriter.write(file: file, outputName: name, jobID: job.id) { identifier in
                    try FileManager.default.moveItem(at: journalDirectory, to: parkedDirectory)
                    defer { try! FileManager.default.moveItem(at: parkedDirectory, to: journalDirectory) }
                    try checkpoint(identifier)
                }
            },
            cleanup: { try? FileManager.default.removeItem(at: $0) })
        try require(interrupted.status == .interrupted && interrupted.targets[0].status == .needsConfirmation,
              "published DNG checkpoint failure is uncertain instead of a normal target failure")
        try require(rendered.first == targets[0].id && rendered.filter { $0 == targets[0].id }.count == 1,
              "published DNG checkpoint failure renders the first target once before interrupting")
        let firstOutput = BatchFileOutputStore.destination(jobID: job.id, outputName: "target-1.dng")
        let firstBytes = try Data(contentsOf: firstOutput)
        try require(firstBytes == Data("published-\(targets[0].id)".utf8), "checkpoint failure preserves the published DNG")
        let persisted = try journal.load(id: job.id)!
        try require(persisted.targets[0].status == .needsConfirmation,
              "uncertain DNG publication survives a subsequent successful journal save")
        let recovered = persisted.recovered()
        try require(recovered.targets[0].status == .succeeded && recovered.targets[1].status == .pending,
              "recovery verifies the already published DNG before continuing")
        try require(recovered.globalError == nil,
              "verified DNG publication clears the resolved uncertain global error")
        let renderedBeforeResume = rendered
        let completed = try BatchExportRunner.run(job: recovered, journalStore: journal,
            render: { target, _ in
                rendered.append(target.id)
                let file = root.appendingPathComponent("continued-\(UUID().uuidString).dng")
                try Data("continued-\(target.id)".utf8).write(to: file)
                return file
            },
            write: { file, name, _, checkpoint in
                try BatchFileWriter.write(file: file, outputName: name, jobID: job.id, checkpoint: checkpoint)
            },
            cleanup: { try? FileManager.default.removeItem(at: $0) })
        try require(completed.status == .completed && completed.targets.allSatisfy { $0.status == .succeeded },
              "recovered DNG publication continues to finish the batch")
        try require(rendered.filter { $0 == targets[0].id }.count == 1 &&
                    rendered.dropFirst(renderedBeforeResume.count) == [targets[1].id][...] &&
                    (try? Data(contentsOf: firstOutput)) == firstBytes,
              "continuing after checkpoint failure never rerenders or replaces the completed DNG")
    }

    static func testDNGDirectoryFailures(source: BatchSourceSnapshot, targets: [BatchTarget], root: URL) throws {
        for failureDuringRender in [false, true] {
            let job = BatchExportJob(source: source, targets: targets, outputFormat: .renderedDNG)
            let blockedDirectory = BatchFileOutputStore.root().appendingPathComponent(job.id.uuidString)
            try Data("directory blocker".utf8).write(to: blockedDirectory, options: .withoutOverwriting)
            defer { try? FileManager.default.removeItem(at: blockedDirectory) }
            let expectedCause: NSError
            do {
                try FileManager.default.createDirectory(at: blockedDirectory, withIntermediateDirectories: true)
                throw NSError(domain: "DNGPublicationRegression", code: 2)
            } catch {
                expectedCause = error as NSError
            }
            var renderCount = 0
            var checkpointCount = 0
            var loggedCause: NSError?
            var loggedStage: String?
            let result = try BatchExportRunner.run(job: job, journalStore: nil,
                render: { _, _ in
                    renderCount += 1
                    if failureDuringRender { _ = try BatchFileOutputStore.directory(for: job.id) }
                    let file = root.appendingPathComponent("blocked-\(UUID().uuidString).dng")
                    try Data("DNG".utf8).write(to: file)
                    return file
                },
                write: { file, name, _, _ in
                    try BatchFileWriter.write(file: file, outputName: name, jobID: job.id) { _ in checkpointCount += 1 }
                },
                cleanup: { try? FileManager.default.removeItem(at: $0) },
                didFail: { error, stage in
                    loggedCause = (error as NSError).userInfo[NSUnderlyingErrorKey] as? NSError
                    loggedStage = stage
                })
            try require(result.status == .failed && result.globalError != nil && result.targets[0].status == .failed,
                  "DNG directory failure during \(failureDuringRender ? "render" : "publication") is a global storage failure")
            try require(loggedCause?.domain == expectedCause.domain && loggedCause?.code == expectedCause.code &&
                        loggedStage == (failureDuringRender ? "render" : "publish"),
                        "DNG global failures pass the original system domain and code to diagnostics")
            try require(result.recovered().globalError == result.globalError,
                  "DNG recovery preserves unresolved global storage failures")
            if failureDuringRender {
                try require(result.targets[1].status == .pending && renderCount == 1 && checkpointCount == 0,
                      "DNG directory failure during render does not process the second target")
            } else {
                try require(result.targets[1].status != .succeeded && checkpointCount == 0,
                      "DNG directory failure during publication stops without publishing the second target")
            }
            try require((try? Data(contentsOf: blockedDirectory)) == Data("directory blocker".utf8),
                  "DNG directory failure preserves the existing blocking file")
        }
    }
}

private func checkPerTargetSnapshots(_ root: URL) throws {
    let sourceURL = root.appendingPathComponent("frozen-source.raw")
    try Data("source".utf8).write(to: sourceURL)
    let source = BatchSourceSnapshot(identity: PhotoIdentity(resourceIdentifier: "source"),
        sourceFile: .externallyManaged(sourceURL), displayName: "source.raw", settings: .default)
    let targets = try (0...2).map { index -> BatchTarget in
        let url = root.appendingPathComponent("frozen-\(index).raw")
        try Data("input \(index)".utf8).write(to: url)
        return BatchTarget(identity: PhotoIdentity(resourceIdentifier: "\(index)"), sourceURL: url, displayName: "same.raw")
    }
    let job = BatchExportJob(source: source, targets: targets, outputFormat: .renderedDNG, longEdge: 1024)
    var object = try JSONSerialization.jsonObject(with: JSONEncoder().encode(job)) as! [String: Any]
    object["settings_mode"] = "per_target_frozen"
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("per-target"))
    var rejected = false
    do {
        let invalid = try JSONDecoder().decode(BatchExportJob.self, from: JSONSerialization.data(withJSONObject: object))
        try journal.save(invalid)
    } catch { rejected = true }
    try BatchExportTests.require(rejected, "per-target mode cannot silently become a uniform legacy job")
    object["version"] = 2
    var rows = object["targets"] as! [[String: Any]]
    for index in rows.indices {
        var settings = RawSettings.default; settings.exposure = Double(index + 1) / 2
        rows[index]["frozen"] = ["version": 1, "settingsVersion": 1, "ordinal": index,
            "settings": try JSONSerialization.jsonObject(with: JSONEncoder().encode(settings)),
            "inputSHA256": try PhotoIdentity.fallback(for: targets[index].sourceURL).contentIdentifier!,
            "outputFormat": "dng", "longEdge": 1024]
    }
    object["targets"] = rows
    let frozen = try JSONDecoder().decode(BatchExportJob.self, from: JSONSerialization.data(withJSONObject: object))
    var downgraded = object; downgraded.removeValue(forKey: "settings_mode")
    var downgradeRejected = false
    do { _ = try JSONDecoder().decode(BatchExportJob.self, from: JSONSerialization.data(withJSONObject: downgraded)) }
    catch { downgradeRejected = true }
    try BatchExportTests.require(downgradeRejected, "frozen items cannot silently downgrade to uniform settings")
    var missingSnapshots = downgraded
    missingSnapshots["targets"] = rows.map { row -> [String: Any] in
        var copy = row; copy.removeValue(forKey: "frozen"); return copy
    }
    var missingRejected = false
    do { _ = try JSONDecoder().decode(BatchExportJob.self, from: JSONSerialization.data(withJSONObject: missingSnapshots)) }
    catch { missingRejected = true }
    try BatchExportTests.require(missingRejected, "new per-target job version cannot fall back to uniform after losing its mode and snapshots")

    var exposures: [Double] = []
    var published = 0
    let serialBudget = BatchPipelineBudget(stage1Concurrency: 1, stage2Concurrency: 1, stage3Concurrency: 1, maxInFlight: 1)
    _ = try BatchExportRunner.run(job: frozen, journalStore: journal, budget: serialBudget, render: { _, settings in
        exposures.append(settings.exposure)
    }, write: { _, _, _, _ in published += 1 }, shouldCancel: { published == 1 })
    var restored = try journal.load(id: frozen.id)!
    try BatchExportTests.require(exposures == [0.5], "cancel retains first item's distinct setting")
    restored = try BatchExportRunner.run(job: restored, journalStore: journal, budget: serialBudget, render: { target, settings in
        exposures.append(settings.exposure)
        if target.id == targets[1].id { throw BatchExportError.target("retry me") }
    }, write: { _, _, _, _ in })
    try BatchExportTests.require(exposures == [0.5, 1, 1.5], "resume preserves per-photo differences and order")
    _ = try BatchExportRunner.retryFailed(job: restored, journalStore: journal, render: { _, settings in
        exposures.append(settings.exposure)
    }, write: { _, _, _, _ in })
    try BatchExportTests.require(exposures == [0.5, 1, 1.5, 1], "failed-only retry does not repeat successful items")
    try Data("changed".utf8).write(to: targets[0].sourceURL)
    let changed = try BatchExportRunner.run(job: frozen, journalStore: nil, render: { _, _ in }, write: { _, _, _, _ in })
    try BatchExportTests.require(changed.targets[0].status == .failed && changed.targets[1].status == .succeeded,
                                "changed input fails only its frozen target")
}

private func checkOrphanedJobDirectories(_ root: URL) throws {
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("orphan-journal", isDirectory: true))
    let sourceURL = root.appendingPathComponent("orphan-source.ARW")
    try Data("orphan-source".utf8).write(to: sourceURL)
    let identity = PhotoIdentity(resourceIdentifier: "orphan-source")
    func job(_ status: BatchJobStatus, format: BatchOutputFormat) throws -> BatchExportJob {
        let id = UUID()
        let input = try BatchInputStore.copy(sourceURL, identity: identity, jobID: id, root: journal.directory)
        let source = BatchSourceSnapshot(identity: identity, sourceFile: .externallyManaged(input),
                                         displayName: "orphan-source.ARW", settings: .default)
        var job = BatchExportJob(id: id, source: source,
                                 targets: [BatchTarget(identity: identity, sourceURL: input, displayName: "orphan-source.ARW")],
                                 outputFormat: format, longEdge: 3000)
        job.status = status
        try journal.save(job)
        return job
    }
    let failed = try job(.failed, format: .jpeg)
    let cancelled = try job(.cancelled, format: .jpeg)
    let completedDNG = try job(.completed, format: .renderedDNG)
    let orphanID = UUID()
    let orphanInput = try BatchInputStore.copy(sourceURL, identity: identity, jobID: orphanID, root: journal.directory)
    let unrelated = journal.directory.appendingPathComponent("not-a-job", isDirectory: true)
    try FileManager.default.createDirectory(at: unrelated, withIntermediateDirectories: true)

    journal.removeOrphanedJobDirectories()

    func exists(_ id: UUID) -> Bool {
        FileManager.default.fileExists(atPath: journal.directory.appendingPathComponent(id.uuidString).path)
    }
    BatchExportTests.check(!exists(orphanID) && !FileManager.default.fileExists(atPath: orphanInput.path),
                           "launch cleanup removes a batch input directory without a journal")
    BatchExportTests.check(exists(failed.id) && exists(cancelled.id) && exists(completedDNG.id),
                           "launch cleanup keeps failed, cancelled and DNG job directories that still have journals")
    BatchExportTests.check(FileManager.default.fileExists(atPath: unrelated.path),
                           "launch cleanup ignores directories that are not batch job IDs")
    let pending = try journal.pendingJobs()
    BatchExportTests.check(Set(pending.map(\.id)) == [failed.id, cancelled.id, completedDNG.id] &&
                           pending.allSatisfy { FileManager.default.fileExists(atPath: $0.targets[0].sourceURL.path) },
                           "jobs kept by launch cleanup remain recoverable with their frozen inputs")
}

private func checkCorruptJobIsolation(_ root: URL) throws {
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("corrupt-isolation-journal", isDirectory: true))
    let sourceURL = root.appendingPathComponent("isolation-source.ARW")
    try Data("isolation-source".utf8).write(to: sourceURL)
    let identity = PhotoIdentity(resourceIdentifier: "isolation-source")
    let id = UUID()
    let input = try BatchInputStore.copy(sourceURL, identity: identity, jobID: id, root: journal.directory)
    let source = BatchSourceSnapshot(identity: identity, sourceFile: .externallyManaged(input),
                                     displayName: "isolation-source.ARW", settings: .default)
    var validJob = BatchExportJob(id: id, source: source,
                                  targets: [BatchTarget(identity: identity, sourceURL: input, displayName: "isolation-source.ARW")],
                                  outputFormat: .jpeg, longEdge: 3000)
    validJob.status = .failed
    try journal.save(validJob)

    let corruptID = UUID()
    let corruptFile = journal.directory.appendingPathComponent("\(corruptID.uuidString).json")
    try Data("{\"id\": \"corrupt\", \"version\": truncated...".utf8).write(to: corruptFile)

    let pending = try journal.pendingJobs()
    BatchExportTests.check(pending.count == 1 && pending.first?.id == validJob.id,
                           "pendingJobs isolates corrupt job and returns valid job")
    BatchExportTests.check(!FileManager.default.fileExists(atPath: corruptFile.path),
                           "corrupt job file removed from active json location")
    let quarantinedFiles = try FileManager.default.contentsOfDirectory(at: journal.directory, includingPropertiesForKeys: nil)
        .filter { $0.lastPathComponent.contains("\(corruptID.uuidString).json.corrupt-") }
    BatchExportTests.check(quarantinedFiles.count == 1,
                           "corrupt job file quarantined with timestamp")

    var nextJob = BatchExportJob(id: UUID(), source: source,
                                 targets: [BatchTarget(identity: identity, sourceURL: input, displayName: "isolation-source.ARW")],
                                 outputFormat: .jpeg, longEdge: 2048)
    nextJob.status = .failed
    try journal.save(nextJob)
    let reloaded = try journal.pendingJobs()
    BatchExportTests.check(reloaded.count == 2,
                           "subsequent save succeeds after corrupt job isolation")

    let sameID = UUID()
    try Data("{\"id\": \"half-written\", \"targets\": [truncated".utf8).write(
        to: journal.directory.appendingPathComponent("\(sameID.uuidString).json"))
    var sameIDJob = BatchExportJob(id: sameID, source: source,
                                   targets: [BatchTarget(identity: identity, sourceURL: input, displayName: "isolation-source.ARW")],
                                   outputFormat: .jpeg, longEdge: 3000)
    sameIDJob.status = .failed
    try journal.save(sameIDJob)
    let sameIDQuarantined = try FileManager.default.contentsOfDirectory(at: journal.directory, includingPropertiesForKeys: nil)
        .filter { $0.lastPathComponent.hasPrefix("\(sameID.uuidString).json.corrupt-") }
    BatchExportTests.check(sameIDQuarantined.count == 1,
                           "save isolates the same-ID corrupt journal instead of failing the write path")
    let sameIDReloaded = try journal.load(id: sameID)
    BatchExportTests.check(sameIDReloaded == sameIDJob,
                           "save overwrites the isolated corrupt journal with the new record")

    let lockedStore = try BatchJournalStore(directory: root.appendingPathComponent("corrupt-isolation-locked", isDirectory: true))
    let stuckID = UUID()
    let stuckFile = lockedStore.directory.appendingPathComponent("\(stuckID.uuidString).json")
    try Data("{\"id\": \"unreadable-shape\"".utf8).write(to: stuckFile)
    let originalAttributes = try FileManager.default.attributesOfItem(atPath: lockedStore.directory.path)[.posixPermissions] as? NSNumber
    try FileManager.default.setAttributes([.posixPermissions: NSNumber(value: 0o500)],
                                          ofItemAtPath: lockedStore.directory.path)
    var renameFailureSurfaced = false
    var stuckStillActive = false
    do {
        _ = try lockedStore.pendingJobs()
    } catch {
        renameFailureSurfaced = true
        stuckStillActive = FileManager.default.fileExists(atPath: stuckFile.path)
    }
    try FileManager.default.setAttributes([.posixPermissions: originalAttributes ?? NSNumber(value: 0o700)],
                                          ofItemAtPath: lockedStore.directory.path)
    BatchExportTests.check(renameFailureSurfaced && stuckStillActive,
                           "pendingJobs reports quarantine rename failures instead of leaving the corrupt record to be overwritten")

    let unreadableStore = try BatchJournalStore(directory: root.appendingPathComponent("corrupt-isolation-unreadable", isDirectory: true))
    var healthyJob = BatchExportJob(id: UUID(), source: source,
                                    targets: [BatchTarget(identity: identity, sourceURL: input, displayName: "isolation-source.ARW")],
                                    outputFormat: .jpeg, longEdge: 2048)
    healthyJob.status = .failed
    try unreadableStore.save(healthyJob)
    let healthyFile = unreadableStore.directory.appendingPathComponent("\(healthyJob.id.uuidString).json")
    try FileManager.default.setAttributes([.posixPermissions: NSNumber(value: 0o000)], ofItemAtPath: healthyFile.path)
    var unreadableSurfaced = false
    var healthyStillActive = false
    var unreadableOverwriteRejected = false
    var unreadableNothingQuarantined = false
    do {
        _ = try unreadableStore.pendingJobs()
    } catch {
        unreadableSurfaced = true
        healthyStillActive = FileManager.default.fileExists(atPath: healthyFile.path)
        do {
            try unreadableStore.save(healthyJob)
        } catch {
            unreadableOverwriteRejected = true
        }
        unreadableNothingQuarantined = try FileManager.default.contentsOfDirectory(at: unreadableStore.directory, includingPropertiesForKeys: nil)
            .filter { $0.lastPathComponent.contains(".corrupt-") }.isEmpty
    }
    try FileManager.default.setAttributes([.posixPermissions: NSNumber(value: 0o600)], ofItemAtPath: healthyFile.path)
    BatchExportTests.check(unreadableSurfaced && healthyStillActive && unreadableOverwriteRejected && unreadableNothingQuarantined,
                           "pendingJobs/save surface an unreadable good journal instead of quarantining and overwriting it")
}

private func checkJournalWriteAmplification(_ root: URL) throws {
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("journal-amplify", isDirectory: true))
    let sourceURL = root.appendingPathComponent("amplify-source.ARW")
    try Data("amplify-source".utf8).write(to: sourceURL)
    let identity = PhotoIdentity(resourceIdentifier: "amplify-source")
    let id = UUID()
    let input = try BatchInputStore.copy(sourceURL, identity: identity, jobID: id, root: journal.directory)
    let source = BatchSourceSnapshot(identity: identity, sourceFile: .externallyManaged(input),
                                     displayName: "amplify-source.ARW", settings: .default)
    func job(_ longEdge: Int, status: BatchJobStatus = .failed) -> BatchExportJob {
        var value = BatchExportJob(id: id, source: source,
                                   targets: [BatchTarget(identity: identity, sourceURL: input, displayName: "amplify-source.ARW")],
                                   outputFormat: .jpeg, longEdge: longEdge)
        value.status = status
        return value
    }
    let record = journal.directory.appendingPathComponent("\(id.uuidString).json")

    try journal.save(job(3000))
    try journal.save(job(2048))
    try journal.save(job(1024))
    BatchExportTests.check(journal.diskReloads == 1, "steady-state saves reload the journal once, not once per write")
    let newest = try journal.load(id: id)?.longEdge
    BatchExportTests.check(newest == 1024, "skipped re-reads still persist the newest job")

    let beforeBytes = try Data(contentsOf: record)
    let marker = [UInt8]("\"version\":".utf8)
    let bytes = [UInt8](beforeBytes)
    var matchAt = -1
    var scan = 0
    while scan + marker.count <= bytes.count {
        if Array(bytes[scan..<(scan + marker.count)]) == marker { matchAt = scan }
        scan += 1
    }
    guard matchAt >= 0, matchAt + marker.count < bytes.count,
          bytes[matchAt + marker.count] >= UInt8(ascii: "0"), bytes[matchAt + marker.count] <= UInt8(ascii: "9") else {
        throw BatchExportError.global("amplify fixture journal has no root version digit.")
    }
    var tampered = bytes
    tampered[matchAt + marker.count] = UInt8(ascii: "3")
    let futureBytes = Data(tampered)
    BatchExportTests.check(futureBytes.count == beforeBytes.count && futureBytes != beforeBytes,
                           "future fixture rewrites the root version in place at identical byte length")
    try futureBytes.write(to: record)
    var rejected = false
    do { try journal.save(job(512)) } catch { rejected = true }
    let untouchedBytes = try Data(contentsOf: record)
    BatchExportTests.check(rejected && untouchedBytes == futureBytes && journal.diskReloads == 2,
                           "an externally replaced future-version journal triggers exactly one reload and fails closed")

    var crashed = job(2048, status: .running)
    crashed.targets[0].status = .processing
    try JSONEncoder().encode(crashed).write(to: record)
    try journal.save(crashed)
    try Data("stray".utf8).write(to: journal.directory.appendingPathComponent("\(id.uuidString).json.tmp-stray"))
    let reopened = try BatchJournalStore(directory: journal.directory)
    guard let recovered = try reopened.load(id: id)?.recovered() else {
        throw BatchExportError.global("mid-write kill must leave the previous complete journal loadable")
    }
    BatchExportTests.check(recovered.targets[0].status == .pending && recovered.status == .interrupted,
                           "restart derives the interrupted processing target back to pending without false quarantine")
    try reopened.save(recovered)
    BatchExportTests.check(reopened.diskReloads == 1, "a reopened store runs one full validation on its first save")
}

private func checkFutureJournalRefusesQuarantine(_ root: URL) throws {
    let journal = try BatchJournalStore(directory: root.appendingPathComponent("future-journal", isDirectory: true))
    let sourceURL = root.appendingPathComponent("future-source.ARW")
    try Data("future-source".utf8).write(to: sourceURL)
    let identity = PhotoIdentity(resourceIdentifier: "future-source")
    let id = UUID()
    let input = try BatchInputStore.copy(sourceURL, identity: identity, jobID: id, root: journal.directory)
    let source = BatchSourceSnapshot(identity: identity, sourceFile: .externallyManaged(input),
                                     displayName: "future-source.ARW", settings: .default)
    var job = BatchExportJob(id: id, source: source,
                             targets: [BatchTarget(identity: identity, sourceURL: input, displayName: "future-source.ARW")],
                             outputFormat: .jpeg, longEdge: 3000)
    job.status = .failed
    try journal.save(job)
    let record = journal.directory.appendingPathComponent("\(id.uuidString).json")
    func rewritten(_ mutate: (inout [String: Any]) -> Void) throws -> Data {
        guard var object = try JSONSerialization.jsonObject(with: Data(contentsOf: record)) as? [String: Any] else {
            throw BatchExportError.global("Test fixture journal is not a JSON object.")
        }
        mutate(&object)
        return try JSONSerialization.data(withJSONObject: object)
    }

    try rewritten { $0["version"] = 99 }.write(to: record)
    var pendingRejected = false
    do { _ = try journal.pendingJobs() } catch { pendingRejected = true }
    BatchExportTests.check(pendingRejected, "pendingJobs refuses to quarantine a future-version journal as corrupt")
    BatchExportTests.check(FileManager.default.fileExists(atPath: record.path),
                           "future-version journal stays on its active path instead of a corrupt rename")
    var saveRejected = false
    var newerJob = job
    newerJob.updatedAt = Date()
    do { try journal.save(newerJob) } catch { saveRejected = true }
    BatchExportTests.check(saveRejected, "save refuses to overwrite a future-version journal")
    let untouched = try JSONSerialization.jsonObject(with: Data(contentsOf: record)) as? [String: Any]
    BatchExportTests.check((untouched?["version"] as? Int) == 99, "rejected save leaves the future record untouched")

    try rewritten { object in
        var sourceObject = object["source"] as? [String: Any] ?? [:]
        var settings = sourceObject["settings"] as? [String: Any] ?? [:]
        settings["processing"] = ["family": "rawlab", "version": 9, "quality": "standard"]
        sourceObject["settings"] = settings
        object["source"] = sourceObject
    }.write(to: record)
    var deepRejected = false
    do { _ = try journal.load(id: id) } catch { deepRejected = true }
    BatchExportTests.check(deepRejected && FileManager.default.fileExists(atPath: record.path),
                           "load refuses to quarantine a journal with a future processing version")

    var v9HDR = HDRSettings()
    v9HDR.colorSettings.grading.blending = 75
    BatchExportTests.check(v9HDR.processingVersion == 9 && v9HDR.recordVersion == 10,
                           "iOS v2 HDR settings report processingVersion 9 and recordVersion 10")
    let v9Store = try BatchJournalStore(directory: root.appendingPathComponent("v9-hdr-journal", isDirectory: true))
    var v9Settings = RawSettings.default
    v9Settings.hdr = v9HDR
    let v9ID = UUID()
    let v9Input = try BatchInputStore.copy(sourceURL, identity: identity, jobID: v9ID, root: v9Store.directory)
    let v9Source = BatchSourceSnapshot(identity: identity, sourceFile: .externallyManaged(v9Input),
                                       displayName: "future-source.ARW", settings: v9Settings)
    var v9Job = BatchExportJob(id: v9ID, source: v9Source,
                               targets: [BatchTarget(identity: identity, sourceURL: v9Input, displayName: "future-source.ARW")],
                               outputFormat: .jpeg, longEdge: 3000)
    v9Job.status = .failed
    try v9Store.save(v9Job)
    let v9Loaded = try v9Store.load(id: v9ID)
    BatchExportTests.check(v9Loaded?.source.settings.hdr == v9HDR,
                           "valid v9/v10 HDR job round-trips through iOS BatchJournalStore")
    let v9Record = v9Store.directory.appendingPathComponent("\(v9ID.uuidString).json")
    var v9Corrupt = try JSONSerialization.jsonObject(with: Data(contentsOf: v9Record)) as! [String: Any]
    v9Corrupt["status"] = "invalid_corrupt_status"
    try JSONSerialization.data(withJSONObject: v9Corrupt).write(to: v9Record)
    let v9Quarantined = try v9Store.load(id: v9ID)
    BatchExportTests.check(v9Quarantined == nil && v9Store.lastQuarantinedURL != nil &&
                           !FileManager.default.fileExists(atPath: v9Record.path),
                           "corrupted v9/v10 HDR job is quarantined on iOS rather than misclassified as future journal")

    for (hdrProc, hdrRec, label) in [(10, 10, "hdr_processing_version=10"), (9, 11, "record_version=11")] {
        try rewritten { object in
            var sourceObject = object["source"] as? [String: Any] ?? [:]
            var settings = sourceObject["settings"] as? [String: Any] ?? [:]
            settings["hdr"] = ["hdr_processing_version": hdrProc, "record_version": hdrRec]
            sourceObject["settings"] = settings
            object["source"] = sourceObject
        }.write(to: record)
        var hdrRejected = false
        let beforeQuarantine = journal.lastQuarantinedURL
        do { _ = try journal.load(id: id) } catch { hdrRejected = true }
        BatchExportTests.check(hdrRejected && journal.lastQuarantinedURL == beforeQuarantine &&
                               FileManager.default.fileExists(atPath: record.path),
                               "iOS load refuses to quarantine a future HDR journal (\(label))")
    }
}

private func checkUniformBatchX3fTargetMode(_ root: URL) throws {
    let store = try EditPersistence(directory: root.appendingPathComponent("x3f-target-edits", isDirectory: true))
    let sourceURL = root.appendingPathComponent("source.x3f")
    try Data("source-x3f".utf8).write(to: sourceURL)

    var sourceSettings = RawSettings.default
    sourceSettings.x3fMode = .legacy
    sourceSettings.exposure = 0.75
    sourceSettings.lensCorrection = LensCorrectionSettings(
        distortion: true,
        tca: true,
        autoCrop: false,
        mode: .manual,
        profileID: "saved-lens-profile",
        focalLength: 35,
        cropFactor: 1.5,
        vignetting: true
    )
    let source = BatchSourceSnapshot(
        identity: try PhotoIdentity.fallback(for: sourceURL),
        sourceFile: .externallyManaged(sourceURL),
        displayName: "source.x3f",
        sourceKind: .raw,
        settings: sourceSettings
    )

    let savedLegacyURL = root.appendingPathComponent("saved-legacy.X3F")
    let savedNormalURL = root.appendingPathComponent("saved-normal.x3f")
    let unsavedNormalURL = root.appendingPathComponent("unsaved-normal.x3f")
    let unsavedLegacyURL = root.appendingPathComponent("unsaved-legacy.x3f")
    let nonX3fURL = root.appendingPathComponent("target.arw")
    for url in [savedLegacyURL, savedNormalURL, unsavedNormalURL, unsavedLegacyURL, nonX3fURL] {
        try Data(url.lastPathComponent.utf8).write(to: url)
    }

    let savedLegacyID = PhotoIdentity(
        resourceIdentifier: "ph-asset-saved-legacy",
        contentIdentifier: try PhotoIdentity.fallback(for: savedLegacyURL).contentIdentifier
    )
    let savedNormalID = try PhotoIdentity.fallback(for: savedNormalURL)
    let unsavedNormalID = try PhotoIdentity.fallback(for: unsavedNormalURL)
    let unsavedLegacyID = try PhotoIdentity.fallback(for: unsavedLegacyURL)
    let nonX3fID = try PhotoIdentity.fallback(for: nonX3fURL)

    var legacyEdit = RawSettings.default
    legacyEdit.x3fMode = .legacy
    try store.save(savedLegacyID, state: PhotoEditState(settings: legacyEdit))

    var normalEdit = RawSettings.default
    normalEdit.x3fMode = .normal
    try store.save(savedNormalID, state: PhotoEditState(settings: normalEdit))

    var defaultCalls: [String] = []
    let resolver = BatchExportJob.x3fModeResolver(store: store) { url in
        defaultCalls.append(url.lastPathComponent)
        switch url.lastPathComponent {
        case savedLegacyURL.lastPathComponent: return .normal
        case savedNormalURL.lastPathComponent: return .legacy
        case unsavedNormalURL.lastPathComponent: return .normal
        case unsavedLegacyURL.lastPathComponent: return .legacy
        default: throw NSError(domain: "UnexpectedDefaultProbe", code: 1)
        }
    }

    let targets = [
        BatchTarget(identity: savedLegacyID, sourceURL: savedLegacyURL, displayName: "saved-legacy.X3F"),
        BatchTarget(identity: savedNormalID, sourceURL: savedNormalURL, displayName: "saved-normal.x3f"),
        BatchTarget(identity: unsavedNormalID, sourceURL: unsavedNormalURL, displayName: "unsaved-normal.x3f"),
        BatchTarget(identity: unsavedLegacyID, sourceURL: unsavedLegacyURL, displayName: "unsaved-legacy.x3f"),
        BatchTarget(identity: nonX3fID, sourceURL: nonX3fURL, displayName: "target.arw")
    ]
    let job = BatchExportJob(source: source, targets: targets)

    let resolvedSavedLegacy = try job.settings(for: job.targets[0], resolveX3fMode: resolver)
    try BatchExportTests.require(
        resolvedSavedLegacy.x3fMode == .legacy &&
            resolvedSavedLegacy.lensCorrection == sourceSettings.lensCorrection &&
            resolvedSavedLegacy.exposure == 0.75,
        "saved legacy X3F mode wins over file default normal and preserves source lens settings"
    )

    let resolvedSavedNormal = try job.settings(for: job.targets[1], resolveX3fMode: resolver)
    try BatchExportTests.require(
        resolvedSavedNormal.x3fMode == .normal &&
            resolvedSavedNormal.lensCorrection?.distortion == false &&
            resolvedSavedNormal.lensCorrection?.tca == false &&
            resolvedSavedNormal.lensCorrection?.vignetting == false &&
            resolvedSavedNormal.lensCorrection?.isEnabled == false &&
            resolvedSavedNormal.lensCorrection?.autoCrop == false &&
            resolvedSavedNormal.lensCorrection?.mode == .manual &&
            resolvedSavedNormal.lensCorrection?.profileID == "saved-lens-profile" &&
            resolvedSavedNormal.lensCorrection?.focalLength == 35 &&
            resolvedSavedNormal.lensCorrection?.cropFactor == 1.5 &&
            resolvedSavedNormal.exposure == 0.75,
        "saved normal X3F mode wins over file default legacy and clears distortion, TCA, and vignetting"
    )

    let resolvedUnsavedNormal = try job.settings(for: job.targets[2], resolveX3fMode: resolver)
    try BatchExportTests.require(
        resolvedUnsavedNormal.x3fMode == .normal &&
            resolvedUnsavedNormal.lensCorrection?.distortion == false &&
            resolvedUnsavedNormal.lensCorrection?.tca == false &&
            resolvedUnsavedNormal.lensCorrection?.vignetting == false &&
            resolvedUnsavedNormal.lensCorrection?.isEnabled == false,
        "unsaved X3F target falls back to file default normal and clears all three lens flags"
    )

    var normalSourceSettings = sourceSettings
    normalSourceSettings.x3fMode = .normal
    let normalSource = BatchSourceSnapshot(
        identity: source.identity,
        sourceFile: source.sourceFile,
        displayName: source.displayName,
        sourceKind: .raw,
        settings: normalSourceSettings
    )
    let resolvedUnsavedLegacy = try normalSource.settings(for: job.targets[3], resolveX3fMode: resolver)
    try BatchExportTests.require(
        resolvedUnsavedLegacy.x3fMode == .legacy &&
            resolvedUnsavedLegacy.lensCorrection == sourceSettings.lensCorrection,
        "unsaved X3F target falls back to file default legacy instead of inheriting normal source mode"
    )

    let resolvedNonX3f = try job.settings(for: job.targets[4], resolveX3fMode: resolver)
    try BatchExportTests.require(
        resolvedNonX3f == sourceSettings &&
            defaultCalls == [unsavedNormalURL.lastPathComponent, unsavedLegacyURL.lastPathComponent] &&
            job.source.settings == sourceSettings,
        "default probe runs only for unsaved X3F targets and non-X3F targets keep existing behavior"
    )

    let extensionlessURL = root.appendingPathComponent("extensionless-x3f")
    try Data("extensionless-x3f".utf8).write(to: extensionlessURL)
    let extensionlessID = try PhotoIdentity.fallback(for: extensionlessURL)
    let copiedExtensionlessURL = try BatchInputStore.copy(
        extensionlessURL,
        identity: extensionlessID,
        jobID: job.id,
        root: root.appendingPathComponent("extensionless-store", isDirectory: true),
        displayName: "extensionless.X3F"
    )
    let legacyRawCopiedTarget = BatchTarget(
        identity: savedNormalID,
        sourceURL: root.appendingPathComponent("legacy-owned.raw"),
        displayName: "legacy-copied.X3F"
    )
    let resolvedLegacyRawCopied = try job.settings(for: legacyRawCopiedTarget, resolveX3fMode: resolver)
    try BatchExportTests.require(
        copiedExtensionlessURL.pathExtension.lowercased() == "x3f" &&
            legacyRawCopiedTarget.isX3f &&
            resolvedLegacyRawCopied.x3fMode == .normal,
        "BatchInputStore preserves displayName X3F suffix for extensionless sources and BatchTarget.isX3f still matches .raw owned copies"
    )

    let corruptURL = root.appendingPathComponent("corrupt.x3f")
    try Data("corrupt".utf8).write(to: corruptURL)
    let corruptTarget = BatchTarget(
        identity: try PhotoIdentity.fallback(for: corruptURL),
        sourceURL: corruptURL,
        displayName: "corrupt.x3f"
    )
    var injectedRendered: [String: RawSettings] = [:]
    let injectedRunnerJob = BatchExportJob(source: source, targets: [corruptTarget, job.targets[1]])
    let injectedOutcome = try BatchExportRunner.run(
        job: injectedRunnerJob,
        journalStore: nil,
        render: { target, effective in
            injectedRendered[target.id] = effective
        },
        write: { _, _, _, _ in },
        resolveX3fMode: resolver
    )
    try BatchExportTests.require(
        injectedOutcome.status == .partialFailure &&
            injectedOutcome.targets[0].status == .failed &&
            injectedOutcome.targets[1].status == .succeeded &&
            injectedRendered[savedNormalID.key]?.x3fMode == .normal &&
            injectedRendered[savedNormalID.key]?.lensCorrection?.distortion == false &&
            injectedRendered[savedNormalID.key]?.lensCorrection?.tca == false &&
            injectedRendered[savedNormalID.key]?.lensCorrection?.vignetting == false,
        "BatchExportRunner uses injected EditPersistence resolver and isolates corrupt X3F probe failures per target"
    )

    let appStore = try EditPersistence.appStore()
    try appStore.save(savedNormalID, state: PhotoEditState(settings: normalEdit))
    defer { try? appStore.reset(savedNormalID) }
    var runnerRendered: RawSettings?
    let runnerJob = BatchExportJob(source: source, targets: [job.targets[1]])
    _ = try BatchExportRunner.run(job: runnerJob, journalStore: nil, render: { _, effective in
        runnerRendered = effective
    }, write: { _, _, _, _ in })
    try BatchExportTests.require(
        runnerRendered?.x3fMode == .normal &&
            runnerRendered?.lensCorrection?.distortion == false &&
            runnerRendered?.lensCorrection?.tca == false &&
            runnerRendered?.lensCorrection?.vignetting == false,
        "BatchExportRunner uniform export resolves saved X3F target mode from appStore and clears lens flags"
    )
}

private func checkTiffAndWideGamutBatchModel(root: URL, source: BatchSourceSnapshot, target: BatchTarget) throws {
    try BatchExportTests.require(
        BatchOutputFormat.tiff.suffix == "tif" &&
        BatchOutputFormat.tiff.contentType == .tiff &&
        BatchOutputFormat.tiff.publishesToPhotos &&
        BatchOutputFormat.tiff.supportsTIFFCompression &&
        BatchOutputFormat.tiff.supportsExportColorSpace &&
        ExportFormat.forOutput(URL(fileURLWithPath: "/tmp/example.tif")) == .tiff &&
        ExportFormat.forOutput(URL(fileURLWithPath: "/tmp/example.tiff")) == .tiff,
        "BatchOutputFormat.tiff exposes .tif suffix, UTType.tiff, Photos publication, and format parsing"
    )
    try BatchExportTests.require(
        ExportColorSpace.available(isHDR: false, format: .tiff) == ExportColorSpace.allCases &&
        ExportColorSpace.available(isHDR: true, format: .jpeg) == [.sRGB] &&
        ExportColorSpace.available(isHDR: false, format: .renderedDNG) == [.sRGB],
        "ExportColorSpace.available gates wide gamut by HDR and format capability"
    )

    let plistURL = URL(fileURLWithPath: #filePath)
        .deletingLastPathComponent()
        .deletingLastPathComponent()
        .deletingLastPathComponent()
        .appendingPathComponent("RawLab/Resources/Info.plist")
    let plistData = try Data(contentsOf: plistURL)
    let plist = try PropertyListSerialization.propertyList(from: plistData, format: nil) as! [String: Any]
    let docTypes = plist["CFBundleDocumentTypes"] as? [[String: Any]] ?? []
    let contentTypes = docTypes.flatMap { $0["LSItemContentTypes"] as? [String] ?? [] }
    let extensions = Set(docTypes.flatMap { $0["CFBundleTypeExtensions"] as? [String] ?? [] }.map { $0.lowercased() })
    try BatchExportTests.require(
        contentTypes.contains("public.tiff") && extensions.contains("tif") && extensions.contains("tiff"),
        "iOS Info.plist declares public.tiff and .tif/.tiff extensions"
    )

    let fakeTif = root.appendingPathComponent("skip-metadata.tif")
    let fakeSrc = root.appendingPathComponent("skip-source.ARW")
    let fakeBytes = Data("II*\0fake-tiff-bytes".utf8)
    try fakeBytes.write(to: fakeTif)
    try Data("raw".utf8).write(to: fakeSrc)
    try ExportMetadata.preserve(from: fakeSrc, in: fakeTif, fallbackSourceProperties: [:], exportColorSpace: .proPhotoRGB)
    let afterTifBytes = try Data(contentsOf: fakeTif)
    try BatchExportTests.require(afterTifBytes == fakeBytes,
                                 "ExportMetadata.preserve skips .tif files without modifying bytes")

    let tiffJournal = try BatchJournalStore(directory: root.appendingPathComponent("tiff-wide-journal", isDirectory: true))
    let tiffJob = BatchExportJob(
        source: source,
        targets: [target],
        outputFormat: .tiff,
        longEdge: 2048,
        outputSharpening: .low,
        tiffCompression: .lzw,
        exportColorSpace: .displayP3
    )
    try BatchExportTests.require(
        tiffJob.targets[0].outputName.hasSuffix(".tif") &&
        tiffJob.effectiveTiffCompression == .lzw &&
        tiffJob.effectiveExportColorSpace == .displayP3,
        "16-bit TIFF batch job assigns .tif suffix and retains LZW + Display P3"
    )
    try tiffJournal.save(tiffJob)
    let loadedTiff = try tiffJournal.load(id: tiffJob.id)
    try BatchExportTests.require(
        loadedTiff?.outputFormat == .tiff &&
        loadedTiff?.effectiveTiffCompression == .lzw &&
        loadedTiff?.effectiveExportColorSpace == .displayP3 &&
        loadedTiff?.targets[0].outputName.hasSuffix(".tif") == true,
        "16-bit TIFF LZW + Display P3 batch job round-trips through iOS BatchJournalStore"
    )

    let wideJpegJob = BatchExportJob(
        source: source,
        targets: [target],
        outputFormat: .jpeg,
        exportColorSpace: .proPhotoRGB
    )
    try tiffJournal.save(wideJpegJob)
    let loadedWideJpeg = try tiffJournal.load(id: wideJpegJob.id)
    try BatchExportTests.require(
        loadedWideJpeg?.effectiveExportColorSpace == .proPhotoRGB &&
        loadedWideJpeg?.effectiveTiffCompression == .deflate,
        "Wide-gamut JPEG batch job round-trips ProPhoto RGB through BatchJournalStore"
    )

    var mismatched = loadedTiff!
    mismatched.version = 2
    mismatched.settingsMode = .perTargetFrozen
    mismatched.targets[0].frozen = BatchFrozenSettings(
        ordinal: 0,
        settings: source.settings,
        inputSHA256: try PhotoIdentity.cachedFallback(for: target.sourceURL).contentIdentifier!,
        outputFormat: .tiff,
        longEdge: 2048,
        outputSharpening: .low,
        tiffCompression: .deflate,
        exportColorSpace: .displayP3
    )
    var mismatchRejected = false
    do { try mismatched.validate() } catch { mismatchRejected = true }
    try BatchExportTests.require(mismatchRejected,
                                 "per_target_frozen job validation rejects mismatched tiffCompression")
}
