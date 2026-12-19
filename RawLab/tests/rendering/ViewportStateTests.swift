import RawLabKit
import Foundation
import Observation
import UIKit

@main
struct ViewportStateTests {
    static func settle(_ seconds: TimeInterval = 0.35) {
        RunLoop.main.run(until: Date().addingTimeInterval(seconds))
    }

    static func checkDNGResize(directory: URL, succeeds: Bool) throws -> Bool {
        let imageURL = directory.appendingPathComponent("resize-source.jpg")
        let image = UIGraphicsImageRenderer(size: CGSize(width: 48, height: 32)).image { context in
            UIColor(red: 0.4, green: 0.45, blue: 0.5, alpha: 1).setFill()
            context.fill(CGRect(x: 0, y: 0, width: 48, height: 32))
        }
        try image.jpegData(compressionQuality: 0.9)!.write(to: imageURL)
        let model = RawEditorViewModel(editPersistence: try EditPersistence(directory: directory.appendingPathComponent(UUID().uuidString)))
        model.hasImage = true
        model.sourceKind = .raster
        // Export reopens the source; the cached preview can still resize if that file is missing.
        model.sourceFile = .externallyManaged(succeeds ? imageURL : directory.appendingPathComponent("missing-source.jpg"))
        let buffer = try model.processor.loadRasterBuffer(url: imageURL).buffer
        model.draftBuffer = succeeds ? buffer : nil
        model.draftPreviewBuffer = buffer
        var settings = RawSettings.default
        settings.denoise.apply(.clean)
        var completed = false, expectedResult = false
        model.exportDNG(settings: settings, longEdge: 64) { result in
            switch result {
            case .success(let output):
                expectedResult = succeeds && FileManager.default.fileExists(atPath: output.path)
                try? FileManager.default.removeItem(at: output)
            case .failure:
                expectedResult = !succeeds
            }
            completed = true
        }
        precondition(model.isBusy)
        model.updatePreviewSize(1216, settings: settings)
        settings.exposure = 0.5
        model.updatePreviewSize(896, settings: settings)
        precondition(model.requestedPreviewLongEdge == 896 && model.previewLongEdge == 1280)
        let deadline = Date().addingTimeInterval(10)
        while !completed && Date() < deadline { settle(0.01) }
        settle()
        let passed = completed && expectedResult && !model.isBusy && !model.previewResizePending &&
            model.previewLongEdge == 896 && model.lastPreviewRequest?.settings.exposure == 0.5
        print("\(passed ? "PASS" : "FAIL"): DNG \(succeeds ? "success" : "failure") replays busy resize and latest settings")
        return passed
    }

    static func checkMasterRecipePreviewRecoveryAndStaleClear(directory: URL) throws -> Bool {
        let imageURL = directory.appendingPathComponent("recipe-preview-source.jpg")
        let image = UIGraphicsImageRenderer(size: CGSize(width: 64, height: 48)).image { context in
            UIColor(red: 0.42, green: 0.52, blue: 0.62, alpha: 1).setFill()
            context.fill(CGRect(x: 0, y: 0, width: 64, height: 48))
        }
        try image.jpegData(compressionQuality: 0.9)!.write(to: imageURL)
        let model = RawEditorViewModel(editPersistence: try EditPersistence(directory: directory.appendingPathComponent(UUID().uuidString)))
        model.hasImage = true
        model.sourceKind = .raster
        model.sourceFile = .externallyManaged(imageURL)
        let buffer = try model.processor.loadRasterBuffer(url: imageURL).buffer
        model.draftBuffer = buffer
        model.draftPreviewBuffer = buffer

        // Finding #4 + @Observable tracking: Initial SwiftUI evaluation (before .onAppear sets cache.key)
        // must still subscribe to `masterRecipePreviews`, and opening panel while isBusy == true must resume when isBusy clears.
        final class ObservationFlag: @unchecked Sendable { var fired = false }
        let livePreviewObservation = ObservationFlag()
        let initialObservedPreview = withObservationTracking {
            model.liveMasterRecipePreview(for: MasterRecipe.hamadaDaylightV2.id, settings: .default)
        } onChange: {
            livePreviewObservation.fired = true
        }
        guard initialObservedPreview == nil else {
            print("FAIL: expected nil initial live preview before panel open")
            return false
        }
        model.isBusy = true
        model.setMasterRecipePreviewPanelVisible(true, settings: .default)
        guard !model.masterRecipePreviewQueue.isEmpty && model.masterRecipePreviews.isEmpty else {
            print("FAIL: expected queued thumbnails while isBusy == true")
            return false
        }
        model.isBusy = false
        let deadline = Date().addingTimeInterval(20)
        while model.masterRecipePreviews.count < MasterRecipe.allRecipes.count && Date() < deadline {
            settle(0.02)
        }
        guard model.masterRecipePreviews.count == MasterRecipe.allRecipes.count else {
            print("FAIL: clearing isBusy did not resume master recipe preview pump (got \(model.masterRecipePreviews.count))")
            return false
        }
        guard livePreviewObservation.fired,
              model.liveMasterRecipePreview(for: MasterRecipe.hamadaDaylightV2.id, settings: .default) != nil else {
            print("FAIL: liveMasterRecipePreview did not trigger @Observable invalidation after initial mount")
            return false
        }

        // Finding #6: Stale key guard hides mismatched preview immediately, and closed-panel baseline update clears cache.
        var rotated = RawSettings.default
        var geo = rotated.geometrySettings
        geo.quarterTurns = 1
        rotated.geometrySettings = geo
        guard model.liveMasterRecipePreview(for: MasterRecipe.hamadaDaylightV2.id, settings: rotated) == nil else {
            print("FAIL: liveMasterRecipePreview must return nil when workingSettings baseline key differs from cached key")
            return false
        }
        model.setMasterRecipePreviewPanelVisible(false, settings: .default)
        model.updatePreview(settings: rotated)
        guard model.masterRecipePreviews.isEmpty else {
            print("FAIL: baseline edit while panel closed left stale master recipe previews")
            return false
        }
        print("PASS: iOS master recipe previews resume when isBusy clears and evict stale cache on closed-panel baseline edit")
        return true
    }

    static func main() throws {
        let directory = URL(fileURLWithPath: CommandLine.arguments[1]).appendingPathComponent("edits")
        let model = RawEditorViewModel(editPersistence: try EditPersistence(directory: directory))
        model.hasImage = true
        var settings = RawSettings.default
        settings.denoise.apply(.clean)
        model.isBusy = true
        model.updatePreviewSize(1216, settings: settings)
        precondition(model.requestedPreviewLongEdge == 1216 && model.previewLongEdge == 1280)
        model.isBusy = false
        model.updatePreviewSize(model.requestedPreviewLongEdge, settings: model.currentPreviewSettings)
        precondition(model.previewResizePending)
        model.updatePreviewSize(768, settings: settings)
        settings.exposure = 0.5
        model.updatePreview(settings: settings)
        precondition(model.previewLongEdge == 1280)
        settle()
        precondition(model.previewLongEdge == 768 && !model.previewResizePending && !model.previewRendering)
        precondition(model.lastPreviewRequest?.settings.exposure == 0.5)
        model.updatePreviewSize(640, settings: settings)
        model.updatePreviewSize(768, settings: settings)
        precondition(!model.previewResizePending)
        settle()
        precondition(model.previewLongEdge == 768)
        model.updatePreviewSize(512, settings: settings)
        settings.denoise.enabled = false
        model.updatePreview(settings: settings)
        precondition(model.previewLongEdge == 512 && !model.previewResizePending)
        settle()
        precondition(!model.previewRendering)
        print("PASS: busy resize replay, quiet resize, latest edits, cancellation, disable denoise")
        let output = directory.deletingLastPathComponent()
        let successReplay = try checkDNGResize(directory: output, succeeds: true)
        let failureReplay = try checkDNGResize(directory: output, succeeds: false)
        let recipePreviewChecks = try checkMasterRecipePreviewRecoveryAndStaleClear(directory: output)
        if !successReplay || !failureReplay || !recipePreviewChecks { exit(1) }
    }
}
