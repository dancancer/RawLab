using System.Diagnostics;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

namespace RawLab.Windows;
internal static partial class Native
{
    private const string Dll = "sony2fuji.dll";
    [StructLayout(LayoutKind.Sequential)]
    internal struct Request
    {
        public uint Version, StructSize;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? InputPath;
        public int InputType; public IntPtr InputPixels;
        public uint InputWidth, InputHeight; public int InputPixelFormat, InputColorSpace, InputIsLinear;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? LutPath;
        public float LutStrength; public int WbMode;
        public float Wb0,Wb1,Wb2,Wb3,ExposureEv,Brightness,Contrast,Saturation,Temperature,Tint,Highlights,Shadows,ToneCurve,NoiseReduction,Sharpening;
        public int SizeMode; public uint TargetWidth,TargetHeight,LongEdge,ShortEdge;
        public int OutputTarget;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? OutputPath;
        public int OutputFormat; public uint JpegQuality; public int Intent; public uint PreviewLongEdge;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct Buffer { public IntPtr Data; public nuint Size; public uint Width,Height,Stride; public int PixelFormat; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRDiagnostic { public uint Version, StructSize, Reason, Field; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRSourceInfo
    {
        public uint Version, StructSize, Width, Height, Orientation, Container, Protocol, ColorDescription;
        public float ContentHeadroom;
        public uint HeadroomKind;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32, ArraySubType = UnmanagedType.U1)] public byte[] SourceSha256;
        public uint CameraCapabilities;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRDecodeOptions { public uint Version, StructSize, Intent, LongEdge; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRCameraDevelopment
    {
        public uint Version, StructSize, WhiteBalance, ExposureReference;
        public float Temperature, Tint;
        public uint FbddLevel, LensFlags;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? LensProfile;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRCameraDevelopmentV2
    {
        public HDRCameraDevelopment Base;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string ProfilePath;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 65, ArraySubType = UnmanagedType.U1)] public byte[] ProfileSha256;
    }
    internal enum FileKind : int
    {
        Unknown = 0,
        Raw = 1,
        Raster = 2,
    }

    internal enum FileContainer : int
    {
        Unknown = 0,
        Jpeg = 1,
        Png = 2,
        Heif = 3,
        Tiff = 4,
        Dng = 5,
        X3f = 6,
        Raf = 7,
        Crw = 8,
        Cr3 = 9,
        RawTiff = 10,
        SpecialRaw = 11,
    }

    internal const uint CameraInputProfileInfoVersion = 1u;
    internal const uint CameraInputProfileFlagForwardMatrix = 1u;
    internal const uint CameraInputProfileFlagHueSatMap = 2u;
    internal const uint CameraInputProfileFlagLookTable = 4u;
    internal const uint CameraInputProfileFlagToneCurve = 8u;

    internal enum CameraInputProfileError : uint
    {
        Ok = 0,
        Malformed = 1,
        TooLarge = 2,
        TripleIlluminant = 3,
        UnsupportedIlluminant = 4,
        InvalidCalibration = 5,
        InvalidTable = 6,
        InvalidToneCurve = 7,
        UnsupportedStages = 8,
        CameraModelMismatch = 9,
        UnsupportedSource = 10,
        UnsupportedProcessingVersion = 11,
        NonIdentityDngCalibration = 12,
        DngVersionTooNew = 13,
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct CameraInputProfileInfo
    {
        public uint Version;
        public uint StructSize;
        public uint ErrorCode;
        public uint CalibrationCount;
        public uint Illuminant1;
        public uint Illuminant2;
        public uint Flags;
        public uint MatchesRaw;
        public uint RawErrorCode;
        public uint DefaultBlackRender;
        public double BaselineExposureOffset;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 65, ArraySubType = UnmanagedType.U1)] public byte[] Sha256Hex;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 256, ArraySubType = UnmanagedType.U1)] public byte[] UniqueCameraModel;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 256, ArraySubType = UnmanagedType.U1)] public byte[] ProfileName;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 7, ArraySubType = UnmanagedType.U1)] public byte[] Reserved;

        internal static CameraInputProfileInfo Create() => new()
        {
            Version = CameraInputProfileInfoVersion,
            StructSize = (uint)Marshal.SizeOf<CameraInputProfileInfo>(),
            Sha256Hex = new byte[65],
            UniqueCameraModel = new byte[256],
            ProfileName = new byte[256],
            Reserved = new byte[7],
        };
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRCameraProfileInfo
    {
        public uint Version, StructSize;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 64, ArraySubType = UnmanagedType.U1)] public byte[] CameraModel;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 65, ArraySubType = UnmanagedType.U1)] public byte[] Sha256;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRBuffer
    {
        public uint Version, StructSize;
        public IntPtr Data;
        public ulong SizeBytes;
        public uint Width, Height;
        public ulong StrideBytes;
        public uint PixelFormat, ColorEncoding;
        public float ContentHeadroom;
        public uint HeadroomKind;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRImagePair
    {
        public uint Version, StructSize;
        public HDRBuffer Hdr, Sdr;
        public uint NativeWidth, NativeHeight, OrientationApplied;
        public uint SourceIntent, RenderIntent, IsProxy;
        public ulong DecodeRevision;
        public float SourceHeadroom;
        public uint SourceHeadroomKind;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32, ArraySubType = UnmanagedType.U1)] public byte[] SourceSha256;
        public ulong OwnerToken;
        public uint OutputNativeWidth, OutputNativeHeight;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct RenderOptions
    {
        public uint Version, StructSize;
        public int InputType, InputPixelFormat;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? InputPath;
        public IntPtr InputPixels;
        public uint InputWidth, InputHeight;
        public int InputColorSpace, InputIsLinear;
        public int Intent, SizeMode;
        public uint TargetWidth, TargetHeight, LongEdge, ShortEdge, PreviewLongEdge;
        public int InteractivePreview, ViewportPreview;
        public uint Reserved;
        public IntPtr ViewportRoi;
        public int OutputTarget, OutputFormat;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? OutputPath;
        public uint JpegQuality, MetadataPrivacyFlags;
    }
    internal static class MetadataPrivacyFlags
    {
        internal const uint None = 0u;
        internal const uint IncludeLocation = 1u << 0;
        internal const uint IncludeSerialNumbers = 1u << 1;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRRenderOptions
    {
        public uint Version, StructSize, Intent, LongEdge;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRLookInfo
    {
        public uint Version, StructSize, GridSize, Reserved;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)] public float[] DomainMin;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)] public float[] DomainMax;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 65)] public byte[] Sha256;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRExportConfig
    {
        public uint Version, StructSize, JpegQuality, BaseColor, MetadataPolicy;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? MetadataSourcePath;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32, ArraySubType = UnmanagedType.U1)] public byte[] SourceSha256;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRSdrExportConfig
    {
        public uint Version, StructSize, OutputFormat, Quality;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? MetadataSourcePath;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32, ArraySubType = UnmanagedType.U1)] public byte[] SourceSha256;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRSdrExportConfigV2
    {
        public HDRSdrExportConfig Base;
        public uint MetadataPolicy;
    }
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal delegate int HDRReadRowsCallback(IntPtr context, uint hdr, uint firstRow, uint rowCount, IntPtr output);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal delegate int HDRFinishDecodeCallback(IntPtr context);
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal delegate int CancellationCallback(IntPtr context);
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRStreamSource
    {
        public uint Version, StructSize, NativeWidth, NativeHeight, OrientationApplied, SourceIntent;
        public ulong DecodeRevision;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? DecoderIdentifier;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32, ArraySubType = UnmanagedType.U1)] public byte[] SourceSha256;
        public IntPtr Context;
        public HDRReadRowsCallback? ReadRows;
        public HDRFinishDecodeCallback? FinishDecode;
        public CancellationCallback? IsCancelled;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HDRStreamResult
    {
        public uint Version, StructSize, Width, Height, NativeWidth, NativeHeight, OutputNativeWidth, OutputNativeHeight;
        public ulong DecodeRevision;
        public float SourceHeadroom, EditedHeadroom;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct GpuConfig { public uint Version,StructSize; public int Mode; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct WaveletConfig { public uint Version,StructSize; public int Enabled; public float Luma,Chroma,Coarse; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct ColorGradingConfig { public uint Version, StructSize; public float ShadowsHue, ShadowsSaturation, MidtonesHue, MidtonesSaturation, HighlightsHue, HighlightsSaturation; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct ColorGradingV2Config {
        public uint Version, StructSize;
        public float ShadowsHue, ShadowsSaturation, ShadowsLuminance;
        public float MidtonesHue, MidtonesSaturation, MidtonesLuminance;
        public float HighlightsHue, HighlightsSaturation, HighlightsLuminance;
        public float GlobalHue, GlobalSaturation, GlobalLuminance;
        public float Blending, Balance;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct AtmosphereConfig { public uint Version, StructSize; public float Clarity, Dehaze; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct ToneControlsConfig { public uint Version, StructSize; public float BlackPoint, WhitePoint, Vibrance; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct ProcessingMigrationResult
    {
        public uint Version, StructSize;
        public int SourceVersion, TargetVersion, Disposition;
        public uint EvaluationCount;
        public float ExposureEv, Contrast, Highlights, Shadows, Saturation;
        public float BlackPoint, WhitePoint, Vibrance, Clarity, Dehaze;
        public float RgbRmse, P99Error, WorstTileRmse, DetailRmse;
    }
    internal const uint RawSourceInfoVersion = 1;
    internal const uint RawCapNoiseReduction = 1u << 0;
    internal const uint RawCapCaptureSharpening = 1u << 1;
    internal const uint RawCapDualDemosaic = 1u << 2;
    internal enum RawCfaKind : int
    {
        Unknown = 0,
        Bayer = 1,
        XTrans = 2,
        LinearRaw = 3,
        Foveon = 4,
        FourColor = 5,
        SuperCcd = 6,
        Other = 7,
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct RawSourceInfoV1
    {
        public uint Version, StructSize;
        public RawCfaKind CfaKind;
        public uint Capabilities;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct RecipeWbRequest
    {
        public uint Version, StructSize;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? InputPath;
        public int ProcessingVersion, X3fMode, ExposureMode, RecipeActive;
        public float RecipeStrength;
        public int CustomWb;
        public float Temperature, Tint;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct RecipeWbResult
    {
        public uint Version, StructSize;
        public int WbMode;
        public float Temperature, Tint, CameraTemperature, CameraTint;
        public int CameraCalibrated;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct ToneCurveConfig {
        public uint Version, StructSize; public int Mode; public uint Count;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=66)] public double[] Points;
    }
    internal enum WbProbeAvailability { Available = 0, Overexposed = 1, Outside = 2, Unavailable = 3 }
    [StructLayout(LayoutKind.Sequential)]
    internal struct WbProbeQuery {
        public uint Version, StructSize;
        public float NormX, NormY;
        public uint WindowSize, Reserved;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct WbProbeResult {
        public uint Version, StructSize;
        public int Availability;
        public uint ValidPixelCount, RejectedOverexposedCount;
        public float Temperature, Tint;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)] public float[] SampledRgb;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)] public float[] WbMul;
        public uint Reserved;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct ToneCurveSetConfig {
        public uint Version, StructSize;
        public ToneCurveConfig Master, Red, Green, Blue;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct ToneCurveParametricConfig {
        public uint Version, StructSize;
        public float Highlights, Lights, Darks, Shadows;
        public float SplitShadow, SplitMidtone, SplitHighlight;
        public uint Reserved;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct ToneCurveSetV2Config {
        public uint Version, StructSize;
        public int ApplyToLuminosity;
        public uint Reserved;
        public ToneCurveConfig Master, Red, Green, Blue;
        public ToneCurveParametricConfig Parametric;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct PhotoEffectsConfig
    {
        public uint Version,StructSize;
        public float VignetteAmount,VignetteMidpoint,VignetteRoundness,VignetteFeather,VignetteHighlights;
        public float GrainAmount,GrainSize,GrainRoughness;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct GeometryConfig
    {
        public uint Version, StructSize;
        public float CropX, CropY, CropWidth, CropHeight;
        public int QuarterTurns, FlipHorizontal, FlipVertical;
        public float StraightenDegrees;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct PerspectiveConfig
    {
        public uint Version,StructSize;
        public float Horizontal,Vertical;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HslConfig
    {
        public uint Version, StructSize;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=8)] public float[] Hue;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=8)] public float[] Saturation;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=8)] public float[] Lightness;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HslProbeQuery
    {
        public uint Version,StructSize;
        public ulong SourceRevision,RequestRevision;
        public float X,Y;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct HslProbeResult
    {
        public uint Version,StructSize;
        public ulong SourceRevision,RequestRevision;
        public uint Width,Height;
        public int Availability,Quality;
        [MarshalAs(UnmanagedType.ByValArray,SizeConst=3)] public float[] Rgb;
        [MarshalAs(UnmanagedType.ByValArray,SizeConst=3)] public float[] Hsl;
        [MarshalAs(UnmanagedType.ByValArray,SizeConst=8)] public float[] Weights;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct LensConfig {
        public uint Version, StructSize;
        public int Distortion, Tca, AutoCrop;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string ProfileId;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct LensConfigV2 { public LensConfig Base; public int Vignetting; }
    [StructLayout(LayoutKind.Sequential)]
    internal struct LensProfile {
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=512)] public byte[] Id;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=128)] public byte[] Maker;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=256)] public byte[] Model;
        public int HasDistortion, HasTca, IsMatch;
    }
    [StructLayout(LayoutKind.Sequential)]
    internal struct LensReport {
        public int State;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=128)] public byte[] CameraMake;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=128)] public byte[] CameraModel;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst=256)] public byte[] LensModel;
        public float FocalLength;
        public LensProfile Profile;
        public int AppliedDistortion, AppliedTca;
        public float CropScale;
    }
    internal const int PixelFormatRgba8 = 1;
    internal const int PixelFormatRgba16 = 2;
    internal const int PixelFormatBgra8 = 3;
    internal const int OutputTargetFile = 0;
    internal const int OutputTargetBuffer = 1;
    internal const int OutputTargetGpuSurface = 2;
    internal const int OutputTiff = 5;
    internal const int ColorSpaceSrgb = 0;
    internal const int ColorSpaceAdobeRgb = 4;
    internal const int ColorSpaceDisplayP3 = 5;
    internal const int ColorSpaceProPhotoRgb = 6;
    internal enum TiffCompression
    {
        Deflate = 0,
        Lzw = 1,
    }
    internal const uint GpuSurfaceDescVersion = 1u;
    internal const uint GpuSurfaceCapsVersion = 1u;
    internal const uint ImageStatsResultVersion = 1u;
    internal const uint StatsHistogramFlag = 1u;
    internal const uint StatsClippingFlag = 2u;

    internal enum GpuSurfaceKind
    {
        None = 0,
        MetalIosurface = 1,
        D3d11SharedHandle = 2,
        AndroidHardwareBuffer = 3,
        LinuxDmabuf = 4,
    }

    internal enum ExecutorStageKind
    {
        All = 0,
        Decode = 1,
        Develop = 2,
        Encode = 3,
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct GpuSurfaceDesc
    {
        public uint Version, StructSize, SurfaceKind, PixelFormat;
        public uint Width, Height, StrideBytes, Flags;
        public IntPtr NativeHandle;
        public ulong ResourceOffset;
        public uint UsageFlags, AdapterLuidLow;
        public int AdapterLuidHigh;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct GpuSurfaceCaps
    {
        public uint Version, StructSize, SupportedSurfaceKinds, AdapterLuidLow;
        public int AdapterLuidHigh;
        public uint Reserved;
    }

    internal const uint MaskOverlayOptionsVersion = 1u;

    [StructLayout(LayoutKind.Sequential)]
    internal struct MaskOverlayOptionsV1
    {
        public uint Version;
        public uint StructSize;
        public int LayerIndex;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? LayerId;
        public float Opacity;
        public float TintR;
        public float TintG;
        public float TintB;
        public uint ApplyGeometry;
        public uint Reserved0;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ImageStatsResult
    {
        public uint Version, StructSize, Flags, Width, Height;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 768)] public uint[] Bins;
        public uint Shadows, Highlights, ClippingComputed;
        public Buffer ClippingMask;
    }

    internal const uint InspectionSampleVersion = 1u;

    internal enum InspectionOverlayMode
    {
        None = 0,
        SketchLuminance = 1,
        WarmCoolBw = 2,
        OversaturationHeatmap = 3,
        SkinHueAmplification = 4,
        NeutralGray50 = 5,
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct InspectionSample
    {
        public uint Version, StructSize;
        public byte R, G, B, Reserved0;
        public uint Reserved1;
        public double HueDeg, SaturationPct, BrightnessPct, Luminance;
    }

    internal const uint FocusPointInfoVersion = 1u;
    internal const uint FocusPointProjectionVersion = 1u;

    internal enum FocusPointStatus : int
    {
        Unavailable = 0,
        Available = 1,
        ManualFocus = 2,
        NoAfMetadata = 3,
        UnsupportedFormat = 4,
        OutsideCrop = 5,
        NotRaw = 6,
    }

    internal enum FocusPointSource : int
    {
        None = 0,
        SonyFocusLocation = 1,
        SonyFlexibleSpot = 2,
        CanonAfInfo = 3,
        NikonAfInfo = 4,
        FujiFocusPixel = 5,
        OlympusAf = 6,
        PentaxRicohAf = 7,
        PanasonicAf = 8,
        ExifSubjectArea = 9,
    }

    internal enum FocusModeKind : int
    {
        Unknown = 0,
        Auto = 1,
        Manual = 2,
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct FocusPointInfo
    {
        public uint Version;
        public uint StructSize;
        public int Available;
        public FocusPointStatus Status;
        public FocusPointSource Source;
        public FocusModeKind FocusMode;
        public uint OrientedSourceWidth;
        public uint OrientedSourceHeight;
        public double NormX;
        public double NormY;
        public double NormWidth;
        public double NormHeight;
        public int HasBox;
        public int ExifOrientation;
        public int RawFlip;
        public uint Reserved0;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct FocusPointProjection
    {
        public uint Version;
        public uint StructSize;
        public int Visible;
        public int HasBox;
        public double NormX;
        public double NormY;
        public double NormWidth;
        public double NormHeight;
        public uint OutputWidth;
        public uint OutputHeight;
        public uint Reserved0;
        public uint Reserved1;
    }

    internal const int StatusOk = 0;
    internal const int StatusInvalidArgument = 1;
    internal const int StatusUnsupported = 2;
    internal const int StatusIoError = 3;
    internal const int StatusProcessingError = 4;
    internal const int StatusOutOfMemory = 5;
    internal const int StatusCancelled = 7;
    internal const int StatusLicenseRequired = 9;
    internal const int LutColorApproximateBase = 8;

    internal enum XmpKind : int
    {
        Unknown = 0,
        EnhancedProfile = 1,
        ParametricPreset = 2,
    }

    internal sealed class AnalogLicenseRequiredException(string message) : InvalidOperationException(message);

    [StructLayout(LayoutKind.Sequential)]
    internal struct DcpBlob
    {
        public IntPtr Data;
        public nuint SizeBytes;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct AIConfig
    {
        public uint Version, StructSize;
        public int Enabled, Backend;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string ModelDirectory;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string CacheDirectory;
    }

    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal delegate int AIProgress(IntPtr context, int phase, ulong completed, ulong total);

    internal static string Text(byte[]? value)
    {
        if (value == null) return "";
        var end = Array.IndexOf(value, (byte)0);
        return System.Text.Encoding.UTF8.GetString(value, 0, end >= 0 ? end : value.Length);
    }
    internal sealed class Session : SafeHandleZeroOrMinusOneIsInvalid
    {
        public Session() : base(true) { CheckWithoutSession(sony2fuji_session_create(out var value)); SetHandle(value); }
        protected override bool ReleaseHandle() => sony2fuji_session_destroy(handle) == 0;
    }
    internal enum UnsupportedReason
    {
        None = 0,
        ForceGpu = 1,
    }
    internal enum GpuFallbackReason
    {
        None = 0,
        BasicV3Controls = 1,
        Atmosphere = 2,
        Curves = 3,
        C5Wavelet = 4,
        DcpLook = 5,
        LutContract = 6,
        Geometry = 7,
        DisplayInput = 8,
        GpuDisabled = 9,
        NoAdapter = 10,
        Cooldown = 11,
        DeviceError = 12,
        FilterError = 13,
        UnsupportedCapability = 14,
        VramBudget = 15,
    }
    internal static string FormatErrorMessage(
        int status,
        string? x3fDetail,
        UnsupportedReason unsupportedReason = UnsupportedReason.None,
        string? gpuError = null)
    {
        if (status != 0 && !string.IsNullOrEmpty(x3fDetail))
            return Loc.Format("无法正常显影 X3F：{0}", x3fDetail);
        return status switch {
            1 => Loc.Text("参数或输出路径无效。"),
            2 => unsupportedReason == UnsupportedReason.ForceGpu
                ? Loc.Text("当前照片、外观或处理方式不支持强制 GPU，可切换为自动（Auto）回退。")
                : Loc.Text("不支持此照片、外观或处理方式。请检查文件兼容性和处理设置。"),
            3 => Loc.Text("无法读取或写入文件，请检查路径和访问权限。"),
            4 => !string.IsNullOrWhiteSpace(gpuError)
                ? Loc.Format("照片处理失败：{0}", gpuError)
                : Loc.Text("照片处理失败。"),
            5 => Loc.Text("内存不足，请关闭其他大型应用或使用适合窗口预览。"),
            9 => Loc.Text("当前配方暂时无法导出。"),
            _ => Loc.Text("照片处理失败。")
        };
    }
    private const string NativeErrorContextKey = "RawLab.NativeErrorContext";
    internal static InvalidOperationException CreateNativeException(
        int status, string? x3fDetail, UnsupportedReason unsupportedReason = UnsupportedReason.None,
        GpuFallbackReason fallbackReason = GpuFallbackReason.None, string? gpuError = null, string? processingError = null)
    {
        var ex = new InvalidOperationException(FormatErrorMessage(status, x3fDetail, unsupportedReason, gpuError));
        ex.Data[NativeErrorContextKey] = BuildNativeErrorContext(status, x3fDetail, unsupportedReason, fallbackReason, gpuError, processingError);
        return ex;
    }
    internal static Dictionary<string, string>? WithErrorContext(Exception error, Dictionary<string, string>? baseContext = null)
    {
        if (error.Data[NativeErrorContextKey] is not IReadOnlyDictionary<string, string> ctx) return baseContext;
        var merged = baseContext == null ? new Dictionary<string, string>(StringComparer.Ordinal) : new Dictionary<string, string>(baseContext, StringComparer.Ordinal);
        foreach (var pair in ctx) merged[pair.Key] = pair.Value;
        return merged;
    }
    internal static void Check(int status, Session session)
    {
        ArgumentNullException.ThrowIfNull(session);
        if (status == 0) return;
        if (status == StatusCancelled) throw new OperationCanceledException();
        if (status == StatusLicenseRequired)
            throw new AnalogLicenseRequiredException(FormatErrorMessage(status, null));
        var detail = Marshal.PtrToStringUTF8(sony2fuji_session_x3f_error(session));
        var unsupportedReason = status == 2
            ? (UnsupportedReason)sony2fuji_session_get_unsupported_reason(session)
            : UnsupportedReason.None;
        var gpuError = Marshal.PtrToStringUTF8(sony2fuji_session_get_gpu_error(session));
        var fallbackReason = (GpuFallbackReason)sony2fuji_session_get_gpu_fallback_reason(session);
        if (fallbackReason != GpuFallbackReason.None || !string.IsNullOrWhiteSpace(gpuError))
            Trace.WriteLine($"Native GPU failure status={status} unsupported={unsupportedReason} fallback={fallbackReason} detail={gpuError}");
        throw CreateNativeException(status, detail, unsupportedReason, fallbackReason, gpuError, GetProcessingError(session));
    }
    internal static void CheckWithoutSession(int status)
    {
        if (status == 0) return;
        if (status == StatusCancelled) throw new OperationCanceledException();
        throw CreateNativeException(status, null);
    }
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] private static extern int sony2fuji_session_create(out IntPtr session);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] private static extern int sony2fuji_session_destroy(IntPtr session);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_apply_params(
        Session session, [MarshalAs(UnmanagedType.LPUTF8Str)] string recipeJson);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_x3f_available();
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_wavelet_denoise_available();
    internal static bool WaveletDenoiseAvailable() {
        if (!IsNativeLibraryAvailable()) return true;
        try { return sony2fuji_wavelet_denoise_available() != 0; } catch (Exception ex) when (ex is DllNotFoundException or EntryPointNotFoundException or BadImageFormatException) { return false; }
    }
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_x3f_default_mode(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string input, out X3fMode mode);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_detect_file_kind(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? hintName,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? hintMime,
        out FileKind outKind,
        out FileContainer outContainer);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_detect_bytes_kind(
        byte[]? data,
        nuint sizeBytes,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? hintName,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? hintMime,
        out FileKind outKind,
        out FileContainer outContainer);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_is_normal_x3f(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? input, X3fMode mode);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern IntPtr sony2fuji_session_x3f_error(Session session);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_set_lens_database(Session session,[MarshalAs(UnmanagedType.LPUTF8Str)] string path);
    [StructLayout(LayoutKind.Sequential)]
    internal struct LensReportV2 { public LensReport Base; public int HasVignetting, AppliedVignetting; }
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_get_lens_report_v2(Session session, out LensReportV2 report);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_inspect_lens(Session session,[MarshalAs(UnmanagedType.LPUTF8Str)] string input,out LensReport report,[Out] LensProfile[]? profiles,uint capacity,out uint count);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_create_hsl_probe_json(
        Session session, ref RenderOptions options, [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        ulong sourceRevision, ulong requestRevision, out IntPtr outProbe);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hsl_probe_sample(IntPtr probe,ref HslProbeQuery query,out HslProbeResult result);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern void sony2fuji_hsl_probe_destroy(IntPtr probe);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_get_geometry_size(Session session,out uint width,out uint height);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_estimate_auto_exposure_json(
        Session session, ref RenderOptions options, [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, out float exposure);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_set_gpu_config(Session session,ref GpuConfig config);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_set_cancellation_callback(
        Session session, CancellationCallback? callback, IntPtr context);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_get_last_backend(Session session);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_get_unsupported_reason(Session session);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_get_gpu_fallback_reason(Session session);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern IntPtr sony2fuji_session_get_gpu_error(Session session);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_sample_tone_curve_v2(
        ref ToneCurveConfig config, ref ToneCurveParametricConfig parametric, [In] double[] x, [Out] double[] y, uint count);
    [DllImport(Dll, EntryPoint="sony2fuji_sample_tone_curve_v2", CallingConvention=CallingConvention.Cdecl)]
    internal static extern int SampleToneCurveV2WithoutParametric(
        ref ToneCurveConfig config, IntPtr parametric, [In] double[] x, [Out] double[] y, uint count);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_get_raw_exposure(Session session,out float baseline,out float metadata);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_get_effective_raw_white_balance(Session session,out float temperature,out float tint);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_get_raw_source_info(Session session, ref RawSourceInfoV1 outInfo);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_resolve_recipe_wb(Session session,ref RecipeWbRequest request,out RecipeWbResult result);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_sample_wb_probe_json(
        Session session, ref RenderOptions options, [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        ref WbProbeQuery query, ref WbProbeResult result);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_render_mask_overlay(
        Session session, ref RenderOptions options, ref MaskOverlayOptionsV1 overlayOptions,
        IntPtr baseImage, out Buffer outOverlay);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_render(
        Session session, ref RenderOptions options, [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        out Buffer outBuffer, IntPtr outRoi);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_migrate_processing_json(
        Session session, ref RenderOptions options, [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        ref ProcessingMigrationResult result);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern void sony2fuji_release_buffer(ref Buffer buffer);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_analyze_image(ref Buffer buffer,int mode,[Out] uint[] bins,out uint shadows,out uint highlights,out Buffer mask);
    [DllImport(Dll, EntryPoint="sony2fuji_analyze_image", CallingConvention=CallingConvention.Cdecl)] internal static extern int AnalyzeWithoutMask(ref Buffer buffer,int mode,[Out] uint[] bins,out uint shadows,out uint highlights,IntPtr mask);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int rawlab_thumbnail([MarshalAs(UnmanagedType.LPUTF8Str)] string path,out Buffer buffer,out int kind,out int flip);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int rawlab_preview([MarshalAs(UnmanagedType.LPUTF8Str)] string path,out Buffer buffer,out int kind,out int flip,out int width,out int height);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_load_display_image([MarshalAs(UnmanagedType.LPUTF8Str)] string path,ref Buffer buffer);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_load_display_preview([MarshalAs(UnmanagedType.LPUTF8Str)] string path,uint edge,ref Buffer buffer,out uint width,out uint height);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_probe(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRSourceInfo info, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_probe_camera_raw_with_processing(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, int processingVersion, ref HDRSourceInfo info, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_decode(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRDecodeOptions options, ref HDRImagePair result, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_decode_camera_raw_json(
        Session? session, [MarshalAs(UnmanagedType.LPUTF8Str)] string file, ref HDRDecodeOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, ref HDRImagePair result, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_decode_camera_raw_lazy_json(
        Session? session, [MarshalAs(UnmanagedType.LPUTF8Str)] string file, ref HDRDecodeOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, ref HDRImagePair result, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_probe_camera_profile(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRCameraProfileInfo info, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_probe_proraw(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRSourceInfo info, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_decode_proraw(
        Session? session, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRDecodeOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string temporaryRoot, ref HDRImagePair result, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_export_proraw_json(
        Session session, [MarshalAs(UnmanagedType.LPUTF8Str)] string sourcePath, ref HDRRenderOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, ref HDRExportConfig config, uint keepHdr,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string temporaryRoot, [MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        ref HDRStreamResult result, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_export_raster_stream_json(
        Session session, [MarshalAs(UnmanagedType.LPUTF8Str)] string sourcePath, ref HDRRenderOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, ref HDRExportConfig config, uint keepHdr,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string temporaryRoot, [MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        ref HDRStreamResult result, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_geometry_size_json(
        uint nativeWidth, uint nativeHeight, ref HDRRenderOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, out uint width, out uint height, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_render_json(
        Session session, ref HDRImagePair source, ref HDRRenderOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, ref HDRImagePair result, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_encode_rgba8(
        ref HDRBuffer source, out Buffer outRgba8);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_encode_bgra8(
        ref HDRBuffer source, out Buffer outBgra8);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_analyze_luminance(
        ref HDRBuffer image, [Out] uint[] evBins, out uint aboveWhite, out float peakLuminance);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_display_into(
        ref HDRBuffer hdr, IntPtr sdr, float displayHeadroom, float contentHeadroom, uint flags,
        IntPtr dst, ulong dstSizeBytes, ulong dstStrideBytes);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_create_hsl_probe_json(
        Session session, ref HDRImagePair source, ref HDRRenderOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, ulong sourceRevision, ulong requestRevision,
        out IntPtr outProbe, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_estimate_auto_exposure(
        ref HDRImagePair source, float temperature, float tint, out float exposure, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_export_jpeg(
        ref HDRImagePair image, ref HDRExportConfig config, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_export_sdr(
        ref HDRImagePair image, ref HDRSdrExportConfig config, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, EntryPoint = nameof(sony2fuji_hdr_export_sdr), CallingConvention=CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_export_sdr_v2(
        ref HDRImagePair image, ref HDRSdrExportConfigV2 config, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_render_export_jpeg_json(
        Session session, ref HDRImagePair source, ref HDRRenderOptions execOptions,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, ref HDRExportConfig config,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, IntPtr outEditedHeadroom, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, EntryPoint = "sony2fuji_hdr_render_export_sdr_json", CallingConvention=CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_render_export_sdr_json_v2(
        Session session, ref HDRImagePair source, ref HDRRenderOptions execOptions,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson, ref HDRSdrExportConfigV2 config,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern void sony2fuji_hdr_release_pair(ref HDRImagePair image);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_get_last_memory_shortfall(
        out ulong outNeededBytes, out ulong outAvailableBytes);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_format_memory_pair(
        ulong neededBytes, ulong availableBytes,
        [Out] byte[] outNeeded, uint neededCapacity,
        [Out] byte[] outAvailable, uint availableCapacity);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_hdr_probe_look(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref HDRLookInfo info, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_prepare_camera_raw_ai(Session session,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, AIProgress progress, IntPtr context, ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention=CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_camera_ai_key(Session session,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path, [Out] byte[] key, uint capacity, ref HDRDiagnostic diagnostic);
    [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_ai_available();
    [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)] internal static extern IntPtr sony2fuji_ai_get_devices();
    [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_set_ai_device(
        Session session,[MarshalAs(UnmanagedType.LPUTF8Str)] string deviceID);
    [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)] internal static extern IntPtr sony2fuji_session_get_ai_diagnostics(Session session);
    [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_set_ai_denoise(Session session,ref AIConfig config);
    [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)] internal static extern int sony2fuji_session_prepare_ai_json(
        Session session, ref RenderOptions options, [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        AIProgress progress, IntPtr context);
    [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)] internal static extern IntPtr sony2fuji_session_get_ai_error(Session session);
    [DllImport(Dll,CallingConvention=CallingConvention.Cdecl)] internal static extern IntPtr sony2fuji_session_get_ai_backend(Session session);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_preview_lut_compatibility_json(
        Session session, ref RenderOptions options, [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string configuration, ref Buffer output);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_compare_lut_previews(ref Buffer candidate, ref Buffer reference,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string conditions, ref DcpBlob output);
    [DllImport(Dll, EntryPoint = "sony2fuji_compile_dcp_with_options", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int CompileDcpWithOptions(
        IntPtr source,
        nuint sourceSizeBytes,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string sourceName,
        IntPtr toneCurveJson,
        nuint toneCurveSizeBytes,
        uint omitAutomaticBlack,
        ref DcpBlob output,
        ref DcpErrorReason reason);
    [DllImport(Dll, EntryPoint = "sony2fuji_release_blob", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void ReleaseBlob(ref DcpBlob blob);
    [DllImport(Dll, EntryPoint = "sony2fuji_validate_look", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int ValidateLook(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        out LookFormat format,
        out uint formatVersion);
    [DllImport(Dll, EntryPoint = "sony2fuji_inspect_lut_color", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int InspectLutColor([MarshalAs(UnmanagedType.LPUTF8Str)] string path);
    [DllImport(Dll, EntryPoint = "sony2fuji_inspect_lut_compatibility", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int InspectLutCompatibility([MarshalAs(UnmanagedType.LPUTF8Str)] string path, ref DcpBlob output);
    [DllImport(Dll, EntryPoint = "sony2fuji_prepare_lut_compatibility", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int PrepareLutCompatibility([MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string request, ref DcpBlob output);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_geometry_infer_source_size(
        uint outputWidth, uint outputHeight, ref GeometryConfig geometry, ref PerspectiveConfig perspective,
        out uint outSourceWidth, out uint outSourceHeight);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_geometry_output_norm_to_source_norm(
        uint sourceWidth, uint sourceHeight, ref GeometryConfig geometry, ref PerspectiveConfig perspective,
        double outX, double outY, out double outSourceX, out double outSourceY, out int outValid);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_geometry_source_norm_to_output_norm(
        uint sourceWidth, uint sourceHeight, ref GeometryConfig geometry, ref PerspectiveConfig perspective,
        double sourceX, double sourceY, out double outOutputX, out double outOutputY, out int outValid);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_inspection_color_from_rgb(
        byte r, byte g, byte b, ref InspectionSample outSample);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_inspection_sample_patch(
        ref Buffer image, double normX, double normY, uint radiusPx, ref InspectionSample outSample);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_inspection_overlay_pixel(
        byte r, byte g, byte b, InspectionOverlayMode mode, out byte outR, out byte outG, out byte outB);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_inspection_render_overlay(
        ref Buffer src, InspectionOverlayMode mode, ref Buffer dst);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_point_color_preview_swatch(
        float srcHue,
        float srcSaturation,
        float srcLuminance,
        float hueShift,
        float saturationShift,
        float luminanceShift,
        [Out] float[] outSrcRgb,
        [Out] float[] outShiftedRgb);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_render_sharpen_mask_preview(
        ref Buffer source, float radius, float masking, out Buffer outMask);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_inspect_raw_focus_point(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? inputPath,
        ref FocusPointInfo outInfo);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_project_focus_point(
        ref FocusPointInfo info,
        ref GeometryConfig geometry,
        ref PerspectiveConfig perspective,
        ref FocusPointProjection outProjection);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_session_project_focus_point(
        IntPtr session,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? inputPath,
        ref FocusPointInfo info,
        ref GeometryConfig geometry,
        ref PerspectiveConfig perspective,
        ref FocusPointProjection outProjection);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_analog_available(out uint outCapabilities);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_analog_copy_catalog_json(out IntPtr outJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_analog_trim_memory();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_analog_free_string(IntPtr ptr);

    internal const int StorePlatformWindows = 3;
    internal const uint StoreNotifyDomainEdits = 0;
    internal const uint StoreNotifyDomainPresets = 1;

    private static int s_nativeAvailableState = -1;

    internal static bool IsNativeLibraryAvailable()
    {
        var cached = Volatile.Read(ref s_nativeAvailableState);
        if (cached >= 0) return cached == 1;
        bool loaded = NativeLibrary.TryLoad(Dll, typeof(Native).Assembly, null, out var handle);
        if (loaded && handle != IntPtr.Zero)
            NativeLibrary.Free(handle);
        Volatile.Write(ref s_nativeAvailableState, loaded ? 1 : 0);
        return loaded;
    }

    internal static byte[] ConsumeBlobBytes(ref DcpBlob blob)
    {
        try
        {
            if (blob.Data == IntPtr.Zero || blob.SizeBytes == 0)
                return [];
            var length = checked((int)blob.SizeBytes);
            var bytes = new byte[length];
            Marshal.Copy(blob.Data, bytes, 0, length);
            return bytes;
        }
        finally
        {
            if (blob.Data != IntPtr.Zero)
                ReleaseBlob(ref blob);
            blob = default;
        }
    }

    internal static string ConsumeBlobUtf8(ref DcpBlob blob)
    {
        var bytes = ConsumeBlobBytes(ref blob);
        return bytes.Length == 0 ? string.Empty : System.Text.Encoding.UTF8.GetString(bytes);
    }

    internal static string ConsumeErrorBlob(ref DcpBlob errorBlob, string fallback = "Native operation failed.")
    {
        var text = ConsumeBlobUtf8(ref errorBlob);
        return string.IsNullOrWhiteSpace(text) ? fallback : text;
    }

    [DllImport(Dll, EntryPoint = "sony2fuji_probe_camera_input_profile", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int ProbeCameraInputProfile(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string dcpPath,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? rawPath,
        ref CameraInputProfileInfo outInfo);

    [DllImport(Dll, EntryPoint = "sony2fuji_list_dng_embedded_profiles", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int ListDngEmbeddedProfiles(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string dngPath,
        ref DcpBlob outJsonBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_xmp_inspect_file(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        out XmpKind outKind,
        ref DcpBlob outJsonBlob,
        ref DcpBlob outErrorBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_xmp_inspect_bytes(
        IntPtr data,
        nuint sizeBytes,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? sourceName,
        out XmpKind outKind,
        ref DcpBlob outJsonBlob,
        ref DcpBlob outErrorBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_xmp_convert_enhanced_profile_file(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string path,
        ref DcpBlob outCubeBlob,
        ref DcpBlob outJsonBlob,
        ref DcpBlob outErrorBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_xmp_convert_enhanced_profile_bytes(
        IntPtr data,
        nuint sizeBytes,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? sourceName,
        ref DcpBlob outCubeBlob,
        ref DcpBlob outJsonBlob,
        ref DcpBlob outErrorBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_store_open(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? dataDir,
        int platform,
        out IntPtr outStore);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_store_close(IntPtr store);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern IntPtr sony2fuji_store_last_error(IntPtr store);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_store_migrate_legacy(IntPtr store, ref DcpBlob outReportJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_store_notify_sequence(
        IntPtr store, uint domain, out ulong outSeq);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_upsert(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoKey,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string recordJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_get(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoKey,
        int includeTombstone,
        out int outFound,
        ref DcpBlob outRecordJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_delete(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoKey,
        int writeTombstone,
        int clearMigration);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_list(IntPtr store, ref DcpBlob outRecordsJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_export_snapshot(IntPtr store, ref DcpBlob outSnapshotJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_upsert_migration(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoKey,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string receiptJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_get_migration(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoKey,
        out int outFound,
        ref DcpBlob outReceiptJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_presets_upsert(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string presetJson,
        ref DcpBlob outResultJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_presets_get(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string idOrName,
        int byName,
        out int outFound,
        ref DcpBlob outPresetJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_presets_list(IntPtr store, ref DcpBlob outListJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_presets_delete(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string id,
        int retireId,
        out int outDeleted);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_presets_retire(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string id);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_snapshots_list(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoKey,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? rendition,
        ref DcpBlob outBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_snapshots_create(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string requestJson,
        ref DcpBlob outBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_snapshots_get(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string snapshotId,
        out int outFound,
        ref DcpBlob outBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_snapshots_rename(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string snapshotId,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string newName,
        ref DcpBlob outBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_snapshots_delete(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string snapshotId,
        out int outDeleted);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_transfer_validate_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson,
        ref DcpBlob outNormalizedJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_transfer_capture_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string requestJson,
        ref DcpBlob outPayloadJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_transfer_prepare_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string targetJson,
        ref DcpBlob outResultJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_transfer_hdr_prepare_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string targetJson,
        int cameraRaw,
        ref DcpBlob outResultJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_transfer_hdr_capture_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string requestJson,
        ref DcpBlob outPayloadJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_transfer_hdr_legacy_payload_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson,
        ref DcpBlob outLegacyJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_transfer_summarize_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string payloadJson,
        ref DcpBlob outSummaryJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_transfer_refinement_scale_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string fieldId,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string valueJson,
        double strength,
        ref DcpBlob outScaledJson,
        ref DcpBlob outErrorBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edit_recipe_validate_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string recipeJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edit_recipe_canonicalize_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string recipeJson,
        ref DcpBlob outCanonicalJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edit_recipe_to_transfer_payload_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string recipeJson,
        ref DcpBlob outPayloadJson,
        ref DcpBlob outErrorBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_open(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string directoryUtf8,
        out IntPtr outJournal);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_batch_journal_close(IntPtr journal);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_validate_job_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string jobJson,
        ref DcpBlob outNormalizedJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_is_future_bytes(
        [In] byte[] data,
        nuint len,
        int maxJobVersion);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern uint sony2fuji_batch_journal_crc32([In] byte[] data, nuint len);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_save_json(
        IntPtr journal,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string jobJson,
        ref DcpBlob outGenerationUtf8);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_record_row_json(
        IntPtr journal,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string jobJson,
        nuint rowIndex);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_load_json(
        IntPtr journal,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string jobId,
        ref DcpBlob outJobJson,
        out int outFound);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_pending_json(
        IntPtr journal,
        ref DcpBlob outIdsJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_quarantine(
        IntPtr journal,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string jobId,
        ref DcpBlob outPathsJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_batch_journal_discard(
        IntPtr journal,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string jobId);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern IntPtr sony2fuji_batch_journal_last_error(IntPtr journal);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_generate_report_id(
        long epochSeconds,
        ref DcpBlob outIdUtf8);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_is_valid_report_id(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? reportId);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_redact_text(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
        nuint maxLength,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? extraPathsJson,
        ref DcpBlob outRedactedUtf8);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_store_create(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? envJson,
        nuint maxBreadcrumbs,
        nuint maxBreadcrumbBytes,
        nuint errorCapacity,
        out IntPtr outStore);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_diag_store_destroy(IntPtr store);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_store_set_session_meta(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string sessionId,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string startedAtIso,
        int recordingActive);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_store_set_extra_paths_json(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? extraPathsJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_store_add_breadcrumb(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string level,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string category,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string stage,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string message,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? contextJson,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? timestampIso);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_store_record_error(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string errorJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_store_clear(IntPtr store);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_store_build_bundle_json(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? userNote,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? reportIdOverride,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? createdAtIso,
        ref DcpBlob outBundleJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_validate_sls_endpoint(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? url,
        int allowLoopback,
        ref DcpBlob outNormalizedUrlUtf8,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diag_store_build_sls_payload_json(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? userNote,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? reportIdOverride,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? createdAtIso,
        ref DcpBlob outPayloadJson,
        ref DcpBlob outErrorBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_ai_model_validate_catalog_json(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string catalogJson,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? platformOpt,
        int allowLoopbackHttp,
        ref DcpBlob outNormalizedJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_ai_model_verify_archive(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string archivePathUtf8,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string descriptorJson,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_ai_model_verify_package(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string packageDirUtf8,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string descriptorJson,
        int verifySha256Hashes,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_ai_model_check_disk_space(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string storageRootUtf8,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string descriptorJson,
        ulong marginBytes,
        out int outSufficient,
        out ulong outRequiredBytes,
        out ulong outAvailableBytes,
        ref DcpBlob outErrorBlob);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_ai_model_cleanup_stale_temp(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string rootDirUtf8,
        ref DcpBlob outRemovedPathsJson);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_apply_params_json(
        Session session,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string editStateJson);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_apply_params_binary(
        Session session,
        [In] byte[] frameBytes,
        nuint byteSize);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_session_render_committed(
        Session session,
        ref RenderOptions options,
        out Buffer outBuffer,
        IntPtr outRoi);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_session_create_hsl_probe_committed(
        Session session,
        ref RenderOptions options,
        ulong sourceRevision,
        ulong requestRevision,
        out IntPtr outProbe);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_render_committed(
        Session session,
        ref HDRImagePair source,
        ref HDRRenderOptions options,
        ref HDRImagePair result,
        ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_render_roi_committed(
        Session session,
        ref HDRImagePair source,
        ref HDRRenderOptions options,
        IntPtr roi,
        ref HDRImagePair result,
        IntPtr outRoi,
        ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_render_camera_raw_roi_committed(
        Session session,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string file,
        ref HDRRenderOptions options,
        IntPtr roi,
        ref HDRImagePair result,
        IntPtr outRoi,
        ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_render_file_roi_committed(
        Session session,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string file,
        ref HDRRenderOptions options,
        IntPtr roi,
        ref HDRImagePair result,
        IntPtr outRoi,
        ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_decode_camera_raw_committed(
        IntPtr session,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string file,
        ref HDRDecodeOptions options,
        ref HDRImagePair result,
        ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_geometry_size_committed(
        Session session,
        uint nativeWidth,
        uint nativeHeight,
        ref HDRRenderOptions options,
        out uint width,
        out uint height,
        ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_roi_source_bounds_committed(
        Session session,
        uint fullSourceWidth,
        uint fullSourceHeight,
        ref HDRRenderOptions options,
        IntPtr roi,
        IntPtr outBounds,
        ref HDRDiagnostic diagnostic);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_create_hsl_probe_committed(
        Session session,
        ref HDRImagePair source,
        ref HDRRenderOptions options,
        ulong sourceRevision,
        ulong requestRevision,
        out IntPtr outProbe,
        ref HDRDiagnostic diagnostic);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_gpu_query_surface_caps(
        uint gpuMode,
        ref GpuSurfaceCaps outCaps);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_session_render_surface(
        Session session,
        ref RenderOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        ref GpuSurfaceDesc targetSurface,
        IntPtr outStats,
        IntPtr outRoi);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, EntryPoint = nameof(sony2fuji_session_render_surface))]
    internal static extern int sony2fuji_session_render_surface_with_stats(
        Session session,
        ref RenderOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        ref GpuSurfaceDesc targetSurface,
        ref ImageStatsResult outStats,
        IntPtr outRoi);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_session_render_surface_committed(
        Session session,
        ref RenderOptions options,
        ref GpuSurfaceDesc targetSurface,
        IntPtr outStats,
        IntPtr outRoi);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, EntryPoint = nameof(sony2fuji_session_render_surface_committed))]
    internal static extern int sony2fuji_session_render_surface_committed_with_stats(
        Session session,
        ref RenderOptions options,
        ref GpuSurfaceDesc targetSurface,
        ref ImageStatsResult outStats,
        IntPtr outRoi);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern uint sony2fuji_executor_recommended_concurrency(uint stageKind);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_hdr_display_surface(
        ref HDRBuffer hdrPlane,
        IntPtr sdrPlane,
        float displayHeadroom,
        float contentHeadroom,
        uint flags,
        ref GpuSurfaceDesc targetSurface);

    internal const uint ScopesConfigVersion = 1u;
    internal const uint ScopesResultVersion = 1u;
    internal const uint ScopesMaxPinnedAnchors = 4u;

    [Flags]
    internal enum ScopesFlag : uint
    {
        LumaWaveform = 1u << 0,
        RgbParade = 1u << 1,
        Vectorscope = 1u << 2,
        WaveformStats = 1u << 3,
    }

    internal enum ScopeToneCurveSampleMode : uint
    {
        IsOutput = 0,
        IsInput = 1,
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ScopeProbeQueryV1
    {
        public float NormX;
        public float NormY;
        public uint RadiusPx;
        public uint Active;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ScopeProbeResultV1
    {
        public int Valid;
        public uint SampleCount;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)] public float[] Rgb;
        public float Luma;
        public float Cb;
        public float Cr;
        public float WaveformX;
        public float WaveformY;
        public float ParadeX;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)] public float[] ParadeY;
        public float VectorscopeX;
        public float VectorscopeY;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 4)] public float[] ToneCurveX;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 4)] public float[] ToneCurveY;

        internal static ScopeProbeResultV1 Create() => new()
        {
            Rgb = new float[3],
            ParadeY = new float[3],
            ToneCurveX = new float[4],
            ToneCurveY = new float[4],
        };
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ScopeWaveformColStatsV1
    {
        public float MinLuma;
        public float P10Luma;
        public float P50Luma;
        public float P90Luma;
        public float MaxLuma;
        public float MeanLuma;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ScopeVectorscopeTargetV1
    {
        public float X75;
        public float Y75;
        public float X100;
        public float Y100;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ScopesConfigV1
    {
        public uint Version;
        public uint StructSize;
        public uint Flags;
        public uint SampleStride;
        public uint WaveformCols;
        public uint WaveformRows;
        public uint ParadeCols;
        public uint ParadeRows;
        public uint VectorscopeSize;
        public ScopeToneCurveSampleMode ToneCurveSampleMode;
        public IntPtr ToneCurve;
        public uint AnchorCount;
        public uint Reserved0;
        public ScopeProbeQueryV1 Anchor0;
        public ScopeProbeQueryV1 Anchor1;
        public ScopeProbeQueryV1 Anchor2;
        public ScopeProbeQueryV1 Anchor3;
        public ScopeProbeQueryV1 LiveProbe;

        internal static ScopesConfigV1 Create() => new()
        {
            Version = ScopesConfigVersion,
            StructSize = (uint)Marshal.SizeOf<ScopesConfigV1>(),
        };
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct ScopesResultV1
    {
        public uint Version;
        public uint StructSize;
        public IntPtr LumaWaveform;
        public uint LumaWaveformCapacity;
        public uint Reserved0;
        public IntPtr ParadeR;
        public IntPtr ParadeG;
        public IntPtr ParadeB;
        public uint ParadeCapacity;
        public uint Reserved1;
        public IntPtr Vectorscope;
        public uint VectorscopeCapacity;
        public uint Reserved2;
        public IntPtr WaveformColStats;
        public uint WaveformColStatsCapacity;
        public uint SampledWidth;
        public uint SampledHeight;
        public uint EffectiveStride;
        public ulong SampledPixels;
        public ScopeVectorscopeTargetV1 VectorscopeTarget0;
        public ScopeVectorscopeTargetV1 VectorscopeTarget1;
        public ScopeVectorscopeTargetV1 VectorscopeTarget2;
        public ScopeVectorscopeTargetV1 VectorscopeTarget3;
        public ScopeVectorscopeTargetV1 VectorscopeTarget4;
        public ScopeVectorscopeTargetV1 VectorscopeTarget5;
        public float SkinLineX0;
        public float SkinLineY0;
        public float SkinLineX1;
        public float SkinLineY1;
        public ScopeProbeResultV1 Anchor0;
        public ScopeProbeResultV1 Anchor1;
        public ScopeProbeResultV1 Anchor2;
        public ScopeProbeResultV1 Anchor3;
        public ScopeProbeResultV1 LiveProbe;

        internal static ScopesResultV1 Create() => new()
        {
            Version = ScopesResultVersion,
            StructSize = (uint)Marshal.SizeOf<ScopesResultV1>(),
            Anchor0 = ScopeProbeResultV1.Create(),
            Anchor1 = ScopeProbeResultV1.Create(),
            Anchor2 = ScopeProbeResultV1.Create(),
            Anchor3 = ScopeProbeResultV1.Create(),
            LiveProbe = ScopeProbeResultV1.Create(),
        };
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_compute_scopes(
        ref Buffer image,
        ref ScopesConfigV1 config,
        ref ScopesResultV1 outResult);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_scopes_project_rgb(
        float r,
        float g,
        float b,
        float normX,
        IntPtr toneCurve,
        ScopeToneCurveSampleMode sampleMode,
        ref ScopeProbeResultV1 outProbe);

    internal enum ScopeTraceKind : uint
    {
        LumaWaveform = 0,
        RgbParade = 1,
        Vectorscope = 2,
    }

    internal enum ScopeTracePixelFormat : uint
    {
        Rgba8 = 0,
        Pbgra8 = 1,
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_scopes_render_trace(
        ScopeTraceKind kind,
        ScopeTracePixelFormat pixelFormat,
        uint width,
        uint height,
        IntPtr plane0,
        IntPtr plane1,
        IntPtr plane2,
        IntPtr outPixels,
        nuint outSizeBytes);

    internal const uint JpegSizeEstimateConfigVersion = 1u;
    internal const uint JpegSizeEstimateResultVersion = 1u;

    internal enum JpegEstimateCodec : uint
    {
        SdrJpeg = 0u,
        HdrJpeg = 1u,
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct JpegSizeEstimateConfigV1
    {
        public uint Version;
        public uint StructSize;
        public uint NativeWidth;
        public uint NativeHeight;
        public uint LongEdge;
        public uint JpegQuality;
        public uint ColorSpace;
        public uint Codec;
        public uint Reserved;

        internal static JpegSizeEstimateConfigV1 Create() => new()
        {
            Version = JpegSizeEstimateConfigVersion,
            StructSize = (uint)Marshal.SizeOf<JpegSizeEstimateConfigV1>(),
        };
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct JpegSizeEstimateResultV1
    {
        public uint Version;
        public uint StructSize;
        public uint OutputWidth;
        public uint OutputHeight;
        public uint UsedImageSample;
        public uint Reserved;
        public ulong EstimatedBytes;
        public ulong MinBytes;
        public ulong MaxBytes;

        internal static JpegSizeEstimateResultV1 Create() => new()
        {
            Version = JpegSizeEstimateResultVersion,
            StructSize = (uint)Marshal.SizeOf<JpegSizeEstimateResultV1>(),
        };
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_estimate_jpeg_file_size(
        IntPtr previewBuffer,
        ref JpegSizeEstimateConfigV1 config,
        ref JpegSizeEstimateResultV1 outResult);

    internal const uint BshDiagnosisVersion = 1u;
    internal const uint BshSampleVersion = 1u;
    internal const int BshHslChannelCount = 8;

    internal enum BshCastHint
    {
        InsufficientNeutrals = 0,
        Balanced = 1,
        WarmYellowAmber = 2,
        CoolBlue = 3,
        Green = 4,
        Magenta = 5
    }

    internal enum BshHslChannel
    {
        Red = 0,
        Orange = 1,
        Yellow = 2,
        Green = 3,
        Aqua = 4,
        Blue = 5,
        Purple = 6,
        Magenta = 7
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct BshDiagnoseOptions
    {
        public uint Version;
        public uint StructSize;
        public uint SampleStride;
        public uint Reserved;

        internal static BshDiagnoseOptions Create(uint sampleStride = 0) => new()
        {
            Version = BshDiagnosisVersion,
            StructSize = (uint)Marshal.SizeOf<BshDiagnoseOptions>(),
            SampleStride = sampleStride,
            Reserved = 0
        };
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct BshHslChannelStats
    {
        public float CoveragePct;
        public float MeanHueDeg;
        public float MeanSatPct;
        public float MeanBrightnessPct;
        public int Active;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct BshDiagnosis
    {
        public uint Version;
        public uint StructSize;
        public uint Width;
        public uint Height;
        public uint BitDepth;
        public uint Channels;
        public ulong SampledPixels;

        public float Blacks0_10Pct;
        public float Shadows10_35Pct;
        public float Midtones35_65Pct;
        public float Lights65_90Pct;
        public float Highlights90_100Pct;
        public float MeanLuma01;
        public float LumaP01;
        public float LumaP05;
        public float LumaP25;
        public float LumaP50;
        public float LumaP75;
        public float LumaP95;
        public float LumaP99;
        public float DynamicSpreadP95MinusP05;

        public float ShadowCrushPct;
        public float WhiteBlowoutPct;
        public float ChannelClipHighAnyPct;
        public float ChannelClipHighRPct;
        public float ChannelClipHighGPct;
        public float ChannelClipHighBPct;

        public float NeutralMidtoneCoveragePct;
        public float ROverG;
        public float BOverG;
        public BshCastHint CastHint;

        public float MeanSPct;
        public float P95SPct;
        public float LowSatPct;
        public float MeltingSaturationPct;
        public int MeltingWarning;
        public uint Reserved;

        public BshHslChannelStats HslChannel0;
        public BshHslChannelStats HslChannel1;
        public BshHslChannelStats HslChannel2;
        public BshHslChannelStats HslChannel3;
        public BshHslChannelStats HslChannel4;
        public BshHslChannelStats HslChannel5;
        public BshHslChannelStats HslChannel6;
        public BshHslChannelStats HslChannel7;

        internal BshHslChannelStats GetHslChannel(int index) => index switch
        {
            0 => HslChannel0,
            1 => HslChannel1,
            2 => HslChannel2,
            3 => HslChannel3,
            4 => HslChannel4,
            5 => HslChannel5,
            6 => HslChannel6,
            7 => HslChannel7,
            _ => default
        };

        internal static BshDiagnosis Create() => new()
        {
            Version = BshDiagnosisVersion,
            StructSize = (uint)Marshal.SizeOf<BshDiagnosis>(),
        };
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct BshSampleQuery
    {
        public uint Version;
        public uint StructSize;
        public float NormX;
        public float NormY;
        public float RadiusNorm;
        public uint Reserved;

        internal static BshSampleQuery Create(float normX, float normY, float radiusNorm) => new()
        {
            Version = BshSampleVersion,
            StructSize = (uint)Marshal.SizeOf<BshSampleQuery>(),
            NormX = normX,
            NormY = normY,
            RadiusNorm = radiusNorm,
            Reserved = 0
        };
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct BshSampleResult
    {
        public uint Version;
        public uint StructSize;
        public uint Width;
        public uint Height;
        public uint PixelX;
        public uint PixelY;
        public uint SampleCount;
        public BshHslChannel NearestHslChannel;

        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)]
        public float[] LinearRgb;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)]
        public float[] SrgbRgb;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)]
        public float[] Hsb;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)]
        public uint[] Rgb8Bit;

        internal static BshSampleResult Create() => new()
        {
            Version = BshSampleVersion,
            StructSize = (uint)Marshal.SizeOf<BshSampleResult>(),
            LinearRgb = new float[3],
            SrgbRgb = new float[3],
            Hsb = new float[3],
            Rgb8Bit = new uint[3]
        };
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_diagnose_image(
        ref Buffer image,
        ref BshDiagnoseOptions options,
        ref BshDiagnosis outDiagnosis);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_sample_region_bsh(
        ref Buffer image,
        ref BshSampleQuery query,
        ref BshSampleResult outResult);

    internal const uint AgentScopesVersion = 1u;
    internal const int AgentHistogramBins = 256;

    internal enum AgentSkinSource
    {
        None = 0,
        ExplicitAnchor = 1,
        ProbeSample = 2,
        OrangeHsl = 3
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct AgentAnchorSample
    {
        public double HueDeg;
        public double SaturationPct;
        public double BrightnessPct;
        public double Luma;
        public int IsSkin;
        public uint Reserved;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct AgentScopes
    {
        public uint Version;
        public uint StructSize;
        public double HighlightClipPct;
        public double ShadowClipPct;
        public double OversatPct;
        public double LumaMean;
        public double ChannelClipHighAnyPct;
        public AgentSkinSource SkinSource;
        public int SkinAnchorIndex;
        public int SkinDetected;
        public int SkinInTargetWindow;
        public double SkinHueDeg;
        public double SkinSaturationPct;
        public double SkinLightnessPct;
        public double SkinLuma;
        public uint HistogramBinCount;
        public uint Reserved;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = AgentHistogramBins)]
        public uint[] Histogram;

        internal static AgentScopes Create() => new()
        {
            Version = AgentScopesVersion,
            StructSize = (uint)Marshal.SizeOf<AgentScopes>(),
            Histogram = new uint[AgentHistogramBins]
        };
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_derive_agent_scopes(
        ref BshDiagnosis diagnosis,
        [In] AgentAnchorSample[]? anchors,
        uint anchorCount,
        [In] uint[]? rgbBins,
        ref AgentScopes outScopes);

    internal const uint AgentProbeVersion = 1u;

    [StructLayout(LayoutKind.Sequential)]
    internal struct AgentProbeResult
    {
        public uint Version;
        public uint StructSize;
        public uint SampleCount;
        public BshHslChannel NearestHslChannel;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 3)]
        public uint[] Rgb8Bit;
        public uint Reserved;
        public AgentAnchorSample Anchor;

        internal static AgentProbeResult Create() => new()
        {
            Version = AgentProbeVersion,
            StructSize = (uint)Marshal.SizeOf<AgentProbeResult>(),
            Rgb8Bit = new uint[3]
        };
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_sample_agent_probe(
        ref Buffer image,
        float normX,
        float normY,
        int isSkin,
        ref AgentProbeResult outResult);
}
