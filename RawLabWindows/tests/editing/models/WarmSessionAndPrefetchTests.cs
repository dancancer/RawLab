using System;
using System.IO;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class WarmSessionAndPrefetchTests
{
    private sealed class FakeEngine(string label) : IDisposable
    {
        public string Label { get; } = label;
        public int DisposeCount { get; private set; }
        public bool IsDisposed => DisposeCount > 0;
        public void Dispose() => DisposeCount++;
    }

    private static OriginalIdentity Identity(string path, long length = 1000, long modified = 2000, long created = 3000) =>
        new(Path.GetFullPath(path), length, modified, created);

    private static WarmPhotoSessionKey KeyFor(
        string path,
        OriginalIdentity source,
        Adjustments? settings = null,
        string? lutPath = null,
        OriginalIdentity? lutIdentity = null,
        int edge = 2000,
        int gpuMode = 1,
        string? aiModelDirectory = null,
        string aiDeviceID = "",
        bool includesCompare = false) =>
        WarmPhotoSessionKey.Create(
            path,
            source,
            settings ?? new Adjustments(),
            lutPath,
            lutIdentity,
            edge,
            gpuMode,
            aiModelDirectory,
            aiDeviceID,
            includesCompare);

    [Fact]
    public void WarmPhotoSessionLru_TakeBeforeParkPreventsSelfEvictionOfOldestStandby()
    {
        var pathA = Path.GetFullPath("A.ARW");
        var pathB = Path.GetFullPath("B.ARW");
        var pathC = Path.GetFullPath("C.ARW");
        var idA = Identity(pathA);
        var idB = Identity(pathB);
        var idC = Identity(pathC);
        var engineA = new FakeEngine("A");
        var engineB = new FakeEngine("B");
        var engineC = new FakeEngine("C");

        using var lru = new WarmPhotoSessionLru<FakeEngine, string>(maxStandby: 2);
        lru.Park(new(pathA, idA, engineA, KeyFor(pathA, idA), "frame-A"));
        lru.Park(new(pathB, idB, engineB, KeyFor(pathB, idB), "frame-B"));
        Assert.Equal(2, lru.Count);

        // Take target oldest entry A before parking outgoing active entry C.
        var takenA = lru.Take(pathA, idA, gpuMode: 1, aiModelDirectory: null);
        Assert.NotNull(takenA);
        Assert.Same(engineA, takenA!.Engine);
        Assert.Equal("frame-A", takenA.ExactFrame);
        Assert.False(engineA.IsDisposed);

        lru.Park(new(pathC, idC, engineC, KeyFor(pathC, idC), "frame-C"));
        Assert.Equal(2, lru.Count);
        Assert.False(engineA.IsDisposed);
        Assert.False(engineB.IsDisposed);
        Assert.False(engineC.IsDisposed);

        // Parking A when moving to a 4th photo evicts the oldest standby entry (B).
        lru.Park(new(pathA, idA, engineA, KeyFor(pathA, idA), "frame-A"));
        Assert.Equal(2, lru.Count);
        Assert.True(engineB.IsDisposed);
        Assert.Equal(1, engineB.DisposeCount);
        Assert.False(engineC.IsDisposed);
        Assert.False(engineA.IsDisposed);

        lru.Clear();
        Assert.Equal(0, lru.Count);
        Assert.True(engineC.IsDisposed);
        Assert.True(engineA.IsDisposed);
    }

    [Fact]
    public void WarmPhotoSessionLru_DisposesAndRejectsStaleSourceGpuOrModelEntries()
    {
        var pathA = Path.GetFullPath("stale-a.ARW");
        var pathB = Path.GetFullPath("stale-b.ARW");
        var idA = Identity(pathA, length: 100);
        var idB = Identity(pathB, length: 200);
        var engineA = new FakeEngine("A");
        var engineB = new FakeEngine("B");

        using var lru = new WarmPhotoSessionLru<FakeEngine, string>(maxStandby: 2);
        lru.Park(new(pathA, idA, engineA, KeyFor(pathA, idA, gpuMode: 1, aiModelDirectory: @"C:\models\v1"), "frame-A"));
        lru.Park(new(pathB, idB, engineB, KeyFor(pathB, idB, gpuMode: 1, aiModelDirectory: @"C:\models\v1"), "frame-B"));

        // Source changed on disk -> miss and dispose.
        var replacedIdA = idA with { Length = 101 };
        Assert.False(lru.ContainsFresh(pathA, replacedIdA, gpuMode: 1, aiModelDirectory: @"C:\models\v1"));
        Assert.Null(lru.Take(pathA, replacedIdA, gpuMode: 1, aiModelDirectory: @"C:\models\v1"));
        Assert.True(engineA.IsDisposed);

        // GPU mode changed -> miss and dispose.
        Assert.Null(lru.Take(pathB, idB, gpuMode: 0, aiModelDirectory: @"C:\models\v1"));
        Assert.True(engineB.IsDisposed);
        Assert.Equal(0, lru.Count);
    }

    [Fact]
    public void WarmPhotoSessionKey_NormalizesRawAsShotAndPreservesRasterAndCustomWhiteBalance()
    {
        var rawPath = Path.GetFullPath("sample.ARW");
        var rawId = Identity(rawPath);
        var rawUnresolved = new Adjustments();
        var rawResolved = new Adjustments();
        rawResolved.ResolveWhiteBalance((5400, 8.5));

        var keyUnresolved = KeyFor(rawPath, rawId, rawUnresolved, includesCompare: true);
        var keyResolved = KeyFor(rawPath, rawId, rawResolved, includesCompare: false);
        Assert.True(keyUnresolved.MatchesExact(keyResolved, requireCompare: false));
        Assert.True(keyUnresolved.MatchesExact(keyResolved, requireCompare: true));
        Assert.False(keyResolved.MatchesExact(keyUnresolved, requireCompare: true));
        Assert.True(keyResolved.MatchesExact(keyUnresolved, requireCompare: false));

        var rawCustomWb = new Adjustments();
        rawCustomWb.Set(Parameter.Temperature, 7200);
        var keyCustom = KeyFor(rawPath, rawId, rawCustomWb);
        Assert.False(keyResolved.MatchesExact(keyCustom, requireCompare: false));

        // Raster white balance keeps CameraWhiteBalance == true while mutating Temperature/Tint.
        var jpgPath = Path.GetFullPath("sample.JPG");
        var jpgId = Identity(jpgPath);
        var jpgDefault = PhotoInput.PrepareInputSettings(jpgPath, new Adjustments());
        var jpgWarm = PhotoInput.PrepareInputSettings(jpgPath, new Adjustments());
        jpgWarm.SetRasterWhiteBalance(Parameter.Temperature, 7400);
        var jpgKeyDefault = KeyFor(jpgPath, jpgId, jpgDefault);
        var jpgKeyWarm = KeyFor(jpgPath, jpgId, jpgWarm);
        Assert.False(jpgKeyDefault.MatchesExact(jpgKeyWarm, requireCompare: false));
    }

    [Fact]
    public void ShouldRunProgressiveStage1_TargetsOnlyColdIdentitySdrRawInitialPreview()
    {
        static RenderWork MakeWork(string file, Adjustments? settings = null, int edge = 2000, bool interactive = true, bool refine = true) =>
            new(file, settings ?? new Adjustments(), null, edge, interactive, GpuMode: 1, Compare: false, Refine: refine, TransformGeneration: 0, OpenRevision: 1, Source: null, AIIdentity: null);

        Assert.True(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.ARW"), adoptedWarmEngine: false));
        Assert.False(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.ARW"), adoptedWarmEngine: true));
        Assert.False(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.JPG"), adoptedWarmEngine: false));
        Assert.False(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.HIF"), adoptedWarmEngine: false));
        Assert.False(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.X3F"), adoptedWarmEngine: false));
        Assert.False(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.ARW", edge: 0), adoptedWarmEngine: false));
        Assert.False(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.ARW", refine: false), adoptedWarmEngine: false));

        var cropped = new Adjustments { Geometry = new GeometrySettings(0.1, 0.1, 0.8, 0.8) };
        Assert.False(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.ARW", cropped), adoptedWarmEngine: false));

        var ai = new Adjustments { AIDenoiseEnabled = true };
        Assert.False(PreviewRenderCoordinator.ShouldRunProgressiveStage1(MakeWork("photo.ARW", ai), adoptedWarmEngine: false));
    }

    [Fact]
    public void RawCacheDiffersFromNeutral_IdentifiesCacheClobberingEdits()
    {
        var defaults = new Adjustments();
        var neutralDefaults = NeutralReference.Settings("photo.ARW", defaults);
        Assert.False(RenderEngine.RawCacheDiffersFromNeutral("photo.ARW", defaults, neutralDefaults));

        var customWb = new Adjustments();
        customWb.Set(Parameter.Temperature, 7600);
        Assert.True(RenderEngine.RawCacheDiffersFromNeutral("photo.ARW", customWb, NeutralReference.Settings("photo.ARW", customWb)));

        var customExposureMode = new Adjustments { ExposureMode = 0 };
        Assert.True(RenderEngine.RawCacheDiffersFromNeutral("photo.ARW", customExposureMode, NeutralReference.Settings("photo.ARW", customExposureMode)));

        var aiDenoise = new Adjustments { AIDenoiseEnabled = true };
        Assert.True(RenderEngine.RawCacheDiffersFromNeutral("photo.ARW", aiDenoise, NeutralReference.Settings("photo.ARW", aiDenoise)));

        var rasterCustom = PhotoInput.PrepareInputSettings("photo.JPG", new Adjustments());
        rasterCustom.SetRasterWhiteBalance(Parameter.Temperature, 7600);
        Assert.False(RenderEngine.RawCacheDiffersFromNeutral("photo.JPG", rasterCustom, NeutralReference.Settings("photo.JPG", rasterCustom)));
    }

    [Fact]
    public void PickAdjacentPrefetchCandidate_RespectsDirectionAndBoundaryFallback()
    {
        string[] folder =
        [
            Path.GetFullPath("01.ARW"),
            Path.GetFullPath("02.ARW"),
            Path.GetFullPath("03.ARW")
        ];

        Assert.Equal(folder[2], PreviewRenderCoordinator.PickAdjacentPrefetchCandidate(folder, folder[1], direction: 1));
        Assert.Equal(folder[0], PreviewRenderCoordinator.PickAdjacentPrefetchCandidate(folder, folder[1], direction: -1));
        Assert.Equal(folder[1], PreviewRenderCoordinator.PickAdjacentPrefetchCandidate(folder, folder[2], direction: 1));
        Assert.Equal(folder[1], PreviewRenderCoordinator.PickAdjacentPrefetchCandidate(folder, folder[0], direction: -1));
        Assert.Null(PreviewRenderCoordinator.PickAdjacentPrefetchCandidate(folder, Path.GetFullPath("other.ARW"), direction: 1));
    }
}
