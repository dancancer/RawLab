import RawLabKit
import Foundation
import SwiftUI

@main struct EditorToolDraftTests {
    static func check(_ condition: Bool, _ message: String) throws {
        guard condition else { throw NSError(domain: message, code: 1) }
        print("PASS: \(message)")
    }
    @MainActor static func main() throws {
        var original = RawSettings.default
        original.saturation = 1.2
        var draft = EditorToolDraft(tool: .adjustment(.exposure), original: original)
        var requested = original; requested.exposure = 1.5; requested.saturation = 1.8
        draft.update(requested, interactive: true)
        requested.exposure = 2
        draft.update(requested, interactive: false)
        var committed = original; committed.saturation = 1.4
        let projected = draft.projecting(on: committed)
        try check(projected.exposure == 2 && projected.saturation == 1.4, "Scalar draft projects only its own fields")
        try check(draft.undoSteps.count == 1, "A drag makes one local undo step")
        draft.undo()
        try check(draft.value == original, "Undo restores the entry values")
        draft.redo()
        try check(draft.value.exposure == 2 && draft.value.saturation == 1.2, "Redo restores only the tool scope")
        var hsl = EditorToolDraft(tool: .adjustment(.hsl), original: original)
        requested = original; requested.hslSettings.set(.saturation, channel: 2, value: 30); requested.exposure = 3
        hsl.update(requested)
        try check(hsl.value.hslSettings.saturation[2] == 30 && hsl.value.exposure == original.exposure, "HSL preserves unrelated fields")
        var hdr = RawSettings.default; hdr.hdr = HDRSettings()
        try check(!EditorToolDraft(tool: .film, original: hdr).changed, "Opening an HDR look does not change its version")
        let encoded = try JSONEncoder().encode(draft)
        let reopened = try JSONDecoder().decode(EditorToolDraft.self, from: encoded)
        try check(reopened == draft, "Tool content and local history survive a disk round trip")
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        defer { try? FileManager.default.removeItem(at: directory) }
        let store = EditorToolDraftStore(directory: directory)
        let identity = PhotoIdentity(resourceIdentifier: "source", contentIdentifier: "original-bytes")
        try store.save(identity: identity, draft: draft)
        try check(try store.load(identity: identity, committed: original) == draft, "The same photo restores its draft separately from committed settings")
        try check(try store.load(identity: PhotoIdentity(contentIdentifier: "different"), committed: original) == nil, "Another photo never receives the draft")
        try check(try store.load(identity: identity, committed: committed) == nil, "Changed committed settings invalidate recovery")
        try store.clear(identity: identity)
        try check(try store.load(identity: identity, committed: original) == nil, "Cancel removes the matching draft")
        for lengths in [[45_000], [188_000], [188_000, 188_000, 188_000]] {
            var masked = RawSettings.default
            masked.localMaskSettings = LocalMaskStackSettings(layers: try lengths.enumerated().map { index, length in
                let raster = LocalMaskRaster(width: 1536, height: 1024, data: String(repeating: "\(index)Ab+", count: length / 4),
                                             source: "apple-vision/subject/1", feather: 12.5,
                                             rect: try checkPresent(LocalMaskRasterRect(edges: [0.1, 0.2, 0.7, 1]), "Mask rect is valid"))
                return LocalMaskLayer(id: "l\(index)", name: "Subject", components: [
                    LocalMaskComponent(id: "c\(index)", op: .add, payload: .raster(try checkPresent(raster, "Raster mask \(index) is valid")))
                ])
            })
            var maskDraft = EditorToolDraft.localMasks(original: masked)
            for edit in 1...100 {
                var next = maskDraft.value
                next.localMaskSettings.layers[0].adjustments.exposureEv = Double(edit) * 0.02
                maskDraft.update(next)
            }
            for _ in 0..<40 { maskDraft.undo() }
            try store.save(identity: identity, draft: maskDraft)
            try check(try store.load(identity: identity, committed: masked) == maskDraft,
                "\(lengths.count) image masks of \(lengths[0]) characters survive 100 undo and redo steps")
            try check(try store.load(identity: PhotoIdentity(contentIdentifier: "different"), committed: .default) == nil,
                "A long image mask draft does not block another photo")
            try store.clear(identity: identity)
            try check(try store.load(identity: identity, committed: masked) == nil, "A long image mask draft can be cleared")
        }
        var painted = RawSettings.default
        painted.localMaskSettings = LocalMaskStackSettings(layers: [LocalMaskLayer(id: "l", name: "Brush", components: [
            LocalMaskComponent(id: "c", payload: .brush(LocalMaskBrush(strokes: [])))
        ])])
        var paintDraft = EditorToolDraft.localMasks(original: painted)
        for stroke in 0..<90 {
            var next = paintDraft.value
            var brush = next.localMaskSettings.layers[0].components[0].brush
            brush.strokes.append(LocalMaskBrushStroke(points: (0..<100).map {
                LocalMaskPoint(x: Double($0) / 101.7, y: Double(stroke) / 91.3)
            }))
            next.localMaskSettings.layers[0].components[0].brush = brush
            paintDraft.update(next)
        }
        try store.save(identity: identity, draft: paintDraft)
        var recovered = try checkPresent(try store.load(identity: identity, committed: painted), "90 long strokes are recovered")
        try check(recovered.value == paintDraft.value && recovered.canUndo, "Every stroke is kept, with the latest undo steps")
        let size = try Data(contentsOf: directory.appendingPathComponent("active.json")).count
        try check(size > 3 * 1024 * 1024, "Trimming keeps as much history as fits")
        recovered.undo()
        paintDraft.undo()
        try check(recovered.value == paintDraft.value, "The kept undo steps are the most recent ones")
        for _ in 0..<20 { paintDraft.undo() }
        try store.save(identity: identity, draft: paintDraft)
        recovered = try checkPresent(try store.load(identity: identity, committed: painted), "A long draft with redo steps is recovered")
        recovered.redo()
        paintDraft.redo()
        try check(recovered.value == paintDraft.value && recovered.canUndo, "The nearest redo step is kept too")
        try store.clear(identity: identity)

        // 笔画点数用满、每笔又很短时，改动前后两份设置就有好几 MB。
        var crowded = RawSettings.default
        crowded.localMaskSettings = LocalMaskStackSettings(layers: (0..<LocalMaskLimits.maxLayers).map { layer in
            LocalMaskLayer(id: "l\(layer)", name: "Brush", components: (0..<LocalMaskLimits.maxComponentsPerLayer).map { component in
                LocalMaskComponent(id: "c\(component)", payload: .brush(LocalMaskBrush(strokes: (0..<42).map { stroke in
                    LocalMaskBrushStroke(points: (0..<3).map {
                        LocalMaskPoint(x: Double(stroke * 3 + $0) / 131.7, y: Double(layer * 16 + component) / 263.3)
                    })
                })))
            })
        })
        try check(crowded.localMaskSettings.isValid, "A photo full of short strokes is valid")
        var crowdedDraft = EditorToolDraft.localMasks(original: crowded)
        var renamed = crowded
        renamed.localMaskSettings.layers[0].name = "Sky"
        crowdedDraft.update(renamed)
        try store.save(identity: identity, draft: crowdedDraft)
        try check(try Data(contentsOf: directory.appendingPathComponent("active.json")).count > 4 * 1024 * 1024, "This draft is larger than the room for undo steps")
        try check(try store.load(identity: identity, committed: crowded)?.value == renamed, "A photo full of short strokes is recovered")
        try store.clear(identity: identity)
        try check(try store.load(identity: identity, committed: crowded) == nil, "A very large draft can be cleared")

        let staleLens = EditorToolSourceState(collapsedEditorTool: .lens)
        try check(staleLens.afterSourceChange.collapsedEditorTool == nil,
            "A new photo never inherits the collapsed editor tool of the old one")
        let staleRecipe = EditorToolSourceState(choosingMasterRecipe: true)
        try check(!staleRecipe.afterSourceChange.choosingMasterRecipe,
            "A new photo never stays inside the old master recipe picker")
        try check(EditorToolSourceState().afterSourceChange == EditorToolSourceState(),
            "The overview tool state survives a source change unchanged")

        let sdrFx = PhotoEffectsSettings(vignetteAmount: -12.5, vignetteMidpoint: 62.5,
            vignetteRoundness: -12.5, vignetteFeather: 50.5, vignetteHighlights: 12.5,
            grainAmount: 12.25, grainSize: 37.75, grainRoughness: 50.5)
        var sdrDecimalBase = RawSettings.default
        sdrDecimalBase.effectSettings = sdrFx
        try check(!EditorToolDraft(tool: .adjustment(.vignette), original: sdrDecimalBase).changed,
            "Opening a vignette draft with decimals does not mark it changed")
        try check(!EditorToolDraft(tool: .adjustment(.grain), original: sdrDecimalBase).changed,
            "Opening a grain draft with decimals does not mark it changed")

        var vigDraft = EditorToolDraft(tool: .adjustment(.vignette), original: sdrDecimalBase)
        var vigEdit = vigDraft.value
        vigEdit.setEditingEffect(.vignetteAmount, to: -10.3)
        vigDraft.update(vigEdit)
        let vigIdentity = PhotoIdentity(resourceIdentifier: "vig-decimal", contentIdentifier: "vig-bytes")
        try store.save(identity: vigIdentity, draft: vigDraft)
        let loadedVig = try checkPresent(try store.load(identity: vigIdentity, committed: sdrDecimalBase),
            "Vignette decimal draft reloads from store")
        let projectedVig = loadedVig.projecting(on: sdrDecimalBase)
        try check(projectedVig.effectSettings.vignetteAmount == -10.3,
            "Edited vignette UI slider preserves decimal value (-10.3)")
        try check(projectedVig.effectSettings.vignetteMidpoint == 62.5
            && projectedVig.effectSettings.vignetteRoundness == -12.5
            && projectedVig.effectSettings.vignetteFeather == 50.5
            && projectedVig.effectSettings.vignetteHighlights == 12.5,
            "Untouched SDR vignette draft siblings preserve decimals after store reload")
        try check(projectedVig.effectSettings.grainAmount == 12.25
            && projectedVig.effectSettings.grainSize == 37.75
            && projectedVig.effectSettings.grainRoughness == 50.5,
            "Vignette draft projection preserves SDR grain decimals")

        var grainDraft = EditorToolDraft(tool: .adjustment(.grain), original: sdrDecimalBase)
        var grainEdit = grainDraft.value
        grainEdit.setEditingEffect(.grainAmount, to: 15.0)
        grainDraft.update(grainEdit)
        let grainIdentity = PhotoIdentity(resourceIdentifier: "grain-decimal", contentIdentifier: "grain-bytes")
        try store.save(identity: grainIdentity, draft: grainDraft)
        let loadedGrain = try checkPresent(try store.load(identity: grainIdentity, committed: sdrDecimalBase),
            "Grain decimal draft reloads from store")
        let projectedGrain = loadedGrain.projecting(on: sdrDecimalBase)
        try check(projectedGrain.effectSettings.grainAmount == 15.0,
            "Edited grain UI slider updates to 15.0")
        try check(projectedGrain.effectSettings.grainSize == 37.75
            && projectedGrain.effectSettings.grainRoughness == 50.5,
            "Untouched SDR grain draft siblings preserve decimals after store reload")

        var hdrDecimalBase = try RawSettings.default.withHDRMode(true, sourceIsHDR: true)
        hdrDecimalBase.hdr?.effectsSettings = HDRPhotoEffectsSettings(
            vignetteAmount: -12.5, vignetteMidpoint: 62.5,
            vignetteRoundness: -12.5, vignetteFeather: 50.5, vignetteHighlights: 12.5,
            grainAmount: 12.25, grainSize: 37.75, grainRoughness: 50.5)
        try check(!EditorToolDraft(tool: .adjustment(.vignette), original: hdrDecimalBase).changed,
            "Opening an HDR vignette draft with decimals does not mark it changed")
        var hdrVigDraft = EditorToolDraft(tool: .adjustment(.vignette), original: hdrDecimalBase)
        var hdrVigEdit = hdrVigDraft.value
        hdrVigEdit.setEditingEffect(.vignetteAmount, to: -10.3)
        hdrVigDraft.update(hdrVigEdit)
        let hdrVigIdentity = PhotoIdentity(resourceIdentifier: "hdr-vig-decimal", contentIdentifier: "hdr-vig-bytes")
        try store.save(identity: hdrVigIdentity, draft: hdrVigDraft)
        let loadedHdrVig = try checkPresent(try store.load(identity: hdrVigIdentity, committed: hdrDecimalBase),
            "HDR vignette decimal draft reloads from store")
        let projectedHdrVig = loadedHdrVig.projecting(on: hdrDecimalBase)
        try check(projectedHdrVig.hdr?.effectsSettings.vignetteAmount == -10.3,
            "Edited HDR vignette UI slider preserves decimal value (-10.3)")
        try check(projectedHdrVig.hdr?.effectsSettings.vignetteMidpoint == 62.5
            && projectedHdrVig.hdr?.effectsSettings.vignetteRoundness == -12.5
            && projectedHdrVig.hdr?.effectsSettings.vignetteFeather == 50.5
            && projectedHdrVig.hdr?.effectsSettings.vignetteHighlights == 12.5
            && projectedHdrVig.hdr?.effectsSettings.grainAmount == 12.25
            && projectedHdrVig.hdr?.effectsSettings.grainSize == 37.75
            && projectedHdrVig.hdr?.effectsSettings.grainRoughness == 50.5,
            "Untouched HDR effects preserve exact decimals after draft store reload")

        var hdrGrainDraft = EditorToolDraft(tool: .adjustment(.grain), original: hdrDecimalBase)
        var hdrGrainEdit = hdrGrainDraft.value
        hdrGrainEdit.setEditingEffect(.grainAmount, to: 15.0)
        hdrGrainDraft.update(hdrGrainEdit)
        let hdrGrainIdentity = PhotoIdentity(resourceIdentifier: "hdr-grain-decimal", contentIdentifier: "hdr-grain-bytes")
        try store.save(identity: hdrGrainIdentity, draft: hdrGrainDraft)
        let loadedHdrGrain = try checkPresent(try store.load(identity: hdrGrainIdentity, committed: hdrDecimalBase),
            "HDR grain decimal draft reloads from store")
        let projectedHdrGrain = loadedHdrGrain.projecting(on: hdrDecimalBase)
        try check(projectedHdrGrain.hdr?.effectsSettings.grainAmount == 15.0
            && projectedHdrGrain.hdr?.effectsSettings.grainSize == 37.75
            && projectedHdrGrain.hdr?.effectsSettings.grainRoughness == 50.5,
            "Untouched HDR grain draft siblings preserve exact decimals after store reload")

        var opticsBase = RawSettings.default
        opticsBase.setEffect(.vignetteAmount, to: -25)
        opticsBase.setFilmOptics(.halationAmount, to: 22)
        opticsBase.setFilmOptics(.bloomAmount, to: 14)
        var opticsDraft = EditorToolDraft(tool: .adjustment(.grain), original: opticsBase)
        var opticsEdit = opticsDraft.value
        opticsEdit.applyGrainToneCurve(.negativeAsymmetric)
        opticsEdit.applyGrainFormatPreset(.film135)
        opticsEdit.setEditingEffect(.grainAmount, to: 34)
        opticsEdit.setFilmOptics(.halationAmount, to: 55)
        opticsEdit.setFilmOptics(.bloomAmount, to: 30)
        opticsEdit.setEditingEffect(.vignetteAmount, to: -10)
        opticsDraft.update(opticsEdit)
        try check(opticsDraft.changed, "Grain curve/preset/amount changes mark Grain draft changed")
        let projectedOptics = opticsDraft.projecting(on: opticsBase)
        try check(projectedOptics.effectSettings.grainToneCurve == .negativeAsymmetric
            && projectedOptics.effectSettings.grainFormatPreset == .film135
            && projectedOptics.effectSettings.grainSize == 18
            && projectedOptics.effectSettings.grainAmount == 34
            && projectedOptics.filmOpticsSettings.halationAmount == 22
            && projectedOptics.filmOpticsSettings.bloomAmount == 14
            && projectedOptics.effectSettings.vignetteAmount == -25,
            "Grain draft projection updates grain curve/size/amount while preserving pre-existing filmOptics and vignette")

        var halationBase = RawSettings.default
        halationBase.setEffect(.vignetteAmount, to: -25)
        halationBase.setEffect(.grainAmount, to: 16)
        halationBase.setEffect(.grainSize, to: 28)
        halationBase.filmOptics = FilmOpticsSettings(bloomAmount: 30, bloomThreshold: 60, bloomRadius: 45)
        var halationDraft = EditorToolDraft(tool: .halation, original: halationBase)
        try check(!halationDraft.changed, "Unmodified Halation draft starts unchanged")
        var halationEdit = halationDraft.value
        halationEdit.setFilmOptics(.halationAmount, to: 55)
        halationEdit.setFilmOptics(.halationThreshold, to: 68)
        halationEdit.setFilmOptics(.halationRadius, to: 42)
        halationEdit.setFilmOptics(.halationHue, to: 12)
        halationEdit.setFilmOptics(.bloomAmount, to: 80)
        halationEdit.setEditingEffect(.grainAmount, to: 60)
        halationEdit.setEditingEffect(.vignetteAmount, to: 10)
        halationDraft.update(halationEdit)
        try check(halationDraft.changed, "Halation parameter changes mark Halation draft changed")
        let projectedHalation = halationDraft.projecting(on: halationBase)
        try check(projectedHalation.filmOpticsSettings.halationAmount == 55
            && projectedHalation.filmOpticsSettings.halationThreshold == 68
            && projectedHalation.filmOpticsSettings.halationRadius == 42
            && projectedHalation.filmOpticsSettings.halationHue == 12
            && projectedHalation.filmOpticsSettings.bloomAmount == 30
            && projectedHalation.filmOpticsSettings.bloomThreshold == 60
            && projectedHalation.filmOpticsSettings.bloomRadius == 45
            && projectedHalation.effectSettings.grainAmount == 16
            && projectedHalation.effectSettings.grainSize == 28
            && projectedHalation.effectSettings.vignetteAmount == -25,
            "Halation draft projection updates only halation parameters without disturbing bloom, grain, or vignette")

        let bloomBase = projectedHalation
        var bloomDraft = EditorToolDraft(tool: .bloom, original: bloomBase)
        try check(!bloomDraft.changed, "Unmodified Bloom draft starts unchanged")
        var bloomEdit = bloomDraft.value
        bloomEdit.setFilmOptics(.bloomAmount, to: 48)
        bloomEdit.setFilmOptics(.bloomThreshold, to: 62)
        bloomEdit.setFilmOptics(.bloomRadius, to: 52)
        bloomEdit.setFilmOptics(.halationAmount, to: 5)
        bloomEdit.setEditingEffect(.grainAmount, to: 70)
        bloomEdit.setEditingEffect(.vignetteAmount, to: 15)
        bloomDraft.update(bloomEdit)
        try check(bloomDraft.changed, "Bloom parameter changes mark Bloom draft changed")
        let projectedBloom = bloomDraft.projecting(on: bloomBase)
        try check(projectedBloom.filmOpticsSettings.bloomAmount == 48
            && projectedBloom.filmOpticsSettings.bloomThreshold == 62
            && projectedBloom.filmOpticsSettings.bloomRadius == 52
            && projectedBloom.filmOpticsSettings.halationAmount == 55
            && projectedBloom.filmOpticsSettings.halationThreshold == 68
            && projectedBloom.filmOpticsSettings.halationRadius == 42
            && projectedBloom.filmOpticsSettings.halationHue == 12
            && projectedBloom.effectSettings.grainAmount == 16
            && projectedBloom.effectSettings.grainSize == 28
            && projectedBloom.effectSettings.vignetteAmount == -25,
            "Bloom draft projection updates only bloom parameters without disturbing halation, grain, or vignette")

        var localBase = RawSettings.default
        localBase.exposure = 0.5
        var maskDraft = EditorToolDraft.localMasks(original: localBase)
        try check(!maskDraft.changed && maskDraft.workspaceTool == .localMasks,
                  "Unmodified localMasks draft starts unchanged with .localMasks workspaceTool")
        var maskEdit = maskDraft.value
        let linearComp = LocalMaskComponent(id: "c-lin", op: .add, payload: .linear(.init(start: .init(x: 0.2, y: 0.2), end: .init(x: 0.8, y: 0.8), feather: 80)))
        let radialComp = LocalMaskComponent(id: "c-rad", op: .subtract, payload: .radial(.init()))
        let brushComp = LocalMaskComponent(id: "c-br", op: .add, payload: .brush(.init(strokes: [.init(points: [.init(x: 0.4, y: 0.4), .init(x: 0.6, y: 0.6)])])))
        let lumComp = LocalMaskComponent(id: "c-lum", op: .intersect, payload: .luminanceRange(.init()))
        let colorComp = LocalMaskComponent(id: "c-col", op: .add, payload: .colorRange(.init()))
        let lowSatComp = LocalMaskComponent(id: "c-ls", op: .subtract, payload: .lowSatProtect(.init()))
        let maskLayer = LocalMaskLayer(
            id: "layer-1",
            name: "Sky",
            components: [linearComp, radialComp, brushComp, lumComp, colorComp, lowSatComp],
            adjustments: LocalMaskAdjustments(
                exposureEv: -0.75, contrast: 0.2, highlights: -0.3, shadows: 0.15,
                blackPoint: -0.1, whitePoint: 0.1, temperature: 15, tint: -5,
                toneCurve: .init(mode: .custom, points: [.init(x: 0, y: 0), .init(x: 0.5, y: 0.6), .init(x: 1, y: 1)]),
                saturation: 0.25, hueShift: 10, texture: 0.2, clarity: 0.3, dehaze: 0.4, sharpening: 0.25, denoise: 0.15
            )
        )
        maskEdit.localMaskSettings = LocalMaskStackSettings(layers: [maskLayer])
        maskDraft.update(maskEdit)
        maskEdit.localMaskSettings.layers[0].adjustments.exposureEv = -1.25
        maskDraft.update(maskEdit)
        try check(maskDraft.changed && maskDraft.canUndo, "Edited localMasks draft tracks undo steps")
        maskDraft.undo()
        try check(abs(maskDraft.value.localMaskSettings.layers[0].adjustments.exposureEv - (-0.75)) < 1e-6,
                  "localMasks draft undo steps back to -0.75 EV")
        maskDraft.redo()
        try check(abs(maskDraft.value.localMaskSettings.layers[0].adjustments.exposureEv - (-1.25)) < 1e-6,
                  "localMasks draft redo restores -1.25 EV")

        let maskID = PhotoIdentity(resourceIdentifier: "local-mask-draft", contentIdentifier: "mask-bytes")
        try store.save(identity: maskID, draft: maskDraft)
        let loadedMask = try checkPresent(try store.load(identity: maskID, committed: localBase),
                                          "localMasks draft reloads from store")
        let projectedMask = loadedMask.projecting(on: localBase)
        try check(loadedMask.workspaceTool == .localMasks
            && projectedMask.exposure == 0.5
            && projectedMask.localMaskSettings.layers.count == 1
            && projectedMask.localMaskSettings.layers[0].components.count == 6
            && abs(projectedMask.localMaskSettings.layers[0].adjustments.exposureEv - (-1.25)) < 1e-6,
            "localMasks draft store round-trip and projection preserve global exposure and all 6 components/16 adjustments")

        var spotDraft = EditorToolDraft.spotHeal(original: localBase)
        var spotEdit = spotDraft.value
        spotEdit.spotHealSettings = SpotHealSettings(items: [
            SpotHealItem(id: "sp-1", mode: .heal, shape: .circle, sourceMode: .auto, radius: 0.02, target: .init(x: 0.5, y: 0.5)),
            SpotHealItem(id: "sp-2", mode: .clone, shape: .stroke, sourceMode: .manual, radius: 0.015, target: .init(x: 0.2, y: 0.2), source: .init(x: 0.35, y: 0.25), points: [.init(x: 0.2, y: 0.2), .init(x: 0.25, y: 0.22)])
        ])
        spotDraft.update(spotEdit)
        let spotID = PhotoIdentity(resourceIdentifier: "spot-heal-draft", contentIdentifier: "spot-bytes")
        try store.save(identity: spotID, draft: spotDraft)
        let loadedSpot = try checkPresent(try store.load(identity: spotID, committed: localBase),
                                          "spotHeal draft reloads from store")
        let projectedSpot = loadedSpot.projecting(on: localBase)
        try check(loadedSpot.workspaceTool == .spotHeal
            && projectedSpot.exposure == 0.5
            && projectedSpot.spotHealSettings.items.count == 2
            && projectedSpot.spotHealSettings.items[1].mode == .clone
            && projectedSpot.spotHealSettings.items[1].sourceMode == .manual,
            "spotHeal draft store round-trip and projection preserve global exposure and Heal/Clone items")

        try check(!AdjustmentTransferScope.all.includeMasks && !AdjustmentTransferScope.all.includeHeal
            && !AdjustmentTransferScope.modified.includeMasks && !AdjustmentTransferScope.modified.includeHeal
            && !AdjustmentTransferScope.custom(AdjustmentTransferField.common).includeMasks
            && !AdjustmentTransferScope.custom(AdjustmentTransferField.common).includeHeal,
            "AdjustmentTransferScope leaves includeMasks and includeHeal unchecked by default across all modes")

        let sourceMeta = AdjustmentTransferSource(identifier: "mask-only-src", isRaw: true, processingVersion: 3, recipe: nil)
        let masksOnlyPayload = try AdjustmentTransferPayload(
            source: sourceMeta,
            values: [:],
            localMasks: LocalMaskStackSettings(layers: [maskLayer])
        )
        try check(masksOnlyPayload.fields.isEmpty && AdjustmentTransferSummary(payload: masksOnlyPayload).count == 1,
                  "AdjustmentTransferSummary counts masks-only payload as 1 adjustment")

        let masksAndHealPayload = try AdjustmentTransferPayload(
            source: sourceMeta,
            values: [:],
            localMasks: LocalMaskStackSettings(layers: [maskLayer]),
            spotHeal: SpotHealSettings(items: [
                SpotHealItem(id: "sp-only", mode: .heal, shape: .circle, sourceMode: .auto, radius: 0.02, target: .init(x: 0.5, y: 0.5))
            ])
        )
        try check(AdjustmentTransferSummary(payload: masksAndHealPayload).count == 2,
                  "AdjustmentTransferSummary counts masks + spot heal payload as 2 adjustments")

        var scopeValue = "custom"
        var fieldsValue = AdjustmentTransferField.common
        var includeMasksValue = false
        var includeHealValue = false
        let scopeBinding = Binding(get: { scopeValue }, set: { scopeValue = $0 })
        let fieldsBinding = Binding(get: { fieldsValue }, set: { fieldsValue = $0 })
        let masksBinding = Binding(get: { includeMasksValue }, set: { includeMasksValue = $0 })
        let healBinding = Binding(get: { includeHealValue }, set: { includeHealValue = $0 })

        let presetScopeEditor = IOSAdjustmentScopeEditor(
            scope: scopeBinding,
            fields: fieldsBinding,
            preview: .success(masksOnlyPayload),
            lookName: { _, _ in nil },
            errorMessage: { $0.localizedDescription },
            identifier: "preset.save",
            fieldIdentifier: "preset",
            titleKey: "调整范围"
        )
        var presetDump = ""
        dump(presetScopeEditor.body, to: &presetDump)
        try check(!presetScopeEditor.allowMasksAndHeal && !presetDump.contains("local_masks") && !presetDump.contains("spot_heal"),
                  "IOSAdjustmentScopeEditor defaults allowMasksAndHeal to false and omits masks/heal toggles")

        let explicitOffEditor = IOSAdjustmentScopeEditor(
            scope: scopeBinding,
            fields: fieldsBinding,
            includeMasks: masksBinding,
            includeHeal: healBinding,
            preview: .success(masksOnlyPayload),
            lookName: { _, _ in nil },
            errorMessage: { $0.localizedDescription },
            allowMasksAndHeal: false
        )
        var explicitOffDump = ""
        dump(explicitOffEditor.body, to: &explicitOffDump)
        try check(!explicitOffDump.contains("local_masks") && !explicitOffDump.contains("spot_heal"),
                  "IOSAdjustmentScopeEditor with allowMasksAndHeal: false omits masks/heal toggles")

        let transferEditor = IOSAdjustmentScopeEditor(
            scope: scopeBinding,
            fields: fieldsBinding,
            includeMasks: masksBinding,
            includeHeal: healBinding,
            preview: .success(masksOnlyPayload),
            lookName: { _, _ in nil },
            errorMessage: { $0.localizedDescription },
            allowMasksAndHeal: true
        )
        var transferDump = ""
        dump(transferEditor.body, to: &transferDump)
        try check(transferDump.contains("local_masks") && transferDump.contains("spot_heal"),
                  "IOSAdjustmentScopeEditor with allowMasksAndHeal: true renders masks/heal toggles")
        try check(!transferDump.contains("capture_sharpening"),
                  "IOSAdjustmentScopeEditor defaults allowCaptureSharpening to false and omits capture_sharpening toggle")

        var includeCS = false
        let csBinding = Binding(get: { includeCS }, set: { includeCS = $0 })
        let csEditor = IOSAdjustmentScopeEditor(
            scope: scopeBinding,
            fields: fieldsBinding,
            includeMasks: masksBinding,
            includeHeal: healBinding,
            includeCaptureSharpening: csBinding,
            preview: .success(masksOnlyPayload),
            lookName: { _, _ in nil },
            errorMessage: { $0.localizedDescription },
            allowMasksAndHeal: true,
            allowCaptureSharpening: true
        )
        var csDump = ""
        dump(csEditor.body, to: &csDump)
        try check(csDump.contains("capture_sharpening"),
                  "IOSAdjustmentScopeEditor with allowCaptureSharpening: true renders capture_sharpening toggle")

        var csOriginal = RawSettings.default
        csOriginal.exposure = 0.75
        var csDraft = EditorToolDraft(tool: .captureSharpening, original: csOriginal)
        var csRequested = csOriginal
        csRequested.exposure = 2.0
        csRequested.captureSharpening = CaptureSharpeningSettings(
            enabled: true,
            radiusMode: .manual,
            radius: 1.05,
            thresholdMode: .manual,
            threshold: 42,
            iterations: 4,
            antiRinging: false,
            cornerBoost: 0.15
        )
        csDraft.update(csRequested)
        var csCommitted = csOriginal
        csCommitted.exposure = 1.25
        let csProjected = csDraft.projecting(on: csCommitted)
        try check(csProjected.captureSharpening == csRequested.captureSharpening && csProjected.exposure == 1.25,
                  "Capture Sharpening draft projects only captureSharpening and preserves unrelated exposure")
    }

    static func checkPresent<T>(_ value: T?, _ message: String) throws -> T {
        guard let value else { throw NSError(domain: message, code: 1) }
        print("PASS: \(message)")
        return value
    }
}
