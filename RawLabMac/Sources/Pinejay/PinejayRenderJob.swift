import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes

/// 渲染一张要传回松鸦的成品图所需的全部输入，在主线程取好后交给后台。
struct PinejayRenderRequest {
    let original: URL
    let state: PhotoEditState
    let store: MacEditPersistence
    let films: [Film]
    let gpuMode: sony2fuji_gpu_mode
    let longEdge: Int?
    let output: URL
}

enum PinejayRenderJob {
    static let jpegQuality = 92
    static let previewLongEdge = 2048

    /// 走批量导出同一套取设置、查资源、渲染和写拍摄信息的代码，画面和用户自己导出的 JPEG 一致。
    static func render(_ request: PinejayRenderRequest, cancellation: AIPreparation) throws {
        let photo = try MacCollectionPhoto(request.original)
        // 要渲染的是松鸦上那一版编辑，不是本机编辑库里此刻的内容，所以把它当作“当前照片”的记录交进去
        let snapshot = try MacCollectionExportPreparation(
            selection: [photo.id], photos: [photo.id: photo], drafts: [],
            activeFile: photo.url, activeRecord: MacPhotoEditRecord(identity: photo.original, state: request.state),
            activeRevision: UUID(), activeAIBusy: false, store: request.store, films: request.films,
            skipped: [], format: .jpeg, longEdge: request.longEdge,
            directory: request.output.deletingLastPathComponent()
        ).snapshot(photo)
        // 强制显卡模式下 HDR 不能渲染，改成自动
        let forcedHDR = snapshot.settings.isHDREditing && request.gpuMode == SONY2FUJI_GPU_FORCE
        let engine = try RenderEngine(gpuMode: forcedHDR ? SONY2FUJI_GPU_AUTO : request.gpuMode)
        // 公用的 HDR 缓存会被最终渲染清空，正开着的 HDR 照片就得重新解码，所以用自己的一份
        engine.hdrSources = HDRSourceCache()
        if snapshot.settings.activeAIDenoise {
            try engine.prepareAI(photo.url, settings: snapshot.settings, progress: cancellation)
        }
        _ = try engine.render(
            photo.url, settings: snapshot.settings, lut: snapshot.look, edge: nil, output: request.output,
            exportLongEdge: request.longEdge, exportFormat: .jpeg, jpegQuality: jpegQuality,
            includeLocation: true, shouldCancel: { cancellation.isCancelled }
        )
    }
}
