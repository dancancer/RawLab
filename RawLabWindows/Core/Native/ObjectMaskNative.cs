using System.Runtime.InteropServices;

namespace RawLab.Windows;

internal sealed class ObjectMaskFailureException(ObjectMaskFailure failure, string? message = null)
    : Exception(message ?? failure.ToString())
{
    internal ObjectMaskFailure Failure { get; } = failure;
}

internal static class ObjectMaskNative
{
    private const uint ApiVersion = 1;
    private const int PixelBgra8 = 3;
    private const int EdgeCoarse = 0;

    [StructLayout(LayoutKind.Sequential)]
    internal struct OpenRequest
    {
        public uint Version, StructSize;
        public IntPtr Pixels;
        public uint Width, Height;
        public nuint RowBytes;
        public int PixelFormat;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? ModelDirectory;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? AiDevice;
        public Native.CancellationCallback? IsCancelled;
        public IntPtr CancelContext;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Point
    {
        public float X, Y;
        public int Add;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Prompt
    {
        public uint Version, StructSize;
        public int HasBox;
        public float BoxX0, BoxY0, BoxX1, BoxY1;
        public IntPtr Points;
        public uint PointCount;
        public Native.CancellationCallback? IsCancelled;
        public IntPtr CancelContext;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct RefineOptions
    {
        public uint Version, StructSize;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? FastDirectory;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? BalancedDirectory;
        [MarshalAs(UnmanagedType.LPUTF8Str)] public string? FineDirectory;
        public int FineLevel;
        public ulong FreePixels, FreeChars;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Result
    {
        public int Outcome, Edge;
        public uint Width, Height;
        public float RectX0, RectY0, RectX1, RectY1;
        public IntPtr Data, Source, Pixels, Message;
    }

    /// <summary>第一次调用会加载推理运行库，不要放在界面线程。</summary>
    internal static bool IsAvailable() => Native.sony2fuji_object_mask_available() != 0;

    internal static string? CatalogKey() => Marshal.PtrToStringUTF8(Native.sony2fuji_object_mask_catalog_key());

    internal static IntPtr Open(
        SubjectMaskPicture picture,
        string? modelDirectory,
        string? aiDevice,
        CancellationToken token,
        Action<string>? log = null)
    {
        Native.CancellationCallback isCancelled = _ => token.IsCancellationRequested ? 1 : 0;
        var pixels = GCHandle.Alloc(picture.Pixels, GCHandleType.Pinned);
        try
        {
            var request = new OpenRequest
            {
                Version = ApiVersion,
                StructSize = (uint)Marshal.SizeOf<OpenRequest>(),
                Pixels = pixels.AddrOfPinnedObject(),
                Width = (uint)picture.Width,
                Height = (uint)picture.Height,
                RowBytes = (nuint)picture.RowBytes,
                PixelFormat = PixelBgra8,
                ModelDirectory = modelDirectory,
                AiDevice = string.IsNullOrEmpty(aiDevice) ? null : aiDevice,
                IsCancelled = isCancelled
            };
            var status = Native.sony2fuji_object_session_open(ref request, out var session, out var result);
            try
            {
                _ = Unpack(status, ref result, log);
                return session;
            }
            catch
            {
                if (session != IntPtr.Zero) Native.sony2fuji_object_session_close(session);
                throw;
            }
            finally { Native.sony2fuji_object_result_release(ref result); }
        }
        finally
        {
            pixels.Free();
            GC.KeepAlive(isCancelled);
        }
    }

    internal static ObjectSelection? Select(IntPtr session, ObjectPrompt prompt, CancellationToken token, Action<string>? log = null) =>
        Ask(prompt, token, log, (ref Prompt nativePrompt, out Result result) =>
            Native.sony2fuji_object_session_select(session, ref nativePrompt, out result));

    internal static ObjectSelection? Refine(
        IntPtr session,
        ObjectPrompt prompt,
        IReadOnlyList<string?> fineModelDirectories,
        SubjectMaskLevel fineLevel,
        long freePixels,
        long freeCharacters,
        CancellationToken token,
        Action<string>? log = null)
    {
        var options = new RefineOptions
        {
            Version = ApiVersion,
            StructSize = (uint)Marshal.SizeOf<RefineOptions>(),
            FastDirectory = fineModelDirectories.Count > 0 ? fineModelDirectories[0] : null,
            BalancedDirectory = fineModelDirectories.Count > 1 ? fineModelDirectories[1] : null,
            FineDirectory = fineModelDirectories.Count > 2 ? fineModelDirectories[2] : null,
            FineLevel = (int)fineLevel,
            FreePixels = (ulong)Math.Max(0L, freePixels),
            FreeChars = (ulong)Math.Max(0L, freeCharacters)
        };
        return Ask(prompt, token, log, (ref Prompt nativePrompt, out Result result) =>
            Native.sony2fuji_object_session_refine(session, ref nativePrompt, ref options, out result));
    }

    internal static void Idle(IntPtr session)
    {
        if (session != IntPtr.Zero) Native.sony2fuji_object_session_idle(session);
    }

    internal static void Close(ref IntPtr session)
    {
        if (session == IntPtr.Zero) return;
        Native.sony2fuji_object_session_close(session);
        session = IntPtr.Zero;
    }

    private delegate int NativeAsk(ref Prompt prompt, out Result result);

    private static ObjectSelection? Ask(ObjectPrompt prompt, CancellationToken token, Action<string>? log, NativeAsk call)
    {
        Native.CancellationCallback isCancelled = _ => token.IsCancellationRequested ? 1 : 0;
        var nativePoints = prompt.Points.Count > 0
            ? prompt.Points.Select(p => new Point { X = (float)p.X, Y = (float)p.Y, Add = p.Add ? 1 : 0 }).ToArray()
            : null;
        GCHandle pointsHandle = default;
        try
        {
            if (nativePoints != null) pointsHandle = GCHandle.Alloc(nativePoints, GCHandleType.Pinned);
            var nativePrompt = new Prompt
            {
                Version = ApiVersion,
                StructSize = (uint)Marshal.SizeOf<Prompt>(),
                HasBox = prompt.Box != null ? 1 : 0,
                BoxX0 = (float)(prompt.Box?.X0 ?? 0),
                BoxY0 = (float)(prompt.Box?.Y0 ?? 0),
                BoxX1 = (float)(prompt.Box?.X1 ?? 0),
                BoxY1 = (float)(prompt.Box?.Y1 ?? 0),
                Points = nativePoints != null ? pointsHandle.AddrOfPinnedObject() : IntPtr.Zero,
                PointCount = (uint)(nativePoints?.Length ?? 0),
                IsCancelled = isCancelled
            };
            var status = call(ref nativePrompt, out var result);
            try { return Unpack(status, ref result, log); }
            finally { Native.sony2fuji_object_result_release(ref result); }
        }
        finally
        {
            if (pointsHandle.IsAllocated) pointsHandle.Free();
            GC.KeepAlive(isCancelled);
        }
    }

    internal static ObjectSelection? Unpack(int status, ref Result result, Action<string>? log)
    {
        if (status != 0) throw new ObjectMaskFailureException(ObjectMaskFailure.Failed, $"The object mask call failed ({status}).");
        var outcome = (SubjectMaskOutcome)result.Outcome;
        // 只有真正失败才记入错误报告；正常回退说明、未找到物体与取消不写错误文件，且日志回调异常绝不能改写结果。
        if (outcome is not (SubjectMaskOutcome.Ok or SubjectMaskOutcome.NoSubject or SubjectMaskOutcome.Cancelled) &&
            Marshal.PtrToStringUTF8(result.Message) is { Length: > 0 } message)
        {
            try { log?.Invoke(message); }
            catch { }
        }
        switch (outcome)
        {
            case SubjectMaskOutcome.Ok: break;
            case SubjectMaskOutcome.NoSubject: return null;
            case SubjectMaskOutcome.ModelMissing: throw new ObjectMaskFailureException(ObjectMaskFailure.ModelMissing);
            case SubjectMaskOutcome.Unsupported: throw new ObjectMaskFailureException(ObjectMaskFailure.Unsupported);
            case SubjectMaskOutcome.OutOfMemory: throw new ObjectMaskFailureException(ObjectMaskFailure.OutOfMemory);
            case SubjectMaskOutcome.MaskTooLarge: throw new ObjectMaskFailureException(ObjectMaskFailure.MaskTooLarge);
            case SubjectMaskOutcome.Cancelled: throw new ObjectMaskFailureException(ObjectMaskFailure.Cancelled);
            default: throw new ObjectMaskFailureException(ObjectMaskFailure.Failed);
        }
        if (result.Data == IntPtr.Zero || result.Pixels == IntPtr.Zero) return null;
        var width = checked((int)result.Width);
        var height = checked((int)result.Height);
        var rect = new LocalMaskRasterRect(result.RectX0, result.RectY0, result.RectX1, result.RectY1);
        var raster = new LocalMaskRasterParams(
            width, height,
            Marshal.PtrToStringUTF8(result.Data) ?? "",
            Marshal.PtrToStringUTF8(result.Source),
            rect: rect);
        if (!raster.IsValid) throw new ObjectMaskFailureException(ObjectMaskFailure.Failed, "Invalid object mask raster.");
        var coverage = new byte[checked(width * height)];
        Marshal.Copy(result.Pixels, coverage, 0, coverage.Length);
        return new ObjectSelection(raster, coverage, result.Edge != EdgeCoarse);
    }
}

/// <summary>lutools 里的「选择物体」会话。只在 <see cref="ObjectMaskRunner"/> 的串行队列上调用。</summary>
internal sealed class ObjectMaskSession(
    ObjectMaskModel model,
    Func<IReadOnlyList<string?>> fineModelDirectories,
    Func<string> aiDeviceProvider,
    Func<string, bool> isDeviceAvailable,
    Action<string>? log = null,
    Action? onModelDamaged = null,
    Func<bool>? isAvailable = null) : IObjectMaskCore
{
    private IntPtr session;
    private bool? cachedAvailable;

    ~ObjectMaskSession() => Close();

    public string ModelDirectory(CancellationToken token)
    {
        // C10：available() 会加载推理运行库，在后台队列首次调用并记住结果。
        if (!(cachedAvailable ??= (isAvailable ?? ObjectMaskNative.IsAvailable)()))
            throw new ObjectMaskFailureException(ObjectMaskFailure.Unsupported);
        var (directory, damaged) = model.ResolveVerifiedDirectory(token);
        if (damaged) onModelDamaged?.Invoke();
        return directory ?? throw new ObjectMaskFailureException(ObjectMaskFailure.ModelMissing);
    }

    public void Open(SubjectMaskPicture image, string modelDirectory, CancellationToken token)
    {
        Close();
        var aiDevice = aiDeviceProvider();
        try
        {
            session = ObjectMaskNative.Open(image, modelDirectory, aiDevice, token, log);
        }
        catch (ObjectMaskFailureException ex) when (
            ex.Failure == ObjectMaskFailure.Failed &&
            aiDevice.Length > 0 &&
            !isDeviceAvailable(aiDevice))
        {
            // C11：核心对选定显卡消失只报 FAILED，刷新设备列表确认后转成 DeviceMissing。
            throw new ObjectMaskFailureException(ObjectMaskFailure.DeviceMissing);
        }
    }

    public ObjectSelection? Select(ObjectPrompt prompt, CancellationToken token) =>
        ObjectMaskNative.Select(session, prompt, token, log);

    public ObjectSelection? Refine(ObjectPrompt prompt, long freePixels, long freeCharacters, CancellationToken token) =>
        ObjectMaskNative.Refine(session, prompt, fineModelDirectories(), SubjectMaskLevel.Fine, freePixels, freeCharacters, token, log);

    public void Idle() => ObjectMaskNative.Idle(session);

    public void Close() => ObjectMaskNative.Close(ref session);
}
