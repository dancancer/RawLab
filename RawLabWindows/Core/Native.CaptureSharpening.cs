using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal static partial class Native
{
    internal const uint CaptureSharpeningReportVersion = 1u;

    [StructLayout(LayoutKind.Sequential)]
    internal struct CaptureSharpeningReportV1
    {
        public uint Version;
        public uint StructSize;
        public uint Requested;
        public uint Eligible;
        public uint Applied;
        public CaptureSharpeningAutoSource AutoSource;
        public int NoiseTiles;
        public int Iterations;
        public ulong ClippedPixels;
        public float AppliedSigma;
        public float EstimatedAutoSigma;
        public float DiffractionSigma;
        public float ImageSigma;
        public float PixelPitchUm;
        public float Aperture;
        public float CornerBoost;
        public float MeanMask;

        internal static CaptureSharpeningReportV1 Create() => new()
        {
            Version = CaptureSharpeningReportVersion,
            StructSize = (uint)Marshal.SizeOf<CaptureSharpeningReportV1>()
        };
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_session_get_capture_sharpening_report(
        Session session,
        ref CaptureSharpeningReportV1 outReport);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_session_render_capture_sharpening_mask_preview(
        Session session,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string inputPath,
        float normX0,
        float normY0,
        float normX1,
        float normY1,
        uint maxOutputLongEdge,
        out Buffer outRgba8);
}
