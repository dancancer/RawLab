using System.IO;
using System.Text.Json;

namespace RawLab.Windows;

internal static class AgentRecipeTestTool
{
    internal static string AgentRecipe(this RenderEngine engine,string path,Adjustments settings,string? look,string output,int? longEdge=null)
    {
        if(settings.AIDenoiseEnabled)throw new NotSupportedException(Loc.Text("Agent 配方不支持 AI 降噪，请先关闭 AI 降噪。"));
        var prepared=engine.PrepareRecipe(path,settings);
        var state=prepared.Settings;
        var raster=LibraryEntry.IsRaster(path);
        var request=prepared.Request(path,look,0,output,longEdge);
        var hsl=state.RenderHsl.NativeConfig();var renderEffects=state.RenderEffects;var effects=renderEffects.NativeConfig();
        var denoise=state.Denoise.NativeConfig();var geometry=state.Geometry.NativeConfig();
        var perspective=state.Geometry.NativePerspectiveConfig();
        var calibration=state.RenderCalibration;calibration.Validate();
        var selectiveColor=state.RenderSelectiveColor;selectiveColor.Validate();
        var filmOptics=state.RenderFilmOptics;filmOptics.Validate();
        var isOverlay = state.IsOverlayRecipeActive;
        var overlay = state.RecipeOverlay?.Normalized();
        var overlayStrength = isOverlay ? (float)Math.Clamp(state[Parameter.Strength], 0.0, 2.0) : 0f;
        var effectiveExposureEv = isOverlay
            ? Math.Clamp(request.ExposureEv + (float)overlay!.Exposure * overlayStrength, -20.0f, 20.0f)
            : request.ExposureEv;
        var effectiveHighlights = isOverlay
            ? Math.Clamp(request.Highlights + (float)overlay!.Highlights * overlayStrength, -1.0f, 1.0f)
            : Math.Clamp(request.Highlights, -1f, 1f);
        var effectiveShadows = isOverlay
            ? Math.Clamp(request.Shadows + (float)overlay!.Shadows * overlayStrength, -1.0f, 1.0f)
            : Math.Clamp(request.Shadows, -1f, 1f);
        var rasterRelativeWb = false;
        object whiteBalance;
        if (raster)
        {
            var baseTemp = state[Parameter.Temperature];
            var baseTint = state[Parameter.Tint];
            var effTint = isOverlay ? Math.Clamp(baseTint + overlay!.Tint * overlayStrength, -150.0, 150.0) : baseTint;
            if (!state.IsLegacyMasterRecipeActive && (Math.Abs(baseTemp - 6500.0) > 1e-6 || Math.Abs(effTint) > 1e-6))
            {
                rasterRelativeWb = true;
                whiteBalance = new { mode = "relative", relative_temperature = baseTemp, relative_tint = effTint };
            }
            else
            {
                whiteBalance = new { mode = "none" };
            }
        }
        else if (isOverlay && !state.CameraWhiteBalance)
        {
            var effTint = (float)Math.Clamp(state[Parameter.Tint] + overlay!.Tint * overlayStrength, -150.0, 150.0);
            whiteBalance = new { mode = "temperature", temperature_kelvin = (float)state[Parameter.Temperature], tint = effTint };
        }
        else
        {
            whiteBalance = request.WbMode == 3
                ? new { mode = "temperature", temperature_kelvin = request.Temperature, tint = request.Tint }
                : new { mode = "camera" };
        }
        var exposure=state.ExposureMode switch{0=>"scene",1=>"preview",2=>"sensor",3=>"preview_display",_=>throw new ArgumentOutOfRangeException(nameof(settings))};
        var format=ExportFormatExtensions.FromPath(output) switch{ExportFormat.Jpeg=>"jpeg",ExportFormat.Png=>"png",ExportFormat.RenderedDng=>"dng",_=>throw new ArgumentOutOfRangeException(nameof(output))};
        object size=longEdge is {} edge ? new{mode="limit_long_edge",long_edge=edge} : new{mode="native"};
        var atmosphereSettings=state.RenderAtmosphere;
        var atmosphere=atmosphereSettings.NativeConfig();
        var toneControls=state.RenderToneControls.NativeConfig();
        var tone=new Dictionary<string,object> {
            ["contrast"]=Math.Clamp(request.Contrast,0,2),["saturation"]=Math.Clamp(request.Saturation,0,2),
            ["highlights"]=effectiveHighlights,["shadows"]=effectiveShadows,["s_curve"]=Math.Clamp(request.ToneCurve,-1,1)
        };
        tone["curve"] = state.RenderCurve;
        if(toneControls.BlackPoint!=0)tone["black_point"]=toneControls.BlackPoint;
        if(toneControls.WhitePoint!=0)tone["white_point"]=toneControls.WhitePoint;
        var document=new{
            schema_version=5,
            processing=ProcessingIdentity.Require(state.Processing),
            input=new{path=Path.GetFullPath(path),type=raster ? "raster" : "raw"},
            edits=new{
                exposure=new{mode=exposure,ev=effectiveExposureEv,brightness=request.Brightness},
                white_balance=whiteBalance,
                look=new{path=look==null ? null : Path.GetFullPath(look),strength=look==null ? 1f : (float)Math.Clamp(state[Parameter.Strength],0,2)},
                tone,
                detail=new{sharpening=Math.Clamp(request.Sharpening,0,2)},
                hsl=new{hue=hsl.Hue,saturation=hsl.Saturation,lightness=hsl.Lightness},
                effects=new{vignette_amount=effects.VignetteAmount,vignette_midpoint=effects.VignetteMidpoint,
                    vignette_roundness=effects.VignetteRoundness,vignette_feather=effects.VignetteFeather,vignette_highlights=effects.VignetteHighlights,
                    grain_amount=effects.GrainAmount,grain_size=effects.GrainSize,grain_roughness=effects.GrainRoughness,clarity=atmosphere.Clarity,dehaze=atmosphere.Dehaze},
                denoise=new{raw_level=0,chroma_mode=state.DisplayChromaDenoise,wavelet=new{enabled=denoise.Enabled!=0,
                    luma=denoise.Enabled!=0 ? denoise.Luma : 0,chroma=denoise.Enabled!=0 ? denoise.Chroma : 46,coarse=denoise.Enabled!=0 ? denoise.Coarse : 50}},
                lens_correction=new{distortion=state.Lens.Distortion,tca=state.Lens.Tca,vignetting=state.Lens.Vignetting,auto_crop=state.Lens.AutoCrop,
                    profile_id=string.IsNullOrEmpty(state.Lens.CoreProfileId) ? null : state.Lens.CoreProfileId},
                geometry=new{crop=new{x=geometry.CropX,y=geometry.CropY,width=geometry.CropWidth,height=geometry.CropHeight},
                    quarter_turns=geometry.QuarterTurns,flip_horizontal=geometry.FlipHorizontal!=0,flip_vertical=geometry.FlipVertical!=0,
                    straighten_degrees=geometry.StraightenDegrees,perspective=new{horizontal=perspective.Horizontal,vertical=perspective.Vertical}}
            },
            output=new{path=Path.GetFullPath(output),format,jpeg_quality=request.JpegQuality,size}
        };
        var options=new JsonSerializerOptions{WriteIndented=true};
        var json=JsonSerializer.Serialize(document,options);
        _ = state.RenderGrading.NativeConfig();
        var x3f=PhotoInput.IsX3f(path);
        var hasV2Curve=state.RenderCurve.HasV2Extensions;
        var hasV2Grading=state.RenderGrading.HasV2Extensions;
        var hasHalation=!filmOptics.IsHalationDefault;
        var hasBloom=!filmOptics.IsBloomDefault;
        var hasV14Features=!calibration.IsDefault || !state.PointColor.IsDefault || !selectiveColor.IsDefault ||
            !state.BwMixer.IsDefault || !state.SharpenV2.IsDefault || !filmOptics.IsDefault ||
            atmosphereSettings.Texture!=0 || renderEffects.GrainToneCurve!=GrainToneCurve.Legacy ||
            renderEffects.GrainFormatPreset!=GrainFormatPreset.Custom || state.Lens.HasDefringeSettings;
        var opticalDiffusion = state.RenderOpticalDiffusion();
        var filmEmulsion = state.RenderFilmEmulsion();
        var hasV21Analog = opticalDiffusion.HasValue || filmEmulsion.HasValue;
        var v2Schema=state.RenderCurve.HasFreeEndpointX ? 18 : 17;
        if(!x3f && !hasV2Curve && !hasV2Grading && !hasV14Features && !hasV21Analog && !rasterRelativeWb && toneControls.Vibrance==0 && state.RenderGrading.IsDefault && exposure!="preview_display")return json;
        var result=System.Text.Json.Nodes.JsonNode.Parse(json)!;
        if(exposure=="preview_display") {
            result["schema_version"]=29;
        } else if(hasV21Analog) {
            result["schema_version"]=21;
        } else if(hasV14Features) {
            result["schema_version"]=20;
        } else if(hasV2Curve || hasV2Grading || rasterRelativeWb) {
            result["schema_version"]=v2Schema;
        }
        if(x3f) {
            result["schema_version"]=exposure=="preview_display" ? 29 : hasV21Analog ? 21 : hasV14Features ? 20 : (hasV2Curve || hasV2Grading) ? v2Schema : 7;
            result["x3f_mode"]=state.X3fMode switch { X3fMode.Normal => "normal-v1", X3fMode.Legacy => "legacy", _ => throw new InvalidDataException("Invalid X3F rendering mode") };
        }
        if (opticalDiffusion.HasValue)
            result["edits"]!["optical_diffusion"] = System.Text.Json.Nodes.JsonNode.Parse(opticalDiffusion.Value.GetRawText());
        if (filmEmulsion.HasValue)
            result["edits"]!["film_emulsion"] = System.Text.Json.Nodes.JsonNode.Parse(filmEmulsion.Value.GetRawText());
        if(toneControls.Vibrance!=0 || !calibration.IsDefault || !selectiveColor.IsDefault) {
            var color=new System.Text.Json.Nodes.JsonObject { ["vibrance"]=toneControls.Vibrance };
            if(!calibration.IsDefault) {
                color["calibration"]=new System.Text.Json.Nodes.JsonObject {
                    ["shadow_tint"]=calibration.ShadowTint, ["red_hue"]=calibration.RedHue, ["red_saturation"]=calibration.RedSaturation,
                    ["green_hue"]=calibration.GreenHue, ["green_saturation"]=calibration.GreenSaturation,
                    ["blue_hue"]=calibration.BlueHue, ["blue_saturation"]=calibration.BlueSaturation
                };
            }
            if(!selectiveColor.IsDefault) {
                var bands=new System.Text.Json.Nodes.JsonObject();
                foreach(var kv in selectiveColor.Bands.AsMap()) {
                    bands[kv.Key]=new System.Text.Json.Nodes.JsonObject {
                        ["cyan"]=kv.Value.Cyan, ["magenta"]=kv.Value.Magenta,
                        ["yellow"]=kv.Value.Yellow, ["black"]=kv.Value.Black
                    };
                }
                color["selective_color"]=new System.Text.Json.Nodes.JsonObject {
                    ["method"]=selectiveColor.Method.WireValue(), ["bands"]=bands
                };
            }
            result["edits"]!["color"]=color;
        }
        if(atmosphereSettings.Texture!=0 || renderEffects.GrainToneCurve!=GrainToneCurve.Legacy ||
            renderEffects.GrainFormatPreset!=GrainFormatPreset.Custom || hasHalation || hasBloom) {
            var effectsObj=result["edits"]!["effects"]!.AsObject();
            if(atmosphereSettings.Texture!=0) effectsObj["texture"]=atmosphereSettings.Texture / 100.0;
            if(renderEffects.GrainToneCurve!=GrainToneCurve.Legacy) effectsObj["grain_tone_curve"]=renderEffects.GrainToneCurve.WireValue();
            if(renderEffects.GrainFormatPreset!=GrainFormatPreset.Custom) effectsObj["grain_format_preset"]=renderEffects.GrainFormatPreset.WireValue();
            if(hasHalation) effectsObj["halation"]=new System.Text.Json.Nodes.JsonObject {
                ["amount"]=filmOptics.HalationAmount, ["threshold"]=filmOptics.HalationThreshold,
                ["radius"]=filmOptics.HalationRadius, ["hue"]=filmOptics.HalationHue
            };
            if(hasBloom) effectsObj["bloom"]=new System.Text.Json.Nodes.JsonObject {
                ["amount"]=filmOptics.BloomAmount, ["threshold"]=filmOptics.BloomThreshold, ["radius"]=filmOptics.BloomRadius
            };
        }
        if (!state.RenderGrading.IsDefault) {
            static System.Text.Json.Nodes.JsonObject WheelJson(ColorGradingWheel wheel) {
                var node = new System.Text.Json.Nodes.JsonObject {
                    ["hue"] = wheel.NativeHue, ["saturation"] = (float)wheel.Saturation };
                if (wheel.Luminance != 0.0) node["luminance"] = wheel.Luminance;
                return node;
            }
            var grading = new System.Text.Json.Nodes.JsonObject();
            foreach (var zone in Enum.GetValues<ColorGradingZone>()) {
                grading[zone.ToString().ToLowerInvariant()] = WheelJson(state.RenderGrading[zone]);
            }
            if (!state.RenderGrading.Global.IsDefault) grading["global"] = WheelJson(state.RenderGrading.Global);
            if (state.RenderGrading.Blending != 50.0) grading["blending"] = state.RenderGrading.Blending;
            if (state.RenderGrading.Balance != 0.0) grading["balance"] = state.RenderGrading.Balance;
            result["edits"]!["color_grading"] = grading;
        }
        return result.ToJsonString(options);
    }
}
