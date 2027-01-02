import RawLabKit
import RawLabNativeTypes
import Foundation

extension RenderEngine {
    func agentRecipe(_ url: URL, settings: Adjustments, lut: URL?, output: URL,
                     exportLongEdge: Int? = nil) throws -> Data {
        if let hdr=settings.hdr, hdr.mode == .hdr {
            guard try HDRSourceInfo.probe(url, allowSDRFallback: false) != nil else {
                throw RenderError.failed(L10n.text("此照片不包含受支持的 HDR 增益图。"))
            }
            guard ExportFormat.forOutput(output) == .jpeg else {
                throw RenderError.failed(L10n.text("HDR Agent 配方仅支持 HDR JPEG 输出。"))
            }
            return try HDRRecipe.document(settings:hdr,input:url,output:output,baseColor:.displayP3,longEdge:exportLongEdge)
        }
        guard try HDRSourceInfo.probe(url, allowSDRFallback: false)==nil else {
            throw RenderError.failed(L10n.text("HDR 原片的 Agent 配方需要启用 HDR 编辑。"))
        }
        guard !settings.aiDenoiseEnabled else {
            throw RenderError.failed(L10n.text("Agent 配方不支持 AI 降噪，请先关闭 AI 降噪。"))
        }
        if let edge = exportLongEdge, !(1...65535).contains(edge) {
            throw RenderError.failed(L10n.text("导出长边必须为 1-65535 像素。"))
        }
        let resolved = try resolvedRenderSettings(url, settings: settings)
        let state = resolved.settings
        var request = sony2fuji_request()
        resolved.apply(to: &request)
        let raster = Self.isRasterInput(url)
        let isX3f = Self.isX3fInput(url)
        let exportFormat = ExportFormat.forOutput(output)
        let format: String
        switch exportFormat {
        case .jpeg, .hdrJPEG: format = "jpeg"
        case .hdrHEIF: throw RenderError.failed(L10n.text("不支持此 HDR 格式或颜色描述。"))
        case .png: format = "png"
        case .tiff: format = "tiff"
        case .renderedDNG: format = "dng"
        }
        let size: [String: Any] = exportLongEdge.map { ["mode": "limit_long_edge", "long_edge": $0] } ?? ["mode": "native"]
        let canonicalState = state.canonicalEditState(isRaster: raster, includeDenoise: true, outputSharpening: .off)
        let sessionJSON = try state.sdrSessionStateJSON(
            isRaster: raster,
            lutPath: lut?.standardizedFileURL.path,
            includeDenoise: true,
            aiDenoiseBlend: nil,
            outputSharpening: .off
        )
        guard var document = try JSONSerialization.jsonObject(with: Data(sessionJSON.utf8)) as? [String: Any],
              var edits = document["edits"] as? [String: Any] else {
            throw RenderError.failed(L10n.text("无法生成有效的配方 JSON。"))
        }
        let rasterRelativeActive = raster && (canonicalState.relativeTemperature != 6500 || canonicalState.relativeTint != 0 ||
            (state.hasActiveRecipeOverlay && abs((state.recipeOverlay?.tint ?? 0) * state.recipeScale) > 1e-6))
        let hasV12Features = canonicalState.toneCurve.hasV2Extensions || canonicalState.colorGrading.hasV2Extensions ||
            canonicalState.outputSharpening != .off || rasterRelativeActive
        let schemaVersion = canonicalState.toneCurve.usesHuePreserving ? 30 :
            ((!raster && state.exposureMode == .previewDisplay) ? 29 :
            (exportFormat == .tiff ? 24 :
            (canonicalState.hasV22Features ? 22 :
            (canonicalState.hasV21Features ? 21 :
            (canonicalState.hasV14Features ? 20 :
                (canonicalState.toneCurve.hasFreeEndpointX ? 18 :
                    (hasV12Features ? 17 : (isX3f ? 7 : 5))))))))
        document["schema_version"] = schemaVersion
        document["input"] = ["path": url.standardizedFileURL.path, "type": raster ? "raster" : "raw"]
        document["output"] = ["path": output.standardizedFileURL.path, "format": format, "jpeg_quality": 95, "size": size]
        if isX3f {
            document["x3f_mode"] = state.x3fMode.rawValue
        } else {
            document.removeValue(forKey: "x3f_mode")
        }

        let exposure: String
        if raster {
            exposure = "sensor"
        } else {
            switch state.exposureMode {
            case .scene: exposure = "scene"
            case .preview: exposure = "preview"
            case .sensor: exposure = "sensor"
            case .previewDisplay: exposure = "preview_display"
            }
        }
        var wb: [String: Any] = raster ? ["mode": "none"] : ["mode": "camera"]
        if state.hasActiveRecipeOverlay, let ov = state.recipeOverlay {
            let s = Float(state.clampedLUTStrength)
            request.exposure_ev = min(20, max(-20, request.exposure_ev + Float(ov.exposure) * s))
            request.highlights = min(1, max(-1, request.highlights + Float(ov.highlights) * s))
            request.shadows = min(1, max(-1, request.shadows + Float(ov.shadows) * s))
            if raster {
                let effTemp = Float(state.temperature)
                let effTint = min(150, max(-150, Float(state.tint) + Float(ov.tint) * s))
                if abs(effTemp - 6500) > 1e-6 || abs(effTint) > 1e-6 {
                    wb = ["mode": "relative", "relative_temperature": effTemp, "relative_tint": effTint]
                }
            } else if !state.usesAsShotWhiteBalance {
                let effTint = min(150, max(-150, Float(state.tint) + Float(ov.tint) * s))
                wb = ["mode": "temperature", "temperature_kelvin": Float(state.temperature), "tint": effTint]
            } else if abs(Float(ov.tint) * s) > 1e-6 {
                let cam: WhiteBalance
                if let existing = state.asShotWhiteBalance {
                    cam = existing
                } else {
                    var probe = state
                    probe.recipeOverlay = nil
                    probe.masterRecipeSettingsVersion = 5
                    probe.tint = ov.tint
                    let probed = try resolvedRenderSettings(url, settings: probe)
                    guard let resolvedCam = probed.settings.asShotWhiteBalance else {
                        throw RenderError.failed("无法解析 RAW 拍摄白平衡以叠加格式 6 配方色调。")
                    }
                    cam = resolvedCam
                }
                let effTint = min(150, max(-150, Float(cam.tint) + Float(ov.tint) * s))
                wb = ["mode": "temperature", "temperature_kelvin": Float(cam.temperature), "tint": effTint]
            }
        } else if raster && rasterRelativeActive {
            wb = ["mode": "relative", "relative_temperature": Float(canonicalState.relativeTemperature),
                  "relative_tint": Float(canonicalState.relativeTint)]
        } else if request.wb_mode == SONY2FUJI_WB_TEMPERATURE {
            wb = ["mode": "temperature", "temperature_kelvin": request.temperature, "tint": request.tint]
        }
        edits.removeValue(forKey: "master_recipe")
        edits["exposure"] = ["mode": exposure, "ev": request.exposure_ev, "brightness": request.brightness]
        edits["white_balance"] = wb
        edits["look"] = ["path": lut?.standardizedFileURL.path as Any? ?? NSNull(), "strength": Float(state.strength)]
        if var tone = edits["tone"] as? [String: Any] {
            tone["contrast"] = min(2, max(0, request.contrast))
            tone["saturation"] = min(2, max(0, request.saturation))
            tone["highlights"] = min(1, max(-1, request.highlights))
            tone["shadows"] = min(1, max(-1, request.shadows))
            tone["s_curve"] = request.tone_curve
            edits["tone"] = tone
        }
        if var detail = edits["detail"] as? [String: Any] {
            detail["sharpening"] = request.sharpening
            edits["detail"] = detail
        } else {
            edits["detail"] = ["sharpening": request.sharpening]
        }
        if var denoise = edits["denoise"] as? [String: Any] {
            denoise.removeValue(forKey: "ai_denoise_blend")
            if denoise["wavelet"] == nil {
                denoise["wavelet"] = [
                    "enabled": false,
                    "luma": Float(0),
                    "chroma": Float(46),
                    "coarse": Float(50),
                ]
            }
            edits["denoise"] = denoise
        }
        if var lens = edits["lens_correction"] as? [String: Any], lens["profile_id"] == nil {
            lens["profile_id"] = NSNull()
            edits["lens_correction"] = lens
        }
        if schemaVersion < 17 && state.renderGradingSettings.isDefault {
            edits.removeValue(forKey: "color_grading")
        }
        document["edits"] = edits
        return try JSONSerialization.data(withJSONObject: document, options: [.prettyPrinted, .sortedKeys])
    }
}
