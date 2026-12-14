using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

public sealed class InspectionSuiteTests
{
    [Fact]
    [Trait("Category", "Model")]
    public void ColorSampleTextFormattingMatchesContract()
    {
        var sample = new InspectionColorSample(255, 128, 0, 30.1, 100.0, 100.0, 0.568);
        Assert.Equal("255 128 0", sample.RgbText);
        Assert.Equal("30° 100% 100%", sample.HsbText);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void SessionStateFourAnchorCapAndToggleAndZeroRecipePollution()
    {
        var session = new InspectionSessionState();
        for (var i = 0; i < 4; i++)
            Assert.NotNull(session.PinAnchor(0.1 * (i + 1), 0.5));
        Assert.False(session.CanPinMore);
        Assert.Null(session.PinAnchor(0.9, 0.9));
        Assert.Equal(4, session.Anchors.Count);

        session.SelectOverlay(InspectionOverlayMode.WarmCoolBW);
        session.ToggleNeutralGray50();
        Assert.Equal(InspectionOverlayMode.NeutralGray50, session.Overlay);
        Assert.True(session.HandleEscape());
        Assert.Equal(InspectionOverlayMode.WarmCoolBW, session.Overlay);
        Assert.True(session.HandleEscape());
        Assert.Equal(InspectionOverlayMode.None, session.Overlay);

        // Zero CanonicalEditRecipe pollution
        var settings = new Adjustments
        {
            Geometry = new GeometrySettings(0.1, 0.1, 0.8, 0.8, QuarterTurns: 1),
        };
        settings.Set(Parameter.Exposure, 0.4);
        var baseRecipe = CanonicalEditRecipe.Encode(settings, isRaster: false);
        foreach (var mode in Enum.GetValues<InspectionOverlayMode>())
        {
            session.SelectOverlay(mode);
            Assert.Equal(baseRecipe, CanonicalEditRecipe.Encode(settings, isRaster: false));
        }

        session.ResetForNewSource();
        Assert.Empty(session.Anchors);
        Assert.Equal(InspectionOverlayMode.None, session.Overlay);
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void ColorMathAndLuminanceMatchCanonicalContract()
    {
        var red = InspectionColorSample.FromRgb(255, 0, 0);
        Assert.InRange(red.HueDeg, -0.01, 0.01);
        Assert.InRange(red.SaturationPct, 99.99, 100.01);
        Assert.InRange(red.BrightnessPct, 99.99, 100.01);
        Assert.InRange(red.Luminance, 0.2125, 0.2127);

        var green = InspectionColorSample.FromRgb(0, 255, 0);
        Assert.InRange(green.HueDeg, 119.99, 120.01);
        Assert.InRange(green.Luminance, 0.7151, 0.7153);

        var blue = InspectionColorSample.FromRgb(0, 0, 255);
        Assert.InRange(blue.HueDeg, 239.99, 240.01);
        Assert.InRange(blue.Luminance, 0.0721, 0.0723);

        var gray = InspectionColorSample.FromRgb(128, 128, 128);
        Assert.Equal(0.0, gray.SaturationPct, 3);
        Assert.InRange(gray.Luminance, 128.0 / 255.0 - 1e-4, 128.0 / 255.0 + 1e-4);

        // 3x3 BGRA32 box sampling: left half (100,100,100), right half (200,100,50)
        const int w = 4, h = 4, stride = w * 4;
        var buf = new byte[stride * h];
        for (var y = 0; y < h; y++)
        {
            for (var x = 0; x < w; x++)
            {
                var off = y * stride + x * 4;
                var r = x < 2 ? (byte)100 : (byte)200;
                var g = (byte)100;
                var b = x < 2 ? (byte)100 : (byte)50;
                buf[off] = b;
                buf[off + 1] = g;
                buf[off + 2] = r;
                buf[off + 3] = 255;
            }
        }
        var corner = InspectionColorMath.SampleBgra32(buf, w, h, stride, 0, 0, radiusPx: 0);
        Assert.NotNull(corner);
        Assert.Equal((byte)100, corner!.Value.R);

        var straddle = InspectionColorMath.SampleBgra32(buf, w, h, stride, 1.0 / 3.0, 0.5, radiusPx: 1);
        Assert.NotNull(straddle);
        Assert.Equal((byte)133, straddle!.Value.R);

        Assert.Null(InspectionColorMath.SampleBgra32(buf.AsSpan(0, buf.Length - 1), w, h, stride, 0.5, 0.5, radiusPx: 1));
        Assert.Throws<ArgumentException>(() =>
            InspectionColorMath.ApplyOverlayBgra32(buf, buf, w, h, stride, stride, InspectionOverlayMode.SketchLuminance));
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void GeometryCoordinateMapperRoundTripsAndDetectsCropOut()
    {
        const int srcW = 4000, srcH = 3000;
        var cases = new[]
        {
            new GeometrySettings(),
            new GeometrySettings(QuarterTurns: 1),
            new GeometrySettings(QuarterTurns: 2, FlipHorizontal: true),
            new GeometrySettings(QuarterTurns: 3, FlipVertical: true),
            new GeometrySettings(0.1, 0.2, 0.6, 0.5, 1, true, false, 7.5, 0.35, -0.25),
            new GeometrySettings(0.15, 0.1, 0.7, 0.75, 0, false, true, -12.0, -0.4, 0.5),
        };

        foreach (var geom in cases)
        {
            foreach (var (ox, oy) in new[] { (0.5, 0.5), (0.35, 0.6), (0.68, 0.42) })
            {
                var src = GeometryCoordinateMapper.OutputNormToSourceNorm(ox, oy, srcW, srcH, geom);
                Assert.NotNull(src);
                var back = GeometryCoordinateMapper.SourceNormToOutputNorm(src!.Value.X, src.Value.Y, srcW, srcH, geom);
                Assert.NotNull(back);
                Assert.InRange(back!.Value.X, ox - 1e-4, ox + 1e-4);
                Assert.InRange(back.Value.Y, oy - 1e-4, oy + 1e-4);
            }
        }

        var cropped = new GeometrySettings(0.25, 0.25, 0.5, 0.5);
        Assert.Null(GeometryCoordinateMapper.SourceNormToOutputNorm(0.1, 0.1, srcW, srcH, cropped));
        Assert.NotNull(GeometryCoordinateMapper.SourceNormToOutputNorm(0.5, 0.5, srcW, srcH, cropped));
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void AllFiveObservationOverlaysMatchCoreContract()
    {
        var (dr, dg, db) = InspectionColorMath.ApplyOverlayPixel(80, 80, 80, InspectionOverlayMode.SketchLuminance);
        var (br, bg, bb) = InspectionColorMath.ApplyOverlayPixel(180, 180, 180, InspectionOverlayMode.SketchLuminance);
        Assert.True(dr == dg && dg == db && dr < 80);
        Assert.True(br == bg && bg == bb && br > 180);

        var warm = InspectionColorMath.ApplyOverlayPixel(180, 140, 60, InspectionOverlayMode.WarmCoolBW);
        var cool = InspectionColorMath.ApplyOverlayPixel(60, 140, 220, InspectionOverlayMode.WarmCoolBW);
        Assert.True(warm.R > cool.R);

        var clip = InspectionColorMath.ApplyOverlayPixel(255, 100, 100, InspectionOverlayMode.OversaturationHeatmap);
        Assert.Equal((byte)255, clip.R);
        Assert.True(clip.B > 100);

        var redSkin = InspectionColorMath.ApplyOverlayPixel(210, 130, 120, InspectionOverlayMode.SkinHueAmplification);
        var yellowSkin = InspectionColorMath.ApplyOverlayPixel(210, 195, 120, InspectionOverlayMode.SkinHueAmplification);
        Assert.True(yellowSkin.G > redSkin.G);

        var gray50 = InspectionColorMath.ApplyOverlayPixel(20, 200, 250, InspectionOverlayMode.NeutralGray50);
        Assert.Equal(((byte)128, (byte)128, (byte)128), gray50);
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void OverlayRendererAndHistogramCursorPreserveExportByteIdentity()
    {
        const int w = 16, h = 16, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var y = 0; y < h; y++)
        {
            for (var x = 0; x < w; x++)
            {
                var off = y * stride + x * 4;
                pixels[off] = (byte)(x < 8 ? 110 : 220);
                pixels[off + 1] = 135;
                pixels[off + 2] = (byte)(x < 8 ? 220 : 60);
                pixels[off + 3] = 255;
            }
        }
        var source = BitmapSource.Create(w, h, 96, 96, PixelFormats.Pbgra32, null, pixels, stride);
        source.Freeze();

        static byte[] EncodePng(BitmapSource bmp)
        {
            var enc = new PngBitmapEncoder();
            enc.Frames.Add(BitmapFrame.Create(bmp));
            using var ms = new MemoryStream();
            enc.Save(ms);
            return ms.ToArray();
        }

        static byte[] EncodeJpeg(BitmapSource bmp)
        {
            var enc = new JpegBitmapEncoder { QualityLevel = 92 };
            enc.Frames.Add(BitmapFrame.Create(bmp));
            using var ms = new MemoryStream();
            enc.Save(ms);
            return ms.ToArray();
        }

        var baselinePng = EncodePng(source);
        var baselineJpeg = EncodeJpeg(source);

        var histogram = new HistogramView();
        histogram.SetLuminanceCursor(0.5);
        Assert.Equal(0.5, histogram.LuminanceCursor);
        histogram.SetLuminanceCursor(null);
        Assert.Null(histogram.LuminanceCursor);

        var session = new InspectionSessionState();
        foreach (var mode in Enum.GetValues<InspectionOverlayMode>())
        {
            session.SelectOverlay(mode);
            var viewBitmap = InspectionOverlayRenderer.CreateOverlayBitmap(source, mode);
            Assert.NotNull(viewBitmap);
            if (mode == InspectionOverlayMode.NeutralGray50)
            {
                var graySample = InspectionOverlayRenderer.SampleBitmap(viewBitmap, 0.5, 0.5, 0);
                Assert.NotNull(graySample);
                Assert.Equal((byte)128, graySample!.Value.R);
                Assert.Equal((byte)128, graySample.Value.G);
                Assert.Equal((byte)128, graySample.Value.B);
            }
            // Source bitmap & export bytes remain untouched
            Assert.Equal(baselinePng, EncodePng(source));
            Assert.Equal(baselineJpeg, EncodeJpeg(source));
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void OverlayCacheRetainsReferenceAndResultConcurrentlyWithoutPingPong()
    {
        static BitmapSource MakeBitmap(byte r, byte g, byte b)
        {
            const int w = 8, h = 8, stride = w * 4;
            var pixels = new byte[stride * h];
            for (var i = 0; i < pixels.Length; i += 4)
            {
                pixels[i] = b;
                pixels[i + 1] = g;
                pixels[i + 2] = r;
                pixels[i + 3] = 255;
            }
            var bmp = BitmapSource.Create(w, h, 96, 96, PixelFormats.Pbgra32, null, pixels, stride);
            bmp.Freeze();
            return bmp;
        }

        var reference = MakeBitmap(120, 120, 120);
        var result = MakeBitmap(210, 140, 90);
        var cache = new InspectionOverlayCache(maxEntries: 4);
        var pending = new Queue<Action>();
        var renderScheduled = 0;
        var refreshRequests = 0;

        BitmapSource Resolve(BitmapSource source, InspectionOverlayMode mode)
        {
            if (cache.TryGet(source, mode, out var cached))
                return cached;
            if (cache.TryBeginRender(source, mode))
            {
                renderScheduled++;
                pending.Enqueue(() =>
                {
                    var rendered = InspectionOverlayRenderer.CreateOverlayBitmap(source, mode);
                    cache.CompleteRender(source, mode, rendered);
                    refreshRequests++;
                });
            }
            return source;
        }

        const InspectionOverlayMode activeMode = InspectionOverlayMode.SketchLuminance;

        Assert.Same(reference, Resolve(reference, activeMode));
        Assert.Same(result, Resolve(result, activeMode));
        Assert.Same(reference, Resolve(reference, activeMode));
        Assert.Equal(2, renderScheduled);
        Assert.Equal(2, cache.InFlightCount);

        pending.Dequeue().Invoke();
        Assert.Equal(1, refreshRequests);
        var refPass2 = Resolve(reference, activeMode);
        Assert.NotSame(reference, refPass2);
        Assert.Same(result, Resolve(result, activeMode));
        Assert.Same(refPass2, Resolve(reference, activeMode));
        Assert.Equal(2, renderScheduled);

        pending.Dequeue().Invoke();
        Assert.Equal(2, refreshRequests);
        var refPass3 = Resolve(reference, activeMode);
        var resPass3 = Resolve(result, activeMode);
        var cmpPass3 = Resolve(reference, activeMode);
        Assert.Same(refPass2, refPass3);
        Assert.Same(refPass2, cmpPass3);
        Assert.NotSame(result, resPass3);
        Assert.Equal(2, renderScheduled);
        Assert.Equal(2, cache.Count);
        Assert.Equal(0, cache.InFlightCount);
        Assert.Empty(pending);

        var extra1 = MakeBitmap(50, 90, 140);
        var extra2 = MakeBitmap(180, 60, 40);
        var extra3 = MakeBitmap(90, 200, 110);
        Assert.True(cache.TryBeginRender(extra1, activeMode));
        cache.CompleteRender(extra1, activeMode, InspectionOverlayRenderer.CreateOverlayBitmap(extra1, activeMode));
        Assert.True(cache.TryBeginRender(extra2, activeMode));
        cache.CompleteRender(extra2, activeMode, InspectionOverlayRenderer.CreateOverlayBitmap(extra2, activeMode));
        Assert.Equal(4, cache.Count);
        Assert.True(cache.TryGet(result, activeMode, out _));

        Assert.True(cache.TryBeginRender(extra3, activeMode));
        cache.CompleteRender(extra3, activeMode, InspectionOverlayRenderer.CreateOverlayBitmap(extra3, activeMode));
        Assert.Equal(4, cache.Count);
        Assert.False(cache.TryGet(reference, activeMode, out _));
        Assert.True(cache.TryGet(result, activeMode, out _));

        cache.Clear();
        Assert.Equal(0, cache.Count);
        Assert.Equal(0, cache.InFlightCount);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void FocusPointSessionStateAndUnavailableKeysAndZeroRecipePollution()
    {
        var session = new InspectionSessionState();
        Assert.False(session.FocusPointOverlayEnabled);
        session.FocusPointOverlayEnabled = true;
        Assert.True(session.FocusPointOverlayEnabled);
        session.ResetForNewSource();
        Assert.False(session.FocusPointOverlayEnabled);

        Assert.Null(FocusPointStatus.Available.UnavailableReasonKey());
        var expectedKeys = new Dictionary<FocusPointStatus, string>
        {
            [FocusPointStatus.ManualFocus] = "对焦点不可用：手动对焦",
            [FocusPointStatus.NoAfMetadata] = "对焦点不可用：无对焦元数据",
            [FocusPointStatus.UnsupportedFormat] = "对焦点不可用：暂不支持该机型的对焦点格式",
            [FocusPointStatus.OutsideCrop] = "对焦点已位于裁切区域外",
            [FocusPointStatus.NotRaw] = "仅 RAW 照片支持对焦点显示",
            [FocusPointStatus.Unavailable] = "对焦点不可用",
        };
        var prevLanguage = Loc.Preference;
        try
        {
            foreach (var lang in new[] { "en", "zh-Hans" })
            {
                Loc.Initialize(lang);
                Assert.True(Loc.Strings.ContainsKey("显示对焦点"), $"{lang} catalog missing 显示对焦点");
                foreach (var (status, key) in expectedKeys)
                {
                    Assert.Equal(key, status.UnavailableReasonKey());
                    Assert.True(Loc.Strings.ContainsKey(key), $"{lang} catalog missing {key}");
                }
            }
        }
        finally
        {
            Loc.Initialize(prevLanguage);
        }

        var settings = new Adjustments();
        settings.Set(Parameter.Exposure, 0.35);
        var baselineRecipe = CanonicalEditRecipe.Encode(settings, isRaster: false);
        session.FocusPointOverlayEnabled = true;
        Assert.Equal(baselineRecipe, CanonicalEditRecipe.Encode(settings, isRaster: false));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void CanvasInteractionControllerFocusPointLifecycleAndGenerationGuard()
    {
        var controller = new CanvasInteractionController();
        controller.Inspection.FocusPointOverlayEnabled = true;

        using var firstStarted = new ManualResetEventSlim(false);
        using var allowFirstFinish = new ManualResetEventSlim(false);
        var completions = new List<Action>();
        var currentFile = "photoA.dng";
        long currentOpenRev = 1;

        controller.RequestFocusPointInspection(
            file: "photoA.dng",
            openRevision: 1,
            getCurrentFile: () => currentFile,
            getCurrentOpenRevision: () => currentOpenRev,
            isClosing: () => false,
            dispatchUi: action => { lock (completions) completions.Add(action); },
            onCompleted: () => { },
            inspectHook: _ =>
            {
                firstStarted.Set();
                allowFirstFinish.Wait(TimeSpan.FromSeconds(5));
                return new FocusPointInfo(
                    Available: true,
                    Status: FocusPointStatus.Available,
                    Source: FocusPointSource.ExifSubjectArea,
                    FocusMode: FocusModeKind.Auto,
                    OrientedSourceWidth: 400,
                    OrientedSourceHeight: 300,
                    NormX: 0.25,
                    NormY: 0.5);
            });

        Assert.True(firstStarted.Wait(TimeSpan.FromSeconds(5)));
        Assert.True(controller.FocusPointLoading);

        // Simulate photo switch before photoA completes
        currentFile = "photoB.dng";
        currentOpenRev = 2;
        controller.ResetForNewSource();
        Assert.False(controller.Inspection.FocusPointOverlayEnabled);
        Assert.False(controller.FocusPointLoading);
        Assert.Null(controller.CachedFocusPointInfo);

        allowFirstFinish.Set();
        var deadline = DateTime.UtcNow.AddSeconds(5);
        while (DateTime.UtcNow < deadline)
        {
            Action[] pending;
            lock (completions)
            {
                pending = [.. completions];
                completions.Clear();
            }
            foreach (var action in pending) action();
            if (pending.Length > 0) break;
            Thread.Sleep(10);
        }

        // Stale completion for photoA must be discarded
        Assert.Null(controller.CachedFocusPointInfo);
        Assert.Equal(-1, controller.CachedFocusPointOpenRevision);

        // Now inspect photoB cleanly
        controller.Inspection.FocusPointOverlayEnabled = true;
        controller.RequestFocusPointInspection(
            file: "photoB.dng",
            openRevision: 2,
            getCurrentFile: () => currentFile,
            getCurrentOpenRevision: () => currentOpenRev,
            isClosing: () => false,
            dispatchUi: action => { lock (completions) completions.Add(action); },
            onCompleted: () => { },
            inspectHook: _ => new FocusPointInfo(
                Available: false,
                Status: FocusPointStatus.ManualFocus,
                FocusMode: FocusModeKind.Manual));

        deadline = DateTime.UtcNow.AddSeconds(5);
        while (controller.FocusPointLoading && DateTime.UtcNow < deadline)
        {
            Action[] pending;
            lock (completions)
            {
                pending = [.. completions];
                completions.Clear();
            }
            foreach (var action in pending) action();
            if (controller.FocusPointLoading) Thread.Sleep(10);
        }

        Assert.False(controller.FocusPointLoading);
        Assert.NotNull(controller.CachedFocusPointInfo);
        Assert.Equal(FocusPointStatus.ManualFocus, controller.CachedFocusPointInfo!.Value.Status);

        var dummyResult = new RenderedImage(null, null, new uint[768], 0, 0, 0f, null, 0)
        {
            PixelWidth = 400,
            PixelHeight = 300,
        };
        var settings = new Adjustments();
        Assert.Equal(FocusPointStatus.ManualFocus, controller.FocusPointUnavailableStatus("photoB.dng", 2, dummyResult, settings, null));
        Assert.Null(controller.ActiveFocusPointProjection("photoB.dng", 2, dummyResult, settings, null));

        // Hidden under InspectionOverlayMode
        controller.Inspection.SelectOverlay(InspectionOverlayMode.NeutralGray50);
        Assert.Null(controller.FocusPointUnavailableStatus("photoB.dng", 2, dummyResult, settings, null));
        controller.Inspection.SelectOverlay(InspectionOverlayMode.None);

        // Memory pressure clearing drops cached info
        controller.ClearFocusPointCache();
        Assert.Null(controller.CachedFocusPointInfo);
        Assert.Equal(-1, controller.CachedFocusPointOpenRevision);
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void PhotoCanvasFocusPointHidingRules()
    {
        var bmp = BitmapSource.Create(16, 16, 96, 96, PixelFormats.Pbgra32, null, new byte[16 * 16 * 4], 16 * 4);
        bmp.Freeze();

        var viewport = new Viewport();
        viewport.SetSourceSize(400, 300);
        var canvas = new PhotoCanvas();
        canvas.SetImage(bmp, null);
        canvas.Measure(new Size(400, 300));
        canvas.Arrange(new Rect(0, 0, 400, 300));
        canvas.UpdateLayout();
        canvas.Viewport = viewport;

        var boxProjection = new FocusPointProjection(
            Visible: true,
            HasBox: true,
            NormX: 0.5,
            NormY: 0.5,
            NormWidth: 0.12,
            NormHeight: 0.15,
            OutputWidth: 400,
            OutputHeight: 300);

        canvas.SetFocusPointProjection(boxProjection);
        Assert.NotNull(canvas.InspectionDrawingForTests);
        Assert.True(canvas.InspectionDrawingForTests!.Children.Count > 0);

        canvas.ShowingBefore = true;
        Assert.True(canvas.InspectionDrawingForTests == null || canvas.InspectionDrawingForTests.Children.Count == 0);
        canvas.ShowingBefore = false;
        Assert.True(canvas.InspectionDrawingForTests!.Children.Count > 0);

        canvas.ComparisonEnabled = true;
        Assert.True(canvas.InspectionDrawingForTests == null || canvas.InspectionDrawingForTests.Children.Count == 0);
        canvas.ComparisonEnabled = false;
        Assert.True(canvas.InspectionDrawingForTests!.Children.Count > 0);

        canvas.IsNeutralOrReferencePane = true;
        Assert.True(canvas.InspectionDrawingForTests == null || canvas.InspectionDrawingForTests.Children.Count == 0);
        canvas.IsNeutralOrReferencePane = false;
        Assert.True(canvas.InspectionDrawingForTests!.Children.Count > 0);

        canvas.GeometryEditing = true;
        Assert.True(canvas.InspectionDrawingForTests == null || canvas.InspectionDrawingForTests.Children.Count == 0);
        canvas.GeometryEditing = false;
        Assert.True(canvas.InspectionDrawingForTests!.Children.Count > 0);

        canvas.InspectionOverlayActive = true;
        Assert.True(canvas.InspectionDrawingForTests == null || canvas.InspectionDrawingForTests.Children.Count == 0);
        canvas.InspectionOverlayActive = false;
        Assert.True(canvas.InspectionDrawingForTests!.Children.Count > 0);

        // Point-only reticle renders cleanly when visible
        canvas.SetFocusPointProjection(new FocusPointProjection(
            Visible: true, HasBox: false, NormX: 0.4, NormY: 0.6, OutputWidth: 400, OutputHeight: 300));
        Assert.True(canvas.InspectionDrawingForTests!.Children.Count > 0);

        // Invisible projection renders nothing
        canvas.SetFocusPointProjection(boxProjection with { Visible = false });
        Assert.True(canvas.InspectionDrawingForTests == null || canvas.InspectionDrawingForTests.Children.Count == 0);
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void NativeFocusPointExtractionProjectionAndUnavailableStatuses()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-win-focus-point-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var afDng = Path.Combine(root, "af_subject_area.dng");
            File.WriteAllBytes(afDng, MakeSyntheticDng("Apple", "TestCam", 400, 300, subjectArea: [100, 150, 40, 30]));
            var afInfo = InspectionNative.InspectRawFocusPoint(afDng);
            Assert.True(afInfo.Available);
            Assert.Equal(FocusPointStatus.Available, afInfo.Status);
            Assert.Equal(FocusPointSource.ExifSubjectArea, afInfo.Source);
            Assert.True(afInfo.HasBox);
            Assert.InRange(afInfo.NormX, 100.5 / 400.0 - 1e-6, 100.5 / 400.0 + 1e-6);
            Assert.InRange(afInfo.NormY, 150.5 / 300.0 - 1e-6, 150.5 / 300.0 + 1e-6);

            var mfDng = Path.Combine(root, "sony_mf.dng");
            File.WriteAllBytes(mfDng, MakeSyntheticDng("SONY", "ILCE-7M4", 400, 300, sonyManualFocusWithLocation: true));
            var mfInfo = InspectionNative.InspectRawFocusPoint(mfDng);
            Assert.False(mfInfo.Available);
            Assert.Equal(FocusPointStatus.ManualFocus, mfInfo.Status);
            Assert.Equal(FocusModeKind.Manual, mfInfo.FocusMode);

            var pngPath = Path.Combine(root, "raster.png");
            var pngBmp = BitmapSource.Create(16, 16, 96, 96, PixelFormats.Pbgra32, null, new byte[16 * 16 * 4], 16 * 4);
            pngBmp.Freeze();
            var encoder = new PngBitmapEncoder();
            encoder.Frames.Add(BitmapFrame.Create(pngBmp));
            using (var fs = File.Create(pngPath))
                encoder.Save(fs);

            var pngInfo = InspectionNative.InspectRawFocusPoint(pngPath);
            Assert.False(pngInfo.Available);
            Assert.Equal(FocusPointStatus.NotRaw, pngInfo.Status);

            // Geometry projection parity
            var idProj = InspectionNative.ProjectFocusPoint(afInfo, new GeometrySettings());
            Assert.NotNull(idProj);
            Assert.True(idProj!.Value.Visible);
            Assert.InRange(idProj.Value.NormX, afInfo.NormX - 1e-6, afInfo.NormX + 1e-6);
            Assert.InRange(idProj.Value.NormY, afInfo.NormY - 1e-6, afInfo.NormY + 1e-6);

            var rotatedCrop = new GeometrySettings(CropX: 0.1, CropY: 0.1, CropWidth: 0.8, CropHeight: 0.8, QuarterTurns: 1);
            var rotProj = InspectionNative.ProjectFocusPoint(afInfo, rotatedCrop);
            var expectedRot = GeometryCoordinateMapper.SourceNormToOutputNorm(
                afInfo.NormX, afInfo.NormY, afInfo.OrientedSourceWidth, afInfo.OrientedSourceHeight, rotatedCrop);
            Assert.NotNull(rotProj);
            Assert.NotNull(expectedRot);
            Assert.True(rotProj!.Value.Visible);
            Assert.InRange(rotProj.Value.NormX, expectedRot!.Value.X - 1e-4, expectedRot.Value.X + 1e-4);
            Assert.InRange(rotProj.Value.NormY, expectedRot.Value.Y - 1e-4, expectedRot.Value.Y + 1e-4);

            var tightOutsideCrop = new GeometrySettings(CropX: 0.7, CropY: 0.7, CropWidth: 0.25, CropHeight: 0.25);
            var outsideProj = InspectionNative.ProjectFocusPoint(afInfo, tightOutsideCrop);
            Assert.NotNull(outsideProj);
            Assert.False(outsideProj!.Value.Visible);

            using var engine = new RenderEngine(gpuMode: 0, appPaths: AppPaths.CreateIsolated(Path.Combine(root, "app")));
            var sessionProj = engine.ProjectFocusPoint(afInfo, afDng, rotatedCrop);
            Assert.NotNull(sessionProj);
            Assert.True(sessionProj!.Value.Visible);
            Assert.InRange(sessionProj.Value.NormX, rotProj.Value.NormX - 1e-6, rotProj.Value.NormX + 1e-6);
            Assert.InRange(sessionProj.Value.NormY, rotProj.Value.NormY - 1e-6, rotProj.Value.NormY + 1e-6);
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    private sealed record SynthIfdEntry(
        ushort Tag,
        ushort Type,
        uint Count,
        byte[] Payload,
        bool IsAbsoluteOffset = false,
        uint DirectValue = 0);

    private static void AppendU16(List<byte> buf, ushort v)
    {
        buf.Add((byte)(v & 0xff));
        buf.Add((byte)((v >> 8) & 0xff));
    }

    private static void AppendU32(List<byte> buf, uint v)
    {
        buf.Add((byte)(v & 0xff));
        buf.Add((byte)((v >> 8) & 0xff));
        buf.Add((byte)((v >> 16) & 0xff));
        buf.Add((byte)((v >> 24) & 0xff));
    }

    private static byte[] U16Bytes(params ushort[] vals)
    {
        var outBytes = new List<byte>(vals.Length * 2);
        foreach (var v in vals) AppendU16(outBytes, v);
        return outBytes.ToArray();
    }

    private static uint WriteSynthIfd(List<byte> buf, List<SynthIfdEntry> entries)
    {
        var sorted = entries.OrderBy(e => e.Tag).ToList();
        var values = new uint[sorted.Count];
        for (var i = 0; i < sorted.Count; i++)
        {
            var e = sorted[i];
            if (e.IsAbsoluteOffset || e.Payload.Length == 0)
            {
                values[i] = e.DirectValue;
            }
            else if (e.Payload.Length <= 4)
            {
                uint packed = 0;
                for (var b = 0; b < e.Payload.Length; b++)
                    packed |= (uint)e.Payload[b] << (8 * b);
                values[i] = packed;
            }
            else
            {
                if (buf.Count % 2 != 0) buf.Add(0);
                var off = (uint)buf.Count;
                buf.AddRange(e.Payload);
                values[i] = off;
            }
        }
        if (buf.Count % 2 != 0) buf.Add(0);
        var ifdOff = (uint)buf.Count;
        AppendU16(buf, (ushort)sorted.Count);
        for (var i = 0; i < sorted.Count; i++)
        {
            AppendU16(buf, sorted[i].Tag);
            AppendU16(buf, sorted[i].Type);
            AppendU32(buf, sorted[i].Count);
            AppendU32(buf, values[i]);
        }
        AppendU32(buf, 0);
        return ifdOff;
    }

    private static byte[] MakeSyntheticDng(
        string make,
        string model,
        uint width,
        uint height,
        ushort[]? subjectArea = null,
        bool sonyManualFocusWithLocation = false)
    {
        var buf = new List<byte> { 0x49, 0x49, 0x2a, 0x00, 0x00, 0x00, 0x00, 0x00 };
        var stripSize = (int)(width * height);
        var stripOff = (uint)buf.Count;
        buf.AddRange(Enumerable.Repeat((byte)0x40, Math.Max(64, stripSize)));
        buf.AddRange(new byte[32]);

        var exifEntries = new List<SynthIfdEntry>();
        if (subjectArea != null)
        {
            exifEntries.Add(new SynthIfdEntry(
                Tag: 0x9214,
                Type: 3,
                Count: (uint)subjectArea.Length,
                Payload: U16Bytes(subjectArea)));
        }
        if (sonyManualFocusWithLocation)
        {
            var mnStart = (uint)buf.Count;
            var header = Encoding.UTF8.GetBytes("SONY DSC ").Concat(new byte[] { 0, 0, 0 }).ToArray();
            var mnBlob = new List<byte>(header);
            var locRelOff = mnStart + (uint)header.Length + 2u + 2u * 12u + 4u;
            AppendU16(mnBlob, 2);
            AppendU16(mnBlob, 0x201b);
            AppendU16(mnBlob, 1);
            AppendU32(mnBlob, 1);
            AppendU32(mnBlob, 0);
            AppendU16(mnBlob, 0x2027);
            AppendU16(mnBlob, 3);
            AppendU32(mnBlob, 4);
            AppendU32(mnBlob, locRelOff);
            AppendU32(mnBlob, 0);
            mnBlob.AddRange(U16Bytes((ushort)width, (ushort)height, (ushort)(width / 2), (ushort)(height / 2)));
            buf.AddRange(mnBlob);
            exifEntries.Add(new SynthIfdEntry(
                Tag: 0x927c,
                Type: 7,
                Count: (uint)mnBlob.Count,
                Payload: [],
                IsAbsoluteOffset: true,
                DirectValue: mnStart));
        }

        var exifIfdOff = exifEntries.Count == 0 ? 0u : WriteSynthIfd(buf, exifEntries);
        var makeBytes = Encoding.UTF8.GetBytes(make).Concat(new byte[] { 0 }).ToArray();
        var modelBytes = Encoding.UTF8.GetBytes(model).Concat(new byte[] { 0 }).ToArray();
        var ifd0 = new List<SynthIfdEntry>
        {
            new(256, 4, 1, [], DirectValue: width),
            new(257, 4, 1, [], DirectValue: height),
            new(258, 3, 1, U16Bytes(8)),
            new(259, 3, 1, U16Bytes(1)),
            new(262, 3, 1, U16Bytes(34892)),
            new(271, 2, (uint)makeBytes.Length, makeBytes),
            new(272, 2, (uint)modelBytes.Length, modelBytes),
            new(273, 4, 1, [], IsAbsoluteOffset: true, DirectValue: stripOff),
            new(274, 3, 1, U16Bytes(1)),
            new(277, 3, 1, U16Bytes(1)),
            new(278, 4, 1, [], DirectValue: height),
            new(279, 4, 1, [], DirectValue: (uint)Math.Max(64, stripSize)),
            new(284, 3, 1, U16Bytes(1)),
            new(50706, 1, 4, [1, 4, 0, 0]),
        };
        if (exifIfdOff != 0)
            ifd0.Add(new SynthIfdEntry(0x8769, 13, 1, [], IsAbsoluteOffset: true, DirectValue: exifIfdOff));
        var ifd0Off = WriteSynthIfd(buf, ifd0);
        buf[4] = (byte)(ifd0Off & 0xff);
        buf[5] = (byte)((ifd0Off >> 8) & 0xff);
        buf[6] = (byte)((ifd0Off >> 16) & 0xff);
        buf[7] = (byte)((ifd0Off >> 24) & 0xff);
        return buf.ToArray();
    }
}
