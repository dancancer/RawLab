using F = RawLab.Windows.AdjustmentField;
namespace RawLab.Windows;
internal static class AdjustmentTransferPresentation
{
    private static readonly Dictionary<F,string> labels=new() {
        [F.Look]="外观",
        [F.HdrLook]="外观",
        [F.Strength]="强度",
        [F.OpticalDiffusion]="物理柔光镜",
        [F.FilmEmulsion]="胶片显影",
        [F.Exposure]="曝光",
        [F.ExposureMode]="曝光模式",
        [F.Contrast]="对比度",
        [F.Highlights]="高光",
        [F.Shadows]="阴影",
        [F.SCurve]="S 曲线",
        [F.Curve]="曲线模式与控制点",
        [F.CurveApplyToLuminosity]="仅作用于明度",
        [F.CurveParametric]="参数曲线",
        [F.WhiteBalanceMode]="白平衡模式",
        [F.Temperature]="色温",
        [F.Tint]="色调",
        [F.HdrTemperature]="色温",
        [F.HdrPeakLimit]="HDR 亮度上限", [F.HdrSDRExposure]="SDR 底图曝光",
        [F.HdrSDRContrast]="SDR 底图对比度", [F.HdrSDRSaturation]="SDR 底图饱和度",
        [F.HdrTint]="色调",
        [F.Saturation]="饱和度",
        [F.GradingBlending]="融合",
        [F.GradingBalance]="平衡",
        [F.BlackPoint]="黑场", [F.WhitePoint]="白场", [F.Vibrance]="鲜艳度", [F.Clarity]="清晰度", [F.Dehaze]="去朦胧",
        [F.Texture]="纹理",
        [F.CalibrationShadowTint]="阴影色调",
        [F.CalibrationRedHue]="红原色色相",
        [F.CalibrationRedSaturation]="红原色饱和度",
        [F.CalibrationGreenHue]="绿原色色相",
        [F.CalibrationGreenSaturation]="绿原色饱和度",
        [F.CalibrationBlueHue]="蓝原色色相",
        [F.CalibrationBlueSaturation]="蓝原色饱和度",
        [F.PointColor]="点颜色",
        [F.SelectiveColor]="可选颜色",
        [F.BwEnabled]="黑白",
        [F.BwMixer]="黑白混合",
        [F.VignetteAmount]="暗角",
        [F.VignetteMidpoint]="中点",
        [F.VignetteRoundness]="圆度",
        [F.VignetteFeather]="羽化",
        [F.VignetteHighlights]="高光保护",
        [F.GrainAmount]="颗粒",
        [F.GrainSize]="大小",
        [F.GrainRoughness]="粗糙度",
        [F.GrainToneCurve]="颗粒曲线",
        [F.GrainFormatPreset]="颗粒画幅",
        [F.HalationAmount]="光晕",
        [F.HalationThreshold]="光晕阈值",
        [F.HalationRadius]="光晕半径",
        [F.HalationHue]="光晕色相",
        [F.BloomAmount]="柔光",
        [F.BloomThreshold]="柔光阈值",
        [F.BloomRadius]="柔光半径",
        [F.Sharpening]="锐化",
        [F.SharpeningLuminanceV2]="明度锐化",
        [F.SharpeningRadius]="锐化半径",
        [F.SharpeningDetail]="锐化细节",
        [F.SharpeningMasking]="锐化蒙版",
        [F.RawDenoise]="RAW 降噪",
        [F.PostRGBDenoise]="旧版降噪",
        [F.ChromaDenoise]="色度降噪",
        [F.WaveletDenoise]="降噪参数",
        [F.CropX]="水平位置",
        [F.CropY]="垂直位置",
        [F.CropWidth]="宽度",
        [F.CropHeight]="高度",
        [F.QuarterTurns]="旋转",
        [F.FlipHorizontal]="水平翻转",
        [F.FlipVertical]="垂直翻转",
        [F.Straighten]="拉直",
        [F.PerspectiveHorizontal]="水平透视",
        [F.PerspectiveVertical]="垂直透视",
        [F.LensDistortion]="畸变校正",
        [F.LensTCA]="横向色差",
        [F.LensVignetting]="暗角校正",
        [F.LensAutoCrop]="自动裁边",
        [F.LensProfile]="镜头配置",
        [F.LensDefringePurpleAmount]="紫边数量",
        [F.LensDefringePurpleHue]="紫边色相",
        [F.LensDefringeGreenAmount]="绿边数量",
        [F.LensDefringeGreenHue]="绿边色相"
    };
    internal static string Title(F field)
    {
        if (field == F.HdrCameraDevelopment) return "HDR RAW";
        if (field == F.GradingGlobal) return Loc.Text("颜色分级") + " · " + Loc.Text("全局");
        if(field.GradingZone() is {} zone)return Loc.Text("颜色分级")+" · "+Loc.Text(new[]{"阴影","中间调","高光"}[(int)zone]);
        if(field.HslIndex() is {} index)return Loc.Text(new[]{"红","橙","黄","绿","青","蓝","紫","洋红"}[index%8])+" · "+Loc.Text(new[]{"色相","饱和度","明度"}[index/8]);
        return Loc.Text(labels[field]);
    }
    internal static string Group(string group)
    {
        var key=group switch {"looks"=>"外观","light"=>"光线","color" or "hdr"=>"颜色","effects"=>"效果","detail"=>"细节",_=>"几何与镜头"};
        return Loc.Text(key);
    }
    internal static string Status(AdjustmentStatus status)=>Loc.Text(status switch {
        AdjustmentStatus.Applied=>"已保存",AdjustmentStatus.Unchanged=>"未变化",AdjustmentStatus.Skipped=>"已跳过",
        AdjustmentStatus.Conflict=>"操作已失效",AdjustmentStatus.Failed=>"保存失败",_=>"待处理"
    });
    internal static string Detail(Exception error) => error is PhotoChangedException or AdjustmentOperationExpiredException or AdjustmentHistoryOrderException
        ? Error(error) : error.Message;
    internal static string Error(Exception? error)=>Loc.Text(error switch {
        PhotoChangedException=>"原始文件已被替换，请重新选择照片。",
        AdjustmentOperationExpiredException=>"此操作已过期，请重新操作。",
        AdjustmentHistoryOrderException=>"请按历史顺序撤销或重做。",
        AdjustmentTransferException {Failure:AdjustmentFailure.EmptyScope}=>"请选择至少一项调整。",
        AdjustmentTransferException {Failure:AdjustmentFailure.Draft}=>"请先应用或放弃当前草稿。",
        AdjustmentTransferException {Failure:AdjustmentFailure.MissingLook}=>"目标缺少所选外观，请先导入外观。",
        AdjustmentTransferException {Failure:AdjustmentFailure.Incompatible or AdjustmentFailure.Unrepresentable}=>"所选调整与目标不兼容，请调整范围或跳过目标。",
        AdjustmentTransferException=>"无法读取这份调整，请重新复制。",
        _=>"保存失败，请检查文件和存储位置后重试。"
    });

    internal static string SummarizePayloadJson(AdjustmentPayload payload)
    {
        if (!Native.IsNativeLibraryAvailable())
            return string.Join(", ", payload.Fields.Select(f => f.ID()));
        Native.DcpBlob outBlob = default, errBlob = default;
        var st = Native.sony2fuji_transfer_summarize_json(payload.ToJson(), ref outBlob, ref errBlob);
        var summaryJson = Native.ConsumeBlobUtf8(ref outBlob);
        if (st != 0)
        {
            var (reason, message) = NativeDomainHelpers.ParseErrorBlob(ref errBlob);
            throw NativeDomainHelpers.MapTransferException(reason, message);
        }
        _ = Native.ConsumeBlobUtf8(ref errBlob);
        return summaryJson;
    }
}
