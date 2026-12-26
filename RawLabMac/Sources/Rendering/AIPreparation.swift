import RawLabKit
import RawLabNative
import RawLabNativeTypes
import Foundation

/// 取消标记由锁保护，可以在发起方和渲染线程之间共用。
final class AIPreparation: @unchecked Sendable {
    private let lock = NSLock()
    private var cancelled = false
    let progress: (Int, UInt64, UInt64) -> Void
    init(progress: @escaping (Int, UInt64, UInt64) -> Void) { self.progress = progress }
    func cancel() { lock.lock(); cancelled = true; lock.unlock() }
    var isCancelled: Bool { lock.lock(); defer { lock.unlock() }; return cancelled }
    func report(phase: Int, completed: UInt64, total: UInt64) -> Int32 {
        guard !isCancelled else { return 0 }
        progress(phase, completed, total)
        return isCancelled ? 0 : 1
    }
}

extension RenderEngine {
    static func validateAIInput(_ url: URL, settings: Adjustments) throws {
        if settings.isHDREditing {
            guard hdrCameraAIAvailable,
                  isHDRCameraAICandidate(info: try HDRSourceInfo.probeRAW(url, processing: settings.processing.core), settings: settings) else {
                throw RenderError.aiFailed(L10n.text("此照片或构建尚不能使用 AI 降噪。"))
            }
            guard resolvedAIModelDirectory != nil else {
                throw RenderError.aiFailed(L10n.text(aiModelDownloadSupported ? "尚未下载 AI 降噪模型。" : "此构建未安装 AI 降噪模型。"))
            }
            return
        }
        guard !isRasterInput(url) else { throw RenderError.failed(L10n.text("AI 降噪仅支持 RAW 照片。")) }
        guard !isNormalX3f(url, settings: settings) else {
            throw RenderError.failed(L10n.text("此 X3F 显影模式不支持 AI 降噪。"))
        }
        guard aiAvailable else { throw RenderError.aiFailed(L10n.text("此构建未安装 AI 降噪模型。")) }
        guard aiHardwareAvailable else {
            throw RenderError.aiFailed(L10n.text("AI 降噪需要 Apple Silicon GPU 和 macOS 14.4 或更新版本。"))
        }
        guard resolvedAIModelDirectory != nil else {
            throw RenderError.aiFailed(L10n.text(aiModelDownloadSupported ? "尚未下载 AI 降噪模型。" : "此构建未安装 AI 降噪模型。"))
        }
    }

    static func isHDRCameraAICandidate(info: HDRSourceInfo?, settings: Adjustments) -> Bool {
        info?.supportsBayerDevelopment == true &&
            settings.hdr?.cameraDevelopmentSettings.fbddLevel == 0 && settings.hdr?.cameraDevelopmentSettings.cameraProfile == nil
    }

    func configureAI(enabled: Bool) throws {
        if enabled {
            if !Self.aiAvailable {
                throw RenderError.aiFailed(L10n.text("此构建未安装 AI 降噪模型。"))
            }
            if !Self.aiHardwareAvailable {
                throw RenderError.aiFailed(L10n.text("AI 降噪需要 Apple Silicon GPU 和 macOS 14.4 或更新版本。"))
            }
            if aiModelDirectory == nil {
                throw RenderError.aiFailed(L10n.text(Self.aiModelDownloadSupported ? "尚未下载 AI 降噪模型。" : "此构建未安装 AI 降噪模型。"))
            }
        }
        var config = sony2fuji_ai_denoise_config()
        config.version = SONY2FUJI_AI_DENOISE_CONFIG_VERSION
        config.struct_size = UInt32(MemoryLayout<sony2fuji_ai_denoise_config>.size)
        config.enabled = enabled ? 1 : 0
        config.backend = aiBackend
        let status = (aiModelDirectory?.path ?? "").withCString { model in
            aiCacheDirectory.path.withCString { cache in
                config.model_directory = model; config.cache_directory = cache
                return sony2fuji_session_set_ai_denoise(session, &config)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw aiError(status) }
    }

    func aiError(_ status: sony2fuji_status) -> RenderError {
        if status == SONY2FUJI_STATUS_CANCELLED { return .aiCancelled }
        let detail = String(cString: sony2fuji_session_get_ai_error(session))
        let message = detail.isEmpty ? String(cString: sony2fuji_status_message(status)) : detail
        if status == SONY2FUJI_STATUS_AI_NOT_READY {
            return .aiNotReady(L10n.text("请先完成此照片的 AI 降噪，再预览或导出。") + "\n" + message)
        }
        return .aiFailed(L10n.format("AI 降噪失败：%@", message))
    }

    func withHDRCameraAI<T>(_ url: URL, settings: Adjustments, info: HDRSourceInfo?,
                            operation: (String?) throws -> T) throws -> T {
        guard settings.hdrCameraAIEnabled else { return try operation(nil) }
        guard Self.hdrCameraAIAvailable, Self.isHDRCameraAICandidate(info: info, settings: settings) else {
            throw RenderError.aiFailed(L10n.text("此照片或构建尚不能使用 AI 降噪。"))
        }
        try applyProcessingOnly(settings.processing, aiDenoiseMode: settings.aiDenoiseMode)
        try configureAI(enabled: true)
        do { return try operation(HDRImage.cameraAIKey(url, session: session)) }
        catch let error as HDRNativeError where error.reason == UInt32(SONY2FUJI_HDR_REASON_CAMERA_AI) {
            throw aiError(error.status)
        }
    }

    func prepareAI(_ url: URL, settings: Adjustments, progress: AIPreparation) throws {
        guard !progress.isCancelled else { throw RenderError.aiCancelled }
        if settings.isHDREditing {
            guard Self.hdrCameraAIAvailable,
                  Self.isHDRCameraAICandidate(info: try HDRSourceInfo.probeRAW(url, processing: settings.processing.core), settings: settings) else {
                throw RenderError.aiFailed(L10n.text("此照片或构建尚不能使用 AI 降噪。"))
            }
            try applyProcessingOnly(settings.processing, aiDenoiseMode: settings.aiDenoiseMode)
            try configureAI(enabled: true)
            let context = Unmanaged.passUnretained(progress).toOpaque()
            _ = sony2fuji_session_set_cancellation_callback(session, { context in
                guard let context else { return 0 }
                return Unmanaged<AIPreparation>.fromOpaque(context).takeUnretainedValue().isCancelled ? 1 : 0
            }, context)
            defer { _ = sony2fuji_session_set_cancellation_callback(session, nil, nil) }
            let status = url.path.withCString { path in
                sony2fuji_hdr_prepare_camera_raw_ai(session, path, { context, phase, done, total in
                    guard let context else { return 0 }
                    return Unmanaged<AIPreparation>.fromOpaque(context).takeUnretainedValue()
                        .report(phase: Int(phase), completed: done, total: total)
                }, context, nil)
            }
            guard status == SONY2FUJI_STATUS_OK else { throw aiError(status) }
            guard !progress.isCancelled else { throw RenderError.aiCancelled }
            return
        }
        guard !Self.isRasterInput(url) else { throw RenderError.failed(L10n.text("AI 降噪仅支持 RAW 照片。")) }
        guard !Self.isNormalX3f(url, settings: settings) else {
            throw RenderError.failed(L10n.text("此 X3F 显影模式不支持 AI 降噪。"))
        }
        let editStateJSON = try encodeSessionState(settings, isRaster: false, lut: nil, includeDenoise: false)
        try configureAI(enabled: true)
        var options = sony2fuji_render_options_v1()
        options.version = UInt32(SONY2FUJI_RENDER_OPTIONS_V1_VERSION)
        options.struct_size = UInt32(MemoryLayout<sony2fuji_render_options_v1>.size)
        options.input_type = SONY2FUJI_INPUT_RAW
        options.intent = SONY2FUJI_INTENT_FINAL
        options.size_mode = SONY2FUJI_SIZE_NATIVE
        options.output_target = SONY2FUJI_TARGET_BUFFER
        options.output_format = SONY2FUJI_OUTPUT_RGBA8
        options.jpeg_quality = UInt32(ExportJPEGQuality.defaultQuality)
        let context = Unmanaged.passUnretained(progress).toOpaque()
        let status = url.path.withCString { path in
            options.input_path = path
            paramChannel.invalidate()
            return editStateJSON.withCString { json in
                sony2fuji_session_prepare_ai_json(session, &options, json, { context, phase, done, total in
                    guard let context else { return 0 }
                    return Unmanaged<AIPreparation>.fromOpaque(context).takeUnretainedValue()
                        .report(phase: Int(phase), completed: done, total: total)
                }, context)
            }
        }
        guard status == SONY2FUJI_STATUS_OK else { throw aiError(status) }
        guard !progress.isCancelled else { throw RenderError.aiCancelled }
    }
}
