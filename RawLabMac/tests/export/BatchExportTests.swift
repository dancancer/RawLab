import RawLabKit
import Foundation

private struct Failure: Error { let message: String }
private func check(_ value: @autoclosure () throws -> Bool, _ message: String) throws {
    if try !value() { throw Failure(message: message) }
}

private func perTargetSnapshots(root: URL, inputs: [URL], output: URL) throws {
    var job = MacBatchExportJob(source: inputs[0], settings: Adjustments(), look: nil, lookName: "Neutral")
    job.outputDirectory = output
    job.items = try inputs.map { try MacBatchExportItem(url: $0) }
    for index in job.items.indices { job.items[index].selected = true }
    var object = try JSONSerialization.jsonObject(with: JSONEncoder().encode(job)) as! [String: Any]
    object["settings_mode"] = "per_target_frozen"
    let malformed = try JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: object))
    let invalidJournal = MacBatchJournal(directory: root.appendingPathComponent("invalid-mode"))
    var rejected = false
    do { try invalidJournal.save(malformed) } catch { rejected = true }
    try check(rejected, "per-target mode must not silently resume as a uniform legacy job")
    object["version"] = 3
    var items = object["items"] as! [[String: Any]]
    for index in items.indices {
        var settings = Adjustments(); settings.exposure = Double(index + 1) / 2
        settings.vibrance = Double(index * 10)
        items[index]["frozen"] = ["version": 1, "settingsVersion": 1, "ordinal": index,
            "settings": try JSONSerialization.jsonObject(with: JSONEncoder().encode(settings)),
            "lookName": "Photo\(index)", "outputFormat": "png", "longEdge": 1024]
    }
    object["items"] = items
    var frozen = try JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: object))
    let journal = MacBatchJournal(directory: root.appendingPathComponent("per-target-journal"))
    try journal.save(frozen)
    var captured: [Double] = []
    try MacBatchExportRunner.run(job: &frozen, journal: journal, scope: .unfinished,
                             shouldCancel: { captured.count == 1 }) { _, settings, _, destination in
        captured.append(settings.exposure)
        try check(destination.pathExtension == "png", "each item freezes its output format")
        try Data("frozen".utf8).write(to: destination)
    }
    try check(captured == [0.5], "first frozen item renders independently")
    var resumed = try journal.load()!
    try MacBatchExportRunner.run(job: &resumed, journal: journal, scope: .unfinished,
                             shouldCancel: { false }) { input, settings, _, destination in
        captured.append(settings.exposure)
        if input == inputs[1] { throw Failure(message: "retry me") }
        try Data("resumed".utf8).write(to: destination)
    }
    try check(captured == [0.5, 1, 1.5], "resume preserves order and skips successful items")
    resumed = try journal.load()!
    try MacBatchExportRunner.run(job: &resumed, journal: journal, scope: .failed,
                             shouldCancel: { false }) { _, settings, _, destination in
        captured.append(settings.exposure)
        try Data("retried".utf8).write(to: destination)
    }
    try check(captured == [0.5, 1, 1.5, 1] && resumed.succeededCount == 3,
              "retry uses the same per-target snapshot without rerunning successful photos")
    try check(resumed.items.allSatisfy { $0.output?.pathExtension == "png" }, "published items use frozen format")
    for mode in ["uniform_frozen", ""] {
        var downgraded = object
        if mode.isEmpty { downgraded.removeValue(forKey: "settings_mode") } else { downgraded["settings_mode"] = mode }
        var failed = false
        do { try journal.save(JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: downgraded))) }
        catch { failed = true }
        try check(failed, "per-target snapshots cannot silently downgrade to a global snapshot")
    }
    var duplicate = object
    var duplicatedRows = items
    duplicatedRows[1]["input"] = duplicatedRows[0]["input"]
    duplicatedRows[1]["identity"] = duplicatedRows[0]["identity"]
    duplicatedRows[1]["resourceIdentifier"] = duplicatedRows[0]["resourceIdentifier"]
    duplicate["items"] = duplicatedRows
    var duplicateRejected = false
    do { try journal.save(JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: duplicate))) }
    catch { duplicateRejected = true }
    try check(duplicateRejected, "frozen target identities cannot be duplicated with a new row UUID")
    let symlinkInput = root.appendingPathComponent("symlink-to-one.ARW")
    try? FileManager.default.removeItem(at: symlinkInput)
    try FileManager.default.createSymbolicLink(at: symlinkInput, withDestinationURL: inputs[0])
    let symlinkItem = try MacBatchExportItem(url: symlinkInput)
    try check(symlinkItem.input == inputs[0].resolvingSymlinksInPath().standardizedFileURL &&
              symlinkItem.resourceIdentifier == (items[0]["resourceIdentifier"] as? String),
              "MacBatchExportItem canonicalizes symlinked input and uses <dev>:<ino> resourceIdentifier")
    var symlinkDup = object
    var symlinkRows = items
    symlinkRows[1]["input"] = symlinkItem.input.absoluteString
    symlinkRows[1]["identity"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(symlinkItem.identity))
    symlinkRows[1]["resourceIdentifier"] = symlinkItem.resourceIdentifier
    symlinkDup["items"] = symlinkRows
    var symlinkDupRejected = false
    do { try journal.save(JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: symlinkDup))) }
    catch { symlinkDupRejected = true }
    try check(symlinkDupRejected, "MacBatchExportJob.validate rejects duplicate symlinked targets")
    var sharpeningCheckJob = MacBatchExportJob(source: inputs[0], settings: Adjustments(), look: nil, lookName: "Sharp")
    sharpeningCheckJob.outputFormat = .renderedDNG
    sharpeningCheckJob.outputSharpening = .high
    try check(sharpeningCheckJob.effectiveOutputSharpening == .off, "renderedDNG forces effectiveOutputSharpening to .off")
    var missingLook = object
    var missingLookRows = items
    var missingLookSnapshot = missingLookRows[0]["frozen"] as! [String: Any]
    var v5RecipeSettings = Adjustments(); v5RecipeSettings.applyMasterRecipe(.hamadaDaylightV2)
    missingLookSnapshot["settings"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(v5RecipeSettings))
    missingLookRows[0]["frozen"] = missingLookSnapshot; missingLook["items"] = missingLookRows
    let decodedV5NoLook = try JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: missingLook))
    try journal.save(decodedV5NoLook)
    try check(!v5RecipeSettings.requiresLUTFile, "a v5 white-box recipe snapshot can omit a frozen LUT file")
    var legacyRecipeSettings = v5RecipeSettings
    legacyRecipeSettings.setTransferRecipe(MasterRecipe.hamadaDaylightV2.id, settingsVersion: 4)
    missingLookSnapshot["settings"] = try JSONSerialization.jsonObject(with: JSONEncoder().encode(legacyRecipeSettings))
    missingLookRows[0]["frozen"] = missingLookSnapshot; missingLook["items"] = missingLookRows
    var lookRejected = false
    do { try journal.save(JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: missingLook))) }
    catch { lookRejected = true }
    try check(lookRejected, "a legacy v4 LUT-backed recipe snapshot cannot omit its frozen look")
    var foreign = resumed
    foreign.items[0].resourceIdentifier = "0:0"
    foreign.items[0].status = .waiting
    var touched = false
    try MacBatchExportRunner.run(job: &foreign, journal: journal, scope: .unfinished, shouldCancel: { false }) { _, _, _, output in
        touched = true; try Data("unexpected".utf8).write(to: output)
    }
    try check(foreign.items[0].status == .failed && !touched, "per-photo export rechecks the frozen device and inode identity")
    for invalid in ["unknown", "per_target_frozen"] {
        var bad = object; bad["settings_mode"] = invalid
        var rows = items; rows[0].removeValue(forKey: "frozen"); bad["items"] = rows
        var failed = false
        do {
            let decoded = try JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: bad))
            try journal.save(decoded)
        } catch { failed = true }
        try check(failed, "unknown mode and missing item snapshot are rejected")
    }
}

private func lookDeduplication(root: URL, inputs: [URL]) throws {
    let journal = MacBatchJournal(directory: root.appendingPathComponent("look-dedupe"))
    let original = root.appendingPathComponent("shared-look.cube")
    let lookBytes = Data("LUT 3 1 2\n0 0 0\n1 1 1\n".utf8)
    try lookBytes.write(to: original)
    let sha = try MacBatchFrozenSettings.checksum(original)
    var taskA = MacBatchExportJob(source: inputs[0], settings: Adjustments(), look: nil, lookName: "Shared")
    taskA.version = 3; taskA.settingsMode = .perTargetFrozen
    taskA.items = try [inputs[1], inputs[2]].map { try MacBatchExportItem(url: $0) }
    let first = try journal.snapshotLook(original, jobID: taskA.id, contentIdentifier: sha)
    let second = try journal.snapshotLook(original, jobID: taskA.id, contentIdentifier: sha)
    try check(first == second && first?.lastPathComponent == "\(taskA.id.uuidString)-\(sha).cube",
              "targets sharing one look must reuse the single content-addressed task copy")
    let cubes = { try FileManager.default.contentsOfDirectory(at: journal.directory, includingPropertiesForKeys: nil)
        .filter { $0.pathExtension == "cube" } }
    try check(cubes().count == 1, "one look file per task directory")
    var taskB = MacBatchExportJob(source: inputs[0], settings: Adjustments(), look: nil, lookName: "Shared")
    taskB.version = 3; taskB.settingsMode = .perTargetFrozen
    taskB.items = [try MacBatchExportItem(url: inputs[1])]
    let live = try journal.snapshotLook(original, jobID: taskB.id, contentIdentifier: sha)
    try check(live != first && cubes().count == 2, "each task must own a jobID-scoped copy instead of sharing one flat file")
    taskA.look = first
    taskB.look = live
    let legacy = journal.directory.appendingPathComponent("\(taskA.items[1].id.uuidString).cube")
    try lookBytes.write(to: legacy)
    taskA.items[0].frozen = MacBatchFrozenSettings(ordinal: 0, settings: Adjustments(), look: first,
        lookSHA256: sha, lookName: "Shared", outputFormat: .jpeg, longEdge: 1024)
    taskA.items[1].frozen = MacBatchFrozenSettings(ordinal: 1, settings: Adjustments(), look: legacy,
        lookSHA256: sha, lookName: "Shared", outputFormat: .jpeg, longEdge: 1024)
    taskB.items[0].frozen = MacBatchFrozenSettings(ordinal: 0, settings: Adjustments(), look: live,
        lookSHA256: sha, lookName: "Shared", outputFormat: .jpeg, longEdge: 1024)
    try taskA.validate(); try taskB.validate()
    journal.releaseResources(taskA)
    try check(!FileManager.default.fileExists(atPath: first!.path) && !FileManager.default.fileExists(atPath: legacy.path),
        "releasing a job must reclaim its own content-addressed and legacy UUID-named look copies")
    try check(FileManager.default.fileExists(atPath: live!.path) && (try MacBatchFrozenSettings.checksum(live!) == sha),
        "releasing a prior job must not delete the live job's look (BatchExportFailure.missingLook regression)")
    journal.releaseResources(taskB)
    try check(!FileManager.default.fileExists(atPath: live!.path), "releasing the live job reclaims its own copy")
}
private func journalIsolation(root: URL, inputs: [URL], output: URL) throws {
    let isolationRoot = root.appendingPathComponent("journal-isolation")
    let corruptJournal = MacBatchJournal(directory: isolationRoot.appendingPathComponent("corrupt"))
    try FileManager.default.createDirectory(at: corruptJournal.directory, withIntermediateDirectories: true)
    let corruptURL = corruptJournal.directory.appendingPathComponent("job.json")
    let corruptBytes = Data("{corrupt-batch-journal".utf8)
    try corruptBytes.write(to: corruptURL)

    try check(try corruptJournal.load() == nil, "corrupt job.json isolates to empty state without throwing")
    try check(!FileManager.default.fileExists(atPath: corruptURL.path), "corrupt job.json is moved out of active path")
    guard let firstArchive = corruptJournal.lastQuarantinedURL else {
        throw Failure(message: "corrupt job.json must record its archive URL")
    }
    try check(firstArchive.deletingLastPathComponent().standardizedFileURL == corruptJournal.directory.standardizedFileURL &&
              firstArchive.lastPathComponent.hasPrefix("job.json.corrupt-"),
              "corrupt job.json is renamed under job.json.corrupt-<timestamp>")
    try check(try Data(contentsOf: firstArchive) == corruptBytes, "archived corrupt job.json preserves original bytes")
    guard let loadNotice = corruptJournal.consumeQuarantinedError() else {
        throw Failure(message: "corrupt job.json must surface an isolation error for user notice")
    }
    try check(corruptJournal.consumeQuarantinedError() == nil, "quarantined error is consumed once")
    try check(L10n.format("无法读取上次批量任务：%@", String(describing: loadNotice.localizedDescription))
        .contains(loadNotice.localizedDescription), "existing localized batch recovery notice formats quarantined error")

    var recoveredJob = MacBatchExportJob(source: inputs[0], settings: Adjustments(), look: nil, lookName: "Recovered")
    recoveredJob.outputDirectory = output
    recoveredJob.items = [try MacBatchExportItem(url: inputs[0])]
    recoveredJob.items[0].selected = true
    try corruptJournal.save(recoveredJob)
    try check(try corruptJournal.load()?.id == recoveredJob.id, "save creates a new batch job after corrupt journal isolation")
    try check(try Data(contentsOf: firstArchive) == corruptBytes, "saving a new job retains the archived corrupt file on disk")

    var semanticBadObject = try JSONSerialization.jsonObject(with: JSONEncoder().encode(recoveredJob)) as! [String: Any]
    semanticBadObject["settings_mode"] = "per_target_frozen"
    let semanticJobBytes = try JSONSerialization.data(withJSONObject: semanticBadObject)
    try semanticJobBytes.write(to: corruptURL)
    let replacementJob = MacBatchExportJob(source: inputs[1], settings: Adjustments(), look: nil, lookName: "Replacement")
    try corruptJournal.save(replacementJob)
    guard let secondArchive = corruptJournal.lastQuarantinedURL else {
        throw Failure(message: "semantically unusable job.json must be archived on save")
    }
    try check(secondArchive != firstArchive && (try Data(contentsOf: secondArchive)) == semanticJobBytes &&
              (try Data(contentsOf: firstArchive)) == corruptBytes,
              "direct save archives semantically unusable job.json without colliding with prior corrupt archives")
    try check(corruptJournal.consumeQuarantinedError() != nil && (try corruptJournal.load()?.id) == replacementJob.id,
              "direct save records quarantine error and persists replacement job")

    var badParamObject = try JSONSerialization.jsonObject(with: JSONEncoder().encode(replacementJob)) as! [String: Any]
    var badSettings = badParamObject["settings"] as! [String: Any]
    badSettings["toneControls"] = ["blackPoint": 999, "whitePoint": 0, "vibrance": 0]
    badParamObject["settings"] = badSettings
    let badParamBytes = try JSONSerialization.data(withJSONObject: badParamObject)
    try badParamBytes.write(to: corruptURL)
    try corruptJournal.discard(replacementJob)
    guard let thirdArchive = corruptJournal.lastQuarantinedURL else {
        throw Failure(message: "discard must quarantine rather than delete a damaged job.json")
    }
    try check(thirdArchive != firstArchive && thirdArchive != secondArchive &&
              (try Data(contentsOf: thirdArchive)) == badParamBytes &&
              !FileManager.default.fileExists(atPath: corruptURL.path),
              "discard preserves damaged job.json bytes on disk while clearing active journal state")
    try check(corruptJournal.consumeQuarantinedError() != nil, "discard records quarantined error for caller consumption")

    let unconsumedBytes = Data("{unconsumed-quarantine".utf8)
    try unconsumedBytes.write(to: corruptURL)
    try corruptJournal.discard(replacementJob)
    try check(try corruptJournal.load() == nil && corruptJournal.consumeQuarantinedError() == nil,
              "next healthy load clears any unconsumed quarantinedError")
    try unconsumedBytes.write(to: corruptURL)
    _ = try corruptJournal.load()
    try corruptJournal.save(recoveredJob)
    try check(corruptJournal.consumeQuarantinedError() == nil,
              "next healthy save clears any unconsumed quarantinedError")

    let runnerCorruptBytes = Data("{corrupt-before-runner".utf8)
    try runnerCorruptBytes.write(to: corruptURL)
    var runnerJob = recoveredJob
    var runnerQuarantineCount = 0
    try MacBatchExportRunner.run(job: &runnerJob, journal: corruptJournal, scope: .unfinished,
                              shouldCancel: { false }, onQuarantine: { _ in runnerQuarantineCount += 1 }) { _, _, _, destination in
        try Data("runner-ok".utf8).write(to: destination)
    }
    try check(runnerQuarantineCount == 1 && corruptJournal.consumeQuarantinedError() == nil &&
              (try Data(contentsOf: corruptJournal.lastQuarantinedURL!)) == runnerCorruptBytes,
              "runner forwards quarantine notice once across checkpoint saves and leaves no residual error")

    let baseUniformObject = try JSONSerialization.jsonObject(with: JSONEncoder().encode(recoveredJob)) as! [String: Any]
    let baseSettingsObject = baseUniformObject["settings"] as! [String: Any]
    let semanticCases: [(String, (inout [String: Any], inout [String: Any]) -> Void)] = [
        ("uniform longEdge zero", { jobObj, _ in jobObj["longEdge"] = 0 }),
        ("uniform longEdge above ceiling", { jobObj, _ in jobObj["longEdge"] = 70000 }),
        ("out-of-range scalar exposure", { _, settingsObj in settingsObj["exposure"] = 99.0 }),
        ("out-of-range photoEffects", { _, settingsObj in
            settingsObj["photoEffects"] = [
                "vignetteAmount": 999.0, "vignetteMidpoint": 50.0, "vignetteRoundness": 0.0,
                "vignetteFeather": 50.0, "vignetteHighlights": 0.0,
                "grainAmount": 0.0, "grainSize": 25.0, "grainRoughness": 50.0
            ]
        }),
        ("out-of-range rawNoiseReduction", { _, settingsObj in settingsObj["rawNoiseReduction"] = 99.0 }),
        ("out-of-range chromaNoiseReduction", { _, settingsObj in settingsObj["chromaNoiseReduction"] = 5.0 }),
        ("out-of-range waveletNoiseReduction", { _, settingsObj in
            settingsObj["waveletNoiseReduction"] = [
                "enabled": true, "preset": "custom", "luma": 999.0, "chroma": 50.0, "coarse": 50.0
            ]
        }),
        ("unknown masterRecipeID", { _, settingsObj in
            settingsObj["masterRecipeID"] = "nonexistent-master-recipe"
            settingsObj["masterRecipeSettingsVersion"] = 4
        })
    ]
    let semanticJournal = MacBatchJournal(directory: isolationRoot.appendingPathComponent("semantic-fields"))
    try FileManager.default.createDirectory(at: semanticJournal.directory, withIntermediateDirectories: true)
    let semanticURL = semanticJournal.directory.appendingPathComponent("job.json")
    for (label, mutate) in semanticCases {
        var jobObj = baseUniformObject
        var settingsObj = baseSettingsObject
        mutate(&jobObj, &settingsObj)
        jobObj["settings"] = settingsObj
        let badData = try JSONSerialization.data(withJSONObject: jobObj)
        if label == "out-of-range photoEffects" || label == "out-of-range chromaNoiseReduction" || label == "out-of-range waveletNoiseReduction" {
            var decodeRejected = false
            do { _ = try JSONDecoder().decode(MacBatchExportJob.self, from: badData) }
            catch is DecodingError { decodeRejected = true }
            try check(decodeRejected, "\(label): uniform job decode rejects out-of-range value")
        } else {
            let decodedUniform = try JSONDecoder().decode(MacBatchExportJob.self, from: badData)
            var saveRejected = false
            do { try semanticJournal.save(decodedUniform) } catch { saveRejected = true }
            try check(saveRejected, "\(label): uniform job save rejects semantically unusable value")
        }
        try badData.write(to: semanticURL)
        try check(try semanticJournal.load() == nil, "\(label): uniform job load isolates semantically unusable value")
        guard let archived = semanticJournal.lastQuarantinedURL, semanticJournal.consumeQuarantinedError() != nil else {
            throw Failure(message: "\(label): uniform job load must archive and record quarantine error")
        }
        try check((try Data(contentsOf: archived)) == badData && !FileManager.default.fileExists(atPath: semanticURL.path),
                  "\(label): uniform job load preserves archived bytes")
    }

    var nanEffectsSettings = Adjustments()
    nanEffectsSettings.photoEffects = PhotoEffectsSettings(vignetteAmount: .nan)
    var nanUniformJob = MacBatchExportJob(source: inputs[0], settings: nanEffectsSettings, look: nil, lookName: "NaN")
    nanUniformJob.outputDirectory = output
    nanUniformJob.items = [try MacBatchExportItem(url: inputs[0])]
    nanUniformJob.items[0].selected = true
    var nanUniformSaveRejected = false
    do { try semanticJournal.save(nanUniformJob) } catch { nanUniformSaveRejected = true }
    try check(nanUniformSaveRejected, "non-finite photoEffects: uniform job save rejects invalid photoEffects")

    let dummyLook = isolationRoot.appendingPathComponent("dummy.cube")
    try Data("LUT_3D_SIZE 2\n".utf8).write(to: dummyLook)
    let dummyChecksum = try MacBatchFrozenSettings.checksum(dummyLook)
    for (label, mutate) in semanticCases where !label.hasPrefix("uniform longEdge") {
        var perTargetObj = baseUniformObject
        perTargetObj["version"] = 3
        perTargetObj["settings_mode"] = "per_target_frozen"
        var itemRows = perTargetObj["items"] as! [[String: Any]]
        var frozenSettingsObj = baseSettingsObject
        var ignoredJobObj = perTargetObj
        mutate(&ignoredJobObj, &frozenSettingsObj)
        var frozenObj: [String: Any] = [
            "version": 1, "settingsVersion": 1, "ordinal": 0,
            "settings": frozenSettingsObj,
            "lookName": "Frozen", "outputFormat": "png", "longEdge": 1024
        ]
        if frozenSettingsObj["masterRecipeID"] != nil {
            frozenObj["look"] = dummyLook.absoluteString
            frozenObj["lookSHA256"] = dummyChecksum
        }
        itemRows[0]["frozen"] = frozenObj
        perTargetObj["items"] = itemRows
        let badFrozenData = try JSONSerialization.data(withJSONObject: perTargetObj)
        if label == "out-of-range photoEffects" || label == "out-of-range chromaNoiseReduction" || label == "out-of-range waveletNoiseReduction" {
            var frozenDecodeRejected = false
            do { _ = try JSONDecoder().decode(MacBatchExportJob.self, from: badFrozenData) }
            catch is DecodingError { frozenDecodeRejected = true }
            try check(frozenDecodeRejected, "\(label): per-target frozen job decode rejects out-of-range value")
        } else {
            let decodedFrozen = try JSONDecoder().decode(MacBatchExportJob.self, from: badFrozenData)
            var frozenRejected = false
            do { try semanticJournal.save(decodedFrozen) } catch { frozenRejected = true }
            try check(frozenRejected, "\(label): per-target frozen job save rejects semantically unusable value")
        }
        try badFrozenData.write(to: semanticURL)
        try check(try semanticJournal.load() == nil && semanticJournal.consumeQuarantinedError() != nil,
                  "\(label): per-target frozen job load isolates semantically unusable value")
        try check((try Data(contentsOf: semanticJournal.lastQuarantinedURL!)) == badFrozenData,
                  "\(label): per-target frozen job load preserves archived bytes")
    }

    var nanFrozenJob = MacBatchExportJob(source: inputs[0], settings: Adjustments(), look: nil, lookName: "NaN Frozen")
    nanFrozenJob.version = 3
    nanFrozenJob.settingsMode = .perTargetFrozen
    nanFrozenJob.outputDirectory = output
    var nanFrozenItem = try MacBatchExportItem(url: inputs[0])
    nanFrozenItem.selected = true
    nanFrozenItem.frozen = MacBatchFrozenSettings(ordinal: 0, settings: nanEffectsSettings, look: nil,
                                                  lookSHA256: nil, lookName: "Frozen", outputFormat: .png, longEdge: 1024)
    nanFrozenJob.items = [nanFrozenItem]
    var nanFrozenSaveRejected = false
    do { try semanticJournal.save(nanFrozenJob) } catch { nanFrozenSaveRejected = true }
    try check(nanFrozenSaveRejected, "non-finite photoEffects: per-target frozen job save rejects invalid photoEffects")

    let dirAtJobJournal = MacBatchJournal(directory: isolationRoot.appendingPathComponent("dir-at-job"))
    let dirJobURL = dirAtJobJournal.directory.appendingPathComponent("job.json")
    try FileManager.default.createDirectory(at: dirJobURL, withIntermediateDirectories: true)
    do { _ = try dirAtJobJournal.load(); throw Failure(message: "directory at job.json must fail-closed on load") }
    catch is CocoaError { }
    do { try dirAtJobJournal.save(recoveredJob); throw Failure(message: "directory at job.json must fail-closed on save") }
    catch is CocoaError { }
    do { try dirAtJobJournal.discard(recoveredJob); throw Failure(message: "directory at job.json must fail-closed on discard") }
    catch is CocoaError { }
    try check((try FileManager.default.attributesOfItem(atPath: dirJobURL.path)[.type] as? FileAttributeType) == .typeDirectory,
              "directory at job.json remains untouched")

    let symlinkJournal = MacBatchJournal(directory: isolationRoot.appendingPathComponent("symlink-at-job"))
    try FileManager.default.createDirectory(at: symlinkJournal.directory, withIntermediateDirectories: true)
    let symlinkURL = symlinkJournal.directory.appendingPathComponent("job.json")
    try FileManager.default.createSymbolicLink(atPath: symlinkURL.path, withDestinationPath: "missing-target.json")
    do { _ = try symlinkJournal.load(); throw Failure(message: "symlink at job.json must fail-closed on load") }
    catch is CocoaError { }
    do { try symlinkJournal.save(recoveredJob); throw Failure(message: "symlink at job.json must fail-closed on save") }
    catch is CocoaError { }
    try check((try FileManager.default.attributesOfItem(atPath: symlinkURL.path)[.type] as? FileAttributeType) == .typeSymbolicLink,
              "symlink at job.json remains untouched")

    let fileBatchPath = isolationRoot.appendingPathComponent("file-as-batch-dir")
    let fileBatchBytes = Data("not-a-directory".utf8)
    try fileBatchBytes.write(to: fileBatchPath)
    let fileDirJournal = MacBatchJournal(directory: fileBatchPath)
    do { _ = try fileDirJournal.load(); throw Failure(message: "non-directory batch container must fail-closed on load") }
    catch is CocoaError { }
    do { try fileDirJournal.save(recoveredJob); throw Failure(message: "non-directory batch container must fail-closed on save") }
    catch is CocoaError { }
    try check(try Data(contentsOf: fileBatchPath) == fileBatchBytes, "non-directory batch container remains untouched")

    let futureSchemaJournal = MacBatchJournal(directory: isolationRoot.appendingPathComponent("future-schema"))
    try FileManager.default.createDirectory(at: futureSchemaJournal.directory, withIntermediateDirectories: true)
    var futureSchemaObject = try JSONSerialization.jsonObject(with: JSONEncoder().encode(recoveredJob)) as! [String: Any]
    futureSchemaObject["version"] = 99
    let futureSchemaBytes = try JSONSerialization.data(withJSONObject: futureSchemaObject)
    let futureSchemaURL = futureSchemaJournal.directory.appendingPathComponent("job.json")
    try futureSchemaBytes.write(to: futureSchemaURL)
    do { _ = try futureSchemaJournal.load(); throw Failure(message: "future journal schema must fail-closed on load") }
    catch is CocoaError { }
    do { try futureSchemaJournal.save(recoveredJob); throw Failure(message: "future journal schema must fail-closed on save") }
    catch is CocoaError { }
    try check(try Data(contentsOf: futureSchemaURL) == futureSchemaBytes,
              "future schema batch journal remains intact in place")
    print("PASS: batch journal isolation, quarantine notice lifecycle and semantic validation")
}

private func journalWriteAmplification(root: URL, inputs: [URL], output: URL) throws {
    let dir = root.appendingPathComponent("journal-amplify")
    let journal = MacBatchJournal(directory: dir)
    let url = dir.appendingPathComponent("job.json")
    func job(_ name: String) throws -> MacBatchExportJob {
        var value = MacBatchExportJob(source: inputs[0], settings: Adjustments(), look: nil, lookName: name)
        value.outputDirectory = output
        value.items = [try MacBatchExportItem(url: inputs[0])]
        value.items[0].selected = true
        return value
    }

    try journal.save(job("A"))
    try journal.save(job("B"))
    try journal.save(job("C"))
    try check(journal.diskReloads == 1, "steady-state saves reload the journal once, not once per write")
    try check(try journal.load()?.lookName == "C", "skipped re-reads still persist the newest job")

    var futureObject = try JSONSerialization.jsonObject(with: JSONEncoder().encode(job("D"))) as! [String: Any]
    futureObject["version"] = 999
    let futureBytes = try JSONSerialization.data(withJSONObject: futureObject)
    try futureBytes.write(to: url)
    var rejected = false
    do { try journal.save(job("E")) } catch { rejected = true }
    try check(rejected && (try Data(contentsOf: url)) == futureBytes && journal.diskReloads == 2,
              "an externally replaced future-version journal triggers exactly one reload and fails closed")

    try Data("{corrupt-amplify".utf8).write(to: url)
    try journal.save(job("F"))
    try check(journal.lastQuarantinedURL != nil && journal.diskReloads == 3 && (try journal.load()?.lookName) == "F",
              "an externally corrupted journal is quarantined on the next save instead of being skipped")

    var crashed = try job("G")
    crashed.started = true
    crashed.items[0].status = .running
    try journal.save(crashed)
    try Data("stray".utf8).write(to: dir.appendingPathComponent("job.json.tmp-stray"))
    let reopened = MacBatchJournal(directory: dir)
    guard let recovered = try reopened.load() else {
        throw Failure(message: "mid-write kill must leave the previous complete journal loadable")
    }
    try check(recovered.items[0].status == .waiting && recovered.interrupted,
              "restart derives the interrupted running item back to waiting without false quarantine")
    try reopened.save(recovered)
    try check(reopened.diskReloads == 1 && (try reopened.load()?.lookName) == "G",
              "a reopened journal runs one full validation on its first save and recovers the job")
}

@main struct BatchExportTests {
    static func main() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: root) }
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        let inputs = ["one.ARW", "bad.ARW", "three.ARW"].map { root.appendingPathComponent($0) }
        for url in inputs { try Data(url.lastPathComponent.utf8).write(to: url) }
        let output = root.appendingPathComponent("output")
        try FileManager.default.createDirectory(at: output, withIntermediateDirectories: true)
        try perTargetSnapshots(root: root, inputs: inputs, output: output)
        try lookDeduplication(root: root, inputs: inputs)
        try journalIsolation(root: root, inputs: inputs, output: output)
        try journalWriteAmplification(root: root, inputs: inputs, output: output)
        let existing = output.appendingPathComponent("one-Velvia.jpg")
        try Data("existing".utf8).write(to: existing)
        var settings = Adjustments(); settings.exposure = 0.75
        settings.blackPoint = -32.75; settings.whitePoint = 46.5; settings.vibrance = 21.25
        settings.waveletNoiseReduction = WaveletDenoiseSettings(enabled: true, luma: 10, chroma: 72, coarse: 100)
        settings.exposureMode = .sensor
        var hsl = HSLSettings()
        hsl.set(.saturation, channel: 5, value: -65)
        settings.hsl = hsl
        settings.lensCorrection = LensCorrectionSettings(distortion: true, tca: true)
        settings.setGeometry(.cropWidth, to: 0.6)
        settings.setGeometry(.cropX, to: 0.2)
        settings.setGeometry(.cropHeight, to: 0.75)
        settings.rotateGeometry(clockwise: true)
        settings.flipGeometry(horizontal: true)
        settings.setGeometry(.straightenDegrees, to: 4.5)
        let frozenGeometry = settings.geometrySettings
        var job = MacBatchExportJob(source: inputs[0], settings: settings, look: nil, lookName: "Velvia")
        job.longEdge = 2048
        let encodedJob = try JSONEncoder().encode(job)
        let protectedJournal = MacBatchJournal(directory: root.appendingPathComponent("future-journal"))
        try FileManager.default.createDirectory(at: protectedJournal.directory, withIntermediateDirectories: true)
        var futureJob = try JSONSerialization.jsonObject(with: encodedJob) as! [String: Any]
        var futureSettings = futureJob["settings"] as! [String: Any]
        futureSettings["processing"] = ["family": "rawlab", "version": 99, "quality": "standard"]
        futureJob["settings"] = futureSettings
        let protectedBytes = try JSONSerialization.data(withJSONObject: futureJob)
        let protectedURL = protectedJournal.directory.appendingPathComponent("job.json")
        try protectedBytes.write(to: protectedURL)
        do {
            _ = try protectedJournal.load()
            throw Failure(message: "unknown processing cannot resume")
        } catch is DecodingError { }
        do {
            try protectedJournal.save(job)
            throw Failure(message: "new batch must not overwrite an unsupported journal")
        } catch is DecodingError { }
        try check(try Data(contentsOf: protectedURL) == protectedBytes, "unsupported batch journal remains intact")
        try check(try JSONDecoder().decode(MacBatchExportJob.self, from: encodedJob).settings.geometrySettings == frozenGeometry,
                  "batch journal round-trip preserves geometry")
        try check(try JSONDecoder().decode(MacBatchExportJob.self, from: encodedJob).settings.toneSettings == settings.toneSettings,
                  "batch journal round-trip preserves independent tone controls")
        var dngRecord = try JSONSerialization.jsonObject(with: encodedJob) as! [String: Any]
        dngRecord["outputFormat"] = "dng"
        dngRecord["version"] = 2
        let restoredDNG = try JSONDecoder().decode(MacBatchExportJob.self,
            from: JSONSerialization.data(withJSONObject: dngRecord))
        try check(restoredDNG.suffix == "dng", "rendered DNG journals retain their file format")
        try check(try JSONDecoder().decode(MacBatchExportJob.self, from: encodedJob).suffix == "jpg",
                  "legacy JPEG journals retain their original format")
        var legacyPNG = try JSONSerialization.jsonObject(with: encodedJob) as! [String: Any]
        legacyPNG["png"] = true
        try check(try JSONDecoder().decode(MacBatchExportJob.self,
                  from: JSONSerialization.data(withJSONObject: legacyPNG)).suffix == "png",
                  "legacy PNG journals retain their original format")
        let legacyEncoder = JSONEncoder()
        legacyEncoder.userInfo[Adjustments.legacyV1EncodingKey] = true
        var legacyRecipeJob = try JSONSerialization.jsonObject(with: legacyEncoder.encode(job)) as! [String: Any]
        var legacyRecipeSettings = legacyRecipeJob["settings"] as! [String: Any]
        legacyRecipeSettings["masterRecipeID"] = MasterRecipe.hamadaDaylightV2.id
        legacyRecipeSettings["exposure"] = 0
        legacyRecipeSettings.removeValue(forKey: "masterRecipeSettingsVersion")
        legacyRecipeJob["settings"] = legacyRecipeSettings
        let legacyRecipeJournal = MacBatchJournal(directory: root.appendingPathComponent("legacy-recipe-journal"))
        try FileManager.default.createDirectory(at: legacyRecipeJournal.directory, withIntermediateDirectories: true)
        try JSONSerialization.data(withJSONObject: legacyRecipeJob).write(to: legacyRecipeJournal.directory.appendingPathComponent("job.json"))
        let restoredRecipeJob = try legacyRecipeJournal.load()!
        try check(restoredRecipeJob.settings.exposure == 0.4 && restoredRecipeJob.settings.shadows == 0.2 &&
                  restoredRecipeJob.settings.tint == 5,
                  "unfinished legacy recipe jobs migrate their frozen controls")
        try legacyRecipeJournal.save(restoredRecipeJob)
        try check(try legacyRecipeJournal.load()?.settings == restoredRecipeJob.settings,
                  "reloaded migrated jobs do not apply recipe defaults twice")
        var recipeSettings = Adjustments()
        recipeSettings.applyMasterRecipe(.hamadaDaylightV2)
        recipeSettings.setHSL(.hue, channel: 0, value: 37)
        recipeSettings.strength = 0.5
        let hslJob = MacBatchExportJob(source: inputs[0], settings: recipeSettings, look: nil, lookName: "Hamada")
        let hslJournal = MacBatchJournal(directory: root.appendingPathComponent("hsl-journal"))
        try hslJournal.save(hslJob)
        recipeSettings.applyMasterRecipe(.jungraphyNeon)
        let frozenHSLJob = try hslJournal.load()!
        try check(frozenHSLJob.settings.hslSettings.value(.hue, channel: 0) == 37 &&
                  frozenHSLJob.settings.renderHSLSettings.value(.hue, channel: 0) == 18.5,
                  "new recipe jobs freeze visible HSL and its strength semantics, not static defaults")
        let rasterSource = root.appendingPathComponent("source.png")
        try Data("raster source identity".utf8).write(to: rasterSource)
        var dormant = frozenHSLJob.settings
        dormant.whiteBalanceMode = .custom
        dormant.temperature = 4200
        dormant.tint = 35
        dormant.exposureMode = .sensor
        dormant.rawNoiseReduction = 2
        dormant.lensCorrection = LensCorrectionSettings(distortion: true, tca: true)
        var rasterJob = MacBatchExportJob(source: rasterSource, settings: dormant, look: nil, lookName: "Mixed")
        rasterJob.outputDirectory = output
        var rawTarget = try MacBatchExportItem(url: inputs[0])
        rawTarget.selected = true
        rasterJob.items = [rawTarget]
        var resolved: Adjustments?
        try MacBatchExportRunner.run(job: &rasterJob, journal: hslJournal, scope: .unfinished,
                                 shouldCancel: { false }) { _, snapshot, _, destination in
            resolved = snapshot
            try Data("mixed".utf8).write(to: destination)
        }
        try check(resolved?.whiteBalanceMode == .asShot && resolved?.temperature == 6500 &&
                  resolved?.tint == 0 && resolved?.recipeOverlay == dormant.recipeOverlay &&
                  resolved?.recipeOverlay != nil && resolved?.exposureMode == .previewDisplay &&
                  resolved?.rawNoiseReduction == 0 && resolved?.lensSettings == LensCorrectionSettings(),
                  "raster-source v6 batch cannot apply dormant camera controls to a RAW target and preserves recipeOverlay")
        try check(resolved?.masterRecipeID == dormant.masterRecipeID && resolved?.strength == dormant.strength &&
                  resolved?.exposure == dormant.exposure && resolved?.renderHSLSettings == dormant.renderHSLSettings &&
                  rasterJob.settings == dormant,
                  "mixed batch preserves common style and the immutable source snapshot")
        var legacyDormant = dormant
        legacyDormant.masterRecipeSettingsVersion = 5
        legacyDormant.recipeOverlay = nil
        var legacyRasterJob = MacBatchExportJob(source: rasterSource, settings: legacyDormant, look: nil, lookName: "LegacyMixed")
        legacyRasterJob.outputDirectory = output
        var legacyRawTarget = try MacBatchExportItem(url: inputs[0])
        legacyRawTarget.selected = true
        legacyRasterJob.items = [legacyRawTarget]
        var legacyResolved: Adjustments?
        let legacyMixedJournal = MacBatchJournal(directory: root.appendingPathComponent("legacy-mixed-journal"))
        try MacBatchExportRunner.run(job: &legacyRasterJob, journal: legacyMixedJournal, scope: .unfinished,
                                     shouldCancel: { false }) { _, snapshot, _, destination in
            legacyResolved = snapshot
            try Data("legacy-mixed".utf8).write(to: destination)
        }
        try check(legacyResolved?.whiteBalanceMode == .asShot && legacyResolved?.temperature == 6500 &&
                  legacyResolved?.tint == legacyDormant.tint && legacyResolved?.exposureMode == .previewDisplay &&
                  legacyResolved?.rawNoiseReduction == 0 && legacyResolved?.lensSettings == LensCorrectionSettings(),
                  "raster-source legacy batch keeps recipe-relative tint while stripping dormant camera controls")
        var independentSettings = dormant
        independentSettings.masterRecipeID = nil
        let independentRasterJob = MacBatchExportJob(source: rasterSource, settings: independentSettings,
                                                  look: nil, lookName: "Independent")
        try check(independentRasterJob.settings(for: inputs[0]).tint == 0,
                  "mixed batch drops dormant camera tint when no master recipe is active")
        var v2Job = try JSONSerialization.jsonObject(with: JSONEncoder().encode(hslJob)) as! [String: Any]
        var v2Settings = v2Job["settings"] as! [String: Any]
        v2Settings["masterRecipeSettingsVersion"] = 2
        v2Job["settings"] = v2Settings
        try JSONSerialization.data(withJSONObject: v2Job).write(to: hslJournal.directory.appendingPathComponent("job.json"))
        let oldHSLJob = try hslJournal.load()!
        try check(oldHSLJob.settings.renderHSLSettings.value(.hue, channel: 0) == 37,
                  "unfinished version two jobs retain formerly independent HSL")
        try hslJournal.save(oldHSLJob)
        try check(try hslJournal.load()?.settings == oldHSLJob.settings,
                  "legacy HSL job behavior survives another journal round-trip")
        try check(try JSONDecoder().decode(MacBatchExportJob.self, from: encodedJob).longEdge == 2048,
                  "batch keeps the chosen export size")
        var legacyJob = try JSONSerialization.jsonObject(with: encodedJob) as! [String: Any]
        legacyJob.removeValue(forKey: "longEdge")
        try check(try JSONDecoder().decode(MacBatchExportJob.self, from: JSONSerialization.data(withJSONObject: legacyJob)).longEdge == nil,
                  "older batch tasks retain original export size")
        job.outputDirectory = output
        job.items = try inputs.map { try MacBatchExportItem(url: $0) }
        try check(job.items.allSatisfy { !$0.selected }, "candidates start unselected")
        try check(!BatchExportFailure.noSelection.localizedDescription.contains("RAW"),
                  "empty selection guidance applies to RAW and ordinary photos")
        for index in job.items.indices { job.items[index].selected = true }
        settings.exposure = -1
        settings.reset(.geometry)
        settings.hsl = nil
        settings.exposureMode = .scene
        settings.lensCorrection = LensCorrectionSettings(distortion: true, mode: .manual, profileID: "live-profile")
        let journal = MacBatchJournal(directory: root.appendingPathComponent("journal"))
        var dngJob = job
        dngJob.format = .renderedDNG
        try journal.save(dngJob)
        try check(try journal.load()?.format == .renderedDNG && journal.load()?.version == 2,
                  "new DNG format survives durable journal recovery")
        try check(ExportFormat.forOutput(URL(fileURLWithPath: "/tmp/IMAGE.DNG")) == .renderedDNG &&
                  ExportFormat.renderedDNG.nativeFormat == SONY2FUJI_OUTPUT_DNG,
                  "DNG extension maps to native DNG, not JPEG")
        var dngCalls = 0
        try MacBatchExportRunner.run(job: &dngJob, journal: journal, scope: .unfinished,
                                 shouldCancel: { false }) { _, snapshot, _, destination in
            try check(destination.pathExtension == "dng" && snapshot == job.settings,
                      "DNG batch uses frozen adjustments and DNG temporary filenames")
            dngCalls += 1
            try Data("DNG".utf8).write(to: destination)
        }
        try check(dngCalls == inputs.count && dngJob.items.allSatisfy { $0.output?.pathExtension == "dng" },
                  "DNG batch publishes DNG names for every selected item")
        var calls: [String] = []
        try MacBatchExportRunner.run(job: &job, journal: journal, scope: .unfinished, shouldCancel: { false }) { input, snapshot, _, destination in
            calls.append(input.lastPathComponent)
            try check(snapshot.exposure == 0.75, "snapshot must not follow live edits")
            try check(snapshot.geometrySettings == frozenGeometry, "batch freezes crop, rotation, flips and straightening")
            try check(snapshot.lensSettings == LensCorrectionSettings(distortion: true, tca: true) && snapshot.lensSettings.coreProfileID.isEmpty,
                      "batch freezes automatic mode, not a resolved source lens")
            try check(snapshot.waveletSettings == WaveletDenoiseSettings(enabled: true, luma: 10, chroma: 72, coarse: 100), "batch keeps frozen denoise settings")
            try check(snapshot.hslSettings == hsl && snapshot.exposureMode == .sensor, "batch keeps frozen HSL and exposure baseline")
            if input == inputs[1] { throw Failure(message: "invalid RAW") }
            try Data("rendered".utf8).write(to: destination)
        }
        try check(calls.count == 3, "one failure does not stop subsequent targets")
        try check(job.items.filter { $0.status == .succeeded }.count == 2, "two successful rows")
        try check(job.items[1].status == .failed, "failed row is explicit")
        try check(try String(contentsOf: existing, encoding: .utf8) == "existing", "never overwrite existing output")
        try check(job.items[0].output != existing, "collision gets another name")
        try check(try String(contentsOf: inputs[0], encoding: .utf8) == "one.ARW", "RAW remains untouched")
        calls.removeAll()
        try MacBatchExportRunner.run(job: &job, journal: journal, scope: .failed, shouldCancel: { false }) { input, _, _, destination in
            calls.append(input.lastPathComponent)
            try Data("retry".utf8).write(to: destination)
        }
        try check(calls == ["bad.ARW"], "retry must never repeat successful targets")
        try check(try journal.load()?.items.allSatisfy { $0.status == .succeeded } == true, "completion is journaled")
        try check(try journal.load()?.settings.hslSettings == hsl && journal.load()?.settings.exposureMode == .sensor,
                  "journal preserves HSL and exposure baseline")
        var cancelled = MacBatchExportJob(source: inputs[0], settings: settings, look: nil, lookName: "Neutral")
        cancelled.outputDirectory = output
        cancelled.items = try inputs.map { try MacBatchExportItem(url: $0) }
        for index in cancelled.items.indices { cancelled.items[index].selected = true }
        var stop = false
        try MacBatchExportRunner.run(job: &cancelled, journal: journal, scope: .unfinished, shouldCancel: { stop }) { _, _, _, destination in
            try Data("first".utf8).write(to: destination)
            stop = true
        }
        try check(cancelled.items[0].status == .succeeded && cancelled.items[1].status == .waiting,
                  "cancel retains completed output and leaves remaining inputs unprocessed")
        var duringPreparation = MacBatchExportJob(source: inputs[0], settings: settings, look: nil, lookName: "Neutral")
        duringPreparation.outputDirectory = output
        duringPreparation.items = try inputs.map { try MacBatchExportItem(url: $0) }
        for index in duringPreparation.items.indices { duringPreparation.items[index].selected = true }
        stop = false
        var preparedCount = 0
        try MacBatchExportRunner.run(job: &duringPreparation, journal: journal, scope: .unfinished, shouldCancel: { stop }) { _, _, _, destination in
            preparedCount += 1
            if preparedCount == 2 { stop = true; throw RenderError.aiCancelled }
            try Data("completed".utf8).write(to: destination)
        }
        try check(duringPreparation.cancelled && duringPreparation.failedCount == 0 &&
                  duringPreparation.items[0].status == .succeeded && duringPreparation.items[1].status == .waiting,
                  "AI preparation cancellation keeps the active item retryable and preserves completed output")
        try check(try journal.load()?.items[1].status == .waiting, "AI cancellation saves a retryable journal")
        var interrupted = cancelled
        interrupted.items[1].status = .running
        try journal.save(interrupted)
        let restored = try journal.load()!
        try check(restored.settings.waveletSettings == settings.waveletSettings, "journal preserves denoise settings")
        try check(restored.interrupted && restored.items[1].status == .waiting, "running work restores as interrupted, never successful")
        try check(restored.items[0].status == .succeeded, "recovery preserves successful rows")
        var publishing = cancelled
        let published = output.appendingPathComponent("published.jpg")
        try Data("published".utf8).write(to: published)
        publishing.items[1].output = published
        publishing.items[1].completedIdentity = try OriginalFileIdentity(published)
        publishing.items[1].status = .publishing
        try journal.save(publishing)
        try check(try journal.load()?.items[1].status == .succeeded, "published-before-checkpoint output must not be duplicated")
        var brokenOutput = MacBatchExportJob(source: inputs[0], settings: settings, look: nil, lookName: "Neutral")
        brokenOutput.outputDirectory = output
        brokenOutput.items = try inputs.map { try MacBatchExportItem(url: $0) }
        for index in brokenOutput.items.indices { brokenOutput.items[index].selected = true }
        var storageCalls = 0
        do {
            try MacBatchExportRunner.run(job: &brokenOutput, journal: journal, scope: .unfinished, shouldCancel: { false }) { _, _, _, _ in
                storageCalls += 1
                throw RenderError.outputIO
            }
            throw Failure(message: "output I/O failure must stop the batch")
        } catch RenderError.outputIO { }
        try check(storageCalls == 1, "global storage failure must not attempt remaining photos")
        try check(try journal.load()?.interrupted == true, "global failure persists interrupted state")
        var abandoned = cancelled
        abandoned.items[1].status = .running
        let temporary = output.appendingPathComponent(".rawlab-\(abandoned.id)-\(abandoned.items[1].id).\(abandoned.suffix)")
        try Data("partial output".utf8).write(to: temporary)
        try journal.save(abandoned)
        _ = try journal.load()
        try check(!FileManager.default.fileExists(atPath: temporary.path), "recovery removes abandoned partial output")
        try BatchExportX3fTargetTests.run(root: root)
        try verifyVersionManifestFailClosed(root: root, sampleJob: cancelled, sampleInput: inputs[0])
        print("PASS: snapshot, collisions, failure continuation, retry, cancel and durable recovery")
    }

    private static func verifyVersionManifestFailClosed(root: URL, sampleJob: MacBatchExportJob, sampleInput: URL) throws {
        var maxHDR = HDRSettings()
        maxHDR.colorSettings.grading.blending = 75
        maxHDR.toneSettings.curve.channels.red = ToneCurveShape(
            mode: .custom,
            points: [ToneCurvePoint(x: 0.1, y: 0), ToneCurvePoint(x: 0.5, y: 0.6), ToneCurvePoint(x: 1, y: 1)]
        )
        maxHDR.toneSettings.curve.applyToLuminosity = true
        try check(maxHDR.processingVersion == 10 && maxHDR.recordVersion == 11,
                  "free endpoint X HDR settings exercise processingVersion 10 and recordVersion 11")
        let expectedMax: (BatchJournalVersionKey) -> Int = { key in
            switch key {
            case .job: return 3
            case .frozen: return 1
            case .frozenSettings: return 1
            case .processing: return ProcessingIdentity.maxSupportedVersion
            case .masterRecipeSettings: return 6
            case .hdrProcessing: return maxHDR.processingVersion
            case .hdrRecord: return maxHDR.recordVersion
            case .hdrCameraDevelopment: return HDRCameraDevelopmentSettings().version
            }
        }
        for key in BatchJournalVersionKey.allCases {
            try check(key.maxSupportedVersion == expectedMax(key),
                      "BatchJournalVersionKey.\(key.rawValue) maxSupportedVersion (\(key.maxSupportedVersion)) matches model (\(expectedMax(key)))")
        }

        let encoded = try JSONEncoder().encode(sampleJob)
        for key in BatchJournalVersionKey.allCases {
            var obj = try JSONSerialization.jsonObject(with: encoded) as! [String: Any]
            let bumped = key.maxSupportedVersion + 1
            switch key {
            case .job:
                obj["version"] = bumped
            case .frozen:
                var item = (obj["items"] as! [[String: Any]])[0]
                item["frozen"] = ["version": bumped, "settingsVersion": 1, "ordinal": 0]
                obj["items"] = [item]
            case .frozenSettings:
                var item = (obj["items"] as! [[String: Any]])[0]
                item["frozen"] = ["version": 1, "settingsVersion": bumped, "ordinal": 0]
                obj["items"] = [item]
            case .processing:
                var s = obj["settings"] as! [String: Any]
                s["processing"] = ["family": "rawlab", "version": bumped, "quality": "standard"]
                obj["settings"] = s
            case .masterRecipeSettings:
                var s = obj["settings"] as! [String: Any]
                s["masterRecipeSettingsVersion"] = bumped
                obj["settings"] = s
            case .hdrProcessing:
                var s = obj["settings"] as! [String: Any]
                s["hdr"] = ["hdr_processing_version": bumped, "record_version": 1]
                obj["settings"] = s
            case .hdrRecord:
                var s = obj["settings"] as! [String: Any]
                s["hdr"] = ["hdr_processing_version": 1, "record_version": bumped]
                obj["settings"] = s
            case .hdrCameraDevelopment:
                var s = obj["settings"] as! [String: Any]
                s["hdr"] = ["hdr_processing_version": 9, "record_version": 10, "camera_development": ["version": bumped]]
                obj["settings"] = s
            }
            let dir = root.appendingPathComponent("manifest-\(key.rawValue)")
            try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            let journalURL = dir.appendingPathComponent("job.json")
            let bytes = try JSONSerialization.data(withJSONObject: obj)
            try bytes.write(to: journalURL)
            let journal = MacBatchJournal(directory: dir)
            do {
                _ = try journal.load()
                throw Failure(message: "future \(key.rawValue)=\(bumped) must fail-closed on load")
            } catch where journal.lastQuarantinedURL == nil { }
            try check(try Data(contentsOf: journalURL) == bytes,
                      "future \(key.rawValue)=\(bumped) journal remains intact without quarantine")
        }

        var v9Settings = sampleJob.settings
        v9Settings.hdr = maxHDR
        var v9Job = MacBatchExportJob(source: sampleInput, settings: v9Settings, look: nil, lookName: "V9HDR")
        v9Job.outputDirectory = sampleJob.outputDirectory
        v9Job.items = [try MacBatchExportItem(url: sampleInput)]
        v9Job.items[0].selected = true
        let v9Dir = root.appendingPathComponent("corrupt-v9-hdr-journal")
        let v9Journal = MacBatchJournal(directory: v9Dir)
        try v9Journal.save(v9Job)
        try check((try v9Journal.load())?.settings.hdr == maxHDR,
                  "valid v9/v10 HDR job round-trips through MacBatchJournal")
        let v9URL = v9Dir.appendingPathComponent("job.json")
        var v9Corrupt = try JSONSerialization.jsonObject(with: Data(contentsOf: v9URL)) as! [String: Any]
        v9Corrupt.removeValue(forKey: "lookName")
        try JSONSerialization.data(withJSONObject: v9Corrupt).write(to: v9URL)
        let v9Reloaded = try v9Journal.load()
        try check(v9Reloaded == nil && v9Journal.lastQuarantinedURL != nil &&
                  !FileManager.default.fileExists(atPath: v9URL.path),
                  "corrupted v9/v10 HDR job is quarantined rather than misclassified as future journal")

        var tiffJob = MacBatchExportJob(source: sampleInput, settings: Adjustments(), look: nil, lookName: "TiffWide")
        tiffJob.outputDirectory = sampleJob.outputDirectory
        tiffJob.outputFormat = .tiff
        tiffJob.tiffCompression = .lzw
        tiffJob.exportColorSpace = .displayP3
        tiffJob.items = [try MacBatchExportItem(url: sampleInput)]
        tiffJob.items[0].selected = true
        let tiffDir = root.appendingPathComponent("tiff-wide-journal")
        let tiffJournal = MacBatchJournal(directory: tiffDir)
        try tiffJournal.save(tiffJob)
        let loadedTiff = try tiffJournal.load()
        try check(loadedTiff?.format == .tiff && loadedTiff?.effectiveTiffCompression == .lzw &&
                  loadedTiff?.effectiveExportColorSpace == .displayP3 && loadedTiff?.suffix == "tif",
                  "16-bit TIFF LZW + Display P3 round-trips cleanly through MacBatchJournal")

        var privJob = MacBatchExportJob(source: sampleInput, settings: Adjustments(), look: nil, lookName: "Privacy")
        try check(!privJob.effectiveIncludeLocation && !privJob.effectiveIncludeSerialNumbers,
                  "MacBatchExportJob privacy toggles default to false")
        privJob.outputDirectory = sampleJob.outputDirectory
        privJob.outputFormat = .jpeg
        privJob.includeLocation = true
        privJob.includeSerialNumbers = true
        privJob.items = [try MacBatchExportItem(url: sampleInput)]
        privJob.items[0].selected = true
        let privDir = root.appendingPathComponent("privacy-journal")
        let privJournal = MacBatchJournal(directory: privDir)
        try privJournal.save(privJob)
        let loadedPriv = try privJournal.load()
        try check(loadedPriv?.includeLocation == true && loadedPriv?.includeSerialNumbers == true,
                  "MacBatchExportJob privacy toggles round-trip through MacBatchJournal")
        privJob.outputFormat = .renderedDNG
        try check(!privJob.effectiveIncludeLocation && !privJob.effectiveIncludeSerialNumbers,
                  "MacBatchExportJob forces privacy toggles off for rendered DNG")

        let gb: UInt64 = 1024 * 1024 * 1024
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 1, coreStage1Concurrency: 4, maxPixelCount: 24_000_000, physicalMemoryBytes: 36 * gb) == 1,
                  "single eligible item uses pool size 1")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: nil, physicalMemoryBytes: 36 * gb) == 1,
                  "unknown pixel count falls back conservatively to pool size 1")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 102_000_000, physicalMemoryBytes: 0) == 1,
                  "zero physical memory falls back conservatively to pool size 1")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: UInt64.max / 2, physicalMemoryBytes: 36 * gb) == 1,
                  "overflowing pixel count falls back conservatively to pool size 1")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 24_000_000, physicalMemoryBytes: 16 * gb) == 2,
                  "16 GB Mac with 24 MP fits 2 concurrent engines")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 45_000_000, physicalMemoryBytes: 16 * gb) == 1,
                  "16 GB Mac with 45 MP serializes to 1 engine")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 60_300_000, physicalMemoryBytes: 16 * gb) == 1,
                  "16 GB Mac with 60 MP serializes to 1 engine")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 101_760_000, physicalMemoryBytes: 16 * gb) == 1,
                  "16 GB Mac with 102 MP serializes to 1 engine")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 24_000_000, physicalMemoryBytes: 36 * gb) == 3,
                  "36 GB Mac with 24 MP fits full 3-engine pool")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 1, maxPixelCount: 24_000_000, physicalMemoryBytes: 36 * gb) == 2,
                  "36 GB Mac still respects core stage1 concurrency cap")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 60_300_000, physicalMemoryBytes: 36 * gb) == 2,
                  "36 GB Mac with 60 MP caps at 2 engines")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 80_600_000, physicalMemoryBytes: 36 * gb) == 1,
                  "36 GB Mac with 81 MP resident caps at 1 engine")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 101_760_000, physicalMemoryBytes: 36 * gb) == 2,
                  "36 GB Mac with 102 MP banded fits 2 engines")
        try check(BatchPipelineBudget.recommendedMacPoolSize(
            eligibleCount: 8, coreStage1Concurrency: 4, maxPixelCount: 151_300_000, physicalMemoryBytes: 36 * gb) == 1,
                  "36 GB Mac with 151 MP banded caps at 1 engine")
        _ = sampleInput
    }
}
