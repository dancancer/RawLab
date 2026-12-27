import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes

/// 渲染一张松鸦照片成片所需的输入（回传成品图与按相册批量导出共用）。
struct PinejayRenderRequest {
    let original: URL
    let state: PhotoEditState
    let store: MacEditPersistence
    let films: [Film]
    let gpuMode: sony2fuji_gpu_mode
    let longEdge: Int?
    let output: URL
    /// `true` 表示未修过，忽略 `state` 按 RawLab 默认效果渲染。
    var usesDefaultSettings: Bool = false
    var exportFormat: ExportFormat = .jpeg
    var jpegQuality: Int = PinejayRenderJob.jpegQuality
    var exportColorSpace: ExportColorSpace = .sRGB
    var outputSharpening: OutputSharpening = .off
    var tiffCompression: TiffCompression = .deflate
    var includeLocation: Bool = true
    var includeSerialNumbers: Bool = false
    var adaptiveJPEG: Bool = false
    var stageOutput: Bool = true
}

struct PinejayRenderOutcome: Equatable, Sendable {
    let lookName: String
    let actualFormat: ExportFormat
}

enum PinejayRenderJobError: Error, LocalizedError, Equatable, Sendable {
    case missingLook(name: String)

    var errorDescription: String? {
        L10n.format("本机没有外观文件“%@”。", name)
    }

    var name: String {
        switch self {
        case .missingLook(let name): return name
        }
    }
}

enum PinejayRenderJob {
    static let jpegQuality = 92
    static let previewLongEdge = 2048

    /// 走批量导出同一套取设置、查资源、渲染和写拍摄信息的代码，画面和用户自己导出的一致。
    /// 保持原签名不变，供回传成品图直接调用。
    static func render(_ request: PinejayRenderRequest, cancellation: AIPreparation) throws {
        _ = try renderDetailed(request, cancellation: cancellation)
    }

    /// 完整渲染入口，返回实际生效的外观名与输出格式，供按相册批量导出复用。
    static func renderDetailed(_ request: PinejayRenderRequest, cancellation: AIPreparation) throws -> PinejayRenderOutcome {
        let photo = try MacCollectionPhoto(request.original)
        let snapshot: MacCollectionExportReview.Snapshot
        let effectiveState: PhotoEditState? = request.usesDefaultSettings ? nil : request.state
        do {
            // 要渲染的是指定那一版编辑（或 nil 默认效果），不是本机编辑库里此刻的内容，所以把它当作“当前照片”的记录交进去
            snapshot = try MacCollectionExportPreparation(
                selection: [photo.id], photos: [photo.id: photo], drafts: [],
                activeFile: photo.url, activeRecord: MacPhotoEditRecord(identity: photo.original, state: effectiveState),
                activeRevision: UUID(), activeAIBusy: false, store: request.store, films: request.films,
                skipped: [], format: request.exportFormat, longEdge: request.longEdge,
                outputSharpening: request.outputSharpening,
                tiffCompression: request.tiffCompression,
                exportColorSpace: request.exportColorSpace,
                jpegQuality: request.jpegQuality,
                includeLocation: request.includeLocation,
                includeSerialNumbers: request.includeSerialNumbers,
                directory: request.output.deletingLastPathComponent(),
                adaptiveJPEG: request.adaptiveJPEG
            ).snapshot(photo)
        } catch BatchExportFailure.missingLook {
            throw PinejayRenderJobError.missingLook(name: missingLookDisplayName(from: effectiveState))
        } catch AdjustmentTransferError.missingLook(let name) {
            throw PinejayRenderJobError.missingLook(name: name)
        }

        let actualFormat: ExportFormat = request.adaptiveJPEG
            ? (snapshot.settings.isHDREditing ? .hdrJPEG : .jpeg)
            : request.exportFormat

        if actualFormat.requiresHDR && !snapshot.settings.isHDREditing {
            throw RenderError.failed(actualFormat.hdrRequiredMessage)
        }
        if actualFormat == .tiff && snapshot.settings.isHDREditing {
            throw RenderError.failed(L10n.text("HDR 模式暂不支持 16-bit TIFF 导出。"))
        }

        // 强制显卡模式下 HDR 不能渲染，改成自动
        let forcedHDR = snapshot.settings.isHDREditing && request.gpuMode == SONY2FUJI_GPU_FORCE
        let engine = try RenderEngine(gpuMode: forcedHDR ? SONY2FUJI_GPU_AUTO : request.gpuMode)
        // 公用的 HDR 缓存会被最终渲染清空，正开着的 HDR 照片就得重新解码，所以用自己的一份
        engine.hdrSources = HDRSourceCache()
        if snapshot.settings.activeAIDenoise {
            try engine.prepareAI(photo.url, settings: snapshot.settings, progress: cancellation)
        }
        let colorSpace: ExportColorSpace = (!snapshot.settings.isHDREditing && actualFormat.supportsExportColorSpace)
            ? request.exportColorSpace : .sRGB
        let sharpening: OutputSharpening = actualFormat == .renderedDNG ? .off : request.outputSharpening
        _ = try engine.render(
            photo.url, settings: snapshot.settings, lut: snapshot.look, edge: nil, output: request.output,
            stageOutput: request.stageOutput,
            exportLongEdge: request.longEdge, exportFormat: actualFormat,
            outputSharpening: sharpening,
            tiffCompression: request.tiffCompression,
            exportColorSpace: colorSpace,
            jpegQuality: ExportJPEGQuality.clamped(request.jpegQuality),
            includeLocation: actualFormat != .renderedDNG && request.includeLocation,
            includeSerialNumbers: actualFormat != .renderedDNG && request.includeSerialNumbers,
            shouldCancel: { cancellation.isCancelled }
        )
        return PinejayRenderOutcome(lookName: snapshot.lookName, actualFormat: actualFormat)
    }

    static func missingLookDisplayName(from state: PhotoEditState?) -> String {
        guard let state else { return L10n.text("未知外观") }
        if state.settings.isHDREditing, let hdrName = state.settings.hdr?.lookSettings.name, !hdrName.isEmpty {
            return hdrName
        }
        if let recipeID = state.settings.masterRecipeID, !recipeID.isEmpty {
            return MasterRecipe.recipe(for: recipeID)?.title ?? recipeID
        }
        if let filmID = state.filmID, !filmID.isEmpty {
            var stripped = filmID
            for prefix in ["builtin:", "custom:"] where stripped.hasPrefix(prefix) {
                stripped = String(stripped.dropFirst(prefix.count))
            }
            let name = URL(fileURLWithPath: stripped).lastPathComponent
            return name.isEmpty ? stripped : name
        }
        return L10n.text("未知外观")
    }
}
