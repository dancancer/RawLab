import Foundation
import XCTest
@testable import RawLabKit

final class AdjustmentTransferV22Tests: XCTestCase {
    private var tempDir: URL!

    override func setUpWithError() throws {
        tempDir = FileManager.default.temporaryDirectory
            .appendingPathComponent("TransferV22Tests-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: tempDir, withIntermediateDirectories: true)
    }

    override func tearDownWithError() throws {
        if let tempDir {
            try? FileManager.default.removeItem(at: tempDir)
        }
    }

    func testTransferScopeDefaultsAreUncheckedEverywhere() throws {
        XCTAssertFalse(AdjustmentTransferScope.standard.includeMasks)
        XCTAssertFalse(AdjustmentTransferScope.standard.includeHeal)
        XCTAssertFalse(AdjustmentTransferScope.standard(isHDR: false).includeMasks)
        XCTAssertFalse(AdjustmentTransferScope.standard(isHDR: true).includeHeal)
        XCTAssertFalse(AdjustmentTransferScope.all.includeMasks)
        XCTAssertFalse(AdjustmentTransferScope.all.includeHeal)
        XCTAssertFalse(AdjustmentTransferScope.modified.includeMasks)
        XCTAssertFalse(AdjustmentTransferScope.modified.includeHeal)
        XCTAssertFalse(AdjustmentTransferScope.custom([.exposure]).includeMasks)
        XCTAssertFalse(AdjustmentTransferScope.custom([.exposure]).includeHeal)

        var sourceSettings = Adjustments()
        sourceSettings.exposure = 1.0
        sourceSettings.localMaskSettings = sampleMasks()
        sourceSettings.spotHealSettings = sampleHeal()
        let snapshot = PhotoEditState(settings: sourceSettings)
        let ctx = AdjustmentTransferContext(identifier: "src.ARW", isRaw: true)

        for scope in [AdjustmentTransferScope.standard, .all, .modified, .custom([.exposure])] {
            let payload = try AdjustmentTransfer.capture(scope: scope, snapshot: snapshot, context: ctx)
            XCTAssertNil(payload.localMasks)
            XCTAssertNil(payload.spotHeal)
            let json = try payload.encodeTransferJSONData(prettyPrinted: false)
            let obj = try XCTUnwrap(try JSONSerialization.jsonObject(with: json) as? [String: Any])
            XCTAssertNil(obj["local_masks"])
            XCTAssertNil(obj["spot_heal"])
        }
    }

    func testIncludeMasksAndHealCaptureSummarizeAndModifiedEmptyBehavior() throws {
        let masks = sampleMasks()
        let heal = sampleHeal()
        var sourceSettings = Adjustments()
        sourceSettings.localMaskSettings = masks
        sourceSettings.spotHealSettings = heal
        let snapshot = PhotoEditState(settings: sourceSettings)
        let ctx = AdjustmentTransferContext(identifier: "src.ARW", isRaw: true)

        // Masks-only custom copy (empty values dictionary) must NOT throw EmptyScope
        let masksOnly = try AdjustmentTransfer.capture(
            scope: .custom([], includeMasks: true, includeHeal: false),
            snapshot: snapshot,
            context: ctx
        )
        XCTAssertTrue(masksOnly.values.isEmpty)
        XCTAssertEqual(masksOnly.localMasks, masks)
        XCTAssertNil(masksOnly.spotHeal)

        let summary = AdjustmentTransferSummary(
            payload: masksOnly,
            locale: Locale(identifier: "en"),
            text: { $0 }
        )
        XCTAssertEqual(summary.count, 1)
        XCTAssertEqual(summary.localMaskLayerCount, 1)
        XCTAssertNil(summary.spotHealItemCount)
        XCTAssertEqual(summary.localMasksText, "1 layer")

        // Modified scope with default masks/heal omits them -> EmptyScope if nothing else modified
        let emptySnapshot = PhotoEditState(settings: Adjustments())
        XCTAssertThrowsError(try AdjustmentTransfer.capture(
            scope: .modified(includeMasks: true, includeHeal: true),
            snapshot: emptySnapshot,
            context: ctx
        )) { error in
            XCTAssertEqual(error as? AdjustmentTransferError, .emptyScope)
        }

        // All scope with includeHeal explicitly checked on empty photo includes empty spot_heal
        let allWithEmptyHeal = try AdjustmentTransfer.capture(
            scope: .all(includeMasks: false, includeHeal: true),
            snapshot: emptySnapshot,
            context: ctx
        )
        XCTAssertEqual(allWithEmptyHeal.spotHeal, SpotHealSettings())
        let zhSummary = AdjustmentTransferSummary(payload: allWithEmptyHeal, locale: Locale(identifier: "zh-Hans"), text: { $0 })
        XCTAssertEqual(zhSummary.spotHealText, "无")
    }

    func testHDRTargetRejectsLocalMasksOrSpotHealWithIncompatible() throws {
        var sdrSettings = Adjustments()
        sdrSettings.localMaskSettings = sampleMasks()
        let ctx = AdjustmentTransferContext(identifier: "sdr.ARW", isRaw: true)
        let payload = try AdjustmentTransfer.capture(
            scope: .custom([], includeMasks: true, includeHeal: false),
            snapshot: PhotoEditState(settings: sdrSettings),
            context: ctx
        )

        var hdrTargetSettings = Adjustments()
        var hdr = HDRSettings()
        hdr.mode = .hdr
        hdrTargetSettings.hdr = hdr
        let hdrTarget = PhotoEditState(settings: hdrTargetSettings)
        var hdrCtx = AdjustmentTransferContext(identifier: "hdr.heic", isRaw: false, sourceIsHDR: true)
        hdrCtx.storesLookOnSettings = true

        XCTAssertThrowsError(try AdjustmentTransfer.prepare(payload: payload, target: hdrTarget, context: hdrCtx)) { error in
            guard case .incompatible = error as? AdjustmentTransferError else {
                return XCTFail("Expected incompatible error, got \(error)")
            }
        }

        XCTAssertThrowsError(try AdjustmentTransfer.capture(
            scope: .all(includeMasks: true),
            snapshot: hdrTarget,
            context: hdrCtx
        )) { error in
            guard case .incompatible = error as? AdjustmentTransferError else {
                return XCTFail("Expected incompatible error, got \(error)")
            }
        }
    }

    func testTransferApplyAndUndoRedoRestoresMasksAndSpotHeal() throws {
        let store = try EditPersistence(directory: tempDir)
        let session = IOSAdjustmentTransferSession(store: store)

        let targetID = PhotoIdentity(resourceIdentifier: "t1", contentIdentifier: "c1")
        let initialMasks = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "old", name: "Old", adjustments: .init(exposureEv: -0.5))])
        let initialHeal = SpotHealSettings(items: [SpotHealItem(id: "old-spot")])
        var beforeSettings = Adjustments()
        beforeSettings.localMaskSettings = initialMasks
        beforeSettings.spotHealSettings = initialHeal
        _ = try store.saveState(identity: targetID, state: PhotoEditState(settings: beforeSettings))

        var srcSettings = Adjustments()
        let pastedMasks = sampleMasks()
        srcSettings.localMaskSettings = pastedMasks
        let payload = try IOSAdjustmentTransfer.capture(
            scope: .custom([], includeMasks: true, includeHeal: false),
            snapshot: PhotoEditState(settings: srcSettings),
            context: AdjustmentTransferContext(identifier: "src", isRaw: true).withIOSCapabilities()
        )

        let targetCtx = AdjustmentTransferContext(identifier: targetID.key, isRaw: false).withIOSCapabilities()
        let targetDesc = IOSAdjustmentTransferTarget(
            identity: targetID,
            displayName: "target.JPG",
            defaultState: PhotoEditState(),
            context: targetCtx
        )
        let prepared = try session.prepare(payload: payload, targets: [targetDesc], action: .paste)
        let outcomes = session.apply(prepared)
        XCTAssertEqual(outcomes.first?.status, SharedAdjustmentTransferStatus.applied)

        // Local masks overwritten, spot heal left untouched because spot_heal was absent
        let afterPaste = try store.readState(for: targetID, isX3f: false)
        XCTAssertEqual(afterPaste.state?.settings.localMaskSettings, pastedMasks)
        XCTAssertEqual(afterPaste.state?.settings.spotHealSettings, initialHeal)

        // Undo restores initial masks cleanly
        let undoOutcomes = session.undoPhoto(targetID)
        XCTAssertEqual(undoOutcomes.first?.status, SharedAdjustmentTransferStatus.applied)
        let afterUndo = try store.readState(for: targetID, isX3f: false)
        XCTAssertEqual(afterUndo.state?.settings.localMaskSettings, initialMasks)
        XCTAssertEqual(afterUndo.state?.settings.spotHealSettings, initialHeal)

        // Redo reapplies pasted masks cleanly
        let redoOutcomes = session.redoPhoto(targetID)
        XCTAssertEqual(redoOutcomes.first?.status, SharedAdjustmentTransferStatus.applied)
        let afterRedo = try store.readState(for: targetID, isX3f: false)
        XCTAssertEqual(afterRedo.state?.settings.localMaskSettings, pastedMasks)
    }

    private func sampleMasks() -> LocalMaskStackSettings {
        LocalMaskStackSettings(layers: [
            LocalMaskLayer(
                id: "m1",
                name: "Sky",
                components: [LocalMaskComponent(id: "c1", payload: .linear(.init(start: .init(x: 0.5, y: 0.0), end: .init(x: 0.5, y: 0.7), feather: 80)))],
                adjustments: .init(exposureEv: -0.8, dehaze: 0.25)
            )
        ])
    }

    private func sampleHeal() -> SpotHealSettings {
        SpotHealSettings(items: [
            SpotHealItem(id: "h1", mode: .heal, shape: .circle, sourceMode: .auto, radius: 0.015, target: .init(x: 0.25, y: 0.35))
        ])
    }
}
