using System.Formats.Tar;
using System.IO.Compression;
using System.Net;
using System.Net.Http.Headers;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
public sealed class ObjectMaskModelTests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "rawlab-object-model-" + Guid.NewGuid().ToString("N"));
    private readonly byte[] archive;
    private readonly AIModelPackageDescriptor descriptor;
    private readonly Server server;

    public ObjectMaskModelTests()
    {
        var files = new Dictionary<string, byte[]>
        {
            ["manifest.json"] = "{}"u8.ToArray(),
            ["encoder.onnx"] = RandomNumberGenerator.GetBytes(200_000),
            ["decoder.onnx"] = RandomNumberGenerator.GetBytes(80_000)
        };
        using (var buffer = new MemoryStream())
        {
            using (var gzip = new GZipStream(buffer, CompressionLevel.Fastest, leaveOpen: true))
            using (var tar = new TarWriter(gzip, TarEntryFormat.Ustar))
                foreach (var (name, data) in files)
                    tar.WriteEntry(new UstarTarEntry(TarEntryType.RegularFile, name) { DataStream = new MemoryStream(data) });
            archive = buffer.ToArray();
        }
        static string Sha(byte[] data) => Convert.ToHexString(SHA256.HashData(data)).ToLowerInvariant();
        descriptor = new(1, "object-mask-test", "https://example.invalid/object.tar.gz", "object.tar.gz", Sha(archive), (ulong)archive.Length,
            Sha(files["manifest.json"]), (ulong)files.Sum(f => f.Value.Length),
            [.. files.Select(f => new AIModelArchiveEntry(f.Key, AIModelArchiveEntryKind.File, (ulong)f.Value.Length, Sha(f.Value)))]);
        server = new(archive);
    }

    public void Dispose()
    {
        if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
    }

    private ObjectMaskModel Model() => new(new AIModelPackageStore(
        root, descriptor, availableSpaceProvider: _ => ulong.MaxValue,
        httpClientFactory: () => new HttpClient(server, disposeHandler: false), resumeDownloads: true));

    private sealed class Server(byte[] archive) : HttpMessageHandler
    {
        internal int? CutAfter;
        internal readonly List<long?> Starts = [];

        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var from = request.Headers.Range?.Ranges.Single().From;
            Starts.Add(from);
            var start = from is > 0 ? (int)from.Value : 0;
            var content = new StreamContent(new CutStream(archive.AsMemory(start).ToArray(), CutAfter));
            content.Headers.ContentLength = archive.Length - start;
            if (start > 0) content.Headers.ContentRange = new ContentRangeHeaderValue(start, archive.Length - 1, archive.Length);
            return Task.FromResult(new HttpResponseMessage(start > 0 ? HttpStatusCode.PartialContent : HttpStatusCode.OK) { Content = content });
        }
    }

    private sealed class CutStream(byte[] data, int? cutAfter) : MemoryStream(data)
    {
        public override ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken token = default)
        {
            token.ThrowIfCancellationRequested();
            var left = cutAfter - (int)Position ?? int.MaxValue;
            if (left <= 0) throw new IOException("connection lost");
            return base.ReadAsync(buffer[..Math.Min(buffer.Length, left)], token);
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void StructSizesMatchNativeAbi()
    {
        Assert.Equal(72, Marshal.SizeOf<ObjectMaskNative.OpenRequest>());
        Assert.Equal(12, Marshal.SizeOf<ObjectMaskNative.Point>());
        Assert.Equal(64, Marshal.SizeOf<ObjectMaskNative.Prompt>());
        Assert.Equal(56, Marshal.SizeOf<ObjectMaskNative.RefineOptions>());
        Assert.Equal(64, Marshal.SizeOf<ObjectMaskNative.Result>());
    }

    [Fact]
    [Trait("Category", "Model")]
    public void TheCatalogHasTheOnnxMixedModel()
    {
        var catalog = AIModelCatalog.Load(Path.Combine(TestInputs.Repo(), "Shared", "ai-models", "catalog.json"));
        var entry = catalog.DescriptorFor("object-mask-onnx-mixed");
        entry.Validate();
        Assert.InRange(entry.ArchiveBytes, 60_000_000UL, 90_000_000UL);
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task DownloadResumesAndVerifiesOncePerAppStartAndRemovesDamagedWeights()
    {
        var model = Model();
        Assert.Equal((null, false), model.ResolveVerifiedDirectory(default));
        Assert.Equal((ulong)archive.Length, model.DownloadBytes);

        // 断点续传。
        server.CutAfter = 90_000;
        await Assert.ThrowsAsync<AIModelPackageException>(() => model.DownloadAsync(default, _ => { }));
        Assert.Equal(90_000, model.UsedBytes());
        server.CutAfter = null;
        await model.DownloadAsync(default, _ => { });
        Assert.Equal([null, 90_000], server.Starts);
        var installed = model.InstalledPackageDirectory();
        Assert.NotNull(installed);

        // 模拟重新启动应用（新建 ObjectMaskModel 实例）并把权重改写成相同长度的全 0：
        // 仅按文件大小查不出来，首次装载前的全量 SHA-256 校验必须发现并删除坏包。
        var encoderPath = Path.Combine(installed!, "encoder.onnx");
        var originalLength = new FileInfo(encoderPath).Length;
        File.WriteAllBytes(encoderPath, new byte[originalLength]);

        var afterRestart = Model();
        Assert.Equal((null, true), afterRestart.ResolveVerifiedDirectory(default));
        Assert.Null(afterRestart.InstalledPackageDirectory());
        Assert.Equal(0, afterRestart.UsedBytes());

        // 取消校验不能误删正常包。
        await afterRestart.DownloadAsync(default, _ => { });
        var fresh = Model();
        using var cancelled = new CancellationTokenSource();
        cancelled.Cancel();
        Assert.ThrowsAny<OperationCanceledException>(() => fresh.ResolveVerifiedDirectory(cancelled.Token));
        Assert.NotNull(fresh.InstalledPackageDirectory());

        // 首次校验通过后，本会话记为已校验。
        var (verifiedDir, damaged) = fresh.ResolveVerifiedDirectory(default);
        Assert.False(damaged);
        Assert.Equal(fresh.InstalledPackageDirectory(), verifiedDir);

        // 删除模型释放目录。
        fresh.Remove();
        Assert.Equal(0, fresh.UsedBytes());
        Assert.Null(fresh.InstalledPackageDirectory());
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task SessionReportsDamagedModelAsModelMissingAndCachesUnsupported()
    {
        var model = Model();
        var damagedCount = 0;
        var availChecks = 0;
        var unsupportedSession = new ObjectMaskSession(
            model, () => [null, null, null], () => "", _ => true,
            onModelDamaged: () => damagedCount++,
            isAvailable: () => { availChecks++; return false; });

        Assert.Equal(ObjectMaskFailure.Unsupported,
            Assert.Throws<ObjectMaskFailureException>(() => unsupportedSession.ModelDirectory(default)).Failure);
        Assert.Equal(ObjectMaskFailure.Unsupported,
            Assert.Throws<ObjectMaskFailureException>(() => unsupportedSession.ModelDirectory(default)).Failure);
        Assert.Equal(1, availChecks);

        // 安装并破坏模型文件后，ModelDirectory 报告 ModelMissing 并触发 damaged 回调。
        await model.DownloadAsync(default, _ => { });
        var installed = model.InstalledPackageDirectory()!;
        File.WriteAllBytes(Path.Combine(installed, "decoder.onnx"), new byte[new FileInfo(Path.Combine(installed, "decoder.onnx")).Length]);

        var restartedModel = Model();
        var session = new ObjectMaskSession(
            restartedModel, () => [null, null, null], () => "", _ => true,
            onModelDamaged: () => damagedCount++,
            isAvailable: () => true);
        Assert.Equal(ObjectMaskFailure.ModelMissing,
            Assert.Throws<ObjectMaskFailureException>(() => session.ModelDirectory(default)).Failure);
        Assert.Equal(1, damagedCount);
        Assert.Equal(0, restartedModel.UsedBytes());
    }

    [Fact]
    [Trait("Category", "Model")]
    public async Task LockedWeightFileFailsWithoutDeletingModelAndRecoversWhenReleased()
    {
        var model = Model();
        await model.DownloadAsync(default, _ => { });
        var installed = model.InstalledPackageDirectory()!;
        var bytesBefore = model.UsedBytes();
        Assert.True(bytesBefore > 0);

        var damagedCount = 0;
        var restarted = Model();
        var session = new ObjectMaskSession(
            restarted, () => [null, null, null], () => "", _ => true,
            onModelDamaged: () => damagedCount++,
            isAvailable: () => true);

        // 模拟杀毒软件或备份程序独占锁定 decoder.onnx：必须报普通失败、保留文件，绝不能删掉已下载的模型包。
        using (new FileStream(Path.Combine(installed, "decoder.onnx"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            var ex = Assert.Throws<ObjectMaskFailureException>(() => session.ModelDirectory(default));
            Assert.Equal(ObjectMaskFailure.Failed, ex.Failure);
        }

        Assert.Equal(0, damagedCount);
        Assert.Equal(bytesBefore, restarted.UsedBytes());
        Assert.Equal(installed, restarted.InstalledPackageDirectory());

        // 锁释放后，下一次核对立即通过。
        Assert.Equal(installed, session.ModelDirectory(default));
        Assert.Equal(0, damagedCount);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void UnpackIgnoresNonFailureMessagesAndSwallowsThrowingLog()
    {
        var logged = new List<string>();
        static ObjectSelection? Run(SubjectMaskOutcome outcome, string message, Action<string> log)
        {
            var raster = ImageMaskBrushTests.Raster;
            var pixels = Marshal.AllocCoTaskMem(raster.Width * raster.Height);
            var data = Marshal.StringToCoTaskMemUTF8(raster.Data);
            var source = Marshal.StringToCoTaskMemUTF8("sam2.1-small/object/1;edge=sam");
            var msg = Marshal.StringToCoTaskMemUTF8(message);
            try
            {
                var result = new ObjectMaskNative.Result
                {
                    Outcome = (int)outcome,
                    Edge = 1,
                    Width = (uint)raster.Width,
                    Height = (uint)raster.Height,
                    RectX1 = 1,
                    RectY1 = 1,
                    Data = data,
                    Source = source,
                    Pixels = pixels,
                    Message = msg
                };
                return ObjectMaskNative.Unpack(0, ref result, log);
            }
            finally
            {
                Marshal.FreeCoTaskMem(pixels);
                Marshal.FreeCoTaskMem(data);
                Marshal.FreeCoTaskMem(source);
                Marshal.FreeCoTaskMem(msg);
            }
        }

        // 正常结果（细边缘回退说明）、未找到物体、取消都不写错误日志。
        var ok = Run(SubjectMaskOutcome.Ok, "birefnet-1024: Misses too much of the selection", logged.Add);
        Assert.NotNull(ok);
        Assert.True(ok!.HasFineEdge);
        Assert.Null(Run(SubjectMaskOutcome.NoSubject, "No object at point", logged.Add));
        Assert.Equal(ObjectMaskFailure.Cancelled,
            Assert.Throws<ObjectMaskFailureException>(() => Run(SubjectMaskOutcome.Cancelled, "Cancelled", logged.Add)).Failure);
        Assert.Empty(logged);

        // 真正失败时记录日志，且日志回调自身抛异常时绝不能改写失败原因。
        Assert.Equal(ObjectMaskFailure.OutOfMemory,
            Assert.Throws<ObjectMaskFailureException>(() => Run(SubjectMaskOutcome.OutOfMemory, "Not enough memory", logged.Add)).Failure);
        Assert.Equal(["Not enough memory"], logged);

        Assert.Equal(ObjectMaskFailure.OutOfMemory,
            Assert.Throws<ObjectMaskFailureException>(() =>
                Run(SubjectMaskOutcome.OutOfMemory, "Not enough memory", _ => throw new InvalidOperationException("ui thread"))).Failure);
    }

    [Fact]
    [Trait("Category", "Native")]
    public void TheCoreAcceptsTheCallAndReportsModelMissingOrUnsupported()
    {
        Assert.True(Native.IsNativeLibraryAvailable());
        Assert.Equal("object-mask-onnx-mixed", ObjectMaskNative.CatalogKey());
        var picture = new SubjectMaskPicture(new byte[64 * 48 * 4], 64, 48, 64 * 4);
        var ex = Assert.Throws<ObjectMaskFailureException>(() => ObjectMaskNative.Open(picture, null, null, default));
        Assert.True(ex.Failure is ObjectMaskFailure.ModelMissing or ObjectMaskFailure.Unsupported, $"{ex.Failure}");
        using var cancelled = new CancellationTokenSource();
        cancelled.Cancel();
        var cancelledEx = Assert.Throws<ObjectMaskFailureException>(() => ObjectMaskNative.Open(picture, null, null, cancelled.Token));
        Assert.True(cancelledEx.Failure is ObjectMaskFailure.Cancelled or ObjectMaskFailure.ModelMissing or ObjectMaskFailure.Unsupported, $"{cancelledEx.Failure}");
    }
}
