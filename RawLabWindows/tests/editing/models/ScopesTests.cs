using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class ScopesTests
{
    [Fact]
    [Trait("Category", "Model")]
    public void ScopeCardPreferencesNormalizeMoveAndCollapseCleanly()
    {
        var defaults = new ScopeCardPreferences();
        Assert.False(defaults.IsPanelExpanded);
        Assert.Equal(ScopeComparisonSide.After, defaults.ComparisonSide);
        Assert.Equal(
            [ScopeCardKind.LumaWaveform, ScopeCardKind.RgbParade, ScopeCardKind.Vectorscope],
            defaults.Order);
        Assert.Empty(defaults.CollapsedCards);

        var repaired = ScopeCardPreferences.Normalized(
            isPanelExpanded: true,
            comparisonSide: ScopeComparisonSide.Before,
            order: [ScopeCardKind.Vectorscope, ScopeCardKind.Vectorscope],
            collapsedCards: [ScopeCardKind.RgbParade]);
        Assert.True(repaired.IsPanelExpanded);
        Assert.Equal(ScopeComparisonSide.Before, repaired.ComparisonSide);
        Assert.Equal(
            [ScopeCardKind.Vectorscope, ScopeCardKind.LumaWaveform, ScopeCardKind.RgbParade],
            repaired.Order);
        Assert.Contains(ScopeCardKind.RgbParade, repaired.CollapsedCards);

        var movedUp = repaired.MoveCard(ScopeCardKind.RgbParade, -1);
        Assert.Equal(
            [ScopeCardKind.Vectorscope, ScopeCardKind.RgbParade, ScopeCardKind.LumaWaveform],
            movedUp.Order);
        Assert.Equal(movedUp, movedUp.MoveCard(ScopeCardKind.Vectorscope, -1));
        Assert.Equal(movedUp, movedUp.MoveCard(ScopeCardKind.LumaWaveform, 1));

        var toggled = movedUp.ToggleCardCollapsed(ScopeCardKind.RgbParade);
        Assert.DoesNotContain(ScopeCardKind.RgbParade, toggled.CollapsedCards);
        var collapsedAgain = toggled.ToggleCardCollapsed(ScopeCardKind.LumaWaveform);
        Assert.Contains(ScopeCardKind.LumaWaveform, collapsedAgain.CollapsedCards);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void ScopesPreferenceStorePersistsRoundTripAndRecoversFromCorruption()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-win-scopes-prefs-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var path = Path.Combine(root, "scopes-preferences.json");
            var store = new ScopesPreferenceStore(path);

            var initial = store.Read();
            Assert.False(initial.IsPanelExpanded);
            Assert.Equal(ScopeComparisonSide.After, initial.ComparisonSide);

            var saved = new ScopeCardPreferences()
                .WithPanelExpanded(true)
                .WithComparisonSide(ScopeComparisonSide.Before)
                .MoveCard(ScopeCardKind.Vectorscope, -2)
                .ToggleCardCollapsed(ScopeCardKind.LumaWaveform);
            store.Save(saved);

            var reloaded = new ScopesPreferenceStore(path).Read();
            Assert.True(reloaded.IsPanelExpanded);
            Assert.Equal(ScopeComparisonSide.Before, reloaded.ComparisonSide);
            Assert.Equal(
                [ScopeCardKind.Vectorscope, ScopeCardKind.LumaWaveform, ScopeCardKind.RgbParade],
                reloaded.Order);
            Assert.Single(reloaded.CollapsedCards);
            Assert.Contains(ScopeCardKind.LumaWaveform, reloaded.CollapsedCards);

            File.WriteAllText(path, "{bad json");
            var fallback = store.Read();
            Assert.False(fallback.IsPanelExpanded);
            Assert.Equal(ScopeCardPreferences.DefaultOrder, fallback.Order);
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void ScopesTraceRendererHandlesEmptyAndOversizedSnapshotsWithoutNativeCall()
    {
        var empty = ScopesTraceRenderer.RenderAll(new ScopesSnapshot());
        Assert.Null(empty.LumaWaveform);
        Assert.Null(empty.RgbParade);
        Assert.Null(empty.Vectorscope);

        var oversized = new ScopesSnapshot
        {
            WaveformCols = 513,
            WaveformRows = 4,
            LumaWaveform = new float[513 * 4],
            ParadeCols = 4,
            ParadeRows = 513,
            ParadeR = new float[513 * 4],
            ParadeG = new float[513 * 4],
            ParadeB = new float[513 * 4],
            VectorscopeSize = 513,
            Vectorscope = new float[513 * 513],
        };
        var rendered = ScopesTraceRenderer.RenderAll(oversized);
        Assert.Null(rendered.LumaWaveform);
        Assert.Null(rendered.RgbParade);
        Assert.Null(rendered.Vectorscope);
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void ScopesNativeComputeAndProjectRgbParity()
    {
        const int w = 64, h = 64, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var y = 0; y < h; y++)
        {
            for (var x = 0; x < w; x++)
            {
                var off = y * stride + x * 4;
                if (x < w / 2)
                {
                    pixels[off] = 110;
                    pixels[off + 1] = 50;
                    pixels[off + 2] = 30;
                    pixels[off + 3] = 255;
                }
                else
                {
                    pixels[off] = 122;
                    pixels[off + 1] = 158;
                    pixels[off + 2] = 214;
                    pixels[off + 3] = 255;
                }
            }
        }

        var liftedCurve = new ToneCurveSettings(
            ToneCurveMode.Custom,
            [new(0, 0), new(0.25, 0.36), new(0.5, 0.65), new(0.75, 0.86), new(1, 1)]);

        var snapshot = ScopesNative.ComputeScopes(
            pixels,
            w,
            h,
            stride,
            Native.PixelFormatBgra8,
            new ScopesComputeOptions
            {
                IncludeLumaWaveform = true,
                IncludeRgbParade = true,
                IncludeVectorscope = true,
                IncludeWaveformStats = true,
                WaveformCols = 128,
                WaveformRows = 96,
                ParadeCols = 96,
                ParadeRows = 96,
                VectorscopeSize = 128,
                ToneCurveSampleMode = Native.ScopeToneCurveSampleMode.IsOutput,
                ToneCurve = liftedCurve,
                Anchors =
                [
                    ScopeProbeQuery.FromInspection(0.25, 0.5, radiusPx: 2),
                    ScopeProbeQuery.FromInspection(0.75, 0.5, radiusPx: 2),
                ],
                LiveProbe = ScopeProbeQuery.FromInspection(0.75, 0.5, radiusPx: 2),
            });

        Assert.True(snapshot.SampledPixels > 0);
        Assert.Equal(128, snapshot.WaveformCols);
        Assert.Equal(96, snapshot.WaveformRows);
        Assert.Equal(128, snapshot.WaveformColStats.Length);
        foreach (var col in snapshot.WaveformColStats)
        {
            Assert.True(col.MinLuma <= col.P10Luma + 1e-4f);
            Assert.True(col.P10Luma <= col.P50Luma + 1e-4f);
            Assert.True(col.P50Luma <= col.P90Luma + 1e-4f);
            Assert.True(col.P90Luma <= col.MaxLuma + 1e-4f);
        }

        Assert.Equal(6, snapshot.VectorscopeTargets.Length);
        Assert.Equal(["R", "Yl", "G", "Cy", "B", "Mg"], snapshot.VectorscopeTargets.Select(t => t.Label).ToArray());
        Assert.True(snapshot.SkinLine.End.X < snapshot.SkinLine.Start.X);
        Assert.True(snapshot.SkinLine.End.Y < snapshot.SkinLine.Start.Y);

        Assert.Equal(2, snapshot.Anchors.Count);
        var coolAnchor = snapshot.Anchors[0]!;
        var skinAnchor = snapshot.Anchors[1]!;
        Assert.InRange(coolAnchor.R, 30f / 255f - 0.02f, 30f / 255f + 0.02f);
        Assert.InRange(skinAnchor.R, 214f / 255f - 0.02f, 214f / 255f + 0.02f);
        var skinMasterPoint = skinAnchor.ToneCurvePointFor(ToneCurveChannel.Rgb);
        Assert.InRange(skinMasterPoint.Y, skinAnchor.Luma - 0.02f, skinAnchor.Luma + 0.02f);
        Assert.True(skinMasterPoint.X < skinMasterPoint.Y);

        Assert.NotNull(snapshot.LiveProbe);
        Assert.InRange(snapshot.LiveProbe!.VectorscopeX, 0f, 1f);
        Assert.InRange(snapshot.LiveProbe.VectorscopeY, 0f, 1f);

        var projected = ScopesNative.ProjectRgb(
            0.7f,
            0.55f,
            0.4f,
            0.5f,
            liftedCurve,
            Native.ScopeToneCurveSampleMode.IsOutput);
        Assert.NotNull(projected);
        var projectedPt = projected!.ToneCurvePointFor(ToneCurveChannel.Rgb);
        Assert.True(projectedPt.X < projectedPt.Y);

        var traceImages = ScopesTraceRenderer.RenderAll(snapshot);
        Assert.NotNull(traceImages.LumaWaveform);
        Assert.NotNull(traceImages.RgbParade);
        Assert.NotNull(traceImages.Vectorscope);

        var expectedWf = ScopesNative.RenderTrace(
            Native.ScopeTraceKind.LumaWaveform,
            Native.ScopeTracePixelFormat.Pbgra8,
            snapshot.WaveformCols,
            snapshot.WaveformRows,
            snapshot.LumaWaveform);
        var actualWf = new byte[expectedWf.Length];
        traceImages.LumaWaveform!.CopyPixels(actualWf, snapshot.WaveformCols * 4, 0);
        Assert.Equal(expectedWf, actualWf);
        Assert.Contains(actualWf, b => b > 0);

        var expectedParade = ScopesNative.RenderTrace(
            Native.ScopeTraceKind.RgbParade,
            Native.ScopeTracePixelFormat.Pbgra8,
            snapshot.ParadeCols,
            snapshot.ParadeRows,
            snapshot.ParadeR,
            snapshot.ParadeG,
            snapshot.ParadeB);
        var actualParade = new byte[expectedParade.Length];
        traceImages.RgbParade!.CopyPixels(actualParade, snapshot.ParadeCols * 3 * 4, 0);
        Assert.Equal(expectedParade, actualParade);
        Assert.Contains(actualParade, b => b > 0);

        var expectedVec = ScopesNative.RenderTrace(
            Native.ScopeTraceKind.Vectorscope,
            Native.ScopeTracePixelFormat.Pbgra8,
            snapshot.VectorscopeSize,
            snapshot.VectorscopeSize,
            snapshot.Vectorscope);
        var actualVec = new byte[expectedVec.Length];
        traceImages.Vectorscope!.CopyPixels(actualVec, snapshot.VectorscopeSize * 4, 0);
        Assert.Equal(expectedVec, actualVec);
        Assert.Contains(actualVec, b => b > 0);

        var vecRgba = ScopesNative.RenderTrace(
            Native.ScopeTraceKind.Vectorscope,
            Native.ScopeTracePixelFormat.Rgba8,
            snapshot.VectorscopeSize,
            snapshot.VectorscopeSize,
            snapshot.Vectorscope);
        Assert.Equal(expectedVec.Length, vecRgba.Length);
        for (var off = 0; off < vecRgba.Length; off += 4)
        {
            var r = vecRgba[off];
            var g = vecRgba[off + 1];
            var b = vecRgba[off + 2];
            var a = vecRgba[off + 3];
            Assert.Equal((byte)((b * a + 127) / 255), expectedVec[off]);
            Assert.Equal((byte)((g * a + 127) / 255), expectedVec[off + 1]);
            Assert.Equal((byte)((r * a + 127) / 255), expectedVec[off + 2]);
            Assert.Equal(a, expectedVec[off + 3]);
        }
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void ScopesCoordinatorCoalescesCancelsAndPurgesBufferCache() =>
        WpfTestHost.Run(() =>
        {
            var firstEntered = new ManualResetEventSlim(false);
            var releaseFirst = new ManualResetEventSlim(false);
            var observedInvocations = 0;

            var coordinator = new ScopesCoordinator((_, w, h, _, _, opts) =>
            {
                var callIndex = Interlocked.Increment(ref observedInvocations);
                if (callIndex == 1)
                {
                    firstEntered.Set();
                    releaseFirst.Wait(TimeSpan.FromSeconds(5));
                }
                return new ScopesSnapshot
                {
                    SampledWidth = (uint)w,
                    SampledHeight = (uint)h,
                    SampledPixels = (ulong)(w * h),
                    Anchors = opts.Anchors.Select((a, idx) => new ScopeProbeLocus
                    {
                        Id = $"anchor-{idx}",
                        NormX = a.NormX,
                        NormY = a.NormY,
                        R = 0.5f,
                        G = 0.5f,
                        B = 0.5f,
                        Luma = 0.5f,
                        Cb = 0f,
                        Cr = 0f,
                        WaveformX = (float)a.NormX,
                        WaveformY = 0.5f,
                        ParadeX = (float)a.NormX,
                        ParadeR = 0.5f,
                        ParadeG = 0.5f,
                        ParadeB = 0.5f,
                        VectorscopeX = 0.5f,
                        VectorscopeY = 0.5f,
                        ToneCurvePoints = [new(0.5f, 0.5f), new(0.5f, 0.5f), new(0.5f, 0.5f), new(0.5f, 0.5f)],
                    }).ToArray(),
                };
            });

            BitmapSource MakeBmp(byte level)
            {
                var bmp = BitmapSource.Create(8, 8, 96, 96, PixelFormats.Pbgra32, null, Enumerable.Repeat(level, 8 * 8 * 4).ToArray(), 8 * 4);
                bmp.Freeze();
                return bmp;
            }

            var img1 = MakeBmp(40);
            var img2 = MakeBmp(120);
            var img3 = MakeBmp(220);

            var delivered = new List<int>();
            coordinator.Schedule(
                img1,
                new ScopesComputeOptions { IncludeLumaWaveform = false, IncludeRgbParade = false, IncludeVectorscope = false, Anchors = [ScopeProbeQuery.FromInspection(0.1, 0.1)] },
                res => delivered.Add(res.Snapshot.Anchors.Count),
                callbackDispatcher: Dispatcher.CurrentDispatcher);

            Assert.True(firstEntered.Wait(TimeSpan.FromSeconds(5)));

            coordinator.Schedule(
                img2,
                new ScopesComputeOptions { IncludeLumaWaveform = false, IncludeRgbParade = false, IncludeVectorscope = false, Anchors = [ScopeProbeQuery.FromInspection(0.1, 0.1), ScopeProbeQuery.FromInspection(0.2, 0.2)] },
                res => delivered.Add(res.Snapshot.Anchors.Count),
                callbackDispatcher: Dispatcher.CurrentDispatcher);

            coordinator.Schedule(
                img3,
                new ScopesComputeOptions { IncludeLumaWaveform = false, IncludeRgbParade = false, IncludeVectorscope = false, Anchors = [ScopeProbeQuery.FromInspection(0.1, 0.1), ScopeProbeQuery.FromInspection(0.2, 0.2), ScopeProbeQuery.FromInspection(0.3, 0.3)] },
                res => delivered.Add(res.Snapshot.Anchors.Count),
                callbackDispatcher: Dispatcher.CurrentDispatcher);

            releaseFirst.Set();
            WpfTestHost.PumpUntil(() => delivered.Count >= 1);
            PumpFor(TimeSpan.FromMilliseconds(120));

            Assert.Equal([3], delivered);
            Assert.InRange(coordinator.CachedImageCountForTests, 1, ScopesCoordinator.MaxCachedImages);

            coordinator.CancelAll(purgeCaches: true);
            Assert.Equal(0, coordinator.CachedImageCountForTests);
        });

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void ScopesCoordinatorRunsSourceProviderOffUiThreadAndCachesByKey() =>
        WpfTestHost.Run(() =>
        {
            var uiThreadId = Environment.CurrentManagedThreadId;
            var providerCalls = 0;
            var providerThreadId = uiThreadId;
            var bmp = BitmapSource.Create(8, 8, 96, 96, PixelFormats.Pbgra32, null, Enumerable.Repeat((byte)140, 8 * 8 * 4).ToArray(), 8 * 4);
            bmp.Freeze();

            var coordinator = new ScopesCoordinator((_, w, h, _, _, opts) => new ScopesSnapshot
            {
                SampledWidth = (uint)w,
                SampledHeight = (uint)h,
                SampledPixels = (ulong)(w * h),
                Anchors = opts.Anchors.Select((a, idx) => new ScopeProbeLocus
                {
                    Id = $"anchor-{idx}",
                    NormX = a.NormX,
                    NormY = a.NormY,
                    R = 0.5f,
                    G = 0.5f,
                    B = 0.5f,
                    Luma = 0.5f,
                    Cb = 0f,
                    Cr = 0f,
                    WaveformX = (float)a.NormX,
                    WaveformY = 0.5f,
                    ParadeX = (float)a.NormX,
                    ParadeR = 0.5f,
                    ParadeG = 0.5f,
                    ParadeB = 0.5f,
                    VectorscopeX = 0.5f,
                    VectorscopeY = 0.5f,
                    ToneCurvePoints = [new(0.5f, 0.5f), new(0.5f, 0.5f), new(0.5f, 0.5f), new(0.5f, 0.5f)],
                }).ToArray(),
            });

            var frameKey = new object();
            var delivered = new List<int>();
            coordinator.Schedule(
                frameKey,
                () =>
                {
                    Interlocked.Increment(ref providerCalls);
                    Volatile.Write(ref providerThreadId, Environment.CurrentManagedThreadId);
                    return bmp;
                },
                new ScopesComputeOptions { IncludeLumaWaveform = false, IncludeRgbParade = false, IncludeVectorscope = false, Anchors = [ScopeProbeQuery.FromInspection(0.2, 0.2)] },
                res => delivered.Add(res.Snapshot.Anchors.Count),
                callbackDispatcher: Dispatcher.CurrentDispatcher);

            WpfTestHost.PumpUntil(() => delivered.Count >= 1);
            Assert.Equal(1, Volatile.Read(ref providerCalls));
            Assert.NotEqual(uiThreadId, Volatile.Read(ref providerThreadId));

            coordinator.Schedule(
                frameKey,
                () =>
                {
                    Interlocked.Increment(ref providerCalls);
                    return bmp;
                },
                new ScopesComputeOptions { IncludeLumaWaveform = false, IncludeRgbParade = false, IncludeVectorscope = false, Anchors = [ScopeProbeQuery.FromInspection(0.2, 0.2), ScopeProbeQuery.FromInspection(0.4, 0.4)] },
                res => delivered.Add(res.Snapshot.Anchors.Count),
                callbackDispatcher: Dispatcher.CurrentDispatcher);

            WpfTestHost.PumpUntil(() => delivered.Count >= 2);
            Assert.Equal(1, Volatile.Read(ref providerCalls));
            Assert.Equal([1, 2], delivered);
        });

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void ToneCurveCanvasRendersScopeLociAndClearsSafely() =>
        WpfTestHost.Run(() =>
        {
            var canvas = new ToneCurveCanvas { Width = 232, Height = 164 };
            var curve = new ToneCurveSettings(
                ToneCurveMode.Custom,
                [new(0, 0), new(0.35, 0.45), new(0.7, 0.8), new(1, 1)]);
            canvas.Refresh(curve, "sample", 1, ToneCurveChannel.Rgb, nextShowSplitMarkers: false);

            var probe1 = new ScopeProbeLocus
            {
                Id = "a1",
                NormX = 0.25,
                NormY = 0.4,
                R = 0.35f,
                G = 0.35f,
                B = 0.35f,
                Luma = 0.35f,
                Cb = 0f,
                Cr = 0f,
                WaveformX = 0.25f,
                WaveformY = 0.45f,
                ParadeX = 0.25f,
                ParadeR = 0.45f,
                ParadeG = 0.45f,
                ParadeB = 0.45f,
                VectorscopeX = 0.5f,
                VectorscopeY = 0.5f,
                ToneCurvePoints = [new(0.35f, 0.45f), new(0.35f, 0.45f), new(0.35f, 0.45f), new(0.35f, 0.45f)],
            };
            var liveProbe = probe1 with
            {
                Id = "live",
                ToneCurvePoints = [new(0.7f, 0.8f), new(0.7f, 0.8f), new(0.7f, 0.8f), new(0.7f, 0.8f)],
            };

            canvas.SetScopeLoci(
            [
                new ToneCurveScopeLocus("a1", IsLive: false, IsSelected: true, AnchorNumber: 1, Probe: probe1),
                new ToneCurveScopeLocus("live", IsLive: true, IsSelected: false, AnchorNumber: null, Probe: liveProbe),
            ]);
            Assert.Equal(2, canvas.ScopeLociForTests.Count);

            canvas.Measure(new Size(232, 164));
            canvas.Arrange(new Rect(0, 0, 232, 164));
            canvas.UpdateLayout();
            var bmp = new RenderTargetBitmap(232, 164, 96, 96, PixelFormats.Pbgra32);
            bmp.Render(canvas);
            var bytes = new byte[232 * 164 * 4];
            bmp.CopyPixels(bytes, 232 * 4, 0);
            Assert.Contains(bytes, b => b > 100);

            canvas.SetScopeLoci([]);
            Assert.Empty(canvas.ScopeLociForTests);
        });

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void MainWindowScopesWorkflowAnchorsToneCurveABSideAndScreenshots() =>
        WpfTestHost.Run(() =>
        {
            var output = Path.Combine(Path.GetTempPath(), "rawlab-win-scopes-e2e-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(output);
            var window = TestWindowState.CreateIsolatedWindow(
                output,
                editDirectory: Path.Combine(output, "edits"),
                width: 1440,
                height: 920);
            try
            {
                var photoA = CreateColorScopesTestPng(Path.Combine(output, "photoA.png"));
                var photoB = CreateColorScopesTestPng(Path.Combine(output, "photoB.png"), warmShift: true);

                window.Show();
                WpfTestHost.ArrangeLayout(window, new Size(1440, 920));

                window.OpenFile(photoA);
                WpfTestHost.PumpUntil(() => window.ExportPng.IsEnabled);

                window.SelectGroupForTests(EditorAdjustmentGroup.Light);
                window.SelectToolForTests(EditorAdjustmentTool.ToneCurve);
                var liftedCurve = new ToneCurveSettings(
                    ToneCurveMode.Custom,
                    [new(0, 0), new(0.25, 0.36), new(0.5, 0.65), new(0.75, 0.87), new(1, 1)]);
                window.Settings.EditingCurve = liftedCurve;
                window.RefreshControlsForTests();
                window.ScheduleForTests();
                WpfTestHost.PumpUntil(() => window.ExportPng.IsEnabled);

                window.SetScopesPanelExpandedForTests(true);
                Assert.True(window.ScopesPreferencesForTests.IsPanelExpanded);

                window.PinInspectionAnchorForTests(0.18, 0.35);
                window.PinInspectionAnchorForTests(0.42, 0.30);
                window.PinInspectionAnchorForTests(0.68, 0.62);
                window.PinInspectionAnchorForTests(0.84, 0.25);
                window.PinInspectionAnchorForTests(0.50, 0.50);
                Assert.Equal(4, window.InspectionState.Anchors.Count);

                window.UpdateInspectionHoverForTests(new Point(0.55, 0.50));
                WpfTestHost.PumpUntil(() => window.ScopesSnapshotForTests is { LiveProbe: not null } &&
                                            window.ScopesSnapshotForTests.Anchors.Count == 4 &&
                                            window.ToneCurveScopeLociForTests.Count == 5);

                window.HandleInspectionAnchorCanvasTapForTests(2, altPressed: false);
                var selectedLocus = window.ToneCurveScopeLociForTests.Single(l => l.AnchorNumber == 2);
                Assert.True(selectedLocus.IsSelected);
                Assert.Equal(5, window.CurveEditor.ScopeLociForTests.Count);
                var afterLuma2 = window.ScopesSnapshotForTests!.Anchors[1]!.Luma;

                window.UpdateLayout();
                PumpFor(TimeSpan.FromMilliseconds(80));
                SaveScreenshot(window, "scopes-after-anchors-tonecurve.png", output, alsoSaveInspector: "inspector-after.png");
                window.ScopesPanelForTests.Measure(new Size(320, 900));
                window.ScopesPanelForTests.Arrange(new Rect(0, 0, 320, window.ScopesPanelForTests.DesiredSize.Height));
                window.ScopesPanelForTests.UpdateLayout();
                SaveElementScreenshot(window.ScopesPanelForTests, "scopes-panel-after.png", output);
                SaveElementScreenshot(window.CurveEditor, "tone-curve-synced.png", output);

                var editRecipeBeforeToggle = CanonicalEditRecipe.Encode(window.Settings, isRaster: true);
                Assert.False(window.ViewState.Enabled);
                window.SetScopesComparisonSideForTests(ScopeComparisonSide.Before);
                Assert.Equal(ScopeComparisonSide.Before, window.ScopesPreferencesForTests.ComparisonSide);
                WpfTestHost.PumpUntil(() => window.ReferenceCurrentForTests &&
                                            window.ScopesSnapshotForTests is { Anchors.Count: 4 } snap &&
                                            snap.Anchors[1] != null &&
                                            snap.Anchors[1]!.Luma < afterLuma2 - 0.03f);
                Assert.Equal(editRecipeBeforeToggle, CanonicalEditRecipe.Encode(window.Settings, isRaster: true));
                Assert.False(window.ViewState.Enabled);

                window.MoveScopeCardForTests(ScopeCardKind.Vectorscope, -2);
                window.ToggleScopeCardCollapsedForTests(ScopeCardKind.LumaWaveform);
                Assert.Equal(
                    [ScopeCardKind.Vectorscope, ScopeCardKind.LumaWaveform, ScopeCardKind.RgbParade],
                    window.ScopesPreferencesForTests.Order);
                Assert.Equal(
                    window.ScopesPreferencesForTests.Order,
                    window.ScopesPanelForTests.RenderedCardOrderForTests);
                Assert.Equal(Visibility.Collapsed, window.ScopesPanelForTests.CardBodyForTests(ScopeCardKind.LumaWaveform).Visibility);

                var persisted = window.ScopesPreferenceStoreInstance.Read();
                Assert.Equal(ScopeComparisonSide.Before, persisted.ComparisonSide);
                Assert.Equal(window.ScopesPreferencesForTests.Order, persisted.Order);
                Assert.Contains(ScopeCardKind.LumaWaveform, persisted.CollapsedCards);

                window.UpdateLayout();
                PumpFor(TimeSpan.FromMilliseconds(80));
                SaveScreenshot(window, "scopes-before-reordered-collapsed.png", output);
                SaveElementScreenshot(window.ScopesPanelForTests, "scopes-panel-before-reordered.png", output);

                window.SetScopesComparisonSideForTests(ScopeComparisonSide.After);
                WpfTestHost.PumpUntil(() => window.ScopesSnapshotForTests != null);
                window.SetScopesPanelExpandedForTests(false);
                WpfTestHost.PumpUntil(() => window.ScopesSnapshotForTests is { WaveformCols: 0, ParadeCols: 0, VectorscopeSize: 0 } &&
                                            window.ToneCurveScopeLociForTests.Count == 5);

                window.UpdateInspectionHoverForTests(null);
                Assert.DoesNotContain(window.ToneCurveScopeLociForTests, l => l.IsLive);
                Assert.DoesNotContain(window.CurveEditor.ScopeLociForTests, l => l.IsLive);
                Assert.Equal(4, window.ToneCurveScopeLociForTests.Count);

                window.SelectToolForTests(EditorAdjustmentTool.Exposure);
                Assert.Empty(window.ToneCurveScopeLociForTests);
                Assert.Empty(window.CurveEditor.ScopeLociForTests);
                Assert.Null(window.ScopesSnapshotForTests);

                window.SetScopesPanelExpandedForTests(true);
                WpfTestHost.PumpUntil(() => window.ScopesSnapshotForTests != null && window.ScopesCachedImageCountForTests > 0);
                window.HandleInspectionAnchorCanvasTapForTests(1, altPressed: true);
                Assert.Equal(3, window.InspectionState.Anchors.Count);

                window.ReclaimPreviewCaches();
                Assert.Equal(0, window.ScopesCachedImageCountForTests);
                Assert.Null(window.ScopesSnapshotForTests);

                window.OpenFile(photoB);
                WpfTestHost.PumpUntil(() => window.ExportPng.IsEnabled);
                Assert.Empty(window.InspectionState.Anchors);
            }
            finally
            {
                window.UpdateQuitApproved = true;
                window.Close();
                WpfTestHost.PumpUntil(() => window.CloseFinished);
                window.EditStoreInstance?.Dispose();
                try { if (Directory.Exists(output)) Directory.Delete(output, recursive: true); } catch { }
            }
        });

    private static string CreateColorScopesTestPng(string path, bool warmShift = false)
    {
        const int w = 480, h = 320, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var y = 0; y < h; y++)
        {
            var v = (double)y / (h - 1);
            for (var x = 0; x < w; x++)
            {
                var u = (double)x / (w - 1);
                double r, g, b;
                if (u < 0.25)
                {
                    r = 45 + 90 * (1 - v);
                    g = 95 + 100 * (1 - v);
                    b = 175 + 75 * (1 - v);
                }
                else if (u < 0.50)
                {
                    var l = 25 + 210 * (1 - v);
                    r = g = b = l;
                }
                else if (u < 0.75)
                {
                    r = 212 - 48 * v;
                    g = 158 - 42 * v;
                    b = 124 - 36 * v;
                }
                else
                {
                    if (v < 0.33) { r = 215; g = 65; b = 62; }
                    else if (v < 0.66) { r = 72; g = 198; b = 96; }
                    else { r = 196; g = 172; b = 58; }
                }
                if (warmShift)
                {
                    r = Math.Min(255, r + 15);
                    b = Math.Max(0, b - 15);
                }
                var off = y * stride + x * 4;
                pixels[off] = (byte)Math.Clamp(b, 0, 255);
                pixels[off + 1] = (byte)Math.Clamp(g, 0, 255);
                pixels[off + 2] = (byte)Math.Clamp(r, 0, 255);
                pixels[off + 3] = 255;
            }
        }
        var bmp = BitmapSource.Create(w, h, 96, 96, PixelFormats.Pbgra32, null, pixels, stride);
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        return path;
    }

    private static void SaveScreenshot(MainWindow window, string fileName, string fallbackDir, string? alsoSaveInspector = null)
    {
        if (window.Content is not FrameworkElement content) return;
        var resultsRoot = Environment.GetEnvironmentVariable("RAWLAB_TEST_RESULTS");
        var dir = Path.Combine(string.IsNullOrWhiteSpace(resultsRoot) ? fallbackDir : resultsRoot, "ui-review-W3-1");
        Directory.CreateDirectory(dir);
        const int w = 1440;
        const int h = 920;
        var prevW = content.Width;
        var prevH = content.Height;
        Grid? host = null;
        try
        {
            content.ClearValue(FrameworkElement.WidthProperty);
            content.ClearValue(FrameworkElement.HeightProperty);
            content.Width = w;
            content.Height = h;
            host = new Grid { Width = w, Height = h, Background = window.Background };
            window.Content = null;
            window.UpdateLayout();
            host.Children.Add(content);
            TextElement.SetFontSize(content, window.FontSize);
            TextElement.SetFontFamily(content, window.FontFamily);
            host.Measure(new Size(w, h));
            host.Arrange(new Rect(0, 0, w, h));
            host.UpdateLayout();
            window.UpdateLayout();
            host.UpdateLayout();

            if (window.ScopesPreferencesForTests.IsPanelExpanded && window.ScopesPreferencesForTests.CollapsedCards.Count == 0)
            {
                var scroller = window.DiagnosticsScrollerForTests;
                foreach (FrameworkElement plot in new FrameworkElement[]
                         {
                             window.ScopesPanelForTests.WaveformPlotForTests,
                             window.ScopesPanelForTests.ParadePlotForTests,
                             window.ScopesPanelForTests.VectorscopePlotForTests,
                         })
                {
                    Assert.Equal(Visibility.Visible, plot.Visibility);
                    Assert.True(plot.ActualHeight >= 60, $"Plot height too small: {plot.ActualHeight}");
                    var bounds = plot.TransformToAncestor(scroller).TransformBounds(new Rect(0, 0, plot.ActualWidth, plot.ActualHeight));
                    Assert.True(bounds.Top >= -0.5, $"Scope plot {plot.Name} clipped at top: {bounds.Top}");
                    Assert.True(bounds.Bottom <= scroller.ViewportHeight + 1.0,
                        $"Scope plot clipped at bottom: bottom={bounds.Bottom:F1}, viewport={scroller.ViewportHeight:F1}");
                }
            }

            if (!string.IsNullOrWhiteSpace(alsoSaveInspector))
            {
                SaveElementScreenshot(window.AdjustmentPanel, alsoSaveInspector, fallbackDir);
            }
            var rtb = new RenderTargetBitmap(w, h, 96, 96, PixelFormats.Pbgra32);
            rtb.Render(host);
            WritePng(rtb, Path.Combine(dir, fileName));
        }
        finally
        {
            host?.Children.Remove(content);
            content.Width = prevW;
            content.Height = prevH;
            if (!ReferenceEquals(window.Content, content))
            {
                window.Content = content;
            }
            window.UpdateLayout();
        }
    }

    private static void SaveElementScreenshot(FrameworkElement element, string fileName, string fallbackDir)
    {
        var resultsRoot = Environment.GetEnvironmentVariable("RAWLAB_TEST_RESULTS");
        var dir = Path.Combine(string.IsNullOrWhiteSpace(resultsRoot) ? fallbackDir : resultsRoot, "ui-review-W3-1");
        Directory.CreateDirectory(dir);
        var w = Math.Max(1, (int)Math.Ceiling(element.ActualWidth));
        var h = Math.Max(1, (int)Math.Ceiling(element.ActualHeight));
        if (w <= 1 || h <= 1) return;
        var rtb = new RenderTargetBitmap(w, h, 96, 96, PixelFormats.Pbgra32);
        var bg = element.TryFindResource("Surface") as Brush ?? new SolidColorBrush(Color.FromRgb(39, 39, 41));
        var dv = new DrawingVisual();
        using (var dc = dv.RenderOpen())
        {
            dc.DrawRectangle(bg, null, new Rect(0, 0, w, h));
            dc.DrawRectangle(new VisualBrush(element), null, new Rect(0, 0, w, h));
        }
        rtb.Render(dv);
        WritePng(rtb, Path.Combine(dir, fileName));
    }

    private static void WritePng(BitmapSource bitmap, string path)
    {
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bitmap));
        using var fs = File.Create(path);
        enc.Save(fs);
    }

    private static void PumpFor(TimeSpan duration)
    {
        var deadline = DateTime.UtcNow + duration;
        while (DateTime.UtcNow < deadline)
        {
            var frame = new DispatcherFrame();
            Dispatcher.CurrentDispatcher.BeginInvoke(DispatcherPriority.Background, new Action(() => frame.Continue = false));
            Dispatcher.PushFrame(frame);
            Thread.Sleep(15);
        }
    }
}
