using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal static partial class Native
{
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern IntPtr sony2fuji_session_get_processing_error(Session session);

    internal static string? GetProcessingError(Session session) =>
        Marshal.PtrToStringUTF8(sony2fuji_session_get_processing_error(session));

    internal static void AttachProcessingError(Dictionary<string, string> ctx, string? processingError)
    {
        if (!string.IsNullOrWhiteSpace(processingError))
            ctx["nativeError"] = processingError.Trim();
    }

    internal static Dictionary<string, string> BuildNativeErrorContext(
        int status,
        string? x3fDetail,
        UnsupportedReason unsupportedReason,
        GpuFallbackReason fallbackReason,
        string? gpuError,
        string? processingError)
    {
        var ctx = new Dictionary<string, string>(StringComparer.Ordinal) { ["nativeStatus"] = status.ToString() };
        if (unsupportedReason != UnsupportedReason.None) ctx["unsupportedReason"] = unsupportedReason.ToString();
        if (fallbackReason != GpuFallbackReason.None) ctx["gpuFallbackReason"] = fallbackReason.ToString();
        if (!string.IsNullOrEmpty(x3fDetail)) ctx["hasX3fError"] = "true";
        if (!string.IsNullOrWhiteSpace(gpuError)) ctx["hasGpuError"] = "true";
        AttachProcessingError(ctx, processingError);
        return ctx;
    }

    internal static void AttachFileDiagnostics(Dictionary<string, string> ctx, string? path)
    {
        if (string.IsNullOrWhiteSpace(path)) return;
        try
        {
            var fi = new FileInfo(path);
            if (!fi.Exists)
            {
                ctx["fileBytes"] = "missing";
                ctx["fileFlags"] = "missing";
                return;
            }
            ctx["fileBytes"] = fi.Length.ToString();
            ctx["fileFlags"] = FormatFileDiagnosticFlags(fi.Attributes);
        }
        catch (Exception ex)
        {
            ctx["fileFlags"] = "stat_" + ex.GetType().Name;
        }
    }

    internal static string FormatFileDiagnosticFlags(FileAttributes attributes)
    {
        var bits = (uint)attributes;
        var flags = new List<string>(6);
        if ((bits & 0x1000u) != 0) flags.Add("Offline");
        if ((bits & 0x400u) != 0) flags.Add("ReparsePoint");
        if ((bits & 0x40000u) != 0) flags.Add("RecallOnOpen");
        if ((bits & 0x80000u) != 0) flags.Add("Pinned");
        if ((bits & 0x100000u) != 0) flags.Add("Unpinned");
        if ((bits & 0x400000u) != 0) flags.Add("RecallOnDataAccess");
        return flags.Count == 0 ? "normal" : string.Join(",", flags);
    }
}
