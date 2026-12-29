import RawLabKit
import RawLabNative
import RawLabNativeTypes
import Foundation
import PhotosUI
import SwiftUI

extension RawEditorViewModel {
    var adjustmentAnalogAvailable: Bool { Self.analogAvailabilityOverride ?? AnalogBridge.isAvailable }
    static var analogAvailabilityOverride: Bool?

    func adjustmentTransferFields(for settings: RawSettings) -> Set<AdjustmentTransferField> {
        settings.isHDREditing ? AdjustmentTransferField.hdrTransferFields(cameraRAW: sourceSupportsCameraHDR && !sourceIsProRAW)
            : AdjustmentTransferField.legacyFields(analogAvailable: adjustmentAnalogAvailable)
    }

    struct LookAvailabilitySnapshot {
        let availableLookIDs: Set<String>
        let builtinLookIDs: [String: String]

        static func capture(lutMap: [String: LUTReference]) -> LookAvailabilitySnapshot {
            let fileManager = FileManager.default
            let available = lutMap.values.filter { fileManager.isReadableFile(atPath: $0.sourceURL.path) }
            let builtins = Dictionary(
                available.filter { !$0.isCustom }.map { ($0.sourceURL.lastPathComponent, $0.id) },
                uniquingKeysWith: { first, _ in first }
            )
            let recipes = MasterRecipe.allRecipes.filter {
                if let url = $0.lutURL() { return fileManager.isReadableFile(atPath: url.path) }
                return $0.isLookAvailable()
            }
            let lookIDs = Set(available.map { $0.isCustom ? $0.id : "builtin:\($0.sourceURL.lastPathComponent)" })
                .union(recipes.map { "recipe:\($0.id)" })
            return LookAvailabilitySnapshot(availableLookIDs: lookIDs, builtinLookIDs: builtins)
        }
    }

    private static func payloadNeedsRawWhiteBalance(_ payload: AdjustmentTransferPayload) -> Bool {
        if payload.source.recipe != nil {
            return true
        }
        if let look = payload[.look]?.object, look["kind"]?.string == "recipe" {
            return true
        }
        let wbSelected = payload.fields.intersection(AdjustmentTransferField.whiteBalanceFields)
        return !wbSelected.isEmpty && payload.source.isRaw
    }

    func adjustmentContext(identifier: String, isRaw: Bool,
                           whiteBalance: Sony2FujiProcessor.RawWhiteBalance? = nil,
                           looks: LookAvailabilitySnapshot? = nil) -> IOSAdjustmentTransferContext {
        let lookSnapshot = looks ?? LookAvailabilitySnapshot.capture(lutMap: lutMap)
        return IOSAdjustmentTransferContext(identifier: identifier, isRaw: isRaw,
            sourceIsHDR:identifier==sourceIdentity?.key && sourceIsHDR,
            sourceSupportsCameraHDR: identifier == sourceIdentity?.key && sourceSupportsCameraHDR,
            sourceIsBayerHDR: identifier == sourceIdentity?.key && sourceSupportsCameraHDR && !sourceIsProRAW,
            sourceIsX3f: identifier == sourceIdentity?.key && sourceIsX3f,
            availableLookIDs: lookSnapshot.availableLookIDs,
            builtinLookIDs: lookSnapshot.builtinLookIDs,
            cameraTemperature: whiteBalance?.isCalibrated == true ? whiteBalance?.temperature : nil,
            cameraTint: whiteBalance?.isCalibrated == true ? whiteBalance?.tint : nil,
            analogAvailable: adjustmentAnalogAvailable,
            defaultCaptureSharpening: defaultCaptureSharpening,
            defaultWaveletDenoise: identifier == sourceIdentity?.key ? defaultWaveletDenoise : WaveletDenoiseSettings.initialForNewPhoto(isRaw: isRaw, isX3f: false, isHDREditing: false))
    }

    func missingLookTransferIdentifier(for settings: RawSettings) -> String {
        if settings.isHDREditing {
            return settings.hdr?.lookSettings.name ?? "HDR LUT"
        }
        if let recipeID = settings.masterRecipeID {
            return "recipe:\(recipeID)"
        }
        return settings.lutID ?? "look"
    }

    func copyAdjustments(scope: AdjustmentTransferScope, settings: RawSettings) throws {
        guard isLookAvailable(for: settings) else {
            throw AdjustmentTransferError.missingLook(missingLookTransferIdentifier(for: settings))
        }
        guard let source = editorEditSource, let session = adjustmentSession,
              adjustmentTargetIsCurrent(source.identity.key) else { throw AdjustmentTransferError.draftRequiresPreflight }
        var context = adjustmentContext(identifier: source.identity.key, isRaw: sourceKind == .raw, whiteBalance: rawWhiteBalance)
        context.hasUncommittedDraft = hasAdjustmentDraft
        try adjustmentSourceValidator?()
        try session.copy(scope: scope, snapshot: currentEditState(settings: settings), context: context)
        adjustmentClipboardSourceName = sourceDisplayName ?? source.file.displayName
        adjustmentHistoryRevision = UUID()
    }

    var currentAdjustmentPhoto: IOSAdjustmentPhoto? {
        guard let identity = sourceIdentity, let file = sourceFile, let kind = sourceKind else { return nil }
        return .init(identity: identity, displayName: sourceDisplayName ?? file.displayName, file: file, isRaw: kind == .raw)
    }

    func prepareAdjustmentPaste(_ payload: AdjustmentTransferPayload, photos: [IOSAdjustmentPhoto],
                                action: IOSAdjustmentHistoryTransaction.Action = .paste,
                                completion: @escaping (Result<IOSPreparedAdjustmentTransfer, Error>) -> Void) {
        guard let session = adjustmentSession else { completion(.failure(EditPersistenceError.corruptStore)); return }
        let generation = UUID()
        adjustmentPreparationID = generation
        adjustmentPreparing = true
        let activeSource = editorEditSource, source = sourceRevision
        let lutSnapshot = lutMap
        let activeKey = sourceIdentity?.key
        let analogAvailable = adjustmentAnalogAvailable
        let activeSourceIsHDR = sourceIsHDR
        let activeSupportsCameraHDR = sourceSupportsCameraHDR
        let activeIsBayerHDR = sourceSupportsCameraHDR && !sourceIsProRAW
        let openCaptureSharpeningDefaults = CaptureSharpeningDefaults.load()
        let validateCurrent: (String) -> Bool = { [weak self] key in
            let check = {
                guard let self else { return false }
                return self.adjustmentPreparationID == generation && self.sourceRevision == source && self.adjustmentTargetIsCurrent(key) &&
                    (self.sourceIdentity?.key != key || self.editorEditSource == activeSource)
            }
            return Thread.isMainThread ? check() : DispatchQueue.main.sync(execute: check)
        }
        adjustmentQueue.async {
            let result = Result<IOSPreparedAdjustmentTransfer, Error> {
                let lookSnapshot = LookAvailabilitySnapshot.capture(lutMap: lutSnapshot)
                let effectivePayload = payload.source.isHDR ? try HDRAdjustmentTransfer.legacyPayload(payload) : payload
                let payloadNeedsWB = Self.payloadNeedsRawWhiteBalance(effectivePayload)
                let processor = Sony2FujiProcessor()
                let targets = photos.map { photo -> IOSAdjustmentTransferTarget in
                    var context = IOSAdjustmentTransferContext(
                        identifier: photo.id,
                        isRaw: photo.isRaw,
                        sourceIsHDR: photo.id == activeKey && activeSourceIsHDR,
                        sourceSupportsCameraHDR: photo.id == activeKey && activeSupportsCameraHDR,
                        sourceIsBayerHDR: photo.id == activeKey && activeIsBayerHDR,
                        availableLookIDs: lookSnapshot.availableLookIDs,
                        builtinLookIDs: lookSnapshot.builtinLookIDs,
                        analogAvailable: analogAvailable
                    )
                    var validation: (() throws -> Void)?
                    var defaults = RawSettings.default
                    var isX3fTarget = false
                    do {
                        if let error = photo.error { throw error }
                        guard let file = photo.file else { throw CocoaError(.fileReadNoSuchFile) }
                        let original = try Self.adjustmentSourceValidation(file)
                        validation = { try photo.validateSource?(); try original() }
                        try validation?()
                        isX3fTarget = photo.isX3f
                        context.sourceIsX3f = isX3fTarget
                        let storedTargetState = try self.editPersistence?.readState(for: photo.identity, isX3f: isX3fTarget).state
                        defaults = try storedTargetState?.settings ??
                            file.withReadAccess { try processor.defaultSettings(for: $0, isRaw: photo.isRaw, captureSharpeningDefaults: openCaptureSharpeningDefaults) }
                        context.defaultCaptureSharpening = Self.openedCaptureSharpeningDefault(
                            isRaw: photo.isRaw,
                            isX3f: isX3fTarget,
                            hasSavedEdit: storedTargetState != nil,
                            settings: defaults,
                            defaults: openCaptureSharpeningDefaults
                        )
                        context.defaultWaveletDenoise = Self.openedWaveletDenoiseDefault(
                            isRaw: photo.isRaw,
                            isX3f: isX3fTarget,
                            hasSavedEdit: storedTargetState != nil,
                            settings: defaults
                        )
                        if photo.isRaw {
                            let saved = defaults
                            let rawHDR = try file.withReadAccess {
                                try HDRSourceInfo.probeRAW($0, processing: saved.processing.core)
                            }
                            context.sourceSupportsCameraHDR = rawHDR != nil
                            context.sourceIsBayerHDR = rawHDR?.isCameraRAW == true
                            if saved.isHDREditing {
                                guard let rawHDR else { throw HDRSettings.ModeError.unsupportedSource }
                                try rawHDR.validateEditDecodeVersion(saved.proRAWDecodeVersion)
                                if rawHDR.isCameraRAW {
                                    context.validateHDRCameraRequest = { candidate in
                                        guard let hdr = candidate.hdr else { throw HDRNativeError.invalidSettings }
                                        _ = try file.withReadAccess {
                                            try processor.processHDR(url: $0, settings: hdr, previewLongEdge: 128,
                                                processing: candidate.processing, rawDetail: candidate.rawDetail, captureSharpening: candidate.captureSharpening)
                                        }
                                    }
                                }
                            } else {
                                try file.withReadAccess {
                                    try processor.validateRawFileForTransfer(url: $0, x3fMode: saved.x3fMode)
                                }
                                if payloadNeedsWB || saved.masterRecipeID != nil {
                                    if let wb = try file.withReadAccess({
                                        try processor.resolveRawWhiteBalanceForTransfer(url: $0, settings: saved)
                                    }), wb.isCalibrated {
                                        context.cameraTemperature = wb.temperature
                                        context.cameraTint = wb.tint
                                    }
                                }
                                context.validateLensRequest = { lens in
                                    try file.withReadAccess {
                                        try processor.validateLensForTransfer(url: $0, isRaw: true, x3fMode: saved.x3fMode, lens: lens)
                                    }
                                }
                            }
                        } else {
                            context.sourceIsHDR = try file.withReadAccess { try HDRSourceInfo.probe($0) != nil }
                            if !context.sourceIsHDR {
                                try file.withReadAccess { try processor.validateDisplayImage(url: $0) }
                                context.validateLensRequest = { lens in
                                    try file.withReadAccess {
                                        try processor.validateLensForTransfer(url: $0, isRaw: false, x3fMode: .normal, lens: lens)
                                    }
                                }
                            }
                        }
                    } catch { validation = { throw error } }
                    return IOSAdjustmentTransferTarget(identity: photo.identity, displayName: photo.displayName,
                        defaultState: PhotoEditState(settings:defaults), context: context,
                        isCurrent: { validateCurrent(photo.id) }, validateSource: validation, isX3f: isX3fTarget)
                }
                return try session.prepare(payload: effectivePayload, targets: targets, action: action)
            }
            self.resultDelivery {
                guard self.adjustmentPreparationID == generation else { return }
                self.adjustmentPreparing = false
                completion(result)
            }
        }
    }

    func cancelAdjustmentPreparation() {
        adjustmentPreparationID = UUID()
        adjustmentPreparing = false
    }

    func applyAdjustmentPaste(_ operation: IOSPreparedAdjustmentTransfer, skipping: Set<String>) -> [IOSAdjustmentTransferOutcome] {
        let results = adjustmentSession?.apply(operation, skipping: skipping) ?? []
        acceptAdjustmentOutcomes(results)
        transferResultNotices = operation.effectiveNotices(results).map { L10n.text($0.promptKey) }
        if operation.action == .synchronize {
            batchSelection.selection.recordSynchronization(operation.id, changed: results.contains { $0.status == .applied })
        }
        return results
    }

    func photoIdentity(for source: PhotoImportSource, from item: PhotosPickerItem) async throws -> PhotoIdentity {
        let identity = try PhotoIdentity.fallback(for: source.url, resourceIdentifier: item.itemIdentifier)
        guard !source.isRaw, let store = editPersistence else { return identity }
        return await store.resolvingLegacyContent(for: identity) {
            guard let legacy = try? await PhotoImportFile.loadSource(using: {
                guard let image = try await item.loadTransferable(type: ImagePhotoFile.self) else {
                    throw PhotoImportError.loadFailed
                }
                return image.source
            }) else { return nil }
            defer { PhotoImportFile.release(legacy.url) }
            return try? PhotoIdentity.fallback(for: legacy.url).contentIdentifier
        }
    }

    func loadAdjustmentPhoto(from item: PhotosPickerItem, workflow: String) async throws -> IOSAdjustmentPhoto {
        return try await loadAdjustmentPhoto(stage: "readPhotoLibrary",
                                             context: ["workflow": workflow, "entryPoint": "photos"],
                                             resolveIdentity: { source in
            try await self.photoIdentity(for: source, from: item)
        }) {
            try await PhotoImportFile.load(from: item)
        }
    }

    func loadAdjustmentPhoto(fromFile url: URL, workflow: String) async throws -> IOSAdjustmentPhoto {
        var context = ["workflow": workflow, "entryPoint": "files"]
        context["extension"] = ErrorDiagnostics.fileNameExtension(url)
        return try await loadAdjustmentPhoto(stage: "retainPickerSource", context: context) {
            try await PhotoImportFile.load(fromFile: url)
        }
    }

    private func loadAdjustmentPhoto(stage sourceStage: String, context sourceContext: [String: String],
                                     resolveIdentity: ((PhotoImportSource) async throws -> PhotoIdentity)? = nil,
                                     loadSource: () async throws -> PhotoImportSource) async throws -> IOSAdjustmentPhoto {
        var stage = sourceStage
        var context = sourceContext
        do {
            let source = try await loadSource()
            defer { PhotoImportFile.release(source.url) }
            context["sourceKind"] = source.isRaw ? "raw" : "raster"
            context["extension"] = context["extension"] ?? ErrorDiagnostics.fileNameExtension(source.url)
            stage = "prepareTarget"
            let identity = try await resolveIdentity?(source)
            return try await retainAdjustmentPhoto(source, identity: identity)
        } catch {
            if !Task.isCancelled {
                ErrorDiagnostics.log(error, operation: .adjustment, stage: stage, context: context)
            }
            throw error
        }
    }

    private func retainAdjustmentPhoto(_ source: PhotoImportSource, identity: PhotoIdentity?) async throws -> IOSAdjustmentPhoto {
        try await withCheckedThrowingContinuation { continuation in
            adjustmentQueue.async {
                do {
                    let resolved = try identity ?? PhotoIdentity.fallback(for: source.url)
                    let file = try PhotoSourceFile.copy(source.url)
                    continuation.resume(returning: .init(identity: resolved, displayName: source.displayName, file: file, isRaw: source.isRaw))
                } catch { continuation.resume(throwing: error) }
            }
        }
    }
}
