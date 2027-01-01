using System.Runtime.InteropServices;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class AutoAdjustModelTests
{
    [Fact]
    public void NativeStructLayoutMatches56ByteCAbi()
    {
        Assert.Equal(56, Marshal.SizeOf<Native.AutoAdjustResultV1>());
        Assert.Equal(0, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.Version)).ToInt32());
        Assert.Equal(4, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.StructSize)).ToInt32());
        Assert.Equal(8, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.ExposureEv)).ToInt32());
        Assert.Equal(12, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.WhiteBalance)).ToInt32());
        Assert.Equal(16, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.Temperature)).ToInt32());
        Assert.Equal(20, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.Tint)).ToInt32());
        Assert.Equal(24, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.AsShotTemperature)).ToInt32());
        Assert.Equal(28, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.AsShotTint)).ToInt32());
        Assert.Equal(32, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.Contrast)).ToInt32());
        Assert.Equal(36, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.Highlights)).ToInt32());
        Assert.Equal(40, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.Shadows)).ToInt32());
        Assert.Equal(44, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.BlackPoint)).ToInt32());
        Assert.Equal(48, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.WhitePoint)).ToInt32());
        Assert.Equal(52, Marshal.OffsetOf<Native.AutoAdjustResultV1>(nameof(Native.AutoAdjustResultV1.Vibrance)).ToInt32());

        var init = Native.AutoAdjustResultV1.Create();
        Assert.Equal(1u, init.Version);
        Assert.Equal(56u, init.StructSize);
        Assert.Equal(0, (int)Native.AutoAdjustWhiteBalance.Unavailable);
        Assert.Equal(1, (int)Native.AutoAdjustWhiteBalance.AsShot);
        Assert.Equal(2, (int)Native.AutoAdjustWhiteBalance.Temperature);
        Assert.Equal(3, (int)Native.AutoAdjustWhiteBalance.Relative);
        Assert.Equal(0, (int)Native.AutoAdjustScene.Auto);
        Assert.Equal(8, (int)Native.AutoAdjustScene.Backlit);
    }

    [Fact]
    public void ApplyingAutoAdjustMapsEightBasicSlidersAndPreservesNonBasicControls()
    {
        var current = new Adjustments();
        current.SetCustomWhiteBalance();
        current.Set(Parameter.Temperature, 7200);
        current.Set(Parameter.Tint, -18);
        current.Set(Parameter.Saturation, 1.22);
        current.Set(Parameter.ToneCurve, 0.35);
        current.Set(Parameter.Sharpening, 0.6);
        current.Set(Parameter.Strength, 0.7);
        current.Denoise = new DenoiseSettings(Enabled: true, Luma: 12, Chroma: 45, Coarse: 55);
        current.Geometry = new GeometrySettings(CropWidth: 0.8, StraightenDegrees: 2.5);
        current.Curve = new ToneCurveSettings(
            ToneCurveMode.Custom,
            [new ToneCurvePoint(0, 0), new ToneCurvePoint(0.5, 0.62), new ToneCurvePoint(1, 1)]);
        current.LocalMasks = new LocalMaskStackSettings(
        [
            new LocalMaskLayer(id: "l1", name: "M1", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient, "g1")]),
        ]);
        current.ApplySharpenV2Edit(amount: 0.5, radius: 1.3, detail: 35, masking: 20, luminanceV2: true);

        var estimate = new AutoAdjustEstimate(
            Exposure: 0.755,
            WhiteBalance: AutoAdjustWhiteBalanceEstimate.Unavailable,
            Contrast: 0.125,
            Highlights: -0.355,
            Shadows: 0.254,
            BlackPoint: -0.105,
            WhitePoint: 0.084,
            Vibrance: 0.185);

        var applied = AutoAdjustLogic.ApplyingAutoAdjust(estimate, current, isRaw: true);

        Assert.Equal(0.76, applied[Parameter.Exposure]);
        Assert.Equal(1.13, applied[Parameter.Contrast]);
        // 核心高光负值压暗，模型里正值压暗。
        Assert.Equal(0.36, applied[Parameter.Highlights]);
        Assert.Equal(0.25, applied[Parameter.Shadows]);
        Assert.Equal(-11.0, applied.ToneControls.BlackPoint);
        Assert.Equal(8.0, applied.ToneControls.WhitePoint);
        Assert.Equal(19.0, applied.ToneControls.Vibrance);

        // WB_UNAVAILABLE 保持原有白平衡不动。
        Assert.False(applied.CameraWhiteBalance);
        Assert.Equal(7200, applied[Parameter.Temperature]);
        Assert.Equal(-18, applied[Parameter.Tint]);

        // 其余非基础项保持不变。
        Assert.Equal(current[Parameter.Saturation], applied[Parameter.Saturation]);
        Assert.Equal(current[Parameter.ToneCurve], applied[Parameter.ToneCurve]);
        Assert.Equal(current[Parameter.Sharpening], applied[Parameter.Sharpening]);
        Assert.Equal(current[Parameter.Strength], applied[Parameter.Strength]);
        Assert.Equal(current.Denoise, applied.Denoise);
        Assert.Equal(current.Geometry, applied.Geometry);
        Assert.Equal(current.Curve, applied.Curve);
        Assert.Equal(current.LocalMasks, applied.LocalMasks);
        Assert.Equal(current.SharpenV2, applied.SharpenV2);
    }

    [Fact]
    public void WhiteBalanceModesFollowMacRulesIncludingV5AndV4TintBounds()
    {
        // 1. RAW WB_AS_SHOT（已有相机标定）
        var rawWithAsShot = new Adjustments();
        rawWithAsShot.ResolveWhiteBalance((5250, 7));
        rawWithAsShot.Set(Parameter.Temperature, 3600);
        rawWithAsShot.Set(Parameter.Tint, -24);
        Assert.False(rawWithAsShot.CameraWhiteBalance);

        var asShotEst = new AutoAdjustEstimate(0, AutoAdjustWhiteBalanceEstimate.AsShot(5100, 3), 0, 0, 0, 0, 0, 0);
        var appliedAsShot = AutoAdjustLogic.ApplyingAutoAdjust(asShotEst, rawWithAsShot, isRaw: true);
        Assert.True(appliedAsShot.CameraWhiteBalance);
        Assert.Equal(5250, appliedAsShot[Parameter.Temperature]);
        Assert.Equal(7, appliedAsShot[Parameter.Tint]);

        // 2. RAW WB_AS_SHOT（无缓存相机标定，回退用核心返回的 as_shot 值）
        var rawNoAsShot = new Adjustments();
        rawNoAsShot.SetCustomWhiteBalance();
        rawNoAsShot.Set(Parameter.Temperature, 3800);
        rawNoAsShot.Set(Parameter.Tint, -15);
        var appliedAsShotFallback = AutoAdjustLogic.ApplyingAutoAdjust(asShotEst, rawNoAsShot, isRaw: true);
        Assert.True(appliedAsShotFallback.CameraWhiteBalance);
        Assert.Equal(5100, appliedAsShotFallback[Parameter.Temperature]);
        Assert.Equal(3, appliedAsShotFallback[Parameter.Tint]);

        // 3. RAW WB_TEMPERATURE
        var tempEst = new AutoAdjustEstimate(0, AutoAdjustWhiteBalanceEstimate.CustomTemperature(5849.6, 11.5), 0, 0, 0, 0, 0, 0);
        var appliedTemp = AutoAdjustLogic.ApplyingAutoAdjust(tempEst, rawWithAsShot, isRaw: true);
        Assert.False(appliedTemp.CameraWhiteBalance);
        Assert.Equal(5850, appliedTemp[Parameter.Temperature]);
        Assert.Equal(12, appliedTemp[Parameter.Tint]);

        // 4. 栅格 WB_RELATIVE：v5 夹紧到 -100..100，v4 保留到 -150..150。
        var extremeRel = new AutoAdjustEstimate(0, AutoAdjustWhiteBalanceEstimate.Relative(7000.4, 135.2), 0, 0, 0, 0, 0, 0);
        var v5Raster = new Adjustments { Processing = ProcessingIdentity.V5 };
        var appliedV5 = AutoAdjustLogic.ApplyingAutoAdjust(extremeRel, v5Raster, isRaw: false);
        Assert.True(appliedV5.CameraWhiteBalance);
        Assert.Equal(7000, appliedV5[Parameter.Temperature]);
        Assert.Equal(100, appliedV5[Parameter.Tint]);

        var v4Raster = new Adjustments { Processing = ProcessingIdentity.V4 };
        var appliedV4 = AutoAdjustLogic.ApplyingAutoAdjust(extremeRel, v4Raster, isRaw: false);
        Assert.True(appliedV4.CameraWhiteBalance);
        Assert.Equal(7000, appliedV4[Parameter.Temperature]);
        Assert.Equal(135, appliedV4[Parameter.Tint]);
    }

    [Fact]
    public void DisabledReasonMatchesUnsupportedGates()
    {
        var previous = Loc.Preference;
        try
        {
            Loc.Initialize("zh-Hans");
            var settings = new Adjustments { Processing = ProcessingIdentity.V5 };
            Assert.Null(AutoAdjustLogic.DisabledReason(null, settings));
            Assert.Null(AutoAdjustLogic.DisabledReason("sample.dng", settings));

            settings.Processing = ProcessingIdentity.V4;
            Assert.Null(AutoAdjustLogic.DisabledReason("sample.dng", settings));
            settings.Processing = ProcessingIdentity.V3;
            Assert.Null(AutoAdjustLogic.DisabledReason("sample.dng", settings));

            settings.Processing = ProcessingIdentity.C5;
            Assert.Equal(Loc.Text("自动调整仅支持处理版本 v3 及以上。"), AutoAdjustLogic.DisabledReason("sample.dng", settings));
            settings.Processing = ProcessingIdentity.Legacy;
            Assert.Equal(Loc.Text("自动调整仅支持处理版本 v3 及以上。"), AutoAdjustLogic.DisabledReason("sample.dng", settings));

            settings.Processing = ProcessingIdentity.V5;
            settings.HDR = new HDRSettings { Mode = HDRMode.Hdr };
            Assert.Equal(Loc.Text("HDR 模式暂不支持自动调整。"), AutoAdjustLogic.DisabledReason("sample.jpg", settings));
            settings.HDR = null;

            settings.X3fMode = X3fMode.Normal;
            Assert.Null(AutoAdjustLogic.DisabledReason("sample.x3f", settings));
            settings.X3fMode = X3fMode.Legacy;
            Assert.Equal(Loc.Text("伪红外模式暂不支持自动调整。"), AutoAdjustLogic.DisabledReason("sample.x3f", settings));
        }
        finally
        {
            Loc.Initialize(previous);
        }
    }
}
