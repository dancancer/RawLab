import RawLabKit
import RawLabNative
import RawLabNativeTypes
import Foundation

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

extension RenderEngine {
    /// 以原片为起点估算自动调整建议值，不渲染、不依赖当前滑杆或外观。
    func estimateAutoAdjust(
        _ url: URL,
        settings: Adjustments,
        scene: sony2fuji_auto_adjust_scene = SONY2FUJI_AUTO_ADJUST_SCENE_AUTO
    ) throws -> AutoAdjustEstimate {
        if settings.isHDREditing {
            throw RenderError.failed(L10n.text("HDR 模式暂不支持自动调整。"))
        }
        if settings.processing.version < 3 {
            throw RenderError.failed(L10n.text("旧处理版本暂不支持自动调整，请先升级至处理 v3 及以上。"))
        }
        let isRaster = Self.isRasterInput(url)
        let isX3f = Self.isX3fInput(url)
        if isX3f && settings.x3fMode == .legacy {
            throw RenderError.failed(L10n.text("伪红外模式暂不支持自动调整。"))
        }

        // 构造干净的原片起点：只保留当前照片的处理身份（处理版本、曝光基准、X3F 模式、输入配置）。
        var starting = Adjustments()
        starting.processing = settings.processing
        starting.x3fMode = settings.x3fMode
        starting.exposureMode = isRaster ? .sensor : settings.exposureMode
        starting.inputProfile = isRaster ? nil : settings.inputProfile

        let editStateJSON = try encodeSessionState(
            starting,
            isRaster: isRaster,
            lut: nil,
            includeDenoise: false
        )
        try configureAI(enabled: false)
        guard let session else {
            throw RenderError.failed(L10n.text("无法创建处理会话"))
        }
        paramChannel.invalidate()
        let applyStatus = editStateJSON.withCString { json in
            sony2fuji_apply_params(session, json)
        }
        guard applyStatus == SONY2FUJI_STATUS_OK else {
            throw RenderError.failed(
                L10n.format("无法自动调整：%@", String(cString: sony2fuji_status_message(applyStatus)))
            )
        }

        var request = sony2fuji_request()
        request.version = SONY2FUJI_REQUEST_VERSION
        request.struct_size = UInt32(MemoryLayout<sony2fuji_request>.size)
        request.input_type = SONY2FUJI_INPUT_RAW
        request.lut_strength = 1.0
        request.wb_mode = SONY2FUJI_WB_CAMERA
        request.wb_mul = (1.0, 1.0, 1.0, 1.0)
        request.brightness = 1.0
        request.contrast = 1.0
        request.saturation = 1.0
        request.temperature = 6500.0
        request.size_mode = SONY2FUJI_SIZE_NATIVE
        request.output_target = SONY2FUJI_TARGET_BUFFER
        request.output_format = SONY2FUJI_OUTPUT_RGBA8
        request.jpeg_quality = 92
        request.intent = SONY2FUJI_INTENT_FINAL

        // 栅格图解码全尺寸显示像素，保持与命令行 --auto-adjust 一致。
        var decodedRaster: DisplayImage?
        if isRaster {
            let loaded = try DisplayImage(url, edge: nil, sources: hdrSources)
            decodedRaster = loaded
            let image = loaded.buffer
            request.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER
            request.input_pixels = image.data.map(UnsafeRawPointer.init)
            request.input_width = image.width
            request.input_height = image.height
            request.input_pixel_format = image.pixel_format
            request.input_color_space = SONY2FUJI_COLOR_SRGB
            request.input_is_linear = 0
        }

        var result = sony2fuji_auto_adjust_result_v1()
        result.version = SONY2FUJI_AUTO_ADJUST_RESULT_VERSION
        result.struct_size = UInt32(MemoryLayout<sony2fuji_auto_adjust_result_v1>.size)

        let status: sony2fuji_status = withExtendedLifetime(decodedRaster) {
            url.path.withCString { path in
                request.input_path = path
                return sony2fuji_session_estimate_auto_adjust(session, &request, scene, &result)
            }
        }
        if status == SONY2FUJI_STATUS_UNSUPPORTED {
            if let x3fPtr = sony2fuji_session_x3f_error(session) {
                let detail = String(cString: x3fPtr)
                if !detail.isEmpty {
                    throw RenderError.failed(detail)
                }
            }
            throw RenderError.failed(L10n.text("画面几乎全黑或暂不支持自动调整。"))
        }
        guard status == SONY2FUJI_STATUS_OK else {
            throw RenderError.failed(
                L10n.format("无法自动调整：%@", String(cString: sony2fuji_status_message(status)))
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
