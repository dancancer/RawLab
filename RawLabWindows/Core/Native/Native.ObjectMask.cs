using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal static partial class Native
{
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_object_mask_available();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern IntPtr sony2fuji_object_mask_catalog_key();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_object_session_open(
        ref ObjectMaskNative.OpenRequest request, out IntPtr session, out ObjectMaskNative.Result result);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_object_session_select(
        IntPtr session, ref ObjectMaskNative.Prompt prompt, out ObjectMaskNative.Result result);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern int sony2fuji_object_session_refine(
        IntPtr session, ref ObjectMaskNative.Prompt prompt, ref ObjectMaskNative.RefineOptions options, out ObjectMaskNative.Result result);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_object_session_idle(IntPtr session);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_object_session_close(IntPtr session);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    internal static extern void sony2fuji_object_result_release(ref ObjectMaskNative.Result result);
}
