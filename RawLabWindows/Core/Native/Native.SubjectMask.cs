using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal static partial class Native
{
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_subject_mask_available();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern IntPtr sony2fuji_subject_mask_catalog_key(int level);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_subject_mask_detect_on(
        ref SubjectMaskNative.Request request, [MarshalAs(UnmanagedType.LPUTF8Str)] string aiDevice, out SubjectMaskNative.Result result);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_subject_mask_release(ref SubjectMaskNative.Result result);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_subject_lens_mark(
        int distortionActive, int autoCrop, [MarshalAs(UnmanagedType.LPUTF8Str)] string profileId,
        int hasFocal, double focal, int hasCropFactor, double cropFactor, [Out] byte[] mark);
}
