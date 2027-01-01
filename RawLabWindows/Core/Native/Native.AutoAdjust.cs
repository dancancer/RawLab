using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal static partial class Native
{
    internal const uint AutoAdjustResultVersion = 1;

    internal enum AutoAdjustScene : int
    {
        Auto = 0,
        Night = 1,
        Sunset = 2,
        Silhouette = 3,
        Snow = 4,
        Stage = 5,
        HighKey = 6,
        LowKey = 7,
        Backlit = 8,
    }

    internal enum AutoAdjustWhiteBalance : int
    {
        Unavailable = 0,
        AsShot = 1,
        Temperature = 2,
        Relative = 3,
    }

    // 对应 lutools/include/sony2fuji/ffi/sony2fuji_auto_adjust.h 的 sony2fuji_auto_adjust_result_v1（56 字节）。
    [StructLayout(LayoutKind.Sequential)]
    internal struct AutoAdjustResultV1
    {
        public uint Version;
        public uint StructSize;
        public float ExposureEv;
        public AutoAdjustWhiteBalance WhiteBalance;
        public float Temperature;
        public float Tint;
        public float AsShotTemperature;
        public float AsShotTint;
        public float Contrast;
        public float Highlights;
        public float Shadows;
        public float BlackPoint;
        public float WhitePoint;
        public float Vibrance;

        internal static AutoAdjustResultV1 Create() => new()
        {
            Version = AutoAdjustResultVersion,
            StructSize = (uint)Marshal.SizeOf<AutoAdjustResultV1>(),
        };
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_session_estimate_auto_adjust_json(
        Session session,
        ref RenderOptions options,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? editStateJson,
        AutoAdjustScene scene,
        ref AutoAdjustResultV1 outResult);
}
