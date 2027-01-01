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
    /// 自动调整一律用全尺寸栅格图估算；不写、不清任何预览缓存。
    private func fullSizeDisplayImage(_ url: URL) throws -> DisplayImage {
        if let cached = displayCache, cached.key == (try RawWhiteBalanceCacheKey(url)), cached.edge == nil {
            return cached.image
        }
        return try DisplayImage(url, edge: nil, sources: HDRSourceCache())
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
                let image = try fullSizeDisplayImage(url)
                applyDisplayImage(image, to: &options)
                return withExtendedLifetime(image) {
                    url.path.withCString { path in
                        options.input_path = path
                        return editStateJSON.withCString { json in
                            sony2fuji_session_estimate_auto_adjust_json(session, &options, json, scene, &result)
                        }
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
