import CoreGraphics
import Foundation
import RawLabKit
import RawLabNative
import RawLabNativeTypes

struct AutoAdjustError: LocalizedError, Equatable, Sendable {
    let message: String
    var errorDescription: String? { message }
}

struct AutoAdjustEstimate: Equatable, Sendable {
    enum WhiteBalance: Equatable, Sendable {
        case unavailable
        case asShot(temperature: Double, tint: Double)
        case temperature(Double, tint: Double)
        case relative(temperature: Double, tint: Double)
    }

    let exposure: Double
    let whiteBalance: WhiteBalance
    let contrast: Double
    let highlights: Double
    let shadows: Double
    let blackPoint: Double
    let whitePoint: Double
    let vibrance: Double
}

extension Sony2FujiProcessor {
    /// 以原片为起点估算自动调整建议值，不渲染、不依赖当前滑杆或外观。
    /// - RAW 沿用现有自动曝光策略（`reuse: false`，先放掉预览会话再建临时会话），不多占第二份解码内存。
    /// - 栅格图一律走导出同一条全尺寸读图路径（仅在已有全尺寸全位深 `fullSizeBuffer` 时复用，绝不用预览小图）。
    func estimateAutoAdjust(
        url: URL?,
        isRaw: Bool,
        fullSizeBuffer: Buffer?,
        settings: RawSettings,
        scene: sony2fuji_auto_adjust_scene = SONY2FUJI_AUTO_ADJUST_SCENE_AUTO,
        cancelled: () -> Bool = { false }
    ) throws -> AutoAdjustEstimate {
        if cancelled() { throw CancellationError() }
        if settings.isHDREditing {
            throw AutoAdjustError(message: L10n.text("HDR 模式暂不支持自动调整。"))
        }
        if settings.processing.version < 3 {
            throw AutoAdjustError(message: L10n.text("自动调整仅支持处理版本 v3 及以上。"))
        }
        if isRaw, url?.pathExtension.lowercased() == "x3f", settings.x3fMode == .legacy {
            throw AutoAdjustError(message: L10n.text("伪红外模式暂不支持自动调整。"))
        }

        if isRaw {
            guard let url else {
                throw AutoAdjustError(message: L10n.format("无法自动调整：%@", statusMessage(SONY2FUJI_STATUS_INVALID_ARGUMENT)))
            }
            return try estimateAutoAdjustSession(
                url: url,
                buffer: nil,
                inputType: SONY2FUJI_INPUT_RAW,
                settings: settings,
                scene: scene,
                cancelled: cancelled
            )
        }

        return try autoreleasepool {
            let sourceBuffer: Buffer
            if let full = fullSizeBuffer, !full.isProxy, full.hasFullBitDepth {
                sourceBuffer = full
            } else if let url {
                sourceBuffer = try loadRasterBuffer(url: url).buffer
            } else {
                throw ProcessorError.rasterDecodeFailed
            }
            if cancelled() { throw CancellationError() }
            return try estimateAutoAdjustSession(
                url: url,
                buffer: sourceBuffer,
                inputType: semanticInputType(for: sourceBuffer),
                settings: settings,
                scene: scene,
                cancelled: cancelled
            )
        }
    }

    private func estimateAutoAdjustSession(
        url: URL?,
        buffer: Buffer?,
        inputType: sony2fuji_input_type,
        settings: RawSettings,
        scene: sony2fuji_auto_adjust_scene,
        cancelled: () -> Bool
    ) throws -> AutoAdjustEstimate {
        try withRawSession(reuse: false, inputType: inputType) { session in
            try withSessionCancellation(session, cancelled: cancelled) { isCancelled in
                if isCancelled() { throw CancellationError() }
                try configureGPU(session)
                try configureDisplayLens(session, metadata: buffer?.sourceLensMetadata, settings: settings.lensSettings)
                let editStateJSON = try encodeSessionState(settings, inputType: inputType, lutPath: nil)
                var options = makeRenderOptions(inputType: inputType)
                if let buffer {
                    options.input_width = UInt32(buffer.width)
                    options.input_height = UInt32(buffer.height)
                    options.input_pixel_format = buffer.pixelFormat
                    options.input_color_space = SONY2FUJI_COLOR_SRGB
                    options.input_is_linear = 0
                }
                var result = sony2fuji_auto_adjust_result_v1()
                result.version = SONY2FUJI_AUTO_ADJUST_RESULT_VERSION
                result.struct_size = UInt32(MemoryLayout<sony2fuji_auto_adjust_result_v1>.size)

                let status: sony2fuji_status
                if let buffer {
                    status = buffer.data.withUnsafeBytes { bytes in
                        options.input_pixels = bytes.baseAddress
                        if let url {
                            return url.path.withCString { path in
                                options.input_path = path
                                return editStateJSON.withCString { json in
                                    sony2fuji_session_estimate_auto_adjust_json(session, &options, json, scene, &result)
                                }
                            }
                        }
                        return editStateJSON.withCString { json in
                            sony2fuji_session_estimate_auto_adjust_json(session, &options, json, scene, &result)
                        }
                    }
                } else if let url {
                    status = url.path.withCString { path in
                        options.input_path = path
                        return editStateJSON.withCString { json in
                            sony2fuji_session_estimate_auto_adjust_json(session, &options, json, scene, &result)
                        }
                    }
                } else {
                    throw ProcessorError.rasterDecodeFailed
                }

                if status == SONY2FUJI_STATUS_CANCELLED || isCancelled() {
                    throw CancellationError()
                }
                if status == SONY2FUJI_STATUS_UNSUPPORTED {
                    if sony2fuji_session_get_unsupported_reason(session) == SONY2FUJI_UNSUPPORTED_FORCE_GPU {
                        throw processingFailure(status, session: session)
                    }
                    if let detail = sony2fuji_session_x3f_error(session).map({ String(cString: $0) }), !detail.isEmpty {
                        throw AutoAdjustError(message: detail)
                    }
                    throw AutoAdjustError(message: L10n.text("画面几乎全黑或暂不支持自动调整。"))
                }
                guard status == SONY2FUJI_STATUS_OK else {
                    let detail = sony2fuji_session_x3f_error(session).map { String(cString: $0) } ?? ""
                    throw AutoAdjustError(
                        message: L10n.format("无法自动调整：%@", detail.isEmpty ? statusMessage(status) : detail)
                    )
                }

                let wb: AutoAdjustEstimate.WhiteBalance
                switch result.white_balance {
                case SONY2FUJI_AUTO_ADJUST_WB_AS_SHOT:
                    wb = .asShot(temperature: Double(result.as_shot_temperature), tint: Double(result.as_shot_tint))
                case SONY2FUJI_AUTO_ADJUST_WB_TEMPERATURE:
                    wb = .temperature(Double(result.temperature), tint: Double(result.tint))
                case SONY2FUJI_AUTO_ADJUST_WB_RELATIVE:
                    wb = .relative(temperature: Double(result.temperature), tint: Double(result.tint))
                default:
                    wb = .unavailable
                }

                return AutoAdjustEstimate(
                    exposure: Double(result.exposure_ev),
                    whiteBalance: wb,
                    contrast: Double(result.contrast),
                    highlights: Double(result.highlights),
                    shadows: Double(result.shadows),
                    blackPoint: Double(result.black_point),
                    whitePoint: Double(result.white_point),
                    vibrance: Double(result.vibrance)
                )
            }
        }
    }
}
