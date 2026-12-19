using System.Runtime.InteropServices;
using System.IO;
using System.Text;
using System.Text.Json.Nodes;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed record LUTPreviewFrame(byte[] Pixels, int Width, int Height, int Stride, BitmapSource Image)
{
    internal static LUTPreviewFrame From(Native.Buffer buffer)
    {
        if (buffer.Data == IntPtr.Zero || buffer.PixelFormat != 1 || buffer.Width == 0 || buffer.Height == 0 ||
            buffer.Width > 1024 || buffer.Height > 1024 || buffer.Stride != buffer.Width * 4 || buffer.Size != (nuint)buffer.Stride * buffer.Height)
            throw new InvalidOperationException(Loc.Text("无法生成预览，请检查照片、LUT 和颜色配置。"));
        var pixels = new byte[checked((int)buffer.Size)]; Marshal.Copy(buffer.Data, pixels, 0, pixels.Length);
        var bgra = (byte[])pixels.Clone();
        for (var i = 0; i + 3 < bgra.Length; i += 4) (bgra[i], bgra[i + 2]) = (bgra[i + 2], bgra[i]);
        var image = BitmapSource.Create((int)buffer.Width, (int)buffer.Height, 96, 96, PixelFormats.Bgra32, null, bgra, (int)buffer.Stride);
        image.Freeze(); return new(pixels, (int)buffer.Width, (int)buffer.Height, (int)buffer.Stride, image);
    }
    internal (double Mean, double Maximum, double CandidateBoundary, double ReferenceBoundary) Compare(LUTPreviewFrame reference, LUTReferenceConditions conditions)
    {
        if (!conditions.CanCompare) throw new InvalidOperationException(Loc.Text("请先确认同源图片、处理条件和参考来源。"));
        if (Width != reference.Width || Height != reference.Height)
            throw new InvalidOperationException(Loc.Text("参考图与预览的比例或尺寸不一致，仅可目视比较。"));
        var a = GCHandle.Alloc(Pixels, GCHandleType.Pinned); var b = GCHandle.Alloc(reference.Pixels, GCHandleType.Pinned);
        var blob = new Native.DcpBlob();
        try {
            var left = Buffer(a.AddrOfPinnedObject()); var right = reference.Buffer(b.AddrOfPinnedObject());
            Native.CheckWithoutSession(Native.sony2fuji_compare_lut_previews(ref left, ref right, conditions.Json(), ref blob));
            var bytes = new byte[checked((int)blob.SizeBytes)]; Marshal.Copy(blob.Data, bytes, 0, bytes.Length);
            var result = JsonNode.Parse(Encoding.UTF8.GetString(bytes))!;
            return (result["mean_absolute_rgb"]!.GetValue<double>(), result["max_absolute_rgb"]!.GetValue<double>(),
                result["candidate_boundary_fraction"]!.GetValue<double>(), result["reference_boundary_fraction"]!.GetValue<double>());
        } finally { Native.ReleaseBlob(ref blob); a.Free(); b.Free(); }
    }
    private Native.Buffer Buffer(IntPtr pointer) => new() { Data = pointer, Size = (nuint)Pixels.Length,
        Width = (uint)Width, Height = (uint)Height, Stride = (uint)Stride, PixelFormat = 1 };
}

internal sealed class LUTPreviewWorker : IDisposable
{
    private readonly string directory = Path.Combine(Path.GetTempPath(), "RawLab-LUT-preview-" + Guid.NewGuid().ToString("N"));
    private readonly Native.Session session;
    private Native.Buffer display;
    private HDRSdrInput? hdrDisplay;
    private readonly string source, lut;
    internal bool DisplayInput { get; }
    internal LUTPreviewWorker(string look, string photo)
    {
        session = NewSession(); source = photo; // 本地常规路径：只读引用原片，不再整片拷贝 30–100MB 到临时目录。
        lut = Path.Combine(directory, "look" + Path.GetExtension(look)); DisplayInput = PhotoInput.IsRaster(photo);
        try {
            Directory.CreateDirectory(directory); TempCleanup.WriteOwnerMarker(directory); CopyWritable(look, lut);
            if (DisplayInput)
            {
                if (PhotoInput.ProbeHDR(photo, out _) == HDRProbeState.Supported)
                {
                    using var decoded = HDRNative.Decode(photo, HDRIntent.Preview, 512);
                    hdrDisplay = new HDRSdrInput(HDRDisplay.CopySDROnly(decoded.Pair).SDR);
                    display = hdrDisplay.Buffer;
                }
                else Native.CheckWithoutSession(Native.sony2fuji_load_display_image(source, ref display));
            }
        } catch { Dispose(); throw; }
    }
    // File.Copy 会带上只读属性（相机“保护”过的照片很常见），去掉后临时副本才能被删除。
    private static void CopyWritable(string from, string to)
    {
        File.Copy(from, to); File.SetAttributes(to, File.GetAttributes(to) & ~FileAttributes.ReadOnly);
    }
    private static Native.Session NewSession()
    {
        var session = new Native.Session();
        try {
            var gpu = new Native.GpuConfig { Version = 1, StructSize = 12, Mode = 0 };
            Native.Check(Native.sony2fuji_session_set_gpu_config(session, ref gpu), session);
            return session;
        } catch { session.Dispose(); throw; }
    }
    private static Native.RenderOptions RenderOptions(string? inputPath, Native.Buffer? displayBuffer)
    {
        var options = new Native.RenderOptions
        {
            Version = 1,
            StructSize = (uint)Marshal.SizeOf<Native.RenderOptions>(),
            InputPath = inputPath,
            OutputTarget = 1,
            OutputFormat = 3,
            Intent = 0,
            PreviewLongEdge = 512,
            SizeMode = 3
        };
        if (displayBuffer is { } buf)
        {
            options.InputType = 2;
            options.InputPixels = buf.Data;
            options.InputWidth = buf.Width;
            options.InputHeight = buf.Height;
            options.InputPixelFormat = buf.PixelFormat;
        }
        return options;
    }
    internal LUTPreviewFrame Render(LUTCompatibility? configuration)
    {
        if (configuration != null && !configuration.SupportsPreview(DisplayInput))
            throw new InvalidOperationException(Loc.Text("此配置与预览照片类型不匹配，请更换照片或配置。"));
        var options = RenderOptions(source, DisplayInput ? display : null);
        var output = new Native.Buffer();
        try {
            int status;
            if (configuration == null)
            {
                Native.Check(Native.sony2fuji_apply_params_json(session, CanonicalEditRecipe.ProcessingStateJson(2, "scene")), session);
                status = Native.sony2fuji_session_render_committed(session, ref options, out output, IntPtr.Zero);
            }
            else
            {
                status = Native.sony2fuji_preview_lut_compatibility_json(session, ref options,
                    CanonicalEditRecipe.CompatibilityPreviewStateJson(2, "scene", lut, 1.0),
                    configuration.PreviewRequest(), ref output);
            }
            Native.Check(status, session);
            return LUTPreviewFrame.From(output);
        } finally { Native.sony2fuji_release_buffer(ref output); }
    }
    internal static LUTPreviewFrame Reference(string file)
    {
        using var session = NewSession(); var input = new Native.Buffer(); var output = new Native.Buffer();
        HDRSdrInput? hdrInput = null;
        try {
            if (PhotoInput.ProbeHDR(file, out _) == HDRProbeState.Supported)
            {
                using var decoded = HDRNative.Decode(file, HDRIntent.Preview, 512);
                hdrInput = new HDRSdrInput(HDRDisplay.CopySDROnly(decoded.Pair).SDR); input = hdrInput.Buffer;
            }
            else Native.CheckWithoutSession(Native.sony2fuji_load_display_image(file, ref input));
            var options = RenderOptions(null, input);
            Native.Check(Native.sony2fuji_apply_params_json(session, CanonicalEditRecipe.ProcessingStateJson(2, "scene")), session);
            Native.Check(Native.sony2fuji_session_render_committed(session, ref options, out output, IntPtr.Zero), session);
            return LUTPreviewFrame.From(output);
        } finally { if (hdrInput == null) Native.sony2fuji_release_buffer(ref input); hdrInput?.Dispose(); Native.sony2fuji_release_buffer(ref output); }
    }
    public void Dispose()
    {
        if (hdrDisplay == null) Native.sony2fuji_release_buffer(ref display);
        hdrDisplay?.Dispose(); hdrDisplay = null; session.Dispose();
        // 只吞掉临时目录的清理失败；预览本身的错误由调用方照常抛出。
        try { if (Directory.Exists(directory)) TempCleanup.TryDeleteDirectoryTree(new DirectoryInfo(directory)); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { }
    }
}

// 关闭后排队释放资源；正在运行的 native 调用不会因窗口关闭而失去文件或会话。
internal sealed class LUTPreviewService : IDisposable
{
    private readonly ConcurrentExclusiveSchedulerPair scheduler = new(TaskScheduler.Default, 1);
    private readonly TaskFactory queue;
    private LUTPreviewWorker? worker;
    private bool closed;
    internal LUTPreviewService() => queue = new(CancellationToken.None, TaskCreationOptions.None, TaskContinuationOptions.None, scheduler.ExclusiveScheduler);
    internal Task<(LUTPreviewFrame Baseline, bool DisplayInput)> Load(string look, string photo, CancellationToken token) => queue.StartNew(() => {
        token.ThrowIfCancellationRequested(); var previous = worker; worker = null; previous?.Dispose();
        worker = new LUTPreviewWorker(look, photo); return (worker.Render(null), worker.DisplayInput);
    }, token);
    internal Task<LUTPreviewFrame> Render(LUTCompatibility draft, CancellationToken token) => queue.StartNew(() => {
        token.ThrowIfCancellationRequested(); return (worker ?? throw new InvalidOperationException()).Render(draft);
    }, token);
    internal Task<LUTPreviewFrame> Reference(string file, CancellationToken token) => queue.StartNew(() => {
        token.ThrowIfCancellationRequested(); return LUTPreviewWorker.Reference(file);
    }, token);
    internal Task<(double Mean, double Maximum, double CandidateBoundary, double ReferenceBoundary)> Compare(LUTPreviewFrame a, LUTPreviewFrame b, LUTReferenceConditions conditions, CancellationToken token) =>
        queue.StartNew(() => { token.ThrowIfCancellationRequested(); return a.Compare(b, conditions); }, token);
    public void Dispose()
    {
        if (closed) return; closed = true;
        _ = queue.StartNew(() => { var previous = worker; worker = null; previous?.Dispose(); }).ContinueWith(_ => scheduler.Complete(), TaskScheduler.Default);
    }
}
