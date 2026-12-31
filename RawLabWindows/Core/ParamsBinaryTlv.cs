using System.Buffers.Binary;
using System.Collections.Immutable;
using System.Runtime.InteropServices;
using System.Text;

namespace RawLab.Windows;

internal static partial class ParamsBinaryTlv
{
    internal const ushort WireVersion = 1;
    internal const int FrameHeaderBytes = 16;
    internal const int RecordHeaderBytes = 8;
    internal const int MaxFrameBytes = 1024 * 1024;
    internal const int MaxStringBytes = 4096;
    internal const int ToneCurveMaxPoints = 33;

    internal const byte FlagIsNull = 0x01;
    private const ushort ModeKindHdrBit = 0x0004;
    private const uint LocalMasksBlobVersion = 1u;
    private const uint SpotHealBlobVersion = 1u;
    private const uint WbModeAsShot = 0u;
    private const uint WbModeCustom = 3u;
    private const uint WbModeRasterRelative = 4u;
    private const uint HdrInputTypeGainMap = 0u;
    private const uint HdrBaseColorLinear = 1u;

    internal enum FrameOp : ushort
    {
        FullSnapshot = 0,
        IncrementalPatch = 1
    }

    internal enum FrameMode : ushort
    {
        Sdr = 0,
        Hdr = 1
    }

    internal enum ValueType : byte
    {
        Bool = 0,
        U32 = 1,
        I32 = 2,
        F32 = 3,
        F64 = 4,
        Utf8 = 5,
        Blob = 6
    }

    internal enum Tag : ushort
    {
        SchemaVersion = 0x0001,
        ProcessingVersion = 0x0002,
        X3fMode = 0x0003,
        InputPath = 0x0004,
        RasterInput = 0x0005,
        OutputPath = 0x0006,
        OutputFormat = 0x0007,
        JpegQuality = 0x0008,
        OutputLongEdge = 0x0009,
        OutputSharpening = 0x000A,
        RawDetail = 0x000B,
        TiffCompression = 0x000C,
        ExportColorSpace = 0x000D,
        InputProfileSource = 0x000E,
        InputProfilePath = 0x000F,
        InputProfileSha256 = 0x0010,
        InputProfileName = 0x0011,
        InputProfileCameraModel = 0x0012,
        InputProfileDngIndex = 0x0013,
        InputProfileFlags = 0x0014,
        CaptureSharpeningFlags = 0x0015,
        CaptureSharpeningRadius = 0x0016,
        CaptureSharpeningThreshold = 0x0017,
        CaptureSharpeningIterations = 0x0018,
        CaptureSharpeningCornerBoost = 0x0019,
        LookPath = 0x0100,
        LookStrength = 0x0101,
        MasterRecipeActive = 0x0102,
        MasterRecipeStrength = 0x0103,
        MasterRecipeCustomWb = 0x0104,
        MasterRecipeTempKelvin = 0x0105,
        MasterRecipeTint = 0x0106,
        MasterRecipeWbPolicy = 0x0107,
        MasterRecipeStacksBase = 0x0108,
        MasterRecipeExposureDeltaEv = 0x0109,
        MasterRecipeHighlightsDelta = 0x010A,
        MasterRecipeShadowsDelta = 0x010B,
        MasterRecipeTintDelta = 0x010C,
        ExposureEv = 0x0200,
        ExposureMode = 0x0201,
        Brightness = 0x0202,
        Contrast = 0x0203,
        Highlights = 0x0204,
        Shadows = 0x0205,
        SCurve = 0x0206,
        ToneCurveMaster = 0x0207,
        ToneCurveRed = 0x0208,
        ToneCurveGreen = 0x0209,
        ToneCurveBlue = 0x020A,
        CurveApplyToLuminosity = 0x020B,
        ParametricCurve = 0x020C,
        ToneBlackPoint = 0x020D,
        ToneWhitePoint = 0x020E,
        ColorVibrance = 0x020F,
        WbMode = 0x0300,
        WbTempKelvin = 0x0301,
        WbTint = 0x0302,
        Saturation = 0x0303,
        GradingShadows = 0x0304,
        GradingMidtones = 0x0305,
        GradingHighlights = 0x0306,
        GradingGlobal = 0x0307,
        GradingBlending = 0x0308,
        GradingBalance = 0x0309,
        HslHueRed = 0x0310,
        HslHueOrange = 0x0311,
        HslHueYellow = 0x0312,
        HslHueGreen = 0x0313,
        HslHueAqua = 0x0314,
        HslHueBlue = 0x0315,
        HslHuePurple = 0x0316,
        HslHueMagenta = 0x0317,
        HslSatRed = 0x0318,
        HslSatOrange = 0x0319,
        HslSatYellow = 0x031A,
        HslSatGreen = 0x031B,
        HslSatAqua = 0x031C,
        HslSatBlue = 0x031D,
        HslSatPurple = 0x031E,
        HslSatMagenta = 0x031F,
        HslLumRed = 0x0320,
        HslLumOrange = 0x0321,
        HslLumYellow = 0x0322,
        HslLumGreen = 0x0323,
        HslLumAqua = 0x0324,
        HslLumBlue = 0x0325,
        HslLumPurple = 0x0326,
        HslLumMagenta = 0x0327,
        HslAll = 0x0328,
        CalShadowTint = 0x0330,
        CalRedHue = 0x0331,
        CalRedSat = 0x0332,
        CalGreenHue = 0x0333,
        CalGreenSat = 0x0334,
        CalBlueHue = 0x0335,
        CalBlueSat = 0x0336,

        PointColor = 0x0338,
        SelectiveColor = 0x0339,
        BwEnabled = 0x033A,
        BwMixer = 0x033B,

        VignetteAmount = 0x0400,
        VignetteMidpoint = 0x0401,
        VignetteRoundness = 0x0402,
        VignetteFeather = 0x0403,
        VignetteHighlights = 0x0404,
        GrainAmount = 0x0405,
        GrainSize = 0x0406,
        GrainRoughness = 0x0407,
        GrainToneCurve = 0x0408,
        GrainFormatPreset = 0x0409,
        AtmosphereClarity = 0x040A,
        AtmosphereDehaze = 0x040B,
        AtmosphereTexture = 0x040C,

        HalationAmount = 0x0410,
        HalationThreshold = 0x0411,
        HalationRadius = 0x0412,
        HalationHue = 0x0413,
        BloomAmount = 0x0414,
        BloomThreshold = 0x0415,
        BloomRadius = 0x0416,

        Sharpening = 0x0500,
        SharpenV2Luminance = 0x0501,
        SharpenV2Radius = 0x0502,
        SharpenV2Detail = 0x0503,
        SharpenV2Masking = 0x0504,
        RawNoiseReduction = 0x0505,
        ChromaDenoise = 0x0506,
        WaveletDenoise = 0x0507,
        AiDenoiseBlend = 0x0508,
        AiDenoiseMode = 0x0509,

        CropX = 0x0600,
        CropY = 0x0601,
        CropWidth = 0x0602,
        CropHeight = 0x0603,
        QuarterTurns = 0x0604,
        FlipHorizontal = 0x0605,
        FlipVertical = 0x0606,
        StraightenDegrees = 0x0607,
        PerspectiveHorizontal = 0x0608,
        PerspectiveVertical = 0x0609,

        LensDistortion = 0x0610,
        LensTca = 0x0611,
        LensVignetting = 0x0612,
        LensAutoCrop = 0x0613,
        LensProfileId = 0x0614,
        DefringePurpleAmount = 0x0615,
        DefringePurpleHue = 0x0616,
        DefringeGreenAmount = 0x0617,
        DefringeGreenHue = 0x0618,

        HdrProcessingVersion = 0x0700,
        HdrInputType = 0x0701,
        HdrRelativeTemp = 0x0702,
        HdrRelativeTint = 0x0703,
        HdrPeakLimitEv = 0x0704,
        HdrSdrExposureEv = 0x0705,
        HdrSdrContrast = 0x0706,
        HdrSdrSaturation = 0x0707,
        HdrSharpening = 0x0708,
        HdrClarity = 0x0709,
        HdrDehaze = 0x070A,
        HdrDenoise = 0x070B,
        HdrLookSha256 = 0x070C,
        HdrOutputEnabled = 0x070D,
        HdrBaseColor = 0x070E,

        HdrCamDevPresent = 0x0800,
        HdrCamDevWbMode = 0x0801,
        HdrCamDevTemperature = 0x0802,
        HdrCamDevTint = 0x0803,
        HdrCamDevExposureRef = 0x0804,
        HdrCamDevFbddLevel = 0x0805,
        HdrCamDevLensDistortion = 0x0806,
        HdrCamDevLensTca = 0x0807,
        HdrCamDevLensVignetting = 0x0808,
        HdrCamDevLensAutoCrop = 0x0809,
        HdrCamDevLensProfileId = 0x080A,
        HdrCamDevCameraProfilePath = 0x080B,
        HdrCamDevCameraProfileSha256 = 0x080C,
        HdrCamDevUseAi = 0x080D,
        HdrCamDevProcessingVersion = 0x080E,
        HdrCamDevRawDetail = 0x080F,
        HdrCamDevCaptureSharpeningFlags = 0x0810,
        HdrCamDevCaptureSharpeningRadius = 0x0811,
        HdrCamDevCaptureSharpeningThreshold = 0x0812,
        HdrCamDevCaptureSharpeningIterations = 0x0813,
        HdrCamDevCaptureSharpeningCornerBoost = 0x0814,
        LocalMasks = 0x0A00,
        SpotHeal = 0x0A01
    }

    internal static bool IsHdrOnlyTag(Tag tag)
    {
        var raw = (ushort)tag;
        return raw >= 0x0700 && raw <= 0x081F;
    }

    internal static bool IsSdrOnlyTag(Tag tag)
    {
        var raw = (ushort)tag;
        return tag == Tag.ProcessingVersion ||
               tag == Tag.RawDetail ||
               tag == Tag.TiffCompression ||
               tag == Tag.ExportColorSpace ||
               (raw >= 0x000E && raw <= 0x0019) ||
               tag == Tag.X3fMode ||
               tag == Tag.RasterInput ||
               (raw >= 0x0102 && raw <= 0x0107) ||
               tag == Tag.ExposureMode ||
               tag == Tag.Brightness ||
               (raw >= 0x0300 && raw <= 0x0302) ||
               (raw >= 0x0330 && raw <= 0x033B) ||
               (raw >= 0x0408 && raw <= 0x0416) ||
               (raw >= 0x0500 && raw <= 0x0508) ||
               (raw >= 0x0610 && raw <= 0x0618) ||
               (raw >= 0x0A00 && raw <= 0x0A1F);
    }

    internal static bool IsIndividualHslTag(Tag tag)
    {
        var raw = (ushort)tag;
        return raw >= (ushort)Tag.HslHueRed && raw <= (ushort)Tag.HslLumMagenta;
    }

    internal static bool IsCamDevFieldTag(Tag tag)
    {
        var raw = (ushort)tag;
        return raw >= (ushort)Tag.HdrCamDevWbMode && raw <= (ushort)Tag.HdrCamDevCaptureSharpeningCornerBoost;
    }

    internal sealed class FrameBuilder
    {
        private readonly FrameOp op;
        private readonly FrameMode mode;
        private readonly List<byte> payload = new();
        private readonly HashSet<Tag> seenTags = new();
        private uint recordCount;
        private bool sawHslIndividual;
        private bool sawHslAll;
        private bool sawCamDevFalse;
        private bool sawCamDevField;

        public FrameBuilder(FrameOp op, FrameMode mode)
        {
            this.op = op;
            this.mode = mode;
        }

        public uint RecordCount => recordCount;

        public void AddBool(Tag tag, bool value) =>
            AddRawRecord(tag, ValueType.Bool, 0, stackalloc byte[] { value ? (byte)1 : (byte)0 });

        public void AddU32(Tag tag, uint value)
        {
            Span<byte> buf = stackalloc byte[4];
            BinaryPrimitives.WriteUInt32LittleEndian(buf, value);
            AddRawRecord(tag, ValueType.U32, 0, buf);
        }

        public void AddI32(Tag tag, int value)
        {
            Span<byte> buf = stackalloc byte[4];
            BinaryPrimitives.WriteInt32LittleEndian(buf, value);
            AddRawRecord(tag, ValueType.I32, 0, buf);
        }

        public void AddF32(Tag tag, float value)
        {
            Span<byte> buf = stackalloc byte[4];
            BinaryPrimitives.WriteSingleLittleEndian(buf, value == 0f ? 0f : value);
            AddRawRecord(tag, ValueType.F32, 0, buf);
        }

        public void AddF64(Tag tag, double value)
        {
            Span<byte> buf = stackalloc byte[8];
            BinaryPrimitives.WriteDoubleLittleEndian(buf, value == 0d ? 0d : value);
            AddRawRecord(tag, ValueType.F64, 0, buf);
        }

        public void AddUtf8(Tag tag, string value)
        {
            ArgumentNullException.ThrowIfNull(value);
            var utf8 = Encoding.UTF8.GetBytes(value);
            if (utf8.Length > MaxStringBytes)
                throw new ArgumentException($"RFB1 UTF-8 value exceeds {MaxStringBytes} bytes for tag {tag}.", nameof(value));
            AddRawRecord(tag, ValueType.Utf8, 0, utf8);
        }

        public void AddBlob(Tag tag, ReadOnlySpan<byte> data) =>
            AddRawRecord(tag, ValueType.Blob, 0, data);

        public void AddNull(Tag tag, ValueType valueType) =>
            AddRawRecord(tag, valueType, FlagIsNull, ReadOnlySpan<byte>.Empty);

        public void AddToneCurve(Tag tag, ToneCurveShape curve)
        {
            var points = curve.Points;
            var count = Math.Min(points.Count, ToneCurveMaxPoints);
            Span<byte> buf = stackalloc byte[8 + count * 16];
            BinaryPrimitives.WriteUInt32LittleEndian(buf[..4], curve.Mode == ToneCurveMode.Custom ? 1u : 0u);
            BinaryPrimitives.WriteUInt32LittleEndian(buf.Slice(4, 4), (uint)count);
            for (int i = 0; i < count; i++)
            {
                var offset = 8 + i * 16;
                var x = points[i].X == 0d ? 0d : points[i].X;
                var y = points[i].Y == 0d ? 0d : points[i].Y;
                BinaryPrimitives.WriteDoubleLittleEndian(buf.Slice(offset, 8), x);
                BinaryPrimitives.WriteDoubleLittleEndian(buf.Slice(offset + 8, 8), y);
            }
            AddBlob(tag, buf);
        }

        public void AddParametricCurve(ToneCurveParametric parametric)
        {
            Span<byte> buf = stackalloc byte[28];
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(0, 4), (float)parametric.Highlights);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(4, 4), (float)parametric.Lights);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(8, 4), (float)parametric.Darks);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(12, 4), (float)parametric.Shadows);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(16, 4), (float)parametric.SplitShadow);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(20, 4), (float)parametric.SplitMidtone);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(24, 4), (float)parametric.SplitHighlight);
            AddBlob(Tag.ParametricCurve, buf);
        }

        public void AddGradingWheel(Tag tag, ColorGradingWheel wheel)
        {
            Span<byte> buf = stackalloc byte[12];
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(0, 4), (float)wheel.NativeHue);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(4, 4), (float)wheel.Saturation);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(8, 4), (float)wheel.Luminance);
            AddBlob(tag, buf);
        }

        public void AddHslAll(ReadOnlySpan<float> values24)
        {
            if (values24.Length != 24)
                throw new ArgumentException("HSL array must have exactly 24 elements.", nameof(values24));
            Span<byte> buf = stackalloc byte[96];
            for (int i = 0; i < 24; i++)
                BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(i * 4, 4), values24[i]);
            AddBlob(Tag.HslAll, buf);
        }

        public void AddPointColor(PointColorSettings pointColor)
        {
            var swatches = pointColor.Swatches;
            var count = swatches.Count;
            var buf = new byte[4 + count * 48];
            BinaryPrimitives.WriteUInt32LittleEndian(buf.AsSpan(0, 4), (uint)count);
            for (int i = 0; i < count; i++)
            {
                var sw = swatches[i];
                var off = 4 + i * 48;
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 0, 4), (float)sw.SrcHue);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 4, 4), (float)sw.SrcSaturation);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 8, 4), (float)sw.SrcLuminance);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 12, 4), (float)sw.HueShift);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 16, 4), (float)sw.SaturationShift);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 20, 4), (float)sw.LuminanceShift);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 24, 4), (float)sw.Variance);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 28, 4), (float)sw.Range);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 32, 4), (float)sw.HueRange);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 36, 4), (float)sw.SatRange);
                BinaryPrimitives.WriteSingleLittleEndian(buf.AsSpan(off + 40, 4), (float)sw.LumRange);
                buf[off + 44] = sw.Enabled ? (byte)1 : (byte)0;
                buf[off + 45] = 0;
                buf[off + 46] = 0;
                buf[off + 47] = 0;
            }
            AddBlob(Tag.PointColor, buf);
        }

        public void AddSelectiveColor(SelectiveColorSettings sc)
        {
            Span<byte> buf = stackalloc byte[148];
            BinaryPrimitives.WriteUInt32LittleEndian(buf.Slice(0, 4), sc.Method == SelectiveColorMethod.Absolute ? 1u : 0u);
            var bands = new[]
            {
                sc.Bands.Reds, sc.Bands.Yellows, sc.Bands.Greens,
                sc.Bands.Cyans, sc.Bands.Blues, sc.Bands.Magentas,
                sc.Bands.Whites, sc.Bands.Neutrals, sc.Bands.Blacks
            };
            for (int i = 0; i < bands.Length; i++)
            {
                var off = 4 + i * 16;
                BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(off + 0, 4), (float)bands[i].Cyan);
                BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(off + 4, 4), (float)bands[i].Magenta);
                BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(off + 8, 4), (float)bands[i].Yellow);
                BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(off + 12, 4), (float)bands[i].Black);
            }
            AddBlob(Tag.SelectiveColor, buf);
        }

        public void AddBwMixer(BwMixerSettings bw)
        {
            Span<byte> buf = stackalloc byte[32];
            var m = bw.Mixer;
            float[] weights =
            {
                (float)m.Red, (float)m.Orange, (float)m.Yellow, (float)m.Green,
                (float)m.Aqua, (float)m.Blue, (float)m.Purple, (float)m.Magenta
            };
            for (int i = 0; i < weights.Length; i++)
                BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(i * 4, 4), weights[i]);
            AddBlob(Tag.BwMixer, buf);
        }

        private static void WriteU32(List<byte> buf, uint value)
        {
            Span<byte> tmp = stackalloc byte[4];
            BinaryPrimitives.WriteUInt32LittleEndian(tmp, value);
            buf.AddRange(tmp);
        }

        private static void WriteF32(List<byte> buf, double value)
        {
            Span<byte> tmp = stackalloc byte[4];
            BinaryPrimitives.WriteSingleLittleEndian(tmp, (float)value);
            buf.AddRange(tmp);
        }

        private static void WriteF64(List<byte> buf, double value)
        {
            Span<byte> tmp = stackalloc byte[8];
            BinaryPrimitives.WriteDoubleLittleEndian(tmp, value);
            buf.AddRange(tmp);
        }

        private static void WriteLabel(List<byte> buf, string value)
        {
            if (string.IsNullOrEmpty(value))
            {
                WriteU32(buf, 0u);
                return;
            }
            var utf8 = Encoding.UTF8.GetBytes(value);
            WriteU32(buf, checked((uint)utf8.Length));
            buf.AddRange(utf8);
        }

        public void AddLocalMasks(LocalMaskStackSettings masks)
        {
            masks.Validate();
            var buf = new List<byte>(256);
            WriteU32(buf, LocalMasksBlobVersion);
            WriteU32(buf, checked((uint)masks.Layers.Count));
            foreach (var layer in masks.Layers)
            {
                WriteLabel(buf, layer.Id);
                WriteLabel(buf, layer.Name);
                buf.Add((byte)((layer.Enabled ? 1 : 0) | (layer.Inverted ? 2 : 0)));
                WriteF32(buf, layer.Amount);
                WriteU32(buf, checked((uint)layer.Components.Count));
                foreach (var comp in layer.Components)
                {
                    WriteLabel(buf, comp.Id);
                    WriteU32(buf, (uint)comp.Kind);
                    WriteU32(buf, (uint)comp.Op);
                    buf.Add((byte)((comp.Enabled ? 1 : 0) | (comp.Inverted ? 2 : 0)));
                    WriteF32(buf, comp.Opacity);
                    switch (comp.Kind)
                    {
                        case LocalMaskComponentKind.LinearGradient:
                        {
                            var p = comp.Linear!;
                            WriteF32(buf, p.Start.X);
                            WriteF32(buf, p.Start.Y);
                            WriteF32(buf, p.End.X);
                            WriteF32(buf, p.End.Y);
                            WriteF32(buf, p.Feather);
                            break;
                        }
                        case LocalMaskComponentKind.RadialGradient:
                        {
                            var p = comp.Radial!;
                            WriteF32(buf, p.Center.X);
                            WriteF32(buf, p.Center.Y);
                            WriteF32(buf, p.RadiusX);
                            WriteF32(buf, p.RadiusY);
                            WriteF32(buf, p.RotationDeg);
                            WriteF32(buf, p.Feather);
                            WriteF32(buf, p.Midpoint);
                            break;
                        }
                        case LocalMaskComponentKind.Brush:
                        {
                            var p = comp.Brush!;
                            WriteU32(buf, checked((uint)p.Strokes.Count));
                            foreach (var s in p.Strokes)
                            {
                                WriteF32(buf, s.Radius);
                                WriteF32(buf, s.Feather);
                                WriteF32(buf, s.Flow);
                                WriteF32(buf, s.Density);
                                buf.Add((byte)((s.AutoMask ? 1 : 0) | (s.Erase ? 2 : 0)));
                                WriteU32(buf, checked((uint)s.Points.Count));
                                foreach (var pt in s.Points)
                                {
                                    WriteF32(buf, pt.X);
                                    WriteF32(buf, pt.Y);
                                }
                            }
                            break;
                        }
                        case LocalMaskComponentKind.LuminanceRange:
                        {
                            var p = comp.LuminanceRange!;
                            WriteF32(buf, p.Low);
                            WriteF32(buf, p.High);
                            WriteF32(buf, p.LowFeather);
                            WriteF32(buf, p.HighFeather);
                            break;
                        }
                        case LocalMaskComponentKind.ColorRange:
                        {
                            var p = comp.ColorRange!;
                            WriteF32(buf, p.SrcHue);
                            WriteF32(buf, p.SrcSaturation);
                            WriteF32(buf, p.SrcLuminance);
                            WriteF32(buf, p.Range);
                            WriteF32(buf, p.HueRange);
                            WriteF32(buf, p.SatRange);
                            WriteF32(buf, p.LumRange);
                            break;
                        }
                        case LocalMaskComponentKind.LowSatProtect:
                        {
                            var p = comp.LowSatProtect!;
                            WriteF32(buf, p.Threshold);
                            WriteF32(buf, p.Feather);
                            WriteF32(buf, p.Strength);
                            break;
                        }
                        case LocalMaskComponentKind.Raster:
                            WriteU32(buf, (uint)comp.Raster!.Width);
                            WriteU32(buf, (uint)comp.Raster.Height);
                            WriteF32(buf, (float)comp.Raster.Feather); foreach (var edge in comp.Raster.Rect.Edges) WriteF32(buf, edge);
                            WriteLabel(buf, comp.Raster.Source ?? "");
                            WriteLabel(buf, comp.Raster.Data);
                            break;
                    }
                }
                var a = layer.Adjustments;
                WriteF32(buf, a.ExposureEv);
                WriteF32(buf, a.Contrast);
                WriteF32(buf, a.Highlights);
                WriteF32(buf, a.Shadows);
                WriteF32(buf, a.BlackPoint);
                WriteF32(buf, a.WhitePoint);
                WriteF32(buf, a.Temperature);
                WriteF32(buf, a.Tint);
                WriteF32(buf, a.Saturation);
                WriteF32(buf, a.HueShift);
                WriteF32(buf, a.Texture);
                WriteF32(buf, a.Clarity);
                WriteF32(buf, a.Dehaze);
                WriteF32(buf, a.Sharpening);
                WriteF32(buf, a.Denoise);
                var isCustomCurve = a.ToneCurve.Mode == ToneCurveMode.Custom;
                WriteU32(buf, isCustomCurve ? 1u : 0u);
                var ptCount = isCustomCurve ? checked((uint)a.ToneCurve.Points.Count) : 0u;
                WriteU32(buf, ptCount);
                if (isCustomCurve)
                {
                    foreach (var pt in a.ToneCurve.Points)
                    {
                        WriteF64(buf, pt.X);
                        WriteF64(buf, pt.Y);
                    }
                }
            }
            AddBlob(Tag.LocalMasks, CollectionsMarshal.AsSpan(buf));
        }

        public void AddSpotHeal(SpotHealSettings spot)
        {
            spot.Validate();
            var buf = new List<byte>(128);
            WriteU32(buf, SpotHealBlobVersion);
            WriteU32(buf, checked((uint)spot.Items.Count));
            foreach (var item in spot.Items)
            {
                WriteLabel(buf, item.Id);
                buf.Add((byte)item.Mode);
                buf.Add((byte)item.Shape);
                buf.Add((byte)item.SourceMode);
                buf.Add((byte)(item.Enabled ? 1 : 0));
                WriteF32(buf, item.Radius);
                WriteF32(buf, item.Feather);
                WriteF32(buf, item.Opacity);
                WriteF32(buf, item.Target.X);
                WriteF32(buf, item.Target.Y);
                var src = item.Source ?? new SpotHealPoint(0.5, 0.5);
                WriteF32(buf, src.X);
                WriteF32(buf, src.Y);
                var pts = item.Shape == SpotHealShape.Stroke ? item.Points : null;
                var count = pts != null ? checked((uint)pts.Count) : 0u;
                WriteU32(buf, count);
                if (pts != null)
                {
                    foreach (var pt in pts)
                    {
                        WriteF32(buf, pt.X);
                        WriteF32(buf, pt.Y);
                    }
                }
            }
            AddBlob(Tag.SpotHeal, CollectionsMarshal.AsSpan(buf));
        }

        public void AddWavelet(DenoiseSettings wavelet)
        {
            Span<byte> buf = stackalloc byte[16];
            BinaryPrimitives.WriteUInt32LittleEndian(buf.Slice(0, 4), wavelet.Enabled ? 1u : 0u);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(4, 4), (float)wavelet.Luma);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(8, 4), (float)wavelet.Chroma);
            BinaryPrimitives.WriteSingleLittleEndian(buf.Slice(12, 4), (float)wavelet.Coarse);
            AddBlob(Tag.WaveletDenoise, buf);
        }

        public void AddRawRecord(Tag tag, ValueType valueType, byte flags, ReadOnlySpan<byte> data)
        {
            if (mode == FrameMode.Sdr && IsHdrOnlyTag(tag))
                throw new InvalidOperationException($"HDR-only tag {tag} rejected in SDR frame.");
            if (mode == FrameMode.Hdr && IsSdrOnlyTag(tag))
                throw new InvalidOperationException($"SDR-only tag {tag} rejected in HDR frame.");
            if (!seenTags.Add(tag))
                throw new InvalidOperationException($"Duplicate RFB1 tag {tag}.");

            if (tag == Tag.HslAll)
            {
                if (sawHslIndividual)
                    throw new InvalidOperationException("Cannot mix HslAll with individual HSL tags in one RFB1 frame.");
                sawHslAll = true;
            }
            else if (IsIndividualHslTag(tag))
            {
                if (sawHslAll)
                    throw new InvalidOperationException("Cannot mix individual HSL tags with HslAll in one RFB1 frame.");
                sawHslIndividual = true;
            }

            if (tag == Tag.HdrCamDevPresent)
            {
                bool present = (flags & FlagIsNull) == 0 && data.Length == 1 && data[0] != 0;
                if (!present)
                {
                    if (sawCamDevField)
                        throw new InvalidOperationException("HdrCamDevPresent=false conflicts with camera_development tags.");
                    sawCamDevFalse = true;
                }
            }
            else if (IsCamDevFieldTag(tag))
            {
                if (sawCamDevFalse)
                    throw new InvalidOperationException($"Camera development tag {tag} conflicts with HdrCamDevPresent=false.");
                sawCamDevField = true;
            }

            if ((flags & FlagIsNull) != 0 && data.Length != 0)
                throw new ArgumentException("RFB1 IS_NULL record must have empty payload.");

            Span<byte> header = stackalloc byte[RecordHeaderBytes];
            BinaryPrimitives.WriteUInt16LittleEndian(header.Slice(0, 2), (ushort)tag);
            header[2] = (byte)valueType;
            header[3] = flags;
            BinaryPrimitives.WriteUInt32LittleEndian(header.Slice(4, 4), (uint)data.Length);

            payload.AddRange(header);
            if (!data.IsEmpty)
                payload.AddRange(data);
            recordCount++;
        }

        public byte[] Build()
        {
            var totalBytes = FrameHeaderBytes + payload.Count;
            if (totalBytes > MaxFrameBytes)
                throw new InvalidOperationException($"RFB1 frame exceeds maximum size of {MaxFrameBytes} bytes.");

            var frame = new byte[totalBytes];
            frame[0] = (byte)'R';
            frame[1] = (byte)'F';
            frame[2] = (byte)'B';
            frame[3] = (byte)'1';
            BinaryPrimitives.WriteUInt16LittleEndian(frame.AsSpan(4, 2), WireVersion);
            var modeFlags = (ushort)((ushort)op | (mode == FrameMode.Hdr ? ModeKindHdrBit : 0));
            BinaryPrimitives.WriteUInt16LittleEndian(frame.AsSpan(6, 2), modeFlags);
            BinaryPrimitives.WriteUInt32LittleEndian(frame.AsSpan(8, 4), recordCount);
            BinaryPrimitives.WriteUInt32LittleEndian(frame.AsSpan(12, 4), (uint)payload.Count);
            payload.CopyTo(frame, FrameHeaderBytes);
            return frame;
        }
    }

    internal sealed partial record SdrSnapshot(
        uint SchemaVersion,
        uint ProcessingVersion,
        uint RawDetail,
        uint X3fMode,
        bool RasterInput,
        string? LookPath,
        float LookStrength,
        bool MasterRecipeActive,
        float MasterRecipeStrength,
        bool MasterRecipeCustomWb,
        float MasterRecipeTempKelvin,
        float MasterRecipeTint,
        uint MasterRecipeWbPolicy,
        float ExposureEv,
        uint ExposureMode,
        float Brightness,
        float Contrast,
        float Highlights,
        float Shadows,
        float SCurve,
        ToneCurveShape ToneCurveMaster,
        ToneCurveShape ToneCurveRed,
        ToneCurveShape ToneCurveGreen,
        ToneCurveShape ToneCurveBlue,
        bool CurveApplyToLuminosity,
        ToneCurveParametric ParametricCurve,
        float BlackPoint,
        float WhitePoint,
        float Vibrance,
        uint WbMode,
        float WbTempKelvin,
        float WbTint,
        float Saturation,
        ColorGradingWheel GradingShadows,
        ColorGradingWheel GradingMidtones,
        ColorGradingWheel GradingHighlights,
        ColorGradingWheel GradingGlobal,
        float GradingBlending,
        float GradingBalance,
        ImmutableArray<float> Hsl24,
        float CalShadowTint,
        float CalRedHue,
        float CalRedSat,
        float CalGreenHue,
        float CalGreenSat,
        float CalBlueHue,
        float CalBlueSat,
        PointColorSettings PointColor,
        SelectiveColorSettings SelectiveColor,
        bool BwEnabled,
        BwMixerSettings BwMixer,
        float VignetteAmount,
        float VignetteMidpoint,
        float VignetteRoundness,
        float VignetteFeather,
        float VignetteHighlights,
        float GrainAmount,
        float GrainSize,
        float GrainRoughness,
        uint GrainToneCurve,
        uint GrainFormatPreset,
        float Clarity,
        float Dehaze,
        float Texture,
        float HalationAmount,
        float HalationThreshold,
        float HalationRadius,
        float HalationHue,
        float BloomAmount,
        float BloomThreshold,
        float BloomRadius,
        float Sharpening,
        bool SharpenV2Luminance,
        float SharpenV2Radius,
        float SharpenV2Detail,
        float SharpenV2Masking,
        int RawNoiseReduction,
        int ChromaDenoise,
        DenoiseSettings Wavelet,
        float? AiDenoiseBlend,
        uint AiDenoiseMode,
        float CropX,
        float CropY,
        float CropWidth,
        float CropHeight,
        int QuarterTurns,
        bool FlipHorizontal,
        bool FlipVertical,
        float StraightenDegrees,
        float PerspectiveHorizontal,
        float PerspectiveVertical,
        bool LensDistortion,
        bool LensTca,
        bool LensVignetting,
        bool LensAutoCrop,
        string? LensProfileId,
        float DefringePurpleAmount,
        float DefringePurpleHue,
        float DefringeGreenAmount,
        float DefringeGreenHue,
        uint OutputSharpening,
        LocalMaskStackSettings LocalMasks,
        SpotHealSettings SpotHeal,
        uint OutputFormat = 0u,
        uint TiffCompression = 0u,
        uint ExportColorSpace = 0u,
        uint InputProfileSource = 0u,
        string? InputProfilePath = null,
        string? InputProfileSha256 = null,
        string? InputProfileName = null,
        string? InputProfileCameraModel = null,
        uint InputProfileDngIndex = 0u,
        uint InputProfileFlags = 3u, CaptureSharpeningSettings? CaptureSharpening = null)
    {
        public static SdrSnapshot FromSdr(
            Adjustments settings,
            bool isRaster,
            bool includeDenoise = true,
            OutputSharpening outputSharpening = RawLab.Windows.OutputSharpening.Off,
            string? lutPath = null,
            ExportFormat? outputFormat = null,
            TiffCompression tiffCompression = RawLab.Windows.TiffCompression.Deflate,
            ExportColorSpace exportColorSpace = RawLab.Windows.ExportColorSpace.Srgb,
            string? inputProfilePath = null,
            bool includeInputProfile = true)
        {
            var processingVersion = checked((uint)ProcessingIdentity.Require(settings.Processing).Version);
            var tone = settings.RenderToneControls;
            var atmosphere = settings.RenderAtmosphere;
            var grading = settings.RenderGrading;
            var curve = settings.RenderCurve;
            var hsl = settings.RenderHsl;
            var geometry = settings.Geometry;
            var effects = settings.RenderEffects;
            var denoise = settings.Denoise;
            var calibration = settings.RenderCalibration;
            var pointColor = settings.PointColor;
            var selectiveColor = settings.RenderSelectiveColor;
            var bwMixer = settings.BwMixer;
            var sharpenV2 = settings.SharpenV2;
            var filmOptics = settings.RenderFilmOptics;
            var localMasks = settings.LocalMasks.Copy();
            localMasks.Validate();
            var spotHeal = settings.SpotHeal.Copy();
            spotHeal.Validate();

            var rasterRelativeActive = isRaster && settings.MasterRecipeID == null &&
                (settings[Parameter.Temperature] != 6500 || settings[Parameter.Tint] != 0);
            var hasV12Features = curve.HasV2Extensions || grading.HasV2Extensions || rasterRelativeActive ||
                outputSharpening != RawLab.Windows.OutputSharpening.Off;
            var hasV14Features = !calibration.IsDefault || !pointColor.IsDefault || !selectiveColor.IsDefault ||
                !bwMixer.IsDefault || !sharpenV2.IsDefault || !filmOptics.IsDefault ||
                atmosphere.Texture != 0 || effects.GrainToneCurve != RawLab.Windows.GrainToneCurve.Legacy ||
                effects.GrainFormatPreset != RawLab.Windows.GrainFormatPreset.Custom || settings.Lens.HasDefringeSettings;
            var csEff = ResolveSdrCaptureSharpening(settings, isRaster, processingVersion);
            var activeInputProfile = includeInputProfile &&
                !isRaster &&
                ProcessingIdentity.HasRawFrontEndV4((int)processingVersion) &&
                settings.InputProfile is { IsValid: true } ip &&
                (!ip.IsDcpFile || !string.IsNullOrEmpty(inputProfilePath))
                ? ip
                : null;
            var hasInputProfile = activeInputProfile != null;
            var hasV22Features = !localMasks.IsDefault || !spotHeal.IsDefault;
            var effectiveOutputFormat = outputFormat ?? ExportFormat.Jpeg;
            var effectiveColorSpace = effectiveOutputFormat.SupportsExportColorSpace() ? exportColorSpace : RawLab.Windows.ExportColorSpace.Srgb;
            var effectiveTiffCompression = effectiveOutputFormat.SupportsTiffCompression() ? tiffCompression : RawLab.Windows.TiffCompression.Deflate;
            var hasV24OutputOptions = effectiveOutputFormat == ExportFormat.Tiff ||
                effectiveTiffCompression != RawLab.Windows.TiffCompression.Deflate ||
                effectiveColorSpace != RawLab.Windows.ExportColorSpace.Srgb;
            uint schemaVersion = localMasks.HasRaster ? 28u : csEff.RequiresSchemaV27 ? 27u : hasInputProfile ? 25u : hasV24OutputOptions ? 24u : csEff.IsLegacyV4SimpleOff ? 23u : hasV22Features ? 22u : hasV14Features ? 20u : curve.HasFreeEndpointX ? 18u : hasV12Features ? 17u : (isRaster ? 5u : 7u);

            uint exposureMode = isRaster ? 2u : settings.ExposureMode is >= 0 and <= 3 ? (uint)settings.ExposureMode : 3u;

            var scale = settings.MasterRecipeID == null ? 1.0 : settings[Parameter.Strength];

            uint wbMode;
            float wbTemp;
            float wbTint;
            bool masterActive = false;
            float masterStrength = 1.0f;
            bool masterCustomWb = false;
            float masterTemp = 6500.0f;
            float masterTint = 0.0f;

            if (isRaster)
            {
                if (rasterRelativeActive)
                {
                    wbMode = WbModeRasterRelative;
                    wbTemp = (float)settings[Parameter.Temperature];
                    wbTint = (float)settings[Parameter.Tint];
                }
                else
                {
                    wbMode = WbModeAsShot;
                    wbTemp = 6500.0f;
                    wbTint = 0.0f;
                }
            }
            else if (settings.MasterRecipeID != null)
            {
                var customWb = !settings.CameraWhiteBalance;
                var strength = Math.Clamp(settings[Parameter.Strength], 0.0, 2.0);
                var tint = settings[Parameter.Tint];
                wbMode = WbModeAsShot;
                wbTemp = 6500.0f;
                wbTint = 0.0f;
                masterActive = true;
                masterStrength = (float)strength;
                masterCustomWb = customWb;
                masterTemp = customWb ? (float)settings[Parameter.Temperature] : 6500.0f;
                masterTint = (!customWb && (strength == 0.0 || tint == 0.0)) ? 0.0f : (float)tint;
            }
            else if (!settings.CameraWhiteBalance)
            {
                wbMode = WbModeCustom;
                wbTemp = (float)settings[Parameter.Temperature];
                wbTint = (float)settings[Parameter.Tint];
            }
            else
            {
                wbMode = WbModeAsShot;
                wbTemp = 6500.0f;
                wbTint = 0.0f;
            }

            var hslArr = hsl.Values.Select(v => (float)v).ToImmutableArray();
            var lookNorm = string.IsNullOrEmpty(lutPath) ? null : lutPath;
            var profileNorm = string.IsNullOrEmpty(settings.Lens.CoreProfileId) ? null : settings.Lens.CoreProfileId;
            float? aiBlend = settings.AIDenoiseEnabled
                ? (float)Math.Clamp(settings.AIDenoiseStrength / 100.0, 0.0, 1.0)
                : 1.0f;

            return new SdrSnapshot(
                SchemaVersion: schemaVersion,
                ProcessingVersion: processingVersion,
                RawDetail: csEff.Enabled ? 1u : 0u,
                X3fMode: isRaster || hasInputProfile ? 0u : (uint)settings.X3fMode,
                RasterInput: isRaster,
                LookPath: lookNorm,
                LookStrength: lookNorm != null ? (float)Math.Clamp(settings[Parameter.Strength], 0.0, 2.0) : 1.0f,
                MasterRecipeActive: masterActive,
                MasterRecipeStrength: masterStrength,
                MasterRecipeCustomWb: masterCustomWb,
                MasterRecipeTempKelvin: masterTemp,
                MasterRecipeTint: masterTint,
                MasterRecipeWbPolicy: 0u,
                ExposureEv: (float)(settings[Parameter.Exposure] * scale),
                ExposureMode: exposureMode,
                Brightness: 1.0f,
                Contrast: (float)Math.Clamp(1.0 + (settings[Parameter.Contrast] - 1.0) * scale, 0.0, 2.0),
                Highlights: (float)Math.Clamp(settings[Parameter.Highlights] * scale, -1.0, 1.0),
                Shadows: (float)Math.Clamp(settings[Parameter.Shadows] * scale, -1.0, 1.0),
                SCurve: curve.Mode != ToneCurveMode.Custom ? (float)Math.Clamp(settings[Parameter.ToneCurve] * settings.RefinementScale, -1.0, 1.0) : 0.0f,
                ToneCurveMaster: curve.Master,
                ToneCurveRed: curve.Channels.Red,
                ToneCurveGreen: curve.Channels.Green,
                ToneCurveBlue: curve.Channels.Blue,
                CurveApplyToLuminosity: curve.ApplyToLuminosity,
                ParametricCurve: curve.Parametric,
                BlackPoint: (float)(tone.BlackPoint / 100.0),
                WhitePoint: (float)(tone.WhitePoint / 100.0),
                Vibrance: (float)(tone.Vibrance / 100.0),
                WbMode: wbMode,
                WbTempKelvin: wbTemp,
                WbTint: wbTint,
                Saturation: (float)Math.Clamp(1.0 + (settings[Parameter.Saturation] - 1.0) * scale, 0.0, 2.0),
                GradingShadows: grading.Shadows,
                GradingMidtones: grading.Midtones,
                GradingHighlights: grading.Highlights,
                GradingGlobal: grading.Global,
                GradingBlending: (float)grading.Blending,
                GradingBalance: (float)grading.Balance,
                Hsl24: hslArr,
                CalShadowTint: (float)calibration.ShadowTint,
                CalRedHue: (float)calibration.RedHue,
                CalRedSat: (float)calibration.RedSaturation,
                CalGreenHue: (float)calibration.GreenHue,
                CalGreenSat: (float)calibration.GreenSaturation,
                CalBlueHue: (float)calibration.BlueHue,
                CalBlueSat: (float)calibration.BlueSaturation,
                PointColor: pointColor,
                SelectiveColor: selectiveColor,
                BwEnabled: bwMixer.Enabled,
                BwMixer: bwMixer,
                VignetteAmount: (float)effects.VignetteAmount,
                VignetteMidpoint: (float)effects.VignetteMidpoint,
                VignetteRoundness: (float)effects.VignetteRoundness,
                VignetteFeather: (float)effects.VignetteFeather,
                VignetteHighlights: (float)effects.VignetteHighlights,
                GrainAmount: (float)effects.GrainAmount,
                GrainSize: (float)effects.GrainSize,
                GrainRoughness: (float)effects.GrainRoughness,
                GrainToneCurve: (uint)effects.GrainToneCurve,
                GrainFormatPreset: (uint)effects.GrainFormatPreset,
                Clarity: (float)(atmosphere.Clarity / 100.0),
                Dehaze: (float)(atmosphere.Dehaze / 100.0),
                Texture: (float)(atmosphere.Texture / 100.0),
                HalationAmount: (float)filmOptics.HalationAmount,
                HalationThreshold: (float)filmOptics.HalationThreshold,
                HalationRadius: (float)filmOptics.HalationRadius,
                HalationHue: (float)filmOptics.HalationHue,
                BloomAmount: (float)filmOptics.BloomAmount,
                BloomThreshold: (float)filmOptics.BloomThreshold,
                BloomRadius: (float)filmOptics.BloomRadius,
                Sharpening: (float)Math.Clamp(settings[Parameter.Sharpening], 0.0, 2.0),
                SharpenV2Luminance: sharpenV2.LuminanceV2,
                SharpenV2Radius: (float)sharpenV2.Radius,
                SharpenV2Detail: (float)sharpenV2.Detail,
                SharpenV2Masking: (float)sharpenV2.Masking,
                RawNoiseReduction: 0,
                ChromaDenoise: includeDenoise ? settings.DisplayChromaDenoise : 0,
                Wavelet: includeDenoise ? denoise : new DenoiseSettings(false, 0, 46, 50),
                AiDenoiseBlend: aiBlend,
                AiDenoiseMode: string.Equals(settings.AIDenoiseMode, "quality", StringComparison.Ordinal) ? 1u : 0u,
                CropX: (float)geometry.CropX,
                CropY: (float)geometry.CropY,
                CropWidth: (float)geometry.CropWidth,
                CropHeight: (float)geometry.CropHeight,
                QuarterTurns: geometry.QuarterTurns,
                FlipHorizontal: geometry.FlipHorizontal,
                FlipVertical: geometry.FlipVertical,
                StraightenDegrees: (float)geometry.StraightenDegrees,
                PerspectiveHorizontal: (float)geometry.PerspectiveHorizontal,
                PerspectiveVertical: (float)geometry.PerspectiveVertical,
                LensDistortion: settings.Lens.Distortion,
                LensTca: settings.Lens.Tca,
                LensVignetting: settings.Lens.Vignetting,
                LensAutoCrop: settings.Lens.AutoCrop,
                LensProfileId: profileNorm,
                DefringePurpleAmount: (float)settings.Lens.DefringePurpleAmount,
                DefringePurpleHue: (float)settings.Lens.DefringePurpleHue,
                DefringeGreenAmount: (float)settings.Lens.DefringeGreenAmount,
                DefringeGreenHue: (float)settings.Lens.DefringeGreenHue,
                OutputSharpening: (uint)outputSharpening,
                LocalMasks: localMasks,
                SpotHeal: spotHeal,
                OutputFormat: checked((uint)effectiveOutputFormat.NativeValue()),
                TiffCompression: checked((uint)effectiveTiffCompression.NativeValue()),
                ExportColorSpace: (uint)effectiveColorSpace,
                InputProfileSource: activeInputProfile == null ? 0u : (activeInputProfile.IsDcpFile ? 1u : 2u),
                InputProfilePath: activeInputProfile is { IsDcpFile: true } ? inputProfilePath : null,
                InputProfileSha256: activeInputProfile == null || string.IsNullOrEmpty(activeInputProfile.Sha256) ? null : activeInputProfile.Sha256,
                InputProfileName: activeInputProfile == null || string.IsNullOrEmpty(activeInputProfile.ProfileName) ? null : activeInputProfile.ProfileName,
                InputProfileCameraModel: activeInputProfile == null || string.IsNullOrEmpty(activeInputProfile.UniqueCameraModel) ? null : activeInputProfile.UniqueCameraModel,
                InputProfileDngIndex: activeInputProfile is { IsDngEmbedded: true, DngProfileIndex: { } dngIdx } ? checked((uint)dngIdx) : 0u,
                InputProfileFlags: activeInputProfile?.FlagBitmask ?? 3u, CaptureSharpening: csEff);
        }

        public bool CanPatchFrom(SdrSnapshot previous) =>
            !(previous.AiDenoiseBlend.HasValue && !AiDenoiseBlend.HasValue) && CanPatchCaptureSharpeningFrom(previous);

        private static void AppendNullableUtf8(FrameBuilder fb, Tag tag, string? value)
        {
            if (string.IsNullOrEmpty(value)) fb.AddNull(tag, ValueType.Utf8);
            else fb.AddUtf8(tag, value);
        }

        private void AppendFullInputProfile(FrameBuilder fb)
        {
            if (InputProfileSource == 0u) return;
            fb.AddU32(Tag.InputProfileSource, InputProfileSource);
            if (InputProfileSource == 1u && !string.IsNullOrEmpty(InputProfilePath))
                fb.AddUtf8(Tag.InputProfilePath, InputProfilePath);
            if (!string.IsNullOrEmpty(InputProfileSha256))
                fb.AddUtf8(Tag.InputProfileSha256, InputProfileSha256);
            if (!string.IsNullOrEmpty(InputProfileName))
                fb.AddUtf8(Tag.InputProfileName, InputProfileName);
            if (!string.IsNullOrEmpty(InputProfileCameraModel))
                fb.AddUtf8(Tag.InputProfileCameraModel, InputProfileCameraModel);
            if (InputProfileSource == 2u)
                fb.AddU32(Tag.InputProfileDngIndex, InputProfileDngIndex);
            fb.AddU32(Tag.InputProfileFlags, InputProfileFlags);
        }

        private void AppendInputProfilePatch(FrameBuilder fb, SdrSnapshot prev)
        {
            if (InputProfileSource == prev.InputProfileSource &&
                string.Equals(InputProfilePath, prev.InputProfilePath, StringComparison.Ordinal) &&
                string.Equals(InputProfileSha256, prev.InputProfileSha256, StringComparison.Ordinal) &&
                string.Equals(InputProfileName, prev.InputProfileName, StringComparison.Ordinal) &&
                string.Equals(InputProfileCameraModel, prev.InputProfileCameraModel, StringComparison.Ordinal) &&
                InputProfileDngIndex == prev.InputProfileDngIndex &&
                InputProfileFlags == prev.InputProfileFlags)
            {
                return;
            }
            if (InputProfileSource == 0u)
            {
                if (prev.InputProfileSource != 0u)
                    fb.AddU32(Tag.InputProfileSource, 0u);
                return;
            }
            if (prev.InputProfileSource == 0u)
            {
                AppendFullInputProfile(fb);
                return;
            }
            if (InputProfileSource != prev.InputProfileSource)
                fb.AddU32(Tag.InputProfileSource, InputProfileSource);
            if (!string.Equals(InputProfilePath, prev.InputProfilePath, StringComparison.Ordinal) ||
                (prev.InputProfileSource == 1u && InputProfileSource == 2u))
            {
                AppendNullableUtf8(fb, Tag.InputProfilePath, InputProfilePath);
            }
            if (!string.Equals(InputProfileSha256, prev.InputProfileSha256, StringComparison.Ordinal))
                AppendNullableUtf8(fb, Tag.InputProfileSha256, InputProfileSha256);
            if (!string.Equals(InputProfileName, prev.InputProfileName, StringComparison.Ordinal))
                AppendNullableUtf8(fb, Tag.InputProfileName, InputProfileName);
            if (!string.Equals(InputProfileCameraModel, prev.InputProfileCameraModel, StringComparison.Ordinal))
                AppendNullableUtf8(fb, Tag.InputProfileCameraModel, InputProfileCameraModel);
            if (InputProfileSource == 2u && (prev.InputProfileSource != 2u || InputProfileDngIndex != prev.InputProfileDngIndex))
                fb.AddU32(Tag.InputProfileDngIndex, InputProfileDngIndex);
            if (InputProfileFlags != prev.InputProfileFlags)
                fb.AddU32(Tag.InputProfileFlags, InputProfileFlags);
        }

        public byte[] EncodeFullSnapshot()
        {
            var fb = new FrameBuilder(FrameOp.FullSnapshot, FrameMode.Sdr);
            fb.AddU32(Tag.SchemaVersion, SchemaVersion);
            fb.AddU32(Tag.ProcessingVersion, ProcessingVersion);
            AppendFullCaptureSharpening(fb);
            AppendFullInputProfile(fb);
            fb.AddU32(Tag.X3fMode, X3fMode);
            fb.AddBool(Tag.RasterInput, RasterInput);
            fb.AddU32(Tag.OutputSharpening, OutputSharpening);
            if (OutputFormat != 0u) fb.AddU32(Tag.OutputFormat, OutputFormat);
            if (OutputFormat == (uint)Native.OutputTiff || TiffCompression != 0u)
                fb.AddU32(Tag.TiffCompression, TiffCompression);
            if (ExportColorSpace != 0u) fb.AddU32(Tag.ExportColorSpace, ExportColorSpace);

            if (LookPath == null) fb.AddNull(Tag.LookPath, ValueType.Utf8);
            else fb.AddUtf8(Tag.LookPath, LookPath);
            fb.AddF32(Tag.LookStrength, LookStrength);

            fb.AddBool(Tag.MasterRecipeActive, MasterRecipeActive);
            fb.AddF32(Tag.MasterRecipeStrength, MasterRecipeStrength);
            fb.AddBool(Tag.MasterRecipeCustomWb, MasterRecipeCustomWb);
            fb.AddF32(Tag.MasterRecipeTempKelvin, MasterRecipeTempKelvin);
            fb.AddF32(Tag.MasterRecipeTint, MasterRecipeTint);
            fb.AddU32(Tag.MasterRecipeWbPolicy, MasterRecipeWbPolicy);

            fb.AddF32(Tag.ExposureEv, ExposureEv);
            fb.AddU32(Tag.ExposureMode, ExposureMode);
            fb.AddF32(Tag.Brightness, Brightness);
            fb.AddF32(Tag.Contrast, Contrast);
            fb.AddF32(Tag.Highlights, Highlights);
            fb.AddF32(Tag.Shadows, Shadows);
            fb.AddF32(Tag.SCurve, SCurve);
            fb.AddToneCurve(Tag.ToneCurveMaster, ToneCurveMaster);
            fb.AddToneCurve(Tag.ToneCurveRed, ToneCurveRed);
            fb.AddToneCurve(Tag.ToneCurveGreen, ToneCurveGreen);
            fb.AddToneCurve(Tag.ToneCurveBlue, ToneCurveBlue);
            fb.AddBool(Tag.CurveApplyToLuminosity, CurveApplyToLuminosity);
            fb.AddParametricCurve(ParametricCurve);
            fb.AddF32(Tag.ToneBlackPoint, BlackPoint);
            fb.AddF32(Tag.ToneWhitePoint, WhitePoint);
            fb.AddF32(Tag.ColorVibrance, Vibrance);

            fb.AddU32(Tag.WbMode, WbMode);
            fb.AddF32(Tag.WbTempKelvin, WbTempKelvin);
            fb.AddF32(Tag.WbTint, WbTint);
            fb.AddF32(Tag.Saturation, Saturation);
            fb.AddGradingWheel(Tag.GradingShadows, GradingShadows);
            fb.AddGradingWheel(Tag.GradingMidtones, GradingMidtones);
            fb.AddGradingWheel(Tag.GradingHighlights, GradingHighlights);
            fb.AddGradingWheel(Tag.GradingGlobal, GradingGlobal);
            fb.AddF32(Tag.GradingBlending, GradingBlending);
            fb.AddF32(Tag.GradingBalance, GradingBalance);
            fb.AddHslAll(Hsl24.AsSpan());

            fb.AddF32(Tag.CalShadowTint, CalShadowTint);
            fb.AddF32(Tag.CalRedHue, CalRedHue);
            fb.AddF32(Tag.CalRedSat, CalRedSat);
            fb.AddF32(Tag.CalGreenHue, CalGreenHue);
            fb.AddF32(Tag.CalGreenSat, CalGreenSat);
            fb.AddF32(Tag.CalBlueHue, CalBlueHue);
            fb.AddF32(Tag.CalBlueSat, CalBlueSat);
            fb.AddPointColor(PointColor);
            fb.AddSelectiveColor(SelectiveColor);
            fb.AddBool(Tag.BwEnabled, BwEnabled);
            fb.AddBwMixer(BwMixer);

            fb.AddF32(Tag.VignetteAmount, VignetteAmount);
            fb.AddF32(Tag.VignetteMidpoint, VignetteMidpoint);
            fb.AddF32(Tag.VignetteRoundness, VignetteRoundness);
            fb.AddF32(Tag.VignetteFeather, VignetteFeather);
            fb.AddF32(Tag.VignetteHighlights, VignetteHighlights);
            fb.AddF32(Tag.GrainAmount, GrainAmount);
            fb.AddF32(Tag.GrainSize, GrainSize);
            fb.AddF32(Tag.GrainRoughness, GrainRoughness);
            fb.AddU32(Tag.GrainToneCurve, GrainToneCurve);
            fb.AddU32(Tag.GrainFormatPreset, GrainFormatPreset);
            fb.AddF32(Tag.AtmosphereClarity, Clarity);
            fb.AddF32(Tag.AtmosphereDehaze, Dehaze);
            fb.AddF32(Tag.AtmosphereTexture, Texture);
            fb.AddF32(Tag.HalationAmount, HalationAmount);
            fb.AddF32(Tag.HalationThreshold, HalationThreshold);
            fb.AddF32(Tag.HalationRadius, HalationRadius);
            fb.AddF32(Tag.HalationHue, HalationHue);
            fb.AddF32(Tag.BloomAmount, BloomAmount);
            fb.AddF32(Tag.BloomThreshold, BloomThreshold);
            fb.AddF32(Tag.BloomRadius, BloomRadius);

            fb.AddF32(Tag.Sharpening, Sharpening);
            fb.AddBool(Tag.SharpenV2Luminance, SharpenV2Luminance);
            fb.AddF32(Tag.SharpenV2Radius, SharpenV2Radius);
            fb.AddF32(Tag.SharpenV2Detail, SharpenV2Detail);
            fb.AddF32(Tag.SharpenV2Masking, SharpenV2Masking);
            fb.AddI32(Tag.RawNoiseReduction, RawNoiseReduction);
            fb.AddI32(Tag.ChromaDenoise, ChromaDenoise);
            fb.AddWavelet(Wavelet);
            if (AiDenoiseBlend is { } blend)
                fb.AddF32(Tag.AiDenoiseBlend, blend);
            if (AiDenoiseMode != 0)
                fb.AddU32(Tag.AiDenoiseMode, AiDenoiseMode);

            fb.AddF32(Tag.CropX, CropX);
            fb.AddF32(Tag.CropY, CropY);
            fb.AddF32(Tag.CropWidth, CropWidth);
            fb.AddF32(Tag.CropHeight, CropHeight);
            fb.AddI32(Tag.QuarterTurns, QuarterTurns);
            fb.AddBool(Tag.FlipHorizontal, FlipHorizontal);
            fb.AddBool(Tag.FlipVertical, FlipVertical);
            fb.AddF32(Tag.StraightenDegrees, StraightenDegrees);
            fb.AddF32(Tag.PerspectiveHorizontal, PerspectiveHorizontal);
            fb.AddF32(Tag.PerspectiveVertical, PerspectiveVertical);

            fb.AddBool(Tag.LensDistortion, LensDistortion);
            fb.AddBool(Tag.LensTca, LensTca);
            fb.AddBool(Tag.LensVignetting, LensVignetting);
            fb.AddBool(Tag.LensAutoCrop, LensAutoCrop);
            if (LensProfileId == null) fb.AddNull(Tag.LensProfileId, ValueType.Utf8);
            else fb.AddUtf8(Tag.LensProfileId, LensProfileId);
            fb.AddF32(Tag.DefringePurpleAmount, DefringePurpleAmount);
            fb.AddF32(Tag.DefringePurpleHue, DefringePurpleHue);
            fb.AddF32(Tag.DefringeGreenAmount, DefringeGreenAmount);
            fb.AddF32(Tag.DefringeGreenHue, DefringeGreenHue);
            if (!LocalMasks.IsDefault) fb.AddLocalMasks(LocalMasks);
            if (!SpotHeal.IsDefault) fb.AddSpotHeal(SpotHeal);
            return fb.Build();
        }

        public byte[] EncodeIncrementalPatch(SdrSnapshot prev)
        {
            var fb = new FrameBuilder(FrameOp.IncrementalPatch, FrameMode.Sdr);
            if (SchemaVersion != prev.SchemaVersion) fb.AddU32(Tag.SchemaVersion, SchemaVersion);
            if (ProcessingVersion != prev.ProcessingVersion) fb.AddU32(Tag.ProcessingVersion, ProcessingVersion);
            AppendCaptureSharpeningPatch(fb, prev);
            AppendInputProfilePatch(fb, prev);
            if (X3fMode != prev.X3fMode) fb.AddU32(Tag.X3fMode, X3fMode);
            if (RasterInput != prev.RasterInput) fb.AddBool(Tag.RasterInput, RasterInput);
            if (OutputSharpening != prev.OutputSharpening) fb.AddU32(Tag.OutputSharpening, OutputSharpening);
            if (OutputFormat != prev.OutputFormat) fb.AddU32(Tag.OutputFormat, OutputFormat);
            if (TiffCompression != prev.TiffCompression || (OutputFormat == (uint)Native.OutputTiff && prev.OutputFormat != (uint)Native.OutputTiff))
                fb.AddU32(Tag.TiffCompression, TiffCompression);
            if (ExportColorSpace != prev.ExportColorSpace) fb.AddU32(Tag.ExportColorSpace, ExportColorSpace);

            if (!string.Equals(LookPath, prev.LookPath, StringComparison.Ordinal))
            {
                if (LookPath == null) fb.AddNull(Tag.LookPath, ValueType.Utf8);
                else fb.AddUtf8(Tag.LookPath, LookPath);
            }
            if (LookStrength != prev.LookStrength) fb.AddF32(Tag.LookStrength, LookStrength);

            if (MasterRecipeActive != prev.MasterRecipeActive) fb.AddBool(Tag.MasterRecipeActive, MasterRecipeActive);
            if (MasterRecipeStrength != prev.MasterRecipeStrength) fb.AddF32(Tag.MasterRecipeStrength, MasterRecipeStrength);
            if (MasterRecipeCustomWb != prev.MasterRecipeCustomWb) fb.AddBool(Tag.MasterRecipeCustomWb, MasterRecipeCustomWb);
            if (MasterRecipeTempKelvin != prev.MasterRecipeTempKelvin) fb.AddF32(Tag.MasterRecipeTempKelvin, MasterRecipeTempKelvin);
            if (MasterRecipeTint != prev.MasterRecipeTint) fb.AddF32(Tag.MasterRecipeTint, MasterRecipeTint);
            if (MasterRecipeWbPolicy != prev.MasterRecipeWbPolicy) fb.AddU32(Tag.MasterRecipeWbPolicy, MasterRecipeWbPolicy);

            if (ExposureEv != prev.ExposureEv) fb.AddF32(Tag.ExposureEv, ExposureEv);
            if (ExposureMode != prev.ExposureMode) fb.AddU32(Tag.ExposureMode, ExposureMode);
            if (Brightness != prev.Brightness) fb.AddF32(Tag.Brightness, Brightness);
            if (Contrast != prev.Contrast) fb.AddF32(Tag.Contrast, Contrast);
            if (Highlights != prev.Highlights) fb.AddF32(Tag.Highlights, Highlights);
            if (Shadows != prev.Shadows) fb.AddF32(Tag.Shadows, Shadows);
            if (SCurve != prev.SCurve) fb.AddF32(Tag.SCurve, SCurve);
            if (ToneCurveMaster != prev.ToneCurveMaster) fb.AddToneCurve(Tag.ToneCurveMaster, ToneCurveMaster);
            if (ToneCurveRed != prev.ToneCurveRed) fb.AddToneCurve(Tag.ToneCurveRed, ToneCurveRed);
            if (ToneCurveGreen != prev.ToneCurveGreen) fb.AddToneCurve(Tag.ToneCurveGreen, ToneCurveGreen);
            if (ToneCurveBlue != prev.ToneCurveBlue) fb.AddToneCurve(Tag.ToneCurveBlue, ToneCurveBlue);
            if (CurveApplyToLuminosity != prev.CurveApplyToLuminosity) fb.AddBool(Tag.CurveApplyToLuminosity, CurveApplyToLuminosity);
            if (ParametricCurve != prev.ParametricCurve) fb.AddParametricCurve(ParametricCurve);
            if (BlackPoint != prev.BlackPoint) fb.AddF32(Tag.ToneBlackPoint, BlackPoint);
            if (WhitePoint != prev.WhitePoint) fb.AddF32(Tag.ToneWhitePoint, WhitePoint);
            if (Vibrance != prev.Vibrance) fb.AddF32(Tag.ColorVibrance, Vibrance);

            if (WbMode != prev.WbMode) fb.AddU32(Tag.WbMode, WbMode);
            if (WbTempKelvin != prev.WbTempKelvin) fb.AddF32(Tag.WbTempKelvin, WbTempKelvin);
            if (WbTint != prev.WbTint) fb.AddF32(Tag.WbTint, WbTint);
            if (Saturation != prev.Saturation) fb.AddF32(Tag.Saturation, Saturation);
            if (GradingShadows != prev.GradingShadows) fb.AddGradingWheel(Tag.GradingShadows, GradingShadows);
            if (GradingMidtones != prev.GradingMidtones) fb.AddGradingWheel(Tag.GradingMidtones, GradingMidtones);
            if (GradingHighlights != prev.GradingHighlights) fb.AddGradingWheel(Tag.GradingHighlights, GradingHighlights);
            if (GradingGlobal != prev.GradingGlobal) fb.AddGradingWheel(Tag.GradingGlobal, GradingGlobal);
            if (GradingBlending != prev.GradingBlending) fb.AddF32(Tag.GradingBlending, GradingBlending);
            if (GradingBalance != prev.GradingBalance) fb.AddF32(Tag.GradingBalance, GradingBalance);

            int hslChanged = 0;
            for (int i = 0; i < 24; i++)
                if (Hsl24[i] != prev.Hsl24[i]) hslChanged++;
            if (hslChanged >= 8)
            {
                fb.AddHslAll(Hsl24.AsSpan());
            }
            else if (hslChanged > 0)
            {
                for (int i = 0; i < 24; i++)
                {
                    if (Hsl24[i] != prev.Hsl24[i])
                        fb.AddF32((Tag)((ushort)Tag.HslHueRed + i), Hsl24[i]);
                }
            }

            if (CalShadowTint != prev.CalShadowTint) fb.AddF32(Tag.CalShadowTint, CalShadowTint);
            if (CalRedHue != prev.CalRedHue) fb.AddF32(Tag.CalRedHue, CalRedHue);
            if (CalRedSat != prev.CalRedSat) fb.AddF32(Tag.CalRedSat, CalRedSat);
            if (CalGreenHue != prev.CalGreenHue) fb.AddF32(Tag.CalGreenHue, CalGreenHue);
            if (CalGreenSat != prev.CalGreenSat) fb.AddF32(Tag.CalGreenSat, CalGreenSat);
            if (CalBlueHue != prev.CalBlueHue) fb.AddF32(Tag.CalBlueHue, CalBlueHue);
            if (CalBlueSat != prev.CalBlueSat) fb.AddF32(Tag.CalBlueSat, CalBlueSat);
            if (PointColor != prev.PointColor) fb.AddPointColor(PointColor);
            if (SelectiveColor != prev.SelectiveColor) fb.AddSelectiveColor(SelectiveColor);
            if (BwEnabled != prev.BwEnabled) fb.AddBool(Tag.BwEnabled, BwEnabled);
            if (BwMixer != prev.BwMixer) fb.AddBwMixer(BwMixer);

            if (VignetteAmount != prev.VignetteAmount) fb.AddF32(Tag.VignetteAmount, VignetteAmount);
            if (VignetteMidpoint != prev.VignetteMidpoint) fb.AddF32(Tag.VignetteMidpoint, VignetteMidpoint);
            if (VignetteRoundness != prev.VignetteRoundness) fb.AddF32(Tag.VignetteRoundness, VignetteRoundness);
            if (VignetteFeather != prev.VignetteFeather) fb.AddF32(Tag.VignetteFeather, VignetteFeather);
            if (VignetteHighlights != prev.VignetteHighlights) fb.AddF32(Tag.VignetteHighlights, VignetteHighlights);
            if (GrainAmount != prev.GrainAmount) fb.AddF32(Tag.GrainAmount, GrainAmount);
            if (GrainSize != prev.GrainSize) fb.AddF32(Tag.GrainSize, GrainSize);
            if (GrainRoughness != prev.GrainRoughness) fb.AddF32(Tag.GrainRoughness, GrainRoughness);
            if (GrainToneCurve != prev.GrainToneCurve) fb.AddU32(Tag.GrainToneCurve, GrainToneCurve);
            if (GrainFormatPreset != prev.GrainFormatPreset) fb.AddU32(Tag.GrainFormatPreset, GrainFormatPreset);
            if (Clarity != prev.Clarity) fb.AddF32(Tag.AtmosphereClarity, Clarity);
            if (Dehaze != prev.Dehaze) fb.AddF32(Tag.AtmosphereDehaze, Dehaze);
            if (Texture != prev.Texture) fb.AddF32(Tag.AtmosphereTexture, Texture);
            if (HalationAmount != prev.HalationAmount) fb.AddF32(Tag.HalationAmount, HalationAmount);
            if (HalationThreshold != prev.HalationThreshold) fb.AddF32(Tag.HalationThreshold, HalationThreshold);
            if (HalationRadius != prev.HalationRadius) fb.AddF32(Tag.HalationRadius, HalationRadius);
            if (HalationHue != prev.HalationHue) fb.AddF32(Tag.HalationHue, HalationHue);
            if (BloomAmount != prev.BloomAmount) fb.AddF32(Tag.BloomAmount, BloomAmount);
            if (BloomThreshold != prev.BloomThreshold) fb.AddF32(Tag.BloomThreshold, BloomThreshold);
            if (BloomRadius != prev.BloomRadius) fb.AddF32(Tag.BloomRadius, BloomRadius);

            if (Sharpening != prev.Sharpening) fb.AddF32(Tag.Sharpening, Sharpening);
            if (SharpenV2Luminance != prev.SharpenV2Luminance) fb.AddBool(Tag.SharpenV2Luminance, SharpenV2Luminance);
            if (SharpenV2Radius != prev.SharpenV2Radius) fb.AddF32(Tag.SharpenV2Radius, SharpenV2Radius);
            if (SharpenV2Detail != prev.SharpenV2Detail) fb.AddF32(Tag.SharpenV2Detail, SharpenV2Detail);
            if (SharpenV2Masking != prev.SharpenV2Masking) fb.AddF32(Tag.SharpenV2Masking, SharpenV2Masking);
            if (RawNoiseReduction != prev.RawNoiseReduction) fb.AddI32(Tag.RawNoiseReduction, RawNoiseReduction);
            if (ChromaDenoise != prev.ChromaDenoise) fb.AddI32(Tag.ChromaDenoise, ChromaDenoise);
            if (Wavelet != prev.Wavelet) fb.AddWavelet(Wavelet);
            if (AiDenoiseBlend is { } blend && blend != prev.AiDenoiseBlend)
                fb.AddF32(Tag.AiDenoiseBlend, blend);
            if (AiDenoiseMode != prev.AiDenoiseMode)
                fb.AddU32(Tag.AiDenoiseMode, AiDenoiseMode);

            if (CropX != prev.CropX) fb.AddF32(Tag.CropX, CropX);
            if (CropY != prev.CropY) fb.AddF32(Tag.CropY, CropY);
            if (CropWidth != prev.CropWidth) fb.AddF32(Tag.CropWidth, CropWidth);
            if (CropHeight != prev.CropHeight) fb.AddF32(Tag.CropHeight, CropHeight);
            if (QuarterTurns != prev.QuarterTurns) fb.AddI32(Tag.QuarterTurns, QuarterTurns);
            if (FlipHorizontal != prev.FlipHorizontal) fb.AddBool(Tag.FlipHorizontal, FlipHorizontal);
            if (FlipVertical != prev.FlipVertical) fb.AddBool(Tag.FlipVertical, FlipVertical);
            if (StraightenDegrees != prev.StraightenDegrees) fb.AddF32(Tag.StraightenDegrees, StraightenDegrees);
            if (PerspectiveHorizontal != prev.PerspectiveHorizontal) fb.AddF32(Tag.PerspectiveHorizontal, PerspectiveHorizontal);
            if (PerspectiveVertical != prev.PerspectiveVertical) fb.AddF32(Tag.PerspectiveVertical, PerspectiveVertical);

            if (LensDistortion != prev.LensDistortion) fb.AddBool(Tag.LensDistortion, LensDistortion);
            if (LensTca != prev.LensTca) fb.AddBool(Tag.LensTca, LensTca);
            if (LensVignetting != prev.LensVignetting) fb.AddBool(Tag.LensVignetting, LensVignetting);
            if (LensAutoCrop != prev.LensAutoCrop) fb.AddBool(Tag.LensAutoCrop, LensAutoCrop);
            if (!string.Equals(LensProfileId, prev.LensProfileId, StringComparison.Ordinal))
            {
                if (LensProfileId == null) fb.AddNull(Tag.LensProfileId, ValueType.Utf8);
                else fb.AddUtf8(Tag.LensProfileId, LensProfileId);
            }
            if (DefringePurpleAmount != prev.DefringePurpleAmount) fb.AddF32(Tag.DefringePurpleAmount, DefringePurpleAmount);
            if (DefringePurpleHue != prev.DefringePurpleHue) fb.AddF32(Tag.DefringePurpleHue, DefringePurpleHue);
            if (DefringeGreenAmount != prev.DefringeGreenAmount) fb.AddF32(Tag.DefringeGreenAmount, DefringeGreenAmount);
            if (DefringeGreenHue != prev.DefringeGreenHue) fb.AddF32(Tag.DefringeGreenHue, DefringeGreenHue);
            if (!LocalMasks.Equals(prev.LocalMasks))
            {
                if (LocalMasks.IsDefault) fb.AddNull(Tag.LocalMasks, ValueType.Blob);
                else fb.AddLocalMasks(LocalMasks);
            }
            if (!SpotHeal.Equals(prev.SpotHeal))
            {
                if (SpotHeal.IsDefault) fb.AddNull(Tag.SpotHeal, ValueType.Blob);
                else fb.AddSpotHeal(SpotHeal);
            }
            return fb.Build();
        }
    }

    internal sealed record HdrSnapshot(
        uint SchemaVersion,
        uint HdrProcessingVersion,
        uint HdrInputType,
        string? LookPath,
        string? HdrLookSha256,
        float LookStrength,
        float ExposureEv,
        float HdrRelativeTemp,
        float HdrRelativeTint,
        float Contrast,
        float Highlights,
        float Shadows,
        float SCurve,
        ToneCurveShape ToneCurveMaster,
        ToneCurveShape ToneCurveRed,
        ToneCurveShape ToneCurveGreen,
        ToneCurveShape ToneCurveBlue,
        bool CurveApplyToLuminosity,
        ToneCurveParametric ParametricCurve,
        float BlackPoint,
        float WhitePoint,
        float Vibrance,
        float Saturation,
        ColorGradingWheel GradingShadows,
        ColorGradingWheel GradingMidtones,
        ColorGradingWheel GradingHighlights,
        ColorGradingWheel GradingGlobal,
        float GradingBlending,
        float GradingBalance,
        ImmutableArray<float> Hsl24,
        float PeakLimitEv,
        float SdrExposureEv,
        float SdrContrast,
        float SdrSaturation,
        float VignetteAmount,
        float VignetteMidpoint,
        float VignetteRoundness,
        float VignetteFeather,
        float VignetteHighlights,
        float GrainAmount,
        float GrainSize,
        float GrainRoughness,
        float HdrSharpening,
        float HdrClarity,
        float HdrDehaze,
        float HdrDenoise,
        float CropX,
        float CropY,
        float CropWidth,
        float CropHeight,
        int QuarterTurns,
        bool FlipHorizontal,
        bool FlipVertical,
        float StraightenDegrees,
        float PerspectiveHorizontal,
        float PerspectiveVertical,
        uint OutputSharpening)
    {
        public static HdrSnapshot FromHdr(
            HDRSettings settings,
            string? lookDirectory = null,
            OutputSharpening outputSharpening = RawLab.Windows.OutputSharpening.Off)
        {
            var effectiveVersion = Math.Max(settings.ProcessingVersion,
                outputSharpening != RawLab.Windows.OutputSharpening.Off ? 9 : settings.ProcessingVersion);
            uint schemaVersion = effectiveVersion switch
            {
                1 => 6u,
                >= 2 and <= 7 => (uint)(effectiveVersion + 6),
                8 => 15u,
                9 => 16u,
                _ => 19u
            };
            var tone = settings.ToneSettings;
            var color = settings.ColorSettings;
            var rendition = settings.RenditionSettings;
            var detail = settings.DetailSettings;
            var look = settings.LookSettings;
            var effects = settings.EffectSettings;
            var geo = settings.Geometry;
            var allowV12 = effectiveVersion >= 9;

            var hslArr = effectiveVersion >= 3
                ? color.Hsl.Values.Select(v => (float)v).ToImmutableArray()
                : Enumerable.Repeat(0f, 24).ToImmutableArray();

            var lookPath = effectiveVersion >= 7 ? look.AssetPath(lookDirectory) : null;
            var lookSha = effectiveVersion >= 7 && HDRLookSettings.IsFingerprint(look.Sha256) ? look.Sha256 : null;

            var defaultCurve = new ToneCurveSettings();
            var neutralWheel = new ColorGradingWheel();
            return new HdrSnapshot(
                SchemaVersion: schemaVersion,
                HdrProcessingVersion: (uint)effectiveVersion,
                HdrInputType: HdrInputTypeGainMap,
                LookPath: lookPath,
                HdrLookSha256: lookSha,
                LookStrength: effectiveVersion >= 7 ? (float)look.Strength : 1.0f,
                ExposureEv: (float)settings.Exposure,
                HdrRelativeTemp: (float)settings.Temperature,
                HdrRelativeTint: (float)settings.Tint,
                Contrast: (float)(1.0 + settings.Contrast / 100.0),
                Highlights: (float)(-settings.Highlights / 100.0),
                Shadows: (float)(settings.Shadows / 100.0),
                SCurve: effectiveVersion >= 2 && tone.Curve.Mode != ToneCurveMode.Custom ? (float)(tone.CurveStrength / 100.0) : 0f,
                ToneCurveMaster: effectiveVersion >= 2 ? tone.Curve.Master : defaultCurve.Master,
                ToneCurveRed: effectiveVersion >= 8 ? tone.Curve.Channels.Red : defaultCurve.Channels.Red,
                ToneCurveGreen: effectiveVersion >= 8 ? tone.Curve.Channels.Green : defaultCurve.Channels.Green,
                ToneCurveBlue: effectiveVersion >= 8 ? tone.Curve.Channels.Blue : defaultCurve.Channels.Blue,
                CurveApplyToLuminosity: allowV12 && tone.Curve.ApplyToLuminosity,
                ParametricCurve: allowV12 ? tone.Curve.Parametric : new ToneCurveParametric(),
                BlackPoint: effectiveVersion >= 2 ? (float)(tone.BlackPoint / 100.0) : 0f,
                WhitePoint: effectiveVersion >= 2 ? (float)(tone.WhitePoint / 100.0) : 0f,
                Vibrance: effectiveVersion >= 3 ? (float)(color.Vibrance / 100.0) : 0f,
                Saturation: (float)(1.0 + settings.Saturation / 100.0),
                GradingShadows: effectiveVersion >= 3 ? color.Grading.Shadows : neutralWheel,
                GradingMidtones: effectiveVersion >= 3 ? color.Grading.Midtones : neutralWheel,
                GradingHighlights: effectiveVersion >= 3 ? color.Grading.Highlights : neutralWheel,
                GradingGlobal: allowV12 ? color.Grading.Global : neutralWheel,
                GradingBlending: allowV12 ? (float)color.Grading.Blending : 50.0f,
                GradingBalance: allowV12 ? (float)color.Grading.Balance : 0.0f,
                Hsl24: hslArr,
                PeakLimitEv: effectiveVersion >= 4 ? (float)rendition.PeakLimitEV : 0f,
                SdrExposureEv: effectiveVersion >= 4 ? (float)rendition.SdrExposureEV : 0f,
                SdrContrast: effectiveVersion >= 4 ? (float)(rendition.SdrContrast / 100.0) : 0f,
                SdrSaturation: effectiveVersion >= 4 ? (float)(rendition.SdrSaturation / 100.0) : 0f,
                VignetteAmount: effectiveVersion >= 5 ? (float)effects.VignetteAmount : 0f,
                VignetteMidpoint: effectiveVersion >= 5 ? (float)effects.VignetteMidpoint : 50f,
                VignetteRoundness: effectiveVersion >= 5 ? (float)effects.VignetteRoundness : 0f,
                VignetteFeather: effectiveVersion >= 5 ? (float)effects.VignetteFeather : 50f,
                VignetteHighlights: effectiveVersion >= 5 ? (float)effects.VignetteHighlights : 0f,
                GrainAmount: effectiveVersion >= 5 ? (float)effects.GrainAmount : 0f,
                GrainSize: effectiveVersion >= 5 ? (float)effects.GrainSize : 25f,
                GrainRoughness: effectiveVersion >= 5 ? (float)effects.GrainRoughness : 50f,
                HdrSharpening: effectiveVersion >= 6 ? (float)detail.Sharpening : 0f,
                HdrClarity: effectiveVersion >= 6 ? (float)detail.Clarity : 0f,
                HdrDehaze: effectiveVersion >= 6 ? (float)detail.Dehaze : 0f,
                HdrDenoise: effectiveVersion >= 6 ? (float)detail.Denoise : 0f,
                CropX: (float)geo.CropX,
                CropY: (float)geo.CropY,
                CropWidth: (float)geo.CropWidth,
                CropHeight: (float)geo.CropHeight,
                QuarterTurns: geo.QuarterTurns,
                FlipHorizontal: geo.FlipHorizontal,
                FlipVertical: geo.FlipVertical,
                StraightenDegrees: (float)geo.StraightenDegrees,
                PerspectiveHorizontal: (float)geo.PerspectiveHorizontal,
                PerspectiveVertical: (float)geo.PerspectiveVertical,
                OutputSharpening: (uint)outputSharpening);
        }

        public byte[] EncodeFullSnapshot()
        {
            var fb = new FrameBuilder(FrameOp.FullSnapshot, FrameMode.Hdr);
            fb.AddU32(Tag.SchemaVersion, SchemaVersion);
            fb.AddU32(Tag.OutputSharpening, OutputSharpening);
            if (LookPath == null) fb.AddNull(Tag.LookPath, ValueType.Utf8);
            else fb.AddUtf8(Tag.LookPath, LookPath);
            fb.AddF32(Tag.LookStrength, LookStrength);

            fb.AddF32(Tag.ExposureEv, ExposureEv);
            fb.AddF32(Tag.Contrast, Contrast);
            fb.AddF32(Tag.Highlights, Highlights);
            fb.AddF32(Tag.Shadows, Shadows);
            fb.AddF32(Tag.SCurve, SCurve);
            fb.AddToneCurve(Tag.ToneCurveMaster, ToneCurveMaster);
            fb.AddToneCurve(Tag.ToneCurveRed, ToneCurveRed);
            fb.AddToneCurve(Tag.ToneCurveGreen, ToneCurveGreen);
            fb.AddToneCurve(Tag.ToneCurveBlue, ToneCurveBlue);
            fb.AddBool(Tag.CurveApplyToLuminosity, CurveApplyToLuminosity);
            fb.AddParametricCurve(ParametricCurve);
            fb.AddF32(Tag.ToneBlackPoint, BlackPoint);
            fb.AddF32(Tag.ToneWhitePoint, WhitePoint);
            fb.AddF32(Tag.ColorVibrance, Vibrance);

            fb.AddF32(Tag.Saturation, Saturation);
            fb.AddGradingWheel(Tag.GradingShadows, GradingShadows);
            fb.AddGradingWheel(Tag.GradingMidtones, GradingMidtones);
            fb.AddGradingWheel(Tag.GradingHighlights, GradingHighlights);
            fb.AddGradingWheel(Tag.GradingGlobal, GradingGlobal);
            fb.AddF32(Tag.GradingBlending, GradingBlending);
            fb.AddF32(Tag.GradingBalance, GradingBalance);
            fb.AddHslAll(Hsl24.AsSpan());

            fb.AddF32(Tag.VignetteAmount, VignetteAmount);
            fb.AddF32(Tag.VignetteMidpoint, VignetteMidpoint);
            fb.AddF32(Tag.VignetteRoundness, VignetteRoundness);
            fb.AddF32(Tag.VignetteFeather, VignetteFeather);
            fb.AddF32(Tag.VignetteHighlights, VignetteHighlights);
            fb.AddF32(Tag.GrainAmount, GrainAmount);
            fb.AddF32(Tag.GrainSize, GrainSize);
            fb.AddF32(Tag.GrainRoughness, GrainRoughness);

            fb.AddF32(Tag.CropX, CropX);
            fb.AddF32(Tag.CropY, CropY);
            fb.AddF32(Tag.CropWidth, CropWidth);
            fb.AddF32(Tag.CropHeight, CropHeight);
            fb.AddI32(Tag.QuarterTurns, QuarterTurns);
            fb.AddBool(Tag.FlipHorizontal, FlipHorizontal);
            fb.AddBool(Tag.FlipVertical, FlipVertical);
            fb.AddF32(Tag.StraightenDegrees, StraightenDegrees);
            fb.AddF32(Tag.PerspectiveHorizontal, PerspectiveHorizontal);
            fb.AddF32(Tag.PerspectiveVertical, PerspectiveVertical);

            fb.AddU32(Tag.HdrProcessingVersion, HdrProcessingVersion);
            fb.AddU32(Tag.HdrInputType, HdrInputType);
            fb.AddF32(Tag.HdrRelativeTemp, HdrRelativeTemp);
            fb.AddF32(Tag.HdrRelativeTint, HdrRelativeTint);
            fb.AddF32(Tag.HdrPeakLimitEv, PeakLimitEv);
            fb.AddF32(Tag.HdrSdrExposureEv, SdrExposureEv);
            fb.AddF32(Tag.HdrSdrContrast, SdrContrast);
            fb.AddF32(Tag.HdrSdrSaturation, SdrSaturation);
            fb.AddF32(Tag.HdrSharpening, HdrSharpening);
            fb.AddF32(Tag.HdrClarity, HdrClarity);
            fb.AddF32(Tag.HdrDehaze, HdrDehaze);
            fb.AddF32(Tag.HdrDenoise, HdrDenoise);
            if (HdrLookSha256 == null) fb.AddNull(Tag.HdrLookSha256, ValueType.Utf8);
            else fb.AddUtf8(Tag.HdrLookSha256, HdrLookSha256);
            fb.AddBool(Tag.HdrOutputEnabled, true);
            fb.AddU32(Tag.HdrBaseColor, HdrBaseColorLinear);
            fb.AddBool(Tag.HdrCamDevPresent, false);
            return fb.Build();
        }

        public byte[] EncodeIncrementalPatch(HdrSnapshot prev)
        {
            var fb = new FrameBuilder(FrameOp.IncrementalPatch, FrameMode.Hdr);
            if (SchemaVersion != prev.SchemaVersion) fb.AddU32(Tag.SchemaVersion, SchemaVersion);
            if (HdrProcessingVersion != prev.HdrProcessingVersion) fb.AddU32(Tag.HdrProcessingVersion, HdrProcessingVersion);
            if (OutputSharpening != prev.OutputSharpening) fb.AddU32(Tag.OutputSharpening, OutputSharpening);

            if (!string.Equals(LookPath, prev.LookPath, StringComparison.Ordinal))
            {
                if (LookPath == null) fb.AddNull(Tag.LookPath, ValueType.Utf8);
                else fb.AddUtf8(Tag.LookPath, LookPath);
            }
            if (!string.Equals(HdrLookSha256, prev.HdrLookSha256, StringComparison.Ordinal))
            {
                if (HdrLookSha256 == null) fb.AddNull(Tag.HdrLookSha256, ValueType.Utf8);
                else fb.AddUtf8(Tag.HdrLookSha256, HdrLookSha256);
            }
            if (LookStrength != prev.LookStrength) fb.AddF32(Tag.LookStrength, LookStrength);

            if (ExposureEv != prev.ExposureEv) fb.AddF32(Tag.ExposureEv, ExposureEv);
            if (HdrRelativeTemp != prev.HdrRelativeTemp) fb.AddF32(Tag.HdrRelativeTemp, HdrRelativeTemp);
            if (HdrRelativeTint != prev.HdrRelativeTint) fb.AddF32(Tag.HdrRelativeTint, HdrRelativeTint);
            if (Contrast != prev.Contrast) fb.AddF32(Tag.Contrast, Contrast);
            if (Highlights != prev.Highlights) fb.AddF32(Tag.Highlights, Highlights);
            if (Shadows != prev.Shadows) fb.AddF32(Tag.Shadows, Shadows);
            if (SCurve != prev.SCurve) fb.AddF32(Tag.SCurve, SCurve);
            if (ToneCurveMaster != prev.ToneCurveMaster) fb.AddToneCurve(Tag.ToneCurveMaster, ToneCurveMaster);
            if (ToneCurveRed != prev.ToneCurveRed) fb.AddToneCurve(Tag.ToneCurveRed, ToneCurveRed);
            if (ToneCurveGreen != prev.ToneCurveGreen) fb.AddToneCurve(Tag.ToneCurveGreen, ToneCurveGreen);
            if (ToneCurveBlue != prev.ToneCurveBlue) fb.AddToneCurve(Tag.ToneCurveBlue, ToneCurveBlue);
            if (CurveApplyToLuminosity != prev.CurveApplyToLuminosity) fb.AddBool(Tag.CurveApplyToLuminosity, CurveApplyToLuminosity);
            if (ParametricCurve != prev.ParametricCurve) fb.AddParametricCurve(ParametricCurve);
            if (BlackPoint != prev.BlackPoint) fb.AddF32(Tag.ToneBlackPoint, BlackPoint);
            if (WhitePoint != prev.WhitePoint) fb.AddF32(Tag.ToneWhitePoint, WhitePoint);
            if (Vibrance != prev.Vibrance) fb.AddF32(Tag.ColorVibrance, Vibrance);

            if (Saturation != prev.Saturation) fb.AddF32(Tag.Saturation, Saturation);
            if (GradingShadows != prev.GradingShadows) fb.AddGradingWheel(Tag.GradingShadows, GradingShadows);
            if (GradingMidtones != prev.GradingMidtones) fb.AddGradingWheel(Tag.GradingMidtones, GradingMidtones);
            if (GradingHighlights != prev.GradingHighlights) fb.AddGradingWheel(Tag.GradingHighlights, GradingHighlights);
            if (GradingGlobal != prev.GradingGlobal) fb.AddGradingWheel(Tag.GradingGlobal, GradingGlobal);
            if (GradingBlending != prev.GradingBlending) fb.AddF32(Tag.GradingBlending, GradingBlending);
            if (GradingBalance != prev.GradingBalance) fb.AddF32(Tag.GradingBalance, GradingBalance);

            int hslChanged = 0;
            for (int i = 0; i < 24; i++)
                if (Hsl24[i] != prev.Hsl24[i]) hslChanged++;
            if (hslChanged >= 8)
            {
                fb.AddHslAll(Hsl24.AsSpan());
            }
            else if (hslChanged > 0)
            {
                for (int i = 0; i < 24; i++)
                {
                    if (Hsl24[i] != prev.Hsl24[i])
                        fb.AddF32((Tag)((ushort)Tag.HslHueRed + i), Hsl24[i]);
                }
            }

            if (PeakLimitEv != prev.PeakLimitEv) fb.AddF32(Tag.HdrPeakLimitEv, PeakLimitEv);
            if (SdrExposureEv != prev.SdrExposureEv) fb.AddF32(Tag.HdrSdrExposureEv, SdrExposureEv);
            if (SdrContrast != prev.SdrContrast) fb.AddF32(Tag.HdrSdrContrast, SdrContrast);
            if (SdrSaturation != prev.SdrSaturation) fb.AddF32(Tag.HdrSdrSaturation, SdrSaturation);

            if (VignetteAmount != prev.VignetteAmount) fb.AddF32(Tag.VignetteAmount, VignetteAmount);
            if (VignetteMidpoint != prev.VignetteMidpoint) fb.AddF32(Tag.VignetteMidpoint, VignetteMidpoint);
            if (VignetteRoundness != prev.VignetteRoundness) fb.AddF32(Tag.VignetteRoundness, VignetteRoundness);
            if (VignetteFeather != prev.VignetteFeather) fb.AddF32(Tag.VignetteFeather, VignetteFeather);
            if (VignetteHighlights != prev.VignetteHighlights) fb.AddF32(Tag.VignetteHighlights, VignetteHighlights);
            if (GrainAmount != prev.GrainAmount) fb.AddF32(Tag.GrainAmount, GrainAmount);
            if (GrainSize != prev.GrainSize) fb.AddF32(Tag.GrainSize, GrainSize);
            if (GrainRoughness != prev.GrainRoughness) fb.AddF32(Tag.GrainRoughness, GrainRoughness);

            if (HdrSharpening != prev.HdrSharpening) fb.AddF32(Tag.HdrSharpening, HdrSharpening);
            if (HdrClarity != prev.HdrClarity) fb.AddF32(Tag.HdrClarity, HdrClarity);
            if (HdrDehaze != prev.HdrDehaze) fb.AddF32(Tag.HdrDehaze, HdrDehaze);
            if (HdrDenoise != prev.HdrDenoise) fb.AddF32(Tag.HdrDenoise, HdrDenoise);

            if (CropX != prev.CropX) fb.AddF32(Tag.CropX, CropX);
            if (CropY != prev.CropY) fb.AddF32(Tag.CropY, CropY);
            if (CropWidth != prev.CropWidth) fb.AddF32(Tag.CropWidth, CropWidth);
            if (CropHeight != prev.CropHeight) fb.AddF32(Tag.CropHeight, CropHeight);
            if (QuarterTurns != prev.QuarterTurns) fb.AddI32(Tag.QuarterTurns, QuarterTurns);
            if (FlipHorizontal != prev.FlipHorizontal) fb.AddBool(Tag.FlipHorizontal, FlipHorizontal);
            if (FlipVertical != prev.FlipVertical) fb.AddBool(Tag.FlipVertical, FlipVertical);
            if (StraightenDegrees != prev.StraightenDegrees) fb.AddF32(Tag.StraightenDegrees, StraightenDegrees);
            if (PerspectiveHorizontal != prev.PerspectiveHorizontal) fb.AddF32(Tag.PerspectiveHorizontal, PerspectiveHorizontal);
            if (PerspectiveVertical != prev.PerspectiveVertical) fb.AddF32(Tag.PerspectiveVertical, PerspectiveVertical);
            return fb.Build();
        }
    }

    internal sealed class SessionCommitTracker
    {
        private readonly object gate = new();
        private SdrSnapshot? committedSdr;
        private HdrSnapshot? committedHdr;

        internal bool HasCommittedSdr { get { lock (gate) return committedSdr != null; } }
        internal bool HasCommittedHdr { get { lock (gate) return committedHdr != null; } }
        internal int BinaryFramesSent { get; private set; }
        internal int BinaryPatchesSent { get; private set; }
        internal int JsonFramesSent { get; private set; }

        public void Invalidate()
        {
            lock (gate)
            {
                committedSdr = null;
                committedHdr = null;
            }
        }

        public void CommitSdr(
            Native.Session session,
            Adjustments settings,
            bool isRaster,
            bool includeDenoise,
            OutputSharpening outputSharpening,
            string? lutPath,
            bool interactive,
            Action<int>? statusHandler = null,
            ExportFormat? outputFormat = null,
            TiffCompression tiffCompression = TiffCompression.Deflate,
            ExportColorSpace exportColorSpace = ExportColorSpace.Srgb,
            string? inputProfilePath = null,
            bool includeInputProfile = true)
        {
            lock (gate)
            {
                if (settings.OpticalDiffusionJson != null || settings.FilmEmulsionJson != null)
                {
                    var analogJson = CanonicalEditRecipe.EncodeState(settings, isRaster, includeDenoise, outputSharpening, lutPath, outputFormat, tiffCompression, exportColorSpace, inputProfilePath, includeInputProfile);
                    var analogStatus = Native.sony2fuji_apply_params_json(session, analogJson);
                    if (statusHandler != null) statusHandler(analogStatus);
                    else Native.Check(analogStatus, session);
                    JsonFramesSent++;
                    committedSdr = null;
                    committedHdr = null;
                    return;
                }
                var next = SdrSnapshot.FromSdr(settings, isRaster, includeDenoise, outputSharpening, lutPath, outputFormat, tiffCompression, exportColorSpace, inputProfilePath, includeInputProfile);
                if (interactive && committedSdr is { } prev && next.CanPatchFrom(prev))
                {
                    var patch = next.EncodeIncrementalPatch(prev);
                    var status = Native.sony2fuji_apply_params_binary(session, patch, (nuint)patch.Length);
                    if (statusHandler != null) statusHandler(status);
                    else Native.Check(status, session);
                    BinaryFramesSent++;
                    BinaryPatchesSent++;
                    committedSdr = next;
                    committedHdr = null;
                    return;
                }

                if (interactive)
                {
                    var full = next.EncodeFullSnapshot();
                    var status = Native.sony2fuji_apply_params_binary(session, full, (nuint)full.Length);
                    if (statusHandler != null) statusHandler(status);
                    else Native.Check(status, session);
                    BinaryFramesSent++;
                    committedSdr = next;
                    committedHdr = null;
                    return;
                }

                var editStateJson = CanonicalEditRecipe.EncodeState(settings, isRaster, includeDenoise, outputSharpening, lutPath, outputFormat, tiffCompression, exportColorSpace, inputProfilePath, includeInputProfile);
                var jsonStatus = Native.sony2fuji_apply_params_json(session, editStateJson);
                if (statusHandler != null) statusHandler(jsonStatus);
                else Native.Check(jsonStatus, session);
                JsonFramesSent++;
                committedSdr = next;
                committedHdr = null;
            }
        }

        public void CommitHdr(
            Native.Session session,
            HDRSettings settings,
            string? lookDirectory,
            OutputSharpening outputSharpening,
            bool interactive,
            out Native.HDRDiagnostic diagnostic)
        {
            diagnostic = HDRNative.Diagnostic();
            lock (gate)
            {
                var next = HdrSnapshot.FromHdr(settings, lookDirectory, outputSharpening);
                if (interactive && committedHdr is { } prev)
                {
                    var patch = next.EncodeIncrementalPatch(prev);
                    var status = Native.sony2fuji_apply_params_binary(session, patch, (nuint)patch.Length);
                    if (status != 0)
                    {
                        if (status == HDRNative.StatusCancelled) throw new OperationCanceledException();
                        throw new HDRSourceException(status, 0, 0);
                    }
                    BinaryFramesSent++;
                    BinaryPatchesSent++;
                    committedHdr = next;
                    committedSdr = null;
                    return;
                }

                if (interactive)
                {
                    var full = next.EncodeFullSnapshot();
                    var status = Native.sony2fuji_apply_params_binary(session, full, (nuint)full.Length);
                    if (status != 0)
                    {
                        if (status == HDRNative.StatusCancelled) throw new OperationCanceledException();
                        throw new HDRSourceException(status, 0, 0);
                    }
                    BinaryFramesSent++;
                    committedHdr = next;
                    committedSdr = null;
                    return;
                }

                var editStateJson = settings.ToCanonicalEditStateJson(lookDirectory, outputSharpening);
                var jsonStatus = Native.sony2fuji_apply_params_json(session, editStateJson);
                if (jsonStatus != 0)
                {
                    if (jsonStatus == HDRNative.StatusCancelled) throw new OperationCanceledException();
                    throw new HDRSourceException(jsonStatus, 0, 0);
                }
                JsonFramesSent++;
                committedHdr = next;
                committedSdr = null;
            }
        }
    }
}
