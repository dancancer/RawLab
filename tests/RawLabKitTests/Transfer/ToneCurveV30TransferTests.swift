import Foundation
import XCTest
@testable import RawLabKit

final class ToneCurveV30TransferTests: XCTestCase {
    private var temporaryRoot: URL!

    override func setUpWithError() throws {
        temporaryRoot = FileManager.default.temporaryDirectory
            .appendingPathComponent("RawLabCurveV30Transfer-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: temporaryRoot, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let temporaryRoot {
            try? FileManager.default.removeItem(at: temporaryRoot)
        }
    }

    private func makePhoto(named name: String) throws -> URL {
        let dir = temporaryRoot.appendingPathComponent("photos", isDirectory: true)
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        let url = dir.appendingPathComponent(name)
        try Data("raw-photo-\(name)\n".utf8).write(to: url)
        return url
    }

    private func sampleDecreasingHuePreservingCurve(refineSaturation: Double = 60) -> ToneCurveSettings {
        ToneCurveSettings(
            mode: .custom,
            points: [
                .init(x: 0.0, y: 0.0),
                .init(x: 88.0 / 255.0, y: 188.0 / 255.0),
                .init(x: 168.0 / 255.0, y: 76.0 / 255.0),
                .init(x: 1.0, y: 1.0),
            ],
            channels: ToneCurveChannels(
                red: ToneCurveShape(mode: .custom, points: [.init(x: 0.05, y: 0.85), .init(x: 0.95, y: 0.15)])
            ),
            parametric: ToneCurveParametric(highlights: -20, lights: 15, darks: -10, shadows: 25),
            algorithm: .huePreserving,
            refineSaturation: refineSaturation
        )
    }

    func testNewCurvePersistenceUndoRedoSnapshotPresetAndBatchExport() throws {
        let macDir = temporaryRoot.appendingPathComponent("mac-edits", isDirectory: true)
        let iosDir = temporaryRoot.appendingPathComponent("ios-edits", isDirectory: true)
        let presetDir = temporaryRoot.appendingPathComponent("presets", isDirectory: true)
        try FileManager.default.createDirectory(at: macDir, withIntermediateDirectories: true)

        // 1. 新记录写出与读回（MacEditPersistence 与 iOS EditPersistence，验证默认省略与回默认清空）
        let photoURL = try makePhoto(named: "curve-v30.ARW")
        let macStore = try MacEditPersistence(directory: macDir)
        var settings60 = Adjustments()
        settings60.curveSettings = sampleDecreasingHuePreservingCurve(refineSaturation: 60)
        let state60 = MacPhotoEditState(settings: settings60, filmID: "classic-chrome")
        try macStore.save(photoURL, state: state60)

        let reloaded60 = try XCTUnwrap(try MacEditPersistence(directory: macDir).readState(for: photoURL).state)
        XCTAssertEqual(reloaded60, state60)
        XCTAssertEqual(reloaded60.settings.curveSettings.algorithm, .huePreserving)
        XCTAssertEqual(reloaded60.settings.curveSettings.refineSaturation, 60, accuracy: 1e-9)

        let editsJSONText60 = try String(contentsOf: macDir.appendingPathComponent("edits.json"), encoding: .utf8)
        XCTAssertTrue(editsJSONText60.contains("\"algorithm\":\"hue_preserving\""))
        XCTAssertTrue(editsJSONText60.contains("\"refine_saturation\":60"))

        // 优化饱和度 = 100 时只写 algorithm，省略 refine_saturation
        var settings100 = settings60
        settings100.curveSettings.refineSaturation = 100
        try macStore.save(photoURL, state: MacPhotoEditState(settings: settings100, filmID: "classic-chrome"))
        let editsJSONText100 = try String(contentsOf: macDir.appendingPathComponent("edits.json"), encoding: .utf8)
        XCTAssertTrue(editsJSONText100.contains("\"algorithm\":\"hue_preserving\""))
        XCTAssertFalse(editsJSONText100.contains("refine_saturation"))

        // iOS EditPersistence 读写往返
        let iosStore = try EditPersistence(directory: iosDir)
        let iosID = PhotoIdentity(resourceIdentifier: "PH-V30-1", contentIdentifier: "sha256-v30-1")
        let iosState = PhotoEditState(settings: settings60, filmID: "classic-chrome", updatedAt: Date(timeIntervalSince1970: 1_735_689_600))
        try iosStore.save(iosID, state: iosState)
        let iosReloaded = try XCTUnwrap(try EditPersistence(directory: iosDir).readState(for: iosID, isX3f: false).state)
        XCTAssertEqual(iosReloaded, iosState)

        // 2. 撤销、重做与历史摘要（仅在修改了曲线且前后摘要不同时显示“优化饱和度 N”，后续仅粘贴曝光或 100 时不显示）
        let neutralState = MacPhotoEditState(settings: Adjustments(), filmID: "")
        let curveOnlyState60 = MacPhotoEditState(settings: settings60, filmID: "")
        try macStore.save(photoURL, state: neutralState)
        let transferCtx = MacAdjustmentTransferContext(identifier: photoURL.path, isRaw: false)
        let session = MacAdjustmentTransferSession(store: macStore)
        let pastePayload60 = try MacAdjustmentTransfer.capture(scope: .modified, snapshot: curveOnlyState60, context: transferCtx)
        let targetSpec = AdjustmentTransferTarget(
            url: photoURL,
            defaultState: neutralState,
            context: transferCtx
        )
        let prepared60 = try session.prepare(payload: pastePayload60, targets: [targetSpec], action: .paste)
        let outcomes60 = session.apply(prepared60)
        XCTAssertTrue(session.flushPendingCommits())
        XCTAssertEqual(outcomes60.first?.status, .applied)
        XCTAssertEqual(try macStore.readState(for: photoURL).state?.settings.curveSettings, settings60.curveSettings)
        let tx60ID = try XCTUnwrap(session.transactions.last?.id)
        XCTAssertEqual(session.transactions.last?.curveRefineSaturationHistorySummary(text: { $0 }), "优化饱和度 60")

        let undone = session.undoTransaction(tx60ID)
        XCTAssertTrue(session.flushPendingCommits())
        XCTAssertEqual(undone.first?.status, .applied)
        XCTAssertEqual(try macStore.readState(for: photoURL).state?.settings.curveSettings, ToneCurveSettings())

        let redone = session.redoTransaction(tx60ID)
        XCTAssertTrue(session.flushPendingCommits())
        XCTAssertEqual(redone.first?.status, .applied)
        XCTAssertEqual(try macStore.readState(for: photoURL).state?.settings.curveSettings, settings60.curveSettings)

        // 复核项 D：随后在这张已有“优化饱和度 60”的照片上只粘贴曝光，历史摘要绝不能再带“优化饱和度 60”
        var expOnlySettings = Adjustments()
        expOnlySettings.exposure = 0.85
        let expOnlyPayload = try MacAdjustmentTransfer.capture(
            scope: .custom([.exposure]),
            snapshot: MacPhotoEditState(settings: expOnlySettings, filmID: ""),
            context: transferCtx
        )
        let preparedExpOnly = try session.prepare(payload: expOnlyPayload, targets: [targetSpec], action: .paste)
        let expOutcomes = session.apply(preparedExpOnly)
        XCTAssertTrue(session.flushPendingCommits())
        XCTAssertEqual(expOutcomes.first?.status, .applied)
        XCTAssertNil(
            session.transactions.last?.curveRefineSaturationHistorySummary(text: { $0 }),
            "Pasting exposure onto a photo that already has refineSaturation=60 must not emit curve refine summary"
        )

        // 再次粘贴另一条同样 refineSaturation=60 的曲线（前后摘要相同）也不重复显示
        var another60 = settings60
        another60.curveSettings.parametric.shadows = 10
        let sameSatPayload = try MacAdjustmentTransfer.capture(
            scope: .modified,
            snapshot: MacPhotoEditState(settings: another60, filmID: ""),
            context: transferCtx
        )
        let preparedSameSat = try session.prepare(payload: sameSatPayload, targets: [targetSpec], action: .paste)
        _ = session.apply(preparedSameSat)
        XCTAssertTrue(session.flushPendingCommits())
        XCTAssertNil(session.transactions.last?.curveRefineSaturationHistorySummary(text: { $0 }))

        // refine_saturation == 100 时历史摘要不显示“优化饱和度”
        let pastePayload100 = try MacAdjustmentTransfer.capture(
            scope: .modified,
            snapshot: MacPhotoEditState(settings: settings100, filmID: ""),
            context: transferCtx
        )
        let prepared100 = try session.prepare(payload: pastePayload100, targets: [targetSpec], action: .paste)
        _ = session.apply(prepared100)
        XCTAssertTrue(session.flushPendingCommits())
        XCTAssertNil(session.transactions.last?.curveRefineSaturationHistorySummary(text: { $0 }))

        // 3. 调色快照：用到新曲线时 schema_version 自动取 30，老曲线保持 23，来回读写无损（真实 SQLite 快照同时在 ToneCurveRenderTests 验证）
        let photoKey = photoURL.resolvingSymlinksInPath().standardizedFileURL.path
        let snapPayload60 = try EditSnapshotEntry.encodeCanonicalPayload(state60, rendition: .sdr)
        let snapVer60 = EditSnapshotEntry.recommendedSchemaVersion(for: state60, rendition: .sdr, defaultVersion: 23)
        XCTAssertEqual(snapVer60, 30)
        let createdSnap = EditSnapshotEntry(
            snapshotID: "snap-v30-1",
            photoKey: photoKey,
            rendition: .sdr,
            name: "保色相下降曲线",
            schemaVersion: snapVer60,
            payloadJSON: snapPayload60,
            createdAtMs: 1_735_689_600_000,
            updatedAtMs: 1_735_689_600_000
        )
        XCTAssertEqual(createdSnap.schemaVersion, 30)
        let decodedSnapState = try createdSnap.decodeState(flavor: .mac)
        XCTAssertEqual(decodedSnapState.settings.curveSettings, settings60.curveSettings)

        let legacySnapState = MacPhotoEditState(settings: Adjustments(), filmID: "")
        XCTAssertEqual(EditSnapshotEntry.recommendedSchemaVersion(for: legacySnapState, rendition: .sdr, defaultVersion: 23), 23)

        // 4. 预设：保存、重读、摘要与套用
        let presetStore = AdjustmentPresetStore(directory: presetDir)
        var presetSettings = Adjustments()
        presetSettings.curveSettings = sampleDecreasingHuePreservingCurve(refineSaturation: 45)
        let presetPayload = try MacAdjustmentTransfer.capture(
            scope: .custom([.curve, .curveParametric]),
            snapshot: MacPhotoEditState(settings: presetSettings, filmID: ""),
            context: transferCtx
        )
        let createdPreset = try presetStore.create(name: "LR 保色相曲线", payload: presetPayload)
        let reloadedPresets = try AdjustmentPresetStore(directory: presetDir).list()
        XCTAssertEqual(reloadedPresets.count, 1)
        XCTAssertEqual(reloadedPresets[0], createdPreset)
        let presetSummary = AdjustmentTransferSummary(payload: createdPreset.payload, text: { $0 })
        XCTAssertTrue(presetSummary.valueText(for: .curve, lookName: { _, _ in nil }).contains("优化饱和度 45"))

        let appliedPreset = try MacAdjustmentTransfer.prepare(
            payload: createdPreset.payload,
            target: MacPhotoEditState(settings: Adjustments(), filmID: ""),
            context: transferCtx
        )
        XCTAssertEqual(appliedPreset.settings.curveSettings, presetSettings.curveSettings)

        // 5. 批量导出摘要与标准配方（schema_version: 30）
        let batchRows45 = BatchSettingsSummary.details(presetSettings, isRaw: true)
        XCTAssertTrue(batchRows45.contains { $0.value.contains("45") })
        let batchRows100 = BatchSettingsSummary.details(settings100, isRaw: true)
        XCTAssertFalse(batchRows100.contains { $0.value.contains(L10n.text("优化饱和度")) })

        let recipeJSON = try presetSettings.canonicalParamsJSON(isRaster: false, outputFormat: .tiff)
        let recipeObj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(recipeJSON.utf8)) as? [String: Any])
        XCTAssertEqual(recipeObj["schema_version"] as? Int, 30)
        let toneObj = try XCTUnwrap((recipeObj["edits"] as? [String: Any])?["tone"] as? [String: Any])
        let curveObj = try XCTUnwrap(toneObj["curve"] as? [String: Any])
        XCTAssertEqual(curveObj["algorithm"] as? String, "hue_preserving")
        XCTAssertEqual((curveObj["refine_saturation"] as? NSNumber)?.doubleValue, 45.0)

        let sessionRecipeJSON = try presetSettings.sdrSessionStateJSON(isRaster: false, outputFormat: .tiff)
        let sessionObj = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(sessionRecipeJSON.utf8)) as? [String: Any])
        XCTAssertEqual(sessionObj["schema_version"] as? Int, 30)
        let sessionTone = try XCTUnwrap((sessionObj["edits"] as? [String: Any])?["tone"] as? [String: Any])
        XCTAssertEqual((sessionTone["s_curve"] as? NSNumber)?.doubleValue, 0.0)
    }

    func testCopyPasteSameAlgoMergeCrossAlgoReplaceAndHDRIncompatibility() throws {
        var notices: [AdjustmentTransferNotice] = []
        var ctx = MacAdjustmentTransferContext(identifier: "photo-transfer", isRaw: false)
        ctx.transferNotices = { notices.append($0) }

        // 1. 仅修改新算法参数曲线时，.modified 只捕获带 algorithm: "hue_preserving" 的 light.curve.parametric
        var paramOnlySrc = Adjustments()
        paramOnlySrc.curveSettings = ToneCurveSettings(
            parametric: ToneCurveParametric(highlights: -35),
            algorithm: .huePreserving
        )
        let paramPayload = try MacAdjustmentTransfer.capture(
            scope: .modified,
            snapshot: MacPhotoEditState(settings: paramOnlySrc, filmID: ""),
            context: ctx
        )
        XCTAssertEqual(paramPayload.fields, [.curveParametric])
        XCTAssertEqual(paramPayload[.curveParametric]?.object?["algorithm"]?.string, "hue_preserving")

        // 2. 向量 #11：同算法粘贴合并（目标有 hue_preserving 点曲线 + refine_saturation = 50，叠加参数曲线，不弹提示）
        var sameAlgoTarget = Adjustments()
        sameAlgoTarget.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.35, y: 0.8), .init(x: 0.65, y: 0.25), .init(x: 1, y: 1)],
            algorithm: .huePreserving,
            refineSaturation: 50
        )
        notices.removeAll()
        let mergedSame = try MacAdjustmentTransfer.prepare(
            payload: paramPayload,
            target: MacPhotoEditState(settings: sameAlgoTarget, filmID: ""),
            context: ctx
        )
        XCTAssertTrue(notices.isEmpty)
        XCTAssertEqual(mergedSame.settings.curveSettings.algorithm, .huePreserving)
        XCTAssertEqual(mergedSame.settings.curveSettings.points, sameAlgoTarget.curveSettings.points)
        XCTAssertEqual(mergedSame.settings.curveSettings.refineSaturation, 50, accuracy: 1e-9)
        XCTAssertEqual(mergedSame.settings.curveSettings.parametric.highlights, -35, accuracy: 1e-9)

        // 3. 向量 #12：跨算法整块替换（目标有 per_channel 点曲线 + apply_to_luminosity + 旧 s_curve，粘贴新参数曲线）
        var crossLegacyTarget = Adjustments()
        crossLegacyTarget.toneCurve = 0.35
        crossLegacyTarget.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.65), .init(x: 1, y: 1)],
            applyToLuminosity: true,
            algorithm: .perChannel
        )
        notices.removeAll()
        let replacedToNew = try MacAdjustmentTransfer.prepare(
            payload: paramPayload,
            target: MacPhotoEditState(settings: crossLegacyTarget, filmID: ""),
            context: ctx
        )
        XCTAssertEqual(notices, [.replacedTargetCurveAlgorithm])
        XCTAssertFalse(AdjustmentTransferNotice.localizedStatusSummary(notices).isEmpty)
        XCTAssertEqual(replacedToNew.settings.toneCurve, 0.0, accuracy: 1e-12)
        XCTAssertEqual(replacedToNew.settings.curveSettings.mode, .legacy)
        XCTAssertTrue(replacedToNew.settings.curveSettings.points.isEmpty)
        XCTAssertFalse(replacedToNew.settings.curveSettings.applyToLuminosity)
        XCTAssertEqual(replacedToNew.settings.curveSettings.algorithm, .huePreserving)
        XCTAssertEqual(replacedToNew.settings.curveSettings.parametric.highlights, -35, accuracy: 1e-9)

        // 反向跨算法替换：hue_preserving 目标粘贴 per_channel 点曲线 -> 整块替换为 per_channel 并提示
        var legacySrc = Adjustments()
        legacySrc.curveSettings = ToneCurveSettings(
            mode: .custom,
            points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.62), .init(x: 1, y: 1)],
            applyToLuminosity: true,
            algorithm: .perChannel
        )
        let legacyPayload = try MacAdjustmentTransfer.capture(
            scope: .custom([.curve, .curveApplyToLuminosity]),
            snapshot: MacPhotoEditState(settings: legacySrc, filmID: ""),
            context: ctx
        )
        notices.removeAll()
        let replacedToOld = try MacAdjustmentTransfer.prepare(
            payload: legacyPayload,
            target: MacPhotoEditState(settings: mergedSame.settings, filmID: ""),
            context: ctx
        )
        XCTAssertEqual(notices, [.replacedTargetCurveAlgorithm])
        XCTAssertEqual(replacedToOld.settings.curveSettings.algorithm, .perChannel)
        XCTAssertTrue(replacedToOld.settings.curveSettings.applyToLuminosity)
        XCTAssertEqual(replacedToOld.settings.curveSettings.parametric, ToneCurveParametric())
        XCTAssertEqual(replacedToOld.settings.curveSettings.refineSaturation, 100, accuracy: 1e-9)

        // 来源仅带全默认曲线子集时，不冲掉目标已有的 hue_preserving 算法
        let neutralCurvePayload = try MacAdjustmentTransfer.capture(
            scope: .custom([.sCurve]),
            snapshot: MacPhotoEditState(settings: Adjustments(), filmID: ""),
            context: ctx
        )
        notices.removeAll()
        let keptNew = try MacAdjustmentTransfer.prepare(
            payload: neutralCurvePayload,
            target: MacPhotoEditState(settings: sameAlgoTarget, filmID: ""),
            context: ctx
        )
        XCTAssertTrue(notices.isEmpty)
        XCTAssertEqual(keptNew.settings.curveSettings, sameAlgoTarget.curveSettings)

        // 4. SDR <-> HDR 复制粘贴：遇到曲线时明确报 incompatible("hdr.tone")，绝不悄悄降级成旧算法
        var hdrTarget = Adjustments()
        var hdr = HDRSettings()
        hdr.mode = .hdr
        hdrTarget.hdr = hdr
        var hdrCtx = ctx
        hdrCtx.sourceIsHDR = true
        let sdrNewCurvePayload = try MacAdjustmentTransfer.capture(
            scope: .modified,
            snapshot: MacPhotoEditState(settings: sameAlgoTarget, filmID: ""),
            context: ctx
        )
        XCTAssertThrowsError(try MacAdjustmentTransfer.prepare(
            payload: sdrNewCurvePayload,
            target: MacPhotoEditState(settings: hdrTarget, filmID: ""),
            context: hdrCtx
        )) { error in
            XCTAssertEqual(error as? AdjustmentTransferError, .incompatible("hdr.tone"))
        }
    }
}
