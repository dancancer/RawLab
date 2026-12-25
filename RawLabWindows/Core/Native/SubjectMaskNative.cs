using System.Runtime.InteropServices;

namespace RawLab.Windows;

/// <summary>选择主体的精细程度，顺序与 sony2fuji_subject_level 一致。</summary>
internal enum SubjectMaskLevel { Fast, Balanced, Fine }

/// <summary>前 8 个与 sony2fuji_subject_outcome 一致。</summary>
internal enum SubjectMaskOutcome
{
    Ok, NoSubject, Unsupported, ModelMissing, OutOfMemory, Cancelled, MaskTooLarge, Failed,
    /// <summary>设置里选的 AI 显卡已经不在。核心只报失败，由调用方查出来。</summary>
    DeviceMissing
}

/// <summary>蒙版坐标系里的 8 位 sRGB 图（BGRA8）：镜头校正之后，裁剪、旋转和透视之前。</summary>
internal sealed record SubjectMaskPicture(byte[] Pixels, int Width, int Height, int RowBytes)
{
    internal const int MaxLongEdge = 2048;
}

/// <summary><paramref name="Level"/> 是实际用到的一档；缺模型时是要下载的那一档。</summary>
internal sealed record SubjectMaskDetection(
    SubjectMaskOutcome Outcome,
    SubjectMaskLevel Level = SubjectMaskLevel.Fine,
    LocalMaskRasterParams? Raster = null,
    string? Message = null);

internal static class SubjectMaskNative
{
    private const string Dll = "sony2fuji.dll";
    private const int PixelBgra8 = 3;

    [StructLayout(LayoutKind.Sequential)]
    internal struct Request
    {
        public uint Version, StructSize;
        public IntPtr Pixels;
        public uint Width, Height;
        public nuint RowBytes;
        public int PixelFormat, Level, HasBox;
        public float BoxX0, BoxY0, BoxX1, BoxY1;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? FastDirectory;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? BalancedDirectory;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? FineDirectory;
        public Native.CancellationCallback? IsCancelled;
        public IntPtr CancelContext;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Result
    {
        public int Outcome, Level;
        public uint Width, Height;
        public IntPtr Data, Source, Message;
    }

    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int sony2fuji_subject_mask_available();
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern IntPtr sony2fuji_subject_mask_catalog_key(int level);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int sony2fuji_subject_mask_detect_on(
        ref Request request, [MarshalAs(UnmanagedType.LPUTF8Str)] string aiDevice, out Result result);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern void sony2fuji_subject_mask_release(ref Result result);
    [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
    private static extern int sony2fuji_subject_lens_mark(
        int distortionActive, int autoCrop, [MarshalAs(UnmanagedType.LPUTF8Str)] string profileId,
        int hasFocal, double focal, int hasCropFactor, double cropFactor, [Out] byte[] mark);

    /// <summary>第一次调用会加载推理运行库，不要放在界面线程。</summary>
    internal static bool IsAvailable() => sony2fuji_subject_mask_available() != 0;

    internal static string? CatalogKey(SubjectMaskLevel level) =>
        Marshal.PtrToStringUTF8(sony2fuji_subject_mask_catalog_key((int)level));

    internal static string LensMark(LensSettings lens, bool correctionAvailable)
    {
        var mark = new byte[16];
        RequireOk(sony2fuji_subject_lens_mark(
            correctionAvailable && lens.Distortion ? 1 : 0, lens.AutoCrop ? 1 : 0, lens.CoreProfileId,
            lens.FocalLength.HasValue ? 1 : 0, lens.FocalLength ?? 0,
            lens.CropFactor.HasValue ? 1 : 0, lens.CropFactor ?? 0, mark));
        return System.Text.Encoding.ASCII.GetString(mark, 0, Array.IndexOf(mark, (byte)0));
    }

    /// <summary>同步执行约几秒。<paramref name="directories"/> 按档位给出模型目录，没有下载的为 null。</summary>
    internal static SubjectMaskDetection Detect(
        SubjectMaskPicture picture,
        SubjectMaskLevel level,
        IReadOnlyList<string?> directories,
        string aiDevice,
        CancellationToken token)
    {
        Native.CancellationCallback isCancelled = _ => token.IsCancellationRequested ? 1 : 0;
        var pixels = GCHandle.Alloc(picture.Pixels, GCHandleType.Pinned);
        try
        {
            var request = new Request
            {
                Version = 1,
                StructSize = (uint)Marshal.SizeOf<Request>(),
                Pixels = pixels.AddrOfPinnedObject(),
                Width = (uint)picture.Width,
                Height = (uint)picture.Height,
                RowBytes = (nuint)picture.RowBytes,
                PixelFormat = PixelBgra8,
                Level = (int)level,
                FastDirectory = directories[0],
                BalancedDirectory = directories[1],
                FineDirectory = directories[2],
                IsCancelled = isCancelled
            };
            RequireOk(sony2fuji_subject_mask_detect_on(ref request, aiDevice, out var result));
            try
            {
                var outcome = (SubjectMaskOutcome)result.Outcome;
                return new(outcome, (SubjectMaskLevel)result.Level,
                    outcome != SubjectMaskOutcome.Ok ? null : new LocalMaskRasterParams(
                        checked((int)result.Width), checked((int)result.Height),
                        Marshal.PtrToStringUTF8(result.Data) ?? "", Marshal.PtrToStringUTF8(result.Source)),
                    Marshal.PtrToStringUTF8(result.Message));
            }
            finally { sony2fuji_subject_mask_release(ref result); }
        }
        finally
        {
            pixels.Free();
            GC.KeepAlive(isCancelled);
        }
    }

    private static void RequireOk(int status)
    {
        if (status != 0) throw new InvalidOperationException($"The subject mask call failed ({status}).");
    }
}
