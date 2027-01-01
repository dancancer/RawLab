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
        bool includesCompare = false,
        CaptureSharpeningSettings? baselineCaptureSharpening = null) =>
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
            includesCompare,
            baselineCaptureSharpening);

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

        var legacyPreview = new Adjustments { ExposureMode = 1 };
        legacyPreview.Set(Parameter.Exposure, 0.5);
        var legacyPreviewNeutral = NeutralReference.Settings("photo.ARW", legacyPreview);
        Assert.Equal(1, legacyPreviewNeutral.ExposureMode);
        Assert.False(RenderEngine.RawCacheDiffersFromNeutral("photo.ARW", legacyPreview, legacyPreviewNeutral));

        var sensorExposureMode = new Adjustments { ExposureMode = 2 };
        Assert.Equal(3, NeutralReference.Settings("photo.ARW", sensorExposureMode).ExposureMode);
        Assert.True(RenderEngine.RawCacheDiffersFromNeutral("photo.ARW", sensorExposureMode, NeutralReference.Settings("photo.ARW", sensorExposureMode)));

        var sourceId = new OriginalIdentity("photo.ARW", 12, 34, 56);
        var defaultKey = PreviewRenderCoordinator.CreateNeutralReferenceKey(sourceId, "photo.ARW", defaults, 2000);
        var legacyKey = PreviewRenderCoordinator.CreateNeutralReferenceKey(sourceId, "photo.ARW", legacyPreview, 2000);
        Assert.NotEqual(defaultKey, legacyKey);
        Assert.False(NeutralReference.Matches(defaultKey, sourceId, legacyPreview.Processing, legacyPreview.Geometry, legacyPreview.Lens, 2000, exposureMode: 1));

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

    [Fact]
    public void ShouldRunProgressiveStage1_AllowsNewRawWithAutoCaptureSharpening()
    {
        var autoSettings = PhotoInput.PrepareDefaultSettings("photo.ARW", new CaptureSharpeningDefaults());
        Assert.Equal(CaptureSharpeningSettings.AutoDefault, autoSettings.CaptureSharpening);
        var work = new RenderWork(
            "photo.ARW",
            autoSettings,
            null,
            Edge: 2000,
            Interactive: true,
            GpuMode: 1,
            Compare: false,
            Refine: true,
            TransformGeneration: 0,
            OpenRevision: 1,
            Source: null,
            AIIdentity: null);
        Assert.True(PreviewRenderCoordinator.ShouldRunProgressiveStage1(work, adoptedWarmEngine: false));
    }

    [Fact]
    public void RawCacheDiffersFromNeutral_DetectsCaptureSharpeningDivergenceOnV4Raw()
    {
        var autoDefault = new Adjustments { CaptureSharpening = CaptureSharpeningSettings.AutoDefault };
        var neutralAuto = NeutralReference.Settings("photo.ARW", autoDefault, CaptureSharpeningSettings.AutoDefault);
        Assert.False(RenderEngine.RawCacheDiffersFromNeutral("photo.ARW", autoDefault, neutralAuto));

        var manualCs = new Adjustments
        {
            CaptureSharpening = new CaptureSharpeningSettings(
                Enabled: true,
                RadiusMode: CaptureSharpeningRadiusMode.Manual,
                Radius: 1.20)
        };
        Assert.True(RenderEngine.RawCacheDiffersFromNeutral(
            "photo.ARW", manualCs, NeutralReference.Settings("photo.ARW", manualCs, CaptureSharpeningSettings.AutoDefault)));

        var disabledFromAuto = new Adjustments { CaptureSharpening = CaptureSharpeningSettings.AutoDefault with { Enabled = false } };
        Assert.True(RenderEngine.RawCacheDiffersFromNeutral(
            "photo.ARW", disabledFromAuto, NeutralReference.Settings("photo.ARW", disabledFromAuto, CaptureSharpeningSettings.AutoDefault)));

        var legacyOff = new Adjustments { CaptureSharpening = CaptureSharpeningSettings.Default with { Enabled = false } };
        Assert.True(RenderEngine.RawCacheDiffersFromNeutral(
            "photo.ARW", legacyOff, NeutralReference.Settings("photo.ARW", legacyOff, CaptureSharpeningSettings.Default)));

        // X3F and pre-v4 processing do not activate capture sharpening in the decoded RAW cache key.
        var x3fManual = new Adjustments
        {
            X3fMode = X3fMode.Legacy,
            CaptureSharpening = manualCs.CaptureSharpening
        };
        Assert.False(RenderEngine.RawCacheDiffersFromNeutral(
            "photo.X3F", x3fManual, NeutralReference.Settings("photo.X3F", x3fManual, CaptureSharpeningSettings.Default)));

        var v3Settings = new Adjustments { Processing = ProcessingIdentity.V3 };
        Assert.False(RenderEngine.RawCacheDiffersFromNeutral(
            "photo.ARW", v3Settings, NeutralReference.Settings("photo.ARW", v3Settings, CaptureSharpeningSettings.Default)));
    }

    [Fact]
    public void WarmPhotoSessionKey_DistinguishesCaptureSharpeningSettingsAndCompareBaseline()
    {
        var rawPath = Path.GetFullPath("cs-warm.ARW");
        var rawId = Identity(rawPath);

        var legacyDefault = new Adjustments { CaptureSharpening = CaptureSharpeningSettings.Default };
        var autoDefault = NewPhoto.Raw();
        autoDefault.CaptureSharpening = CaptureSharpeningSettings.AutoDefault;
        var manualCs = new Adjustments
        {
            CaptureSharpening = new CaptureSharpeningSettings(
                Enabled: true,
                RadiusMode: CaptureSharpeningRadiusMode.Manual,
                Radius: 1.20)
        };
        var disabledCs = new Adjustments { CaptureSharpening = CaptureSharpeningSettings.Default with { Enabled = false } };

        var keyDefault = KeyFor(rawPath, rawId, legacyDefault);
        var keyAuto = KeyFor(rawPath, rawId, autoDefault);
        var keyManual = KeyFor(rawPath, rawId, manualCs);
        var keyDisabled = KeyFor(rawPath, rawId, disabledCs);

        Assert.False(keyAuto.MatchesExact(keyManual, requireCompare: false));
        Assert.False(keyAuto.MatchesExact(keyDefault, requireCompare: false));
        Assert.False(keyManual.MatchesExact(keyDefault, requireCompare: false));
        Assert.False(keyDefault.MatchesExact(keyDisabled, requireCompare: false));

        // Prefetch with CaptureSharpeningDefaults matches newly opened unedited RAW settings.
        var prefetchedAuto = PhotoInput.PrepareDefaultSettings(rawPath, new CaptureSharpeningDefaults());
        var prefetchedKey = KeyFor(rawPath, rawId, prefetchedAuto);
        Assert.True(prefetchedKey.MatchesExact(keyAuto, requireCompare: false));
        Assert.False(prefetchedKey.MatchesExact(keyDefault, requireCompare: false));

        // Compare warm hits also require matching neutral CaptureSharpening baseline.
        var compareAutoBaseline = KeyFor(rawPath, rawId, manualCs, includesCompare: true, baselineCaptureSharpening: CaptureSharpeningSettings.AutoDefault);
        var compareLegacyBaseline = KeyFor(rawPath, rawId, manualCs, includesCompare: true, baselineCaptureSharpening: CaptureSharpeningSettings.Default);
        Assert.True(compareAutoBaseline.MatchesExact(compareLegacyBaseline, requireCompare: false));
        Assert.False(compareAutoBaseline.MatchesExact(compareLegacyBaseline, requireCompare: true));
    }

    [Fact]
    public void NormalizePublishedFrame_PreservesLensDuringInteractiveDragAndSuppressesStage1CaptureSharpeningReport()
    {
        var path = Path.GetFullPath("lens-cs.ARW");
        var source = Identity(path);
        var settings = new Adjustments { CaptureSharpening = CaptureSharpeningSettings.AutoDefault };
        var lensInfo = new LensInfo(1, "FE 35mm F1.4 GM", "Sony FE 35mm f/1.4 GM", true, true, 1.02f, Array.Empty<LensCandidate>(), true);
        var settledReport = new CaptureSharpeningReport(
            Requested: true,
            Eligible: true,
            Applied: true,
            AutoSource: CaptureSharpeningAutoSource.ExifAndImage,
            NoiseTiles: 16,
            Iterations: 3,
            ClippedPixels: 0UL,
            AppliedSigma: 0.76f,
            EstimatedAutoSigma: 0.76f,
            DiffractionSigma: 0.62f,
            ImageSigma: 0.79f,
            PixelPitchUm: 3.76f,
            Aperture: 2.8f,
            CornerBoost: 0.0f,
            MeanMask: 0.45f);
        var previousFrame = new RenderedImage(null, null, Array.Empty<uint>(), 0, 0, 0f, null, 3, Lens: lensInfo, CaptureSharpeningReport: settledReport);
        var previousKey = PreviewRenderCoordinator.CreateNeutralReferenceKey(source, path, settings, 2000, CaptureSharpeningSettings.AutoDefault);

        // Interactive drag frame with null Lens preserves previous LensInfo on same photo & settings.
        var interactiveFrame = new RenderedImage(null, null, Array.Empty<uint>(), 0, 0, 0f, null, 3, Lens: null, CaptureSharpeningReport: settledReport);
        var preserved = PreviewRenderCoordinator.NormalizePublishedFrame(
            interactiveFrame, previousFrame, previousKey, source, settings, wasProgressiveStage1: false);
        Assert.Same(lensInfo, preserved.Lens);
        Assert.Same(settledReport, preserved.CaptureSharpeningReport);

        // Progressive Stage-1 suppresses half-res CaptureSharpeningReport while exact/warm frames preserve it.
        var stage1Normalized = PreviewRenderCoordinator.NormalizePublishedFrame(
            interactiveFrame, previousResult: null, previousAcceptedAfter: null, source, settings, wasProgressiveStage1: true);
        Assert.Null(stage1Normalized.CaptureSharpeningReport);
        Assert.Null(stage1Normalized.Lens);

        // Changing LensSettings or file identity must NOT carry stale LensInfo.
        var editedLensSettings = settings.Clone();
        editedLensSettings.Lens = new LensSettings(Distortion: true);
        var afterLensEdit = PreviewRenderCoordinator.NormalizePublishedFrame(
            interactiveFrame, previousFrame, previousKey, source, editedLensSettings, wasProgressiveStage1: false);
        Assert.Null(afterLensEdit.Lens);

        var replacedSource = source with { Length = source.Length + 1 };
        var afterReplace = PreviewRenderCoordinator.NormalizePublishedFrame(
            interactiveFrame, previousFrame, previousKey, replacedSource, settings, wasProgressiveStage1: false);
        Assert.Null(afterReplace.Lens);
    }
}
