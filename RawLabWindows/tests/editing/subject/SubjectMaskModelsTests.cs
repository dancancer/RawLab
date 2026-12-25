using System.Formats.Tar;
using System.IO.Compression;
using System.Net;
using System.Net.Http.Headers;
using System.Security.Cryptography;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class SubjectMaskModelsTests : IDisposable
{
    private readonly string root = Path.Combine(Path.GetTempPath(), "rawlab-subject-models-" + Guid.NewGuid().ToString("N"));
    private readonly byte[] archive;
    private readonly AIModelPackageDescriptor descriptor;
    private readonly Server server;

    public SubjectMaskModelsTests()
    {
        var files = new Dictionary<string, byte[]> { ["manifest.json"] = "{}"u8.ToArray(), ["model.onnx"] = RandomNumberGenerator.GetBytes(300_000) };
        using (var buffer = new MemoryStream())
        {
            using (var gzip = new GZipStream(buffer, CompressionLevel.Fastest, leaveOpen: true))
            using (var tar = new TarWriter(gzip, TarEntryFormat.Ustar))
                foreach (var (name, data) in files) tar.WriteEntry(new UstarTarEntry(TarEntryType.RegularFile, name) { DataStream = new MemoryStream(data) });
            archive = buffer.ToArray();
        }
        static string Sha(byte[] data) => Convert.ToHexString(SHA256.HashData(data)).ToLowerInvariant();
        descriptor = new(1, "subject-mask-test", "https://example.invalid/model.tar.gz", "model.tar.gz", Sha(archive), (ulong)archive.Length,
            Sha(files["manifest.json"]), (ulong)files.Sum(f => f.Value.Length),
            [.. files.Select(f => new AIModelArchiveEntry(f.Key, AIModelArchiveEntryKind.File, (ulong)f.Value.Length, Sha(f.Value)))]);
        server = new(archive);
    }

    public void Dispose()
    {
        if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
    }

    private AIModelPackageStore Store(bool resume = true, Action? beforeUnpack = null) => new(root, descriptor, availableSpaceProvider: _ => ulong.MaxValue,
        onBeforeUnpack: beforeUnpack, httpClientFactory: () => new HttpClient(server, disposeHandler: false), resumeDownloads: resume);

    private string Part => Path.Combine(root, "partial-" + descriptor.ArchiveSha256);

    /// <summary>给出 <see cref="CutAfter"/> 个字节后断开；记下每次要的起点。</summary>
    private sealed class Server(byte[] archive) : HttpMessageHandler
    {
        internal int? CutAfter;
        internal bool SupportsRange = true;
        internal long RangeShift;
        internal readonly List<long?> Starts = [];
        internal Action? AfterFirstBytes;

        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            var from = request.Headers.Range?.Ranges.Single().From;
            Starts.Add(from);
            var partial = from is > 0 && SupportsRange;
            var start = partial ? (int)from!.Value : 0;
            var content = new StreamContent(new CutStream(archive.AsMemory(start).ToArray(), CutAfter, AfterFirstBytes));
            content.Headers.ContentLength = archive.Length - start;
            if (partial) content.Headers.ContentRange = new ContentRangeHeaderValue(start + RangeShift, archive.Length - 1, archive.Length);
            return Task.FromResult(new HttpResponseMessage(partial ? HttpStatusCode.PartialContent : HttpStatusCode.OK) { Content = content });
        }
    }

    private sealed class CutStream(byte[] data, int? cutAfter, Action? afterFirstBytes) : MemoryStream(data)
    {
        public override ValueTask<int> ReadAsync(Memory<byte> buffer, CancellationToken token = default)
        {
            if (Position > 0) afterFirstBytes?.Invoke();
            token.ThrowIfCancellationRequested();
            var left = cutAfter - (int)Position ?? int.MaxValue;
            if (left <= 0) throw new IOException("connection lost");
            return base.ReadAsync(buffer[..Math.Min(buffer.Length, left)], token);
        }
    }

    private static async Task<AIModelPackageErrorCode> Fails(Task task) => (await Assert.ThrowsAsync<AIModelPackageException>(() => task)).Code;

    [Fact]
    public async Task ABrokenDownloadContinuesWhereItStopped()
    {
        server.CutAfter = 100_000;
        Assert.Equal(AIModelPackageErrorCode.NetworkError, await Fails(Store().DownloadAndInstallAsync()));
        Assert.Equal(100_000, Store().UsedBytes());

        server.CutAfter = null;
        var progress = new List<ulong>();
        var installed = await Store().DownloadAndInstallAsync(onProgress: step =>
        {
            if (step.Kind == AIModelInstallPhaseKind.Downloading) progress.Add(step.CompletedBytes);
        });
        Assert.Equal([null, 100_000], server.Starts);
        Assert.True(progress.Skip(1).First() > 100_000, "progress counts what is already there");
        Assert.Equal(installed, Store().InstalledPackageDirectory());
        // 装好后不留下下载的文件。
        Assert.Equal([installed], Directory.GetFileSystemEntries(root));
        Assert.Equal((long)descriptor.UnpackedBytes, Store().UsedBytes());
    }

    [Fact]
    public async Task ACancelledDownloadContinuesToo()
    {
        using var cancellation = new CancellationTokenSource();
        server.AfterFirstBytes = cancellation.Cancel;
        Assert.Equal(AIModelPackageErrorCode.Cancelled, await Fails(Store().DownloadAndInstallAsync(cancellation.Token)));
        server.AfterFirstBytes = null;
        var kept = Store().UsedBytes();
        Assert.InRange(kept, 1, archive.Length - 1);
        await Store().DownloadAndInstallAsync();
        Assert.Equal(kept, server.Starts[1]);
        Assert.NotNull(Store().InstalledPackageDirectory());
    }

    [Fact]
    public async Task AServerWithoutRangesStartsOver()
    {
        server.CutAfter = 100_000;
        await Fails(Store().DownloadAndInstallAsync());
        (server.CutAfter, server.SupportsRange) = (null, false);
        await Store().DownloadAndInstallAsync();
        Assert.NotNull(Store().InstalledPackageDirectory());
    }

    [Fact]
    public async Task AWrongOrDamagedRestIsThrownAway()
    {
        server.CutAfter = 100_000;
        await Fails(Store().DownloadAndInstallAsync());
        (server.CutAfter, server.RangeShift) = (null, 7);
        Assert.Equal(AIModelPackageErrorCode.ArchiveSizeMismatch, await Fails(Store().DownloadAndInstallAsync()));
        Assert.Equal(0, Store().UsedBytes());

        server.RangeShift = 0;
        File.WriteAllBytes(Part, new byte[100_000]);
        Assert.Equal(AIModelPackageErrorCode.ArchiveDigestMismatch, await Fails(Store().DownloadAndInstallAsync()));
        Assert.False(File.Exists(Part));
        await Store().DownloadAndInstallAsync();
        Assert.NotNull(Store().InstalledPackageDirectory());
    }

    /// <summary>不续传的是 AI 降噪模型，用的是同一个仓库。</summary>
    [Theory]
    [InlineData(true)]
    [InlineData(false)]
    public async Task CheckingAndInstallingLeaveTheCallingThreadFree(bool resume)
    {
        if (resume)
        {
            // 上次已经下完，只是没有装好：没有网络可等，也不能在调用的线程上接着做。
            Directory.CreateDirectory(root);
            File.WriteAllBytes(Part, archive);
        }
        using var returned = new ManualResetEventSlim();
        var returnedFirst = false;
        var store = Store(resume, beforeUnpack: () => returnedFirst = returned.Wait(TimeSpan.FromSeconds(5)));
        List<AIModelInstallPhaseKind> phases = [], onCaller = [];
        Task<string>? install = null;
        Thread? caller = null;
        caller = new Thread(() =>
        {
            install = store.DownloadAndInstallAsync(onProgress: step => (Thread.CurrentThread == caller ? onCaller : phases).Add(step.Kind));
            returned.Set();
        });
        caller.Start();
        caller.Join();
        Assert.Equal(await install!, store.InstalledPackageDirectory());
        Assert.True(returnedFirst, "the call returned only after the installation");
        Assert.Empty(onCaller);
        Assert.Equal([AIModelInstallPhaseKind.Verifying, AIModelInstallPhaseKind.Installing], phases.Where(kind => kind != AIModelInstallPhaseKind.Downloading));
        Assert.Equal(resume ? 0 : 1, server.Starts.Count);
    }

    [Fact]
    public async Task ANewDownloadWaitsUntilTheCancelledInstallationHasStopped()
    {
        using var cancellation = new CancellationTokenSource();
        using var unpacking = new ManualResetEventSlim();
        using var goOn = new ManualResetEventSlim();
        var store = Store(beforeUnpack: () => { unpacking.Set(); goOn.Wait(TimeSpan.FromSeconds(5)); });
        var first = store.DownloadAndInstallAsync(cancellation.Token);
        Assert.True(unpacking.Wait(TimeSpan.FromSeconds(5)));
        cancellation.Cancel();
        using var begun = new ManualResetEventSlim();
        using var cancelledWhileWaiting = new CancellationTokenSource(50);
        Assert.Equal(AIModelPackageErrorCode.Cancelled, await Fails(store.DownloadAndInstallAsync(cancelledWhileWaiting.Token, _ => begun.Set())));
        var second = store.DownloadAndInstallAsync(onProgress: _ => begun.Set());
        Assert.False(begun.Wait(200));
        goOn.Set();
        Assert.Equal(AIModelPackageErrorCode.Cancelled, await Fails(first));
        Assert.Equal(await second, store.InstalledPackageDirectory());
        // 第一次已经下完的文件留着，不用再下载。
        Assert.Single(server.Starts);
    }

    [Fact]
    public async Task OtherModelsStillDeleteABrokenDownload()
    {
        server.CutAfter = 100_000;
        await Fails(Store(resume: false).DownloadAndInstallAsync());
        Assert.Empty(Directory.GetFileSystemEntries(root));
    }

    [Fact]
    public async Task RemovingFreesInstalledAndUnfinishedModels()
    {
        var models = new SubjectMaskModels([new(Path.Combine(root, "fast"), null), Store(), new(Path.Combine(root, "fine"), null)]);
        Assert.Equal([null, null, null], models.Directories());
        server.CutAfter = 100_000;
        await Fails(models.DownloadAsync(SubjectMaskLevel.Balanced, default, _ => { }));
        Assert.Equal(100_000, models.UsedBytes());
        models.Remove();
        Assert.Equal(0, models.UsedBytes());

        server.CutAfter = null;
        await models.DownloadAsync(SubjectMaskLevel.Balanced, default, _ => { });
        Assert.Equal([null, Path.Combine(root, descriptor.ManifestSha256), null], models.Directories());
        Assert.Equal((ulong)archive.Length, models.DownloadBytes(SubjectMaskLevel.Balanced));
        models.Remove();
        Assert.Equal((0L, 3), (models.UsedBytes(), models.Directories().Count(d => d == null)));
    }

    [Fact]
    public void TheCatalogHasEveryDirectMLModel()
    {
        var catalog = AIModelCatalog.Load(Path.Combine(TestInputs.Repo(), "Shared", "ai-models", "catalog.json"));
        foreach (var side in new[] { 512, 768, 1024 })
            catalog.DescriptorFor($"subject-mask-directml-{side}").Validate();
    }
}
