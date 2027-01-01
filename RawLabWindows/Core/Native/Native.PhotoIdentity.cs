using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal static partial class Native
{
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    internal delegate int StoreCancelCallback(IntPtr context);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_photo_fingerprint_file(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoPathUtf8,
        int allowCloudDownload,
        out ulong outFileSize,
        ref DcpBlob outFpHex);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_resolve(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoKey,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? currentIdentityJson,
        int allowCloudDownload,
        ref DcpBlob outBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_resolve_decision(
        IntPtr store,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string photoKey,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? currentIdentityJson,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? currentFingerprint,
        int adoptPrevious,
        ref DcpBlob outBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_list_index(
        IntPtr store,
        ref DcpBlob outBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_edits_backfill_step(
        IntPtr store,
        uint maxItems,
        StoreCancelCallback? cancelCb,
        IntPtr cancelCtx,
        ref DcpBlob outBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_store_backup_if_due(
        IntPtr store,
        ref DcpBlob outBlob);

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_store_take_recovery_notice(
        IntPtr store,
        ref DcpBlob outBlob);
}
