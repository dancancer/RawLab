import RawLabKit
import Photos
import PhotosUI
import SwiftUI
import UIKit

extension BatchOutputFormat {
    static func available(isHDR: Bool) -> [BatchOutputFormat] {
        let sdr: [BatchOutputFormat] = [.jpeg, .png, .tiff, .renderedDNG]
        guard isHDR else { return sdr }
        return [.jpeg, .png, .hdrJPEG] + (HDRImage.heifExportAvailable ? [.hdrHEIF] : []) + [.renderedDNG]
    }

    var hdrPhotoFormat: Sony2FujiProcessor.HDRPhotoFormat? {
        switch self {
        case .jpeg: return .sdrJPEG
        case .png: return .sdrPNG
        case .tiff: return .sdrTIFF
        case .hdrJPEG: return .hdrJPEG
        case .hdrHEIF: return .hdrHEIF
        case .renderedDNG: return nil
        }
    }

    func validateHDRHEIF() throws {
        guard self == .hdrHEIF else { return }
        guard HDRImage.heifExportAvailable else {
            throw BatchExportError.target(L10n.text("不支持此 HDR 格式或颜色描述。"))
        }
    }
}

final class IOSHDRBatchPreparation {
    private let source: BatchSourceSnapshot
    let store: EditPersistence?
    private let looks: [String:URL]
    init(source: BatchSourceSnapshot,editor: RawEditorViewModel) {
        self.source=source; store=editor.editPersistence
        looks=editor.lutMap.mapValues(\.sourceURL)
    }
    func prepare(_ target: BatchTarget,ordinal: Int,format: BatchOutputFormat,longEdge: Int?,
                 outputSharpening: OutputSharpening = .off,
                 tiffCompression: TiffCompression = .deflate,
                 exportColorSpace: ExportColorSpace = .sRGB,
                 jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                 includeLocation: Bool = false,
                 includeSerialNumbers: Bool = false) throws -> BatchFrozenSettings {
        guard let store else { throw EditPersistenceError.corruptStore }
        let record=try store.readState(for:target.identity, isX3f: target.isX3f)
        let info=try HDRSourceInfo.probe(target.sourceURL)
        let previous=try record.state ?? PhotoEditState(settings:RawSettings.sourceDefaults(
            for:target.sourceURL,isRaw:target.sourceKind == .raw,sourceIsHDR:info != nil,
            x3fDefaultMode:{ try Sony2FujiProcessor().x3fDefaultMode(for:$0) }))
        let rawInfo = target.sourceKind == .raw && previous.settings.isHDREditing
            ? try HDRSourceInfo.probeRAW(target.sourceURL, processing: previous.settings.processing.core) : nil
        if previous.settings.isHDREditing {
            guard let sourceInfo = info ?? rawInfo else { throw HDRSettings.ModeError.unsupportedSource }
            try sourceInfo.validateEditDecodeVersion(previous.settings.proRAWDecodeVersion)
        }
        let payload=try HDRAdjustmentTransfer.batchPayload(settings:source.settings.hdr!,identifier:source.identity.key,
            processingVersion:source.settings.processing.version,targetIsHDR:previous.settings.isHDREditing)
        let context=IOSAdjustmentTransferContext(identifier:target.id,isRaw:target.sourceKind == .raw,
            sourceIsHDR:info != nil, sourceSupportsCameraHDR: rawInfo != nil, sourceIsBayerHDR: rawInfo?.isCameraRAW == true, sourceIsX3f: target.isX3f)
        let prepared=try IOSAdjustmentTransfer.prepare(payload:payload,target:previous,context:context)
        let settings=prepared.settings
        if format.requiresHDR && !settings.isHDREditing {
            throw BatchExportError.target(format.hdrRequiredMessage)
        }
        if format == .tiff && settings.isHDREditing {
            throw BatchExportError.target(L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。"))
        }
        try format.validateHDRHEIF()
        let look: URL?
        if settings.isHDREditing { look=nil }
        else if let recipe=settings.masterRecipeID { look=MasterRecipe.recipe(for:recipe)?.lutURL(forSettingsVersion: settings.recipeSettingsVersion) }
        else if let id=settings.lutID,id.hasPrefix("recipe-lut:") { look=MasterRecipe.recipe(for:String(id.dropFirst("recipe-lut:".count)))?.legacyLutURL() }
        else { look=settings.lutID.flatMap { looks[$0] } }
        guard !settings.requiresLUTFile || look != nil else { throw BatchExportError.target(L10n.text("目标所需的外观不可用，请先导入外观。")) }
        let hash=try PhotoIdentity.cachedFallback(for:target.sourceURL).contentIdentifier!
        return BatchFrozenSettings(ordinal:ordinal,settings:settings,inputSHA256:hash,lookURL:look,
            lookSHA256:try look.flatMap { try PhotoIdentity.cachedFallback(for:$0).contentIdentifier },
            lookName:settings.isHDREditing ? "HDR" : settings.masterRecipe?.name,outputFormat:format,longEdge:longEdge,
            outputSharpening:format == .renderedDNG || outputSharpening == .off ? nil : outputSharpening,
            tiffCompression: format == .tiff && tiffCompression != .deflate ? tiffCompression : nil,
            exportColorSpace: (!settings.isHDREditing && format.supportsExportColorSpace && exportColorSpace != .sRGB) ? exportColorSpace : nil,
            jpegQuality: format.supportsJpegQuality ? ExportJPEGQuality.clamped(jpegQuality) : nil,
            includeLocation: (format != .renderedDNG && includeLocation) ? true : nil,
            includeSerialNumbers: (format != .renderedDNG && includeSerialNumbers) ? true : nil)
    }
}

enum BatchExportRenderPayload {
    case encodedData(Data)
    case developedBuffer(result: Sony2FujiProcessor.ProcessResult, sourceURL: URL, isRaw: Bool, exportColorSpace: ExportColorSpace = .sRGB, jpegQuality: Int = ExportJPEGQuality.defaultQuality, includeLocation: Bool = false, includeSerialNumbers: Bool = false)
}

extension BatchExportModel {
    func renderDevelopPayload(
        target: BatchTarget,
        settings: RawSettings,
        look: URL?,
        longEdge: Int?,
        format: BatchOutputFormat = .jpeg,
        outputSharpening: OutputSharpening = .off,
        tiffCompression: TiffCompression = .deflate,
        exportColorSpace: ExportColorSpace = .sRGB,
        jpegQuality: Int = ExportJPEGQuality.defaultQuality,
        includeLocation: Bool = false,
        includeSerialNumbers: Bool = false
    ) throws -> BatchExportRenderPayload {
        if settings.isHDREditing && format == .tiff {
            throw BatchExportError.target(L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。"))
        }
        guard let hdrFormat = format.hdrPhotoFormat else { throw CocoaError(.fileWriteUnsupportedScheme) }
        let effectiveJpegQuality = format.supportsJpegQuality ? ExportJPEGQuality.clamped(jpegQuality) : ExportJPEGQuality.defaultQuality
        return try autoreleasepool {
            let processor = Sony2FujiProcessor()
            if let hdr = settings.hdr, settings.isHDREditing {
                let output = FileManager.default.temporaryDirectory.appendingPathComponent("RawLab-batch-\(UUID().uuidString).\(format.suffix)")
                defer { try? FileManager.default.removeItem(at: output) }
                try processor.exportHDR(url: target.sourceURL, settings: hdr, output: output, longEdge: longEdge,
                    outputSharpening: outputSharpening,
                    processing: settings.processing, rawDetail: settings.rawDetail, captureSharpening: settings.captureSharpening, proRAWDecodeVersion: settings.proRAWDecodeVersion, format: hdrFormat,
                    jpegQuality: effectiveJpegQuality,
                    includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers,
                    cancelled: { self.isCancellationRequested })
                return .encodedData(try Data(contentsOf: output))
            }
            guard !format.requiresHDR else { throw BatchExportError.target(format.hdrRequiredMessage) }
            let effectiveCompression: TiffCompression = format == .tiff ? tiffCompression : .deflate
            let effectiveColorSpace: ExportColorSpace = format.supportsExportColorSpace ? exportColorSpace : .sRGB
            let result: Sony2FujiProcessor.ProcessResult
            if target.sourceKind == .raw {
                if format == .tiff {
                    let output = FileManager.default.temporaryDirectory.appendingPathComponent("RawLab-batch-\(UUID().uuidString).tif")
                    defer { try? FileManager.default.removeItem(at: output) }
                    try processor.developOnceMemoryIsBack(target.sourceURL, cancelled: { self.isCancellationRequested }) {
                        try? FileManager.default.removeItem(at: output)
                        try processor.exportTIFF(url: target.sourceURL, settings: settings, lutURL: look,
                                                 outputURL: output, exportLongEdge: longEdge,
                                                 outputSharpening: outputSharpening,
                                                 tiffCompression: effectiveCompression,
                                                 exportColorSpace: effectiveColorSpace,
                                                 includeLocation: includeLocation,
                                                 includeSerialNumbers: includeSerialNumbers,
                                                 cancelled: { self.isCancellationRequested })
                    }
                    if self.isCancellationRequested { throw CancellationError() }
                    return .encodedData(try Data(contentsOf: output))
                }
                if format == .png {
                    let output = FileManager.default.temporaryDirectory.appendingPathComponent("RawLab-batch-\(UUID().uuidString).png")
                    defer { try? FileManager.default.removeItem(at: output) }
                    try processor.developOnceMemoryIsBack(target.sourceURL, cancelled: { self.isCancellationRequested }) {
                        try? FileManager.default.removeItem(at: output)
                        try processor.exportPNG(url: target.sourceURL, settings: settings, lutURL: look,
                                                outputURL: output, exportLongEdge: longEdge,
                                                outputSharpening: outputSharpening,
                                                exportColorSpace: effectiveColorSpace,
                                                includeLocation: includeLocation,
                                                includeSerialNumbers: includeSerialNumbers,
                                                cancelled: { self.isCancellationRequested })
                    }
                    if self.isCancellationRequested { throw CancellationError() }
                    return .encodedData(try Data(contentsOf: output))
                }
                result = try processor.developOnceMemoryIsBack(target.sourceURL, cancelled: { self.isCancellationRequested }) {
                    try processor.processRaw(url: target.sourceURL, settings: settings,
                                             previewLongEdge: nil, lutURL: look,
                                             exportLongEdge: longEdge,
                                             outputSharpening: outputSharpening,
                                             exportColorSpace: effectiveColorSpace,
                                             cancelled: { self.isCancellationRequested })
                }
                if self.isCancellationRequested { throw CancellationError() }
            } else {
                let raster = try processor.loadRasterBuffer(url: target.sourceURL)
                if format == .tiff {
                    let output = FileManager.default.temporaryDirectory.appendingPathComponent("RawLab-batch-\(UUID().uuidString).tif")
                    defer { try? FileManager.default.removeItem(at: output) }
                    try processor.exportTIFF(buffer: raster.buffer, settings: settings, lutURL: look,
                                             sourceURL: target.sourceURL, outputURL: output,
                                             exportLongEdge: longEdge, outputSharpening: outputSharpening,
                                             tiffCompression: effectiveCompression,
                                             exportColorSpace: effectiveColorSpace,
                                             includeLocation: includeLocation,
                                             includeSerialNumbers: includeSerialNumbers)
                    return .encodedData(try Data(contentsOf: output))
                }
                if format == .png {
                    let output = FileManager.default.temporaryDirectory.appendingPathComponent("RawLab-batch-\(UUID().uuidString).png")
                    defer { try? FileManager.default.removeItem(at: output) }
                    try processor.exportPNG(buffer: raster.buffer, settings: settings, lutURL: look,
                                            sourceURL: target.sourceURL, outputURL: output,
                                            exportLongEdge: longEdge, outputSharpening: outputSharpening,
                                            exportColorSpace: effectiveColorSpace,
                                            includeLocation: includeLocation,
                                            includeSerialNumbers: includeSerialNumbers)
                    return .encodedData(try Data(contentsOf: output))
                }
                let buffer = try processor.processBuffer(buffer: raster.buffer, settings: settings,
                                                         previewLongEdge: nil, lutURL: look,
                                                         exportLongEdge: longEdge,
                                                         outputSharpening: outputSharpening,
                                                         exportColorSpace: effectiveColorSpace)
                result = Sony2FujiProcessor.ProcessResult(buffer: buffer, orientation: .up, rawWhiteBalance: nil)
            }
            return .developedBuffer(
                result: result,
                sourceURL: target.sourceURL,
                isRaw: target.sourceKind == .raw,
                exportColorSpace: effectiveColorSpace,
                jpegQuality: effectiveJpegQuality,
                includeLocation: includeLocation,
                includeSerialNumbers: includeSerialNumbers
            )
        }
    }

    func encodeRenderPayload(_ payload: BatchExportRenderPayload) throws -> Data {
        switch payload {
        case .encodedData(let data):
            return data
        case .developedBuffer(let result, let sourceURL, let isRaw, let exportColorSpace, let jpegQuality, let includeLocation, let includeSerialNumbers):
            return try autoreleasepool {
                try Sony2FujiProcessor().makeJPEGData(
                    from: result.buffer,
                    sourceURL: sourceURL,
                    orientation: result.orientation,
                    quality: CGFloat(ExportJPEGQuality.clamped(jpegQuality)) / 100.0,
                    sourceIsRaw: isRaw,
                    exportColorSpace: exportColorSpace,
                    includeLocation: includeLocation,
                    includeSerialNumbers: includeSerialNumbers
                )
            }
        }
    }

    func render(target: BatchTarget, settings: RawSettings, look: URL?, longEdge: Int?,
                format: BatchOutputFormat = .jpeg, outputSharpening: OutputSharpening = .off,
                tiffCompression: TiffCompression = .deflate,
                exportColorSpace: ExportColorSpace = .sRGB,
                jpegQuality: Int = ExportJPEGQuality.defaultQuality,
                includeLocation: Bool = false,
                includeSerialNumbers: Bool = false) throws -> Data {
        let payload = try renderDevelopPayload(
            target: target,
            settings: settings,
            look: look,
            longEdge: longEdge,
            format: format,
            outputSharpening: outputSharpening,
            tiffCompression: tiffCompression,
            exportColorSpace: exportColorSpace,
            jpegQuality: jpegQuality,
            includeLocation: includeLocation,
            includeSerialNumbers: includeSerialNumbers
        )
        return try encodeRenderPayload(payload)
    }

    func renderDNG(target: BatchTarget, settings: RawSettings, look: URL?, longEdge: Int?, jobID: UUID) throws -> URL {
        return try autoreleasepool {
            let processor = Sony2FujiProcessor()
            let output = BatchFileOutputStore.temporaryURL(for: jobID, outputName: target.outputName)
            _ = try BatchFileOutputStore.directory(for: jobID)
            do {
                if let hdr=settings.hdr,settings.isHDREditing {
                    try processor.exportHDRDNG(url: target.sourceURL, settings: hdr, output: output,
                        longEdge: longEdge, processing: settings.processing, rawDetail: settings.rawDetail, captureSharpening: settings.captureSharpening,
                        proRAWDecodeVersion: settings.proRAWDecodeVersion,
                        cancelled: { self.isCancellationRequested })
                } else if target.sourceKind == .raw {
                    try processor.developOnceMemoryIsBack(target.sourceURL, cancelled: { self.isCancellationRequested }) {
                        try? FileManager.default.removeItem(at: output)
                        try processor.exportDNG(url: target.sourceURL, settings: settings, lutURL: look,
                                                outputURL: output, exportLongEdge: longEdge,
                                                cancelled: { self.isCancellationRequested })
                    }
                } else {
                    let raster = try processor.loadRasterBuffer(url: target.sourceURL)
                    try processor.exportDNG(buffer: raster.buffer, settings: settings, lutURL: look,
                                            outputURL: output, exportLongEdge: longEdge)
                }
                if self.isCancellationRequested { throw CancellationError() }
                return output
            } catch let error as Sony2FujiProcessor.ProcessorError {
                try? FileManager.default.removeItem(at: output)
                if case .outputIO = error {
                    throw BatchExportError.global(error.localizedDescription, underlying: error)
                }
                throw error
            } catch {
                try? FileManager.default.removeItem(at: output)
                throw error
            }
        }
    }

    func perform<T>(_ operation: @escaping () throws -> T) async throws -> T {
        try await withCheckedThrowingContinuation { continuation in
            queue.async { continuation.resume(with: Result { try operation() }) }
        }
    }

    func prepareTarget(_ source: PhotoImportSource, identity: PhotoIdentity, jobID: UUID,
                               journalStore: BatchJournalStore) async throws -> BatchTarget {
        let processing = job.source.settings.processing
        let captureSharpening = job.source.settings.captureSharpening
        let sourceX3fMode = job.source.settings.x3fMode
        let store = editPersistence
        return try await perform {
            let inputDirectory=try BatchInputStore.directory(for:jobID,root:journalStore.directory)
            let existing=Set(try FileManager.default.contentsOfDirectory(at:inputDirectory,includingPropertiesForKeys:nil))
            let owned = try BatchInputStore.copy(source.url, identity: identity, jobID: jobID,
                                                 root: journalStore.directory, displayName: source.displayName)
            var accepted=false
            defer { if !accepted && !existing.contains(owned) { try? FileManager.default.removeItem(at:owned) } }
            let processor = Sony2FujiProcessor()
            var neutral = RawSettings.default
            neutral.processing = processing
            neutral.captureSharpening = captureSharpening
            if source.isRaw, owned.pathExtension.lowercased() == "x3f" ||
                (source.displayName as NSString).pathExtension.lowercased() == "x3f" {
                neutral.selectX3fMode(try BatchExportJob.x3fModeResolver(
                    store: store,
                    x3fDefaultMode: { try processor.x3fDefaultMode(for: $0) }
                )(identity, owned))
            } else {
                neutral.x3fMode = sourceX3fMode
            }
            if source.isRaw {
                _ = try processor.processRaw(url: owned, settings: neutral,
                                             previewLongEdge: 160, lutURL: nil)
            } else {
                if try HDRSourceInfo.probe(owned) != nil {
                    _ = try processor.processHDR(url:owned,settings:HDRSettings(),previewLongEdge:160)
                } else {
                    let raster=try processor.loadRasterBuffer(url:owned)
                    _ = try processor.processBuffer(buffer:raster.buffer,settings:neutral,previewLongEdge:160,lutURL:nil)
                }
            }
            let target=BatchTarget(identity: identity, sourceURL: owned,
                               displayName: source.displayName,
                               sourceKind: source.isRaw ? .raw : .raster)
            if let preparation=self.hdrPreparation {
                _ = try preparation.prepare(target,ordinal:0,format:.jpeg,longEdge:nil)
            }
            accepted=true
            return target
        }
    }
}
