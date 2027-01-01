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
    /// 供自动调整使用的全尺寸栅格图读取：已有当前照片的全尺寸缓存直接复用，否则临时读取并用完即释放，
    /// 绝不写进或清掉 displayCache、thumbnailDisplayCache、hdrSources。
    private func withFullSizeRasterForAutoAdjust<T>(
        _ url: URL,
        options: inout sony2fuji_render_options_v1,
        operation: (inout sony2fuji_render_options_v1) throws -> T
    ) throws -> T {
        let key = try RawWhiteBalanceCacheKey(url)
        if let cached = displayCache, cached.key == key, cached.edge == nil {
            let image = cached.image.buffer
            options.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER
            options.input_pixels = image.data.map(UnsafeRawPointer.init)
            options.input_width = image.width
            options.input_height = image.height
            options.input_pixel_format = image.pixel_format
            options.input_color_space = SONY2FUJI_COLOR_SRGB
            options.input_is_linear = 0
            return try url.path.withCString { path in
                options.input_path = path
                return try operation(&options)
            }
        }
        if let info = try HDRSourceInfo.probe(url) {
            let hdrImage = try HDRImage.decode(url, info: info, intent: SONY2FUJI_INTENT_FINAL)
            guard let data = try HDRPresentation.makeSDRImage(hdrImage).dataProvider?.data,
                  let ptr = CFDataGetBytePtr(data) else {
                throw HDRDisplayFailure.invalidBuffer
            }
            options.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER
            options.input_pixels = UnsafeRawPointer(ptr)
            options.input_width = UInt32(hdrImage.width)
            options.input_height = UInt32(hdrImage.height)
            options.input_pixel_format = SONY2FUJI_PIXEL_RGBA8
            options.input_color_space = SONY2FUJI_COLOR_SRGB
            options.input_is_linear = 0
            return try url.path.withCString { path in
                options.input_path = path
                return try operation(&options)
            }
        }
        var buffer = sony2fuji_buffer()
        defer { sony2fuji_release_buffer(&buffer) }
        let loadStatus = url.path.withCString { sony2fuji_load_display_image($0, &buffer) }
        guard loadStatus == SONY2FUJI_STATUS_OK else {
            throw RenderError.displayImage(loadStatus)
        }
        options.input_type = SONY2FUJI_INPUT_DISPLAY_BUFFER
        options.input_pixels = buffer.data.map(UnsafeRawPointer.init)
        options.input_width = buffer.width
        options.input_height = buffer.height
        options.input_pixel_format = buffer.pixel_format
        options.input_color_space = SONY2FUJI_COLOR_SRGB
        options.input_is_linear = 0
        return try url.path.withCString { path in
            options.input_path = path
            return try operation(&options)
        }
    }

    /// 以原片为起点估算自动调整建议值，不渲染、不依赖当前滑杆或外观。
    func estimateAutoAdjust(
        _ url: URL,
        settings: Adjustments,
        scene: sony2fuji_auto_adjust_scene = SONY2FUJI_AUTO_ADJUST_SCENE_AUTO,
        shouldCancel: (() -> Bool)? = nil
    ) throws -> AutoAdjustEstimate {
        if shouldCancel?() == true {
            throw RenderError.aiCancelled
        }
        if settings.isHDREditing {
            throw RenderError.failed(L10n.text("HDR 模式暂不支持自动调整。"))
        }
        if settings.processing.version < 3 {
            throw RenderError.failed(L10n.text("自动调整仅支持处理版本 v3 及以上。"))
        }
        let isRaster = Self.isRasterInput(url)
        let isX3f = Self.isX3fInput(url)
        if isX3f && settings.x3fMode == .legacy {
            throw RenderError.failed(L10n.text("伪红外模式暂不支持自动调整。"))
        }

        // 直接传入当前编辑状态 JSON，核心只取处理版本、曝光基准、输入配置、X3F 模式，忽略滑杆。
        let activeSettings = isRaster ? settings.resolvedForRaster : settings
        let editStateJSON = try encodeSessionState(
            activeSettings,
            isRaster: isRaster,
            lut: nil,
            includeDenoise: false
        )
        guard let session else {
            throw RenderError.failed(L10n.text("无法创建处理会话"))
        }

        var options = sony2fuji_render_options_v1()
        options.version = UInt32(SONY2FUJI_RENDER_OPTIONS_V1_VERSION)
        options.struct_size = UInt32(MemoryLayout<sony2fuji_render_options_v1>.size)
        options.input_type = SONY2FUJI_INPUT_RAW
        options.output_target = SONY2FUJI_TARGET_BUFFER
        options.output_format = SONY2FUJI_OUTPUT_RGBA8
        options.size_mode = SONY2FUJI_SIZE_NATIVE
        options.intent = SONY2FUJI_INTENT_FINAL

        var result = sony2fuji_auto_adjust_result_v1()
        result.version = SONY2FUJI_AUTO_ADJUST_RESULT_VERSION
        result.struct_size = UInt32(MemoryLayout<sony2fuji_auto_adjust_result_v1>.size)

        let status: sony2fuji_status = try withCancellationCallback(shouldCancel) {
            if isRaster {
                return try withFullSizeRasterForAutoAdjust(url, options: &options) { input in
                    editStateJSON.withCString { json in
                        sony2fuji_session_estimate_auto_adjust_json(session, &input, json, scene, &result)
                    }
                }
            }
            return url.path.withCString { path in
                options.input_path = path
                return editStateJSON.withCString { json in
                    sony2fuji_session_estimate_auto_adjust_json(session, &options, json, scene, &result)
                }
            }
        }
        if status == SONY2FUJI_STATUS_CANCELLED || shouldCancel?() == true {
            throw RenderError.aiCancelled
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
