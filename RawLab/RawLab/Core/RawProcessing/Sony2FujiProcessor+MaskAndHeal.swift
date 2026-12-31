import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes
import UIKit
import os

extension Sony2FujiProcessor {
    /// 识别主体和物体用的图，停在局部蒙版所用的坐标上。`developed`：会话里的 RAW 就是按这套设置解码的，不用再解一次。
    /// 内存不够时先等，等过还是不够才抛 `SubjectMaskFailure.outOfMemory`。
    func maskSpaceImage(url: URL, isRaw: Bool, settings: RawSettings, longEdge: Int, developed: Bool,
                        cancelled: @escaping () -> Bool) throws -> CGImage {
        if isRaw, !developed, let bytes = memoryToDevelop(url) {
            makeRoom(for: bytes, cancelled: cancelled)
        }
        do {
            return try renderMaskSpaceImage(url: url, isRaw: isRaw, settings: settings, longEdge: longEdge, cancelled: cancelled)
        } catch let error as ProcessorError where error.diagnosticStatus == SONY2FUJI_STATUS_OUT_OF_MEMORY {
            // 估得不准，或以为不用解码：放掉会话，等满时间，再试最后一次。
            makeRoom(for: .max, cancelled: cancelled)
        }
        do {
            return try renderMaskSpaceImage(url: url, isRaw: isRaw, settings: settings, longEdge: longEdge, cancelled: cancelled)
        } catch let error as ProcessorError where error.diagnosticStatus == SONY2FUJI_STATUS_OUT_OF_MEMORY {
            throw SubjectMaskFailure.outOfMemory
        }
    }

    /// 核心按剩余内存决定解不解码。每像素 42 字节：解码到最后一步时已经用掉约 23，那一步要求剩下的 65% 还放得下 12。
    /// 尺寸问核心：系统不认识的相机，ImageIO 给的是内嵌预览的尺寸。
    private func memoryToDevelop(_ url: URL) -> Int? {
        let size = url.path.withCString { rawlab_get_raw_dimensions($0) }
        return size.width > 0 && size.height > 0 ? Int(size.width) * Int(size.height) * 42 : nil
    }

    /// 核心说内存不够时，等内存回来再解最后一次；还是不够就照旧抛出核心的错误。
    /// 最多等 15 秒：在同一代系统的 Mac 上，看完一张大照片接着解 4500 万像素的，40 次里 13 次过了 6 秒内存才够，最久 12.2 秒。
    func developOnceMemoryIsBack<T>(_ url: URL, cancelled: () -> Bool, _ develop: () throws -> T) throws -> T {
        if cancelled() { throw CancellationError() }
        do {
            return try develop()
        } catch let error as ProcessorError where error.diagnosticStatus == SONY2FUJI_STATUS_OUT_OF_MEMORY {
            makeRoom(for: memoryToDevelop(url) ?? .max, seconds: 15, cancelled: cancelled)
            if cancelled() { throw CancellationError() }
            return try develop()
        }
    }

    /// 剩余内存不到 `bytes` 时，放掉会话里的 RAW 并等内存回来。刚释放的大块内存仍算在应用的占用里，系统过几秒才收回，
    /// 所以照片刚打开时看起来少了 1 GB 多；`malloc_zone_pressure_relief` 催不动它，只能等。
    func makeRoom(for bytes: Int, seconds: Double = 6, cancelled: () -> Bool) {
        func isShort() -> Bool {
            let free = os_proc_available_memory()
            return free > 0 && free < bytes  // 模拟器查不到，是 0
        }
        guard isShort() else { return }
        previewSession.release()
        let deadline = DispatchTime.now() + seconds
        while isShort(), !cancelled(), DispatchTime.now() < deadline { Thread.sleep(forTimeInterval: 0.05) }
    }

    private func renderMaskSpaceImage(url: URL, isRaw: Bool, settings: RawSettings, longEdge: Int,
                                      cancelled: @escaping () -> Bool) throws -> CGImage {
        var neutral = settings.subjectMaskInputSettings()
        // 手机端没有 AI 降噪，从别的设备带来的开关在这里关掉。
        neutral.aiDenoiseEnabled = false
        let edge = CGFloat(longEdge)
        let output: Buffer
        if isRaw {
            output = try processRaw(url: url, settings: neutral, previewLongEdge: edge, lutURL: nil,
                                    viewportPreview: true, includeLensInfo: false, cancelled: cancelled).buffer
        } else {
            output = try processBuffer(buffer: loadRasterBuffer(url: url, previewLongEdge: longEdge).buffer,
                                       settings: neutral, previewLongEdge: edge, lutURL: nil,
                                       viewportPreview: true, cancelled: cancelled)
        }
        guard let image = makeCGImage(from: output) else { throw SubjectMaskFailure.failed }
        return image
    }

    func renderMaskOverlay(
        url: URL?,
        buffer: Buffer?,
        settings: RawSettings,
        previewLongEdge: CGFloat,
        lutURL: URL?,
        layerIndex: Int32 = -1,
        layerID: String? = nil,
        opacity: Float = 0.55,
        cancelled: () -> Bool = { false }
    ) throws -> UIImage? {
        guard !settings.isHDREditing, !settings.localMaskSettings.isEmpty else { return nil }
        if cancelled() { throw CancellationError() }

        let inputType: sony2fuji_input_type
        let width: UInt32
        let height: UInt32
        if let url {
            _ = try url.checkResourceIsReachable()
            inputType = SONY2FUJI_INPUT_RAW
            width = 0
            height = 0
        } else if let buffer {
            inputType = semanticInputType(for: buffer)
            width = UInt32(buffer.width)
            height = UInt32(buffer.height)
        } else {
            return nil
        }

        let overlayOptions = MaskOverlayRenderOptions(
            layerIndex: layerIndex,
            layerID: layerID,
            opacity: opacity,
            tintR: 1.0,
            tintG: 0.15,
            tintB: 0.75,
            applyGeometry: true
        )

        return try withRawSessionChannel(reuse: url != nil, inputType: inputType) { session, paramChannel in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
                if isCancelled() { throw CancellationError() }
                try configureGPU(session)
                try configureDisplayLens(session, metadata: buffer?.sourceLensMetadata, settings: settings.lensSettings)
                let applyStatus: sony2fuji_status
                if settings.renderOpticalDiffusionSettings.enabled || settings.renderFilmEmulsionSettings.enabled {
                    paramChannel.invalidate()
                    let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: lutURL?.path)
                    applyStatus = editStateJSON.withCString { sony2fuji_apply_params_json(session, $0) }
                } else {
                    // JSON 有 1 MiB 上限，画了很多笔的蒙版会超出，超出后蒙版区域就不再更新。
                    let snapshot = try encodeSessionSnapshot(settings, inputType: inputType, lutPath: lutURL?.path)
                    applyStatus = paramChannel.apply(snapshot) { sony2fuji_apply_params_binary(session, $0, $1) }
                }
                guard applyStatus == SONY2FUJI_STATUS_OK else {
                    throw processingFailure(applyStatus, session: session)
                }

                var options = makeRenderOptions(
                    inputType: inputType,
                    width: width,
                    height: height,
                    previewLongEdge: previewLongEdge,
                    exportLongEdge: nil,
                    interactive: false,
                    viewportPreview: true
                )

                let result: MaskOverlayRenderResult
                if let url {
                    result = try url.path.withCString { pathPtr in
                        options.input_path = pathPtr
                        return try CoreMaskOverlayBackend.renderOverlay(
                            session: session,
                            renderOptions: options,
                            overlayOptions: overlayOptions
                        )
                    }
                } else if let buffer {
                    result = try buffer.data.withUnsafeBytes { bytes in
                        options.input_pixels = bytes.baseAddress
                        options.input_width = UInt32(buffer.width)
                        options.input_height = UInt32(buffer.height)
                        options.input_pixel_format = buffer.pixelFormat
                        options.input_color_space = SONY2FUJI_COLOR_SRGB
                        options.input_is_linear = 0
                        return try CoreMaskOverlayBackend.renderOverlay(
                            session: session,
                            renderOptions: options,
                            overlayOptions: overlayOptions
                        )
                    }
                } else {
                    return nil
                }

                if isCancelled() { throw CancellationError() }
                return UIImage(cgImage: result.image, scale: 1, orientation: .up)
            }
        }
    }

    func sampleStage4Range(
        url: URL?,
        buffer: Buffer?,
        settings: RawSettings,
        previewLongEdge: CGFloat,
        outputPoint: CGPoint
    ) throws -> Stage4RangeSample? {
        guard !settings.isHDREditing,
              outputPoint.x.isFinite, outputPoint.y.isFinite,
              (0.0...1.0).contains(outputPoint.x), (0.0...1.0).contains(outputPoint.y) else {
            return nil
        }

        let inputType: sony2fuji_input_type
        let width: UInt32
        let height: UInt32
        if let url {
            _ = try url.checkResourceIsReachable()
            inputType = SONY2FUJI_INPUT_RAW
            width = 0
            height = 0
        } else if let buffer {
            inputType = semanticInputType(for: buffer)
            width = UInt32(buffer.width)
            height = UInt32(buffer.height)
        } else {
            return nil
        }

        let (prepared, isRaster) = prepareSessionState(settings, inputType: inputType)
        return try withRawSession(reuse: url != nil, inputType: inputType) { session in
            try configureGPU(session)
            try configureDisplayLens(session, metadata: buffer?.sourceLensMetadata, settings: prepared.lensSettings)
            var options = makeRenderOptions(
                inputType: inputType,
                width: width,
                height: height,
                previewLongEdge: previewLongEdge,
                exportLongEdge: nil,
                interactive: false,
                viewportPreview: true
            )

            if let url {
                return try url.path.withCString { pathPtr in
                    options.input_path = pathPtr
                    return try CoreLocalMaskRangeSampler.sample(
                        session: session,
                        options: &options,
                        settings: prepared,
                        isRaster: isRaster,
                        includeDenoise: true,
                        sourceRevision: 1,
                        requestRevision: 1,
                        outputX: Double(outputPoint.x),
                        outputY: Double(outputPoint.y)
                    )
                }
            } else if let buffer {
                return try buffer.data.withUnsafeBytes { bytes in
                    options.input_pixels = bytes.baseAddress
                    options.input_width = UInt32(buffer.width)
                    options.input_height = UInt32(buffer.height)
                    options.input_pixel_format = buffer.pixelFormat
                    options.input_color_space = SONY2FUJI_COLOR_SRGB
                    options.input_is_linear = 0
                    return try CoreLocalMaskRangeSampler.sample(
                        session: session,
                        options: &options,
                        settings: prepared,
                        isRaster: isRaster,
                        includeDenoise: true,
                        sourceRevision: 1,
                        requestRevision: 1,
                        outputX: Double(outputPoint.x),
                        outputY: Double(outputPoint.y)
                    )
                }
            }
            return nil
        }
    }
}
