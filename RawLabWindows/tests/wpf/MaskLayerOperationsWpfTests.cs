using System.Diagnostics;
using System.IO.Compression;
using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows.Agent;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class MaskLayerOperationsWpfTests
{
    private sealed class Editor : IDisposable
    {
        private readonly string root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-mask-layers-" + Guid.NewGuid().ToString("N"));
        internal readonly MainWindow Window;
        internal readonly List<TaskCompletionSource<SubjectMaskDetection>> Detections = [];

        internal Editor(bool useNativeRender = true, int width = 1200, int height = 800)
        {
            Directory.CreateDirectory(root);
            Window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: width, height: height);
            Window.GpuMode.SelectedIndex = 0; // CPU，虚拟机无显卡也能稳定跑真实原生渲染。
            WriteGradientPng(Photo("a.png"), redBias: 180, blueBias: 90);
            WriteGradientPng(Photo("b.png"), redBias: 70, blueBias: 190);
            if (!useNativeRender)
            {
                var bmp = CreateGradientBitmap(160, 120, 180, 90);
                var rendered = new RenderedImage(bmp, null, new uint[768], 0, 0, 0, null, 0, NativeWidth: 160, NativeHeight: 120);
                Window.RenderPreviewHook = (_, _, _, _, _, _, _) => new PreviewFrame(rendered, rendered);
            }
            Window.DetectSubjectHook = (_, _, _) =>
            {
                var tcs = new TaskCompletionSource<SubjectMaskDetection>();
                Detections.Add(tcs);
                return tcs.Task;
            };
            Window.Show();
            Open("a.png");
        }

        internal string Photo(string name) => Path.Combine(root, name);
        internal string OutFile(string name) => Path.Combine(root, name);

        internal void Open(string name)
        {
            Window.OpenFile(Photo(name));
            Settle();
        }

        internal void Settle(int timeoutMs = 10000)
        {
            var clock = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() =>
                (Window.ExactReady && !Window.SchedulerBusy && !Window.PreviewResizeTimer.IsEnabled) ||
                clock.ElapsedMilliseconds > timeoutMs);
            Assert.True(Window.ExactReady && !Window.SchedulerBusy, "Preview failed to settle.");
        }

        internal void CompleteDetection(LocalMaskRasterParams? raster = null) =>
            Detections[^1].SetResult(new(SubjectMaskOutcome.Ok, Raster: raster ?? LeftHalfRaster));

        public void Dispose()
        {
            Window.UpdateQuitApproved = true;
            Window.Close();
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    private static void PumpUntilOrFail(Func<bool> condition, string message, int timeoutMs = 10000)
    {
        var clock = Stopwatch.StartNew();
        WpfTestHost.PumpUntil(() => condition() || clock.ElapsedMilliseconds > timeoutMs);
        Assert.True(condition(), message);
    }

    private static void PumpTask(Task task, int timeoutMs = 15000)
    {
        PumpUntilOrFail(() => task.IsCompleted, "Async task timed out on WPF thread.", timeoutMs);
        task.GetAwaiter().GetResult();
    }

    private static T PumpTask<T>(Task<T> task, int timeoutMs = 15000)
    {
        PumpUntilOrFail(() => task.IsCompleted, "Async task timed out on WPF thread.", timeoutMs);
        return task.GetAwaiter().GetResult();
    }

    /// <summary>左半 255、右半 0 的合法 zlib-r8 栅格蒙版。</summary>
    private static readonly LocalMaskRasterParams LeftHalfRaster = CreateHalfMaskRaster(16, 12);

    private static LocalMaskRasterParams CreateHalfMaskRaster(int width, int height)
    {
        var raw = new byte[width * height];
        for (var y = 0; y < height; y++)
            for (var x = 0; x < width / 2; x++)
                raw[y * width + x] = 255;
        using var ms = new MemoryStream();
        using (var zlib = new ZLibStream(ms, CompressionLevel.Optimal, leaveOpen: true))
            zlib.Write(raw, 0, raw.Length);
        return new LocalMaskRasterParams(width, height, Convert.ToBase64String(ms.ToArray()), "test/subject/1");
    }

    private static BitmapSource CreateGradientBitmap(int width, int height, byte redBias, byte blueBias)
    {
        var pixels = new byte[width * height * 4];
        for (var y = 0; y < height; y++)
        {
            for (var x = 0; x < width; x++)
            {
                var off = (y * width + x) * 4;
                pixels[off] = (byte)Math.Clamp(blueBias + x * 40 / width, 20, 230);
                pixels[off + 1] = (byte)Math.Clamp(100 + y * 80 / height, 20, 230);
                pixels[off + 2] = (byte)Math.Clamp(redBias - x * 60 / width, 20, 230);
                pixels[off + 3] = 255;
            }
        }
        var bmp = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, pixels, width * 4);
        bmp.Freeze();
        return bmp;
    }

    private static void WriteGradientPng(string path, byte redBias, byte blueBias)
    {
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(CreateGradientBitmap(160, 120, redBias, blueBias)));
        using var fs = File.Create(path);
        enc.Save(fs);
    }

    private static byte[] ExtractPixels(BitmapSource bmp)
    {
        var (bgra, _, _, _) = RenderEngine.ExtractBGRA8Preview(bmp);
        return bgra;
    }

    private static byte[] RenderNativeReferencePixels(MainWindow window, string file, Adjustments settings, int edge)
    {
        using var engine = new RenderEngine(gpuMode: 0, appPaths: window.Paths);
        var rendered = engine.Render(file, settings, lut: null, edge: edge, interactive: false, output: null, statistics: false, clipping: false, allowSurface: false);
        Assert.NotNull(rendered?.Image);
        return ExtractPixels(rendered!.Image);
    }

    private static T Find<T>(DependencyObject root, string automationId) where T : FrameworkElement =>
        WpfTestHost.Descendants<T>(root).Single(e => AutomationProperties.GetAutomationId(e) == automationId);

    [StaFact]
    [Trait("Category", "Native")]
    [Trait("Suite", "editing")]
    public void SelectBackgroundCreatesInvertedLayerAndSupportsPaintOverlayFeatherOutdatedAndExport() => WpfTestHost.Run(() =>
    {
        Assert.True(Native.IsNativeLibraryAvailable());
        using var editor = new Editor(useNativeRender: true);
        var window = editor.Window;
        window.SelectLocalCategory();
        editor.Settle();

        // 先做一次普通曝光修改，验证“选择背景”自成一步撤销。
        window.Settings.Set(Parameter.Exposure, 0.3);
        window.MarkEditedForTests();
        PumpUntilOrFail(() => !window.EditDirty && !window.HasPendingBackgroundSave, "Initial edit save timed out.");

        WpfTestHost.Click(Find<Button>(window.MaskEditor, "mask.subject.select"));
        editor.CompleteDetection();
        PumpUntilOrFail(() => window.Settings.LocalMasks.Layers.Count == 1, "Subject layer was not added.");
        var subjectLayer = window.Settings.LocalMasks.Layers[0];

        WpfTestHost.Click(Find<Button>(window.MaskEditor, "mask.subject.background"));
        editor.CompleteDetection();
        PumpUntilOrFail(() => window.Settings.LocalMasks.Layers.Count == 2, "Background layer was not added.");
        var bgLayer = window.Settings.LocalMasks.Layers[1];

        Assert.Equal(Loc.Text("背景"), bgLayer.Name);
        Assert.True(bgLayer.Inverted);
        Assert.False(subjectLayer.Inverted);
        Assert.Equal(100.0, bgLayer.Amount);
        Assert.True(bgLayer.Adjustments.IsDefault);
        Assert.Equal(subjectLayer.Components[0].Raster!.Data, bgLayer.Components[0].Raster!.Data);
        Assert.Equal(1, window.MaskEditor.SelectedLayerIndex);

        // 撤销一步只撤掉“背景”，保留“主体”与曝光。
        PumpUntilOrFail(() => !window.EditDirty && !window.HasPendingBackgroundSave, "Background layer save timed out.");
        window.RunPhotoHistoryForTests(undo: true);
        Assert.Single(window.Settings.LocalMasks.Layers);
        Assert.Equal(0.3, window.Settings[Parameter.Exposure]);
        window.RunPhotoHistoryForTests(undo: false);
        Assert.Equal(2, window.Settings.LocalMasks.Layers.Count);

        // 1. 涂抹与擦除（反转图层扩大/缩小选区都正常）。
        var painted = LocalMaskBrushTarget.Paint(window.Settings.LocalMasks, 1,
            new LocalMaskBrushStroke([new(0.2, 0.5), new(0.4, 0.5)], erase: false));
        Assert.NotNull(painted);
        var erased = LocalMaskBrushTarget.Paint(painted!, 1,
            new LocalMaskBrushStroke([new(0.7, 0.5), new(0.8, 0.5)], erase: true));
        Assert.NotNull(erased);
        Assert.Contains(erased!.Layers[1].Components, c => c.Kind == LocalMaskComponentKind.Brush && c.Op == LocalMaskOp.Subtract);
        Assert.Contains(erased.Layers[1].Components, c => c.Kind == LocalMaskComponentKind.Brush && c.Op == LocalMaskOp.Add);

        // 2. 洋红叠加：反转图层与非反转图层产生不同的叠加图。
        using var overlayEngine = new RenderEngine(gpuMode: 0, appPaths: window.Paths);
        var subjOverlay = overlayEngine.RenderMaskOverlay(editor.Photo("a.png"), window.Settings, null, 256, false, 0, subjectLayer.Id, 0.55f, true);
        var bgOverlay = overlayEngine.RenderMaskOverlay(editor.Photo("a.png"), window.Settings, null, 256, false, 1, bgLayer.Id, 0.55f, true);
        Assert.NotNull(subjOverlay);
        Assert.NotNull(bgOverlay);
        Assert.NotEqual(ExtractPixels(subjOverlay!), ExtractPixels(bgOverlay!));

        // 3. 羽化 + 局部调整可正常渲染并导出。
        var featheredRaster = bgLayer.Components[0].Raster! with { Feather = 45 };
        var adjustedBg = bgLayer.With(
            components: [bgLayer.Components[0].With(raster: featheredRaster)],
            adjustments: new LocalMaskAdjustments(ExposureEv: 1.5));
        window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([adjustedBg]), commit: true);
        editor.Settle();

        var exported = editor.OutFile("bg-inverted.png");
        PumpTask(window.ExportPhoto(ExportFormat.Png, exported));
        Assert.True(File.Exists(exported) && new FileInfo(exported).Length > 100);

        // 4. 镜头设置变化触发“已过时”提示（反相图层同样参与 lens 标记比对）。
        var staleBg = adjustedBg.With(
            components: [adjustedBg.Components[0].With(raster: featheredRaster with { Source = "test/subject/1;lens=ed07aff9" })]);
        window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([staleBg]), commit: true);
        window.RefreshControlsForTests();
        Assert.Equal(SubjectMaskNotice.Outdated, window.SubjectMaskForTests.Notice);
    });

    [StaFact]
    [Trait("Category", "Native")]
    [Trait("Suite", "editing")]
    public void DuplicateAndDuplicateInvertPreserveOrderUndoBudgetsAndZeroChangePixels() => WpfTestHost.Run(() =>
    {
        Assert.True(Native.IsNativeLibraryAvailable());
        using var editor = new Editor(useNativeRender: true);
        var window = editor.Window;
        window.SelectLocalCategory();
        editor.Settle();

        var layer0 = new LocalMaskLayer(
            id: "l0", name: "天空", enabled: true, inverted: false, amount: 75,
            components: [new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "c0", linear: new(new(0.2, 0.5), new(0.8, 0.5), 40))],
            adjustments: new LocalMaskAdjustments(ExposureEv: 1.6, Saturation: 0.25));
        var layer1 = new LocalMaskLayer(
            id: "l1", name: "地面", enabled: true, inverted: false, amount: 100,
            components: [new LocalMaskComponent(LocalMaskComponentKind.RadialGradient, id: "c1")]);
        window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([layer0, layer1]), commit: true);
        editor.Settle();
        PumpUntilOrFail(() => !window.EditDirty && !window.HasPendingBackgroundSave, "Initial mask stack save timed out.");

        // 正在拖滑块时不响应。
        window.Interacting = true;
        Assert.Null(window.DuplicateMaskLayer(0, invert: false));
        window.Interacting = false;

        // 先做一次未保存的普通参数改动，再复制图层，确保复制仍是独立一步撤销。
        window.Settings.Set(Parameter.Contrast, 1.15);
        window.MarkEditedForTests();
        var copy = window.DuplicateMaskLayer(0, invert: false);
        Assert.NotNull(copy);
        editor.Settle();
        Assert.Equal(3, window.Settings.LocalMasks.Layers.Count);
        Assert.Equal(copy!.Id, window.Settings.LocalMasks.Layers[1].Id);
        Assert.Equal("天空 " + Loc.Text("副本"), copy.Name);
        Assert.Equal(75, copy.Amount);
        Assert.Equal(1.6, copy.Adjustments.ExposureEv);
        Assert.NotEqual("l0", copy.Id);
        Assert.NotEqual("c0", copy.Components[0].Id);
        Assert.Equal(1, window.MaskEditor.SelectedLayerIndex);

        PumpUntilOrFail(() => !window.EditDirty && !window.HasPendingBackgroundSave, "Duplicate layer save timed out.");
        window.RunPhotoHistoryForTests(undo: true);
        Assert.Equal(2, window.Settings.LocalMasks.Layers.Count);
        Assert.Equal(1.15, window.Settings[Parameter.Contrast]);
        window.RunPhotoHistoryForTests(undo: false);
        Assert.Equal(3, window.Settings.LocalMasks.Layers.Count);

        // 复制并反转：画面逐像素不变。
        editor.Settle();
        var pixelsBefore = ExtractPixels(window.CurrentResult!.Image);
        var invertedCopy = window.DuplicateMaskLayer(0, invert: true);
        Assert.NotNull(invertedCopy);
        editor.Settle();
        var pixelsAfter = ExtractPixels(window.CurrentResult!.Image);
        Assert.Equal(pixelsBefore, pixelsAfter);
        Assert.True(invertedCopy!.Inverted);
        Assert.Equal(100.0, invertedCopy.Amount);
        Assert.True(invertedCopy.Adjustments.IsDefault);
        Assert.Equal(1, window.MaskEditor.SelectedLayerIndex);

        // 满 16 层时菜单变灰且有悬停提示。
        var sixteen = new LocalMaskStackSettings(Enumerable.Range(0, LocalMaskLimits.MaxLayers)
            .Select(i => new LocalMaskLayer(id: $"m{i}", name: $"L{i}", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)])));
        window.ApplyMaskStackEditForTests(sixteen, commit: true);
        Assert.False(window.CanDuplicateMaskLayer);
        var row0 = Find<Border>(window.MaskEditor, "mask.layer.row.0");
        var menu = Assert.IsType<ContextMenu>(row0.ContextMenu);
        var dupItem = Assert.IsType<MenuItem>(menu.Items[0]);
        var dupInvItem = Assert.IsType<MenuItem>(menu.Items[1]);
        Assert.False(dupItem.IsEnabled);
        Assert.False(dupInvItem.IsEnabled);
        Assert.True(ToolTipService.GetShowOnDisabled(dupItem));
        Assert.Equal(Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。"), dupItem.ToolTip);

        // 栅格额度放不下 & 画笔点数放不下：均不写入并给出提示。
        var bigRaster = new LocalMaskRasterParams(2048, 2048, new string('A', 12));
        var rasterFull = new LocalMaskStackSettings([
            new LocalMaskLayer(id: "r0", name: "R0", components: [new(LocalMaskComponentKind.Raster, id: "rc0", raster: bigRaster)]),
            new LocalMaskLayer(id: "r1", name: "R1", components: [new(LocalMaskComponentKind.Raster, id: "rc1", raster: bigRaster)])
        ]);
        window.ApplyMaskStackEditForTests(rasterFull, commit: true);
        Assert.Null(window.DuplicateMaskLayer(0, invert: false));
        Assert.Equal(2, window.Settings.LocalMasks.Layers.Count);
        Assert.Equal(SubjectMaskNotice.StackFull, window.SubjectMaskForTests.Notice);

        var stroke = new LocalMaskBrushStroke(Enumerable.Repeat(new LocalMaskPoint(0.5, 0.5), 512));
        var brushFull = new LocalMaskStackSettings([
            new LocalMaskLayer(id: "b0", name: "B0", components: [new(LocalMaskComponentKind.Brush, id: "bc0", brush: new(Enumerable.Repeat(stroke, 33)))])
        ]);
        window.ApplyMaskStackEditForTests(brushFull, commit: true);
        Assert.Null(window.DuplicateMaskLayer(0, invert: false));
        Assert.Single(window.Settings.LocalMasks.Layers);
        Assert.Equal(SubjectMaskNotice.StackFull, window.SubjectMaskForTests.Notice);
    });

    [StaFact]
    [Trait("Category", "Native")]
    [Trait("Suite", "editing")]
    public void ShowOnlyThisLayerMatchesSingleLayerRenderHandlesDisabledZoomExportAndNoLeakage() => WpfTestHost.Run(() =>
    {
        Assert.True(Native.IsNativeLibraryAvailable());
        using var editor = new Editor(useNativeRender: true);
        var window = editor.Window;
        window.SelectLocalCategory();
        editor.Settle();

        window.Settings.Set(Parameter.Contrast, 1.2);
        var layer1 = new LocalMaskLayer(
            id: "layer-1", name: "左侧提亮", enabled: true, inverted: false, amount: 100,
            components: [new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "c1", linear: new(new(0.2, 0.5), new(0.8, 0.5), 30))],
            adjustments: new LocalMaskAdjustments(ExposureEv: 1.5));
        var layer2 = new LocalMaskLayer(
            id: "layer-2", name: "右侧压暗", enabled: true, inverted: false, amount: 100,
            components: [new LocalMaskComponent(LocalMaskComponentKind.LinearGradient, id: "c2", linear: new(new(0.8, 0.5), new(0.2, 0.5), 30))],
            adjustments: new LocalMaskAdjustments(ExposureEv: -1.5));
        window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([layer1, layer2]), commit: true);
        editor.Settle();
        PumpUntilOrFail(() => !window.EditDirty && !window.HasPendingBackgroundSave, "Two-layer save timed out.");

        var edge = window.PreviewLongEdge;
        var fullPixels = ExtractPixels(window.CurrentResult!.Image);
        var editRevisionBefore = window.EditRevision;
        var baselineExport = editor.OutFile("export-normal.png");
        PumpTask(window.ExportPhoto(ExportFormat.Png, baselineExport));

        // 开启“只看这一层”（layer-1）：画布等于“只有 layer-1”渲染出的画面。
        window.ToggleIsolateMaskLayer("layer-1");
        editor.Settle();
        Assert.Equal("layer-1", window.ActiveIsolatedMaskLayerId);
        Assert.True(window.ResultIsMaskIsolatedForTests);
        Assert.Null(window.AcceptedPhotoPreviewResourcesForTests); // 绝不交给缩略图缓存
        Assert.False(window.EditDirty);
        Assert.Equal(editRevisionBefore, window.EditRevision);
        Assert.Equal(2, window.Settings.LocalMasks.Layers.Count);

        var expectedOnly1 = RenderNativeReferencePixels(window, editor.Photo("a.png"), window.Settings.IsolatingMaskLayer("layer-1"), edge);
        Assert.Equal(expectedOnly1, ExtractPixels(window.CurrentResult!.Image));
        Assert.NotEqual(fullPixels, ExtractPixels(window.CurrentResult!.Image));

        // 正在只看一层时导出：必须与未开启时逐字节相同。
        var isolatedExport = editor.OutFile("export-isolated.png");
        PumpTask(window.ExportPhoto(ExportFormat.Png, isolatedExport));
        Assert.Equal(File.ReadAllBytes(baselineExport), File.ReadAllBytes(isolatedExport));

        // 助手获取 scopes 时不能复用隔离帧。
        using var emptyParams = JsonDocument.Parse("{}");
        var isolatedScopes = PumpTask(((IAgentWindowRpcHandler)window).HandleGetScopesAsync(emptyParams.RootElement, CancellationToken.None));

        // 直接切到 layer-2。
        window.ToggleIsolateMaskLayer("layer-2");
        editor.Settle();
        Assert.Equal("layer-2", window.ActiveIsolatedMaskLayerId);
        var expectedOnly2 = RenderNativeReferencePixels(window, editor.Photo("a.png"), window.Settings.IsolatingMaskLayer("layer-2"), edge);
        Assert.Equal(expectedOnly2, ExtractPixels(window.CurrentResult!.Image));

        // 100% 放大查看清晰原尺寸时同样只看这一层。
        window.ActualClickedForTests(window, new RoutedEventArgs());
        editor.Settle();
        var expected100Only2 = RenderNativeReferencePixels(window, editor.Photo("a.png"), window.Settings.IsolatingMaskLayer("layer-2"), 0);
        Assert.Equal(expected100Only2, ExtractPixels(window.CurrentResult!.Image));

        // 退出后回到全部图层，且原尺寸画面等于全图层渲染结果。
        window.ExitMaskLayerIsolation(reschedule: true);
        editor.Settle();
        Assert.Null(window.ActiveIsolatedMaskLayerId);
        Assert.False(window.ResultIsMaskIsolatedForTests);
        var expected100All = RenderNativeReferencePixels(window, editor.Photo("a.png"), window.Settings, 0);
        Assert.Equal(expected100All, ExtractPixels(window.CurrentResult!.Image));

        // 验证助手在只看一层时拿到的统计与全图层统计一致，且明显不同于单层隔离画面。
        var normalScopes = PumpTask(((IAgentWindowRpcHandler)window).HandleGetScopesAsync(emptyParams.RootElement, CancellationToken.None));
        var isolatedLuma = Convert.ToDouble(isolatedScopes["luma_mean"]);
        var normalLuma = Convert.ToDouble(normalScopes["luma_mean"]);
        var (_, _, _, only1Scopes) = window.RenderZeroWritePreviewAndScopes(
            window.Settings.IsolatingMaskLayer("layer-1"), null, 1024, "jpeg", []);
        Assert.True(Math.Abs(isolatedLuma - normalLuma) < 0.01, $"isolated={isolatedLuma}, normal={normalLuma}");
        Assert.True(Math.Abs(isolatedLuma - only1Scopes.MeanLuma01) > 0.05, $"isolated={isolatedLuma}, only1={only1Scopes.MeanLuma01}");

        // 只看一个停用的图层时，改它的滑块画面必须变化。
        window.FitClickedForTests(window, new RoutedEventArgs());
        editor.Settle();
        var disabledLayer = layer2.With(enabled: false, adjustments: new LocalMaskAdjustments(ExposureEv: 0.0));
        window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([layer1, disabledLayer]), commit: true);
        editor.Settle();
        window.ToggleIsolateMaskLayer("layer-2");
        editor.Settle();
        var beforeDisabledSlider = ExtractPixels(window.CurrentResult!.Image);
        var updatedDisabled = disabledLayer.With(adjustments: new LocalMaskAdjustments(ExposureEv: 2.0));
        window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([layer1, updatedDisabled]), commit: true);
        editor.Settle();
        var afterDisabledSlider = ExtractPixels(window.CurrentResult!.Image);
        Assert.NotEqual(beforeDisabledSlider, afterDisabledSlider);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ShowOnlyThisLayerAutoExitsOnEveryDepartureTrigger() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor(useNativeRender: false);
        var window = editor.Window;
        var l1 = new LocalMaskLayer(id: "l1", name: "主体", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)]);
        var l2 = new LocalMaskLayer(id: "l2", name: "背景", inverted: true, components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.RadialGradient)]);

        void EnterIsolation(bool resetStack = false)
        {
            if (window.Settings.IsHDREditing) { window.Settings.HDR = null; window.RefreshControlsForTests(); }
            if (window.ToolMode != EditorToolMode.LocalMasks) WpfTestHost.Click(window.LocalMaskToolButton);
            if (resetStack || window.Settings.LocalMasks.Layers.All(l => l.Id != "l1"))
            {
                window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([l1, l2]), commit: true);
                PumpUntilOrFail(() => !window.EditDirty && !window.HasPendingBackgroundSave, "Stack save timed out.");
            }
            window.ToggleIsolateMaskLayer("l1");
            Assert.Equal("l1", window.ActiveIsolatedMaskLayerId);
        }

        // 1. 删掉这一层。
        EnterIsolation(resetStack: true);
        window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([l2]), commit: true);
        Assert.Null(window.ActiveIsolatedMaskLayerId);

        // 2. 清空全部蒙版。
        EnterIsolation(resetStack: true);
        window.ExecuteResetForTests(new(EditorResetKind.LocalMasks));
        Assert.Null(window.ActiveIsolatedMaskLayerId);

        // 3. 撤销后这一层不在了。
        EnterIsolation(resetStack: true);
        var l3 = new LocalMaskLayer(id: "l3", name: "新建", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)]);
        window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([l1, l2, l3]), commit: true);
        PumpUntilOrFail(() => !window.EditDirty && !window.HasPendingBackgroundSave, "Third layer save timed out.");
        window.ToggleIsolateMaskLayer("l3");
        Assert.Equal("l3", window.ActiveIsolatedMaskLayerId);
        window.RunPhotoHistoryForTests(undo: true);
        Assert.Null(window.ActiveIsolatedMaskLayerId);

        // 4. 切到 HDR。
        EnterIsolation();
        window.Settings.HDR = new HDRSettings { Mode = HDRMode.Hdr };
        window.RefreshControlsForTests();
        Assert.Null(window.ActiveIsolatedMaskLayerId);

        // 5. 离开局部蒙版面板（切曝光 / 污点修复 / 快速预设）。
        EnterIsolation();
        window.SelectToolForTests(EditorAdjustmentTool.Exposure);
        Assert.Null(window.ActiveIsolatedMaskLayerId);

        EnterIsolation();
        window.ToggleSpotHealShortcut();
        Assert.Null(window.ActiveIsolatedMaskLayerId);

        EnterIsolation();
        window.ShowQuickPresets();
        Assert.Null(window.ActiveIsolatedMaskLayerId);

        // 6. 进入裁剪。
        EnterIsolation();
        window.BeginTransformForTests(TransformTool.Geometry);
        Assert.Null(window.ActiveIsolatedMaskLayerId);
        window.CancelTransformDraftForTests();

        // 7. 隐藏调节栏 / 离开编辑工作区。
        EnterIsolation();
        WpfTestHost.Click(window.AdjustToggleButton);
        Assert.Null(window.ActiveIsolatedMaskLayerId);
        WpfTestHost.Click(window.AdjustToggleButton);

        EnterIsolation();
        WpfTestHost.Click(window.PreviewWorkspaceButton);
        Assert.Null(window.ActiveIsolatedMaskLayerId);
        WpfTestHost.Click(window.EditingWorkspaceButton);

        // 8. 助手接管。
        EnterIsolation();
        window.AgentController.BeginNativeAssistantSession("test-sid", "Test");
        PumpUntilOrFail(() => window.ActiveIsolatedMaskLayerId == null, "Agent takeover did not exit isolation.");
        window.AgentController.EndNativeAssistantSession();
        window.RefreshAgentUiState();

        // 9. 切到别的窗口失去焦点时保持“只看这一层”；最小化才退出。
        EnterIsolation();
        typeof(Window).GetMethod("OnDeactivated", System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic)!
            .Invoke(window, [EventArgs.Empty]);
        Assert.Equal("l1", window.ActiveIsolatedMaskLayerId);
        window.WindowState = WindowState.Minimized;
        Assert.Null(window.ActiveIsolatedMaskLayerId);
        window.WindowState = WindowState.Normal;

        // 10. 换照片。
        EnterIsolation();
        editor.Open("b.png");
        Assert.Null(window.ActiveIsolatedMaskLayerId);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void CaptureMaskLayerScreenshotsWhenRequested()
    {
        var outDir = Environment.GetEnvironmentVariable("RAWLAB_232_SCREENSHOT_DIR");
        if (string.IsNullOrWhiteSpace(outDir)) return;

        WpfTestHost.Run(() =>
        {
            var prevLang = Loc.Preference;
            try
            {
                Directory.CreateDirectory(outDir);
                Loc.Initialize("zh-Hans");
                using (var editor = new Editor(useNativeRender: true, width: 1280, height: 840))
                {
                    var window = editor.Window;
                    window.SelectLocalCategory();
                    editor.Settle();

                    var subjectLayer = new LocalMaskLayer(
                        id: "subj", name: Loc.Text("主体"), enabled: true, inverted: false, amount: 100,
                        components: [new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "c-subj", raster: LeftHalfRaster)],
                        adjustments: new LocalMaskAdjustments(ExposureEv: 0.8));
                    var bgLayer = new LocalMaskLayer(
                        id: "bg", name: Loc.Text("背景"), enabled: true, inverted: true, amount: 100,
                        components: [new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "c-bg", raster: LeftHalfRaster)],
                        adjustments: new LocalMaskAdjustments(ExposureEv: -0.6));
                    window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([subjectLayer, bgLayer]), commit: true);
                    editor.Settle();
                    window.UpdateLayout();

                    SavePng(RenderElementToBitmap(window.AdjustmentPanel), Path.Combine(outDir, "01-masks-zh.png"));

                    // 展开第一行的“⋯”菜单并合成截图（无桌面会话时退回按样式排版菜单内容，避免弹层卡住）。
                    var moreBtn = Find<Button>(window.MaskEditor, "mask.layer.more.0");
                    var menu = window.MaskEditor.BuildLayerContextMenu(subjectLayer, 0);
                    menu.PlacementTarget = moreBtn;
                    menu.Placement = System.Windows.Controls.Primitives.PlacementMode.Bottom;
                    menu.IsOpen = true;
                    var popupClock = Stopwatch.StartNew();
                    WpfTestHost.PumpUntil(() => (menu.ActualWidth > 20 && menu.ActualHeight > 20) || popupClock.ElapsedMilliseconds > 400);
                    SavePng(RenderInspectorWithMenu(window.AdjustmentPanel, moreBtn, menu), Path.Combine(outDir, "03-layer-menu-zh.png"));
                    menu.IsOpen = false;

                    // 正在只看“主体”这一层。
                    window.ToggleIsolateMaskLayer("subj");
                    editor.Settle();
                    window.UpdateLayout();
                    SavePng(RenderElementToBitmap(window.AdjustmentPanel), Path.Combine(outDir, "04-isolate-layer-zh.png"));
                }

                // 德文最窄栏宽（带两个图层，确认 6 个新建按钮、3 个识别按钮与两个图层行均无截断且同屏可见）。
                Loc.Initialize("de");
                using (var editor = new Editor(useNativeRender: false, width: 920, height: 1040))
                {
                    var window = editor.Window;
                    window.RefreshCopyLabelsForTests();
                    window.InspectorColumn.Width = new GridLength(WorkspaceLayout.MinimumInspectorWidth);
                    window.SelectLocalCategory();
                    editor.Settle();
                    var deSubject = new LocalMaskLayer(
                        id: "de-subj", name: Loc.Text("主体"), enabled: true, inverted: false, amount: 100,
                        components: [new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "de-c1", raster: LeftHalfRaster)],
                        adjustments: new LocalMaskAdjustments(ExposureEv: 0.5));
                    var deBg = new LocalMaskLayer(
                        id: "de-bg", name: Loc.Text("背景"), enabled: true, inverted: true, amount: 100,
                        components: [new LocalMaskComponent(LocalMaskComponentKind.Raster, id: "de-c2", raster: LeftHalfRaster)],
                        adjustments: new LocalMaskAdjustments(ExposureEv: -0.5));
                    window.ApplyMaskStackEditForTests(new LocalMaskStackSettings([deSubject, deBg]), commit: true);
                    editor.Settle();
                    window.UpdateLayout();
                    // 虚拟机桌面高度固定 768，直接渲染 MaskEditor 上半区以同屏呈现全部德文按钮与两层列表。
                    SavePng(RenderElementToBitmap(window.MaskEditor, maxHeight: 620, pad: 8), Path.Combine(outDir, "02-masks-narrow-de.png"));
                }
            }
            finally
            {
                Loc.Initialize(prevLang);
            }
        });
    }

    private static BitmapSource RenderElementToBitmap(FrameworkElement element, int? maxHeight = null, int pad = 0)
    {
        element.UpdateLayout();
        var contentW = Math.Max(1, (int)Math.Ceiling(element.ActualWidth));
        var contentH = Math.Max(1, (int)Math.Ceiling(element.ActualHeight));
        var viewH = maxHeight is { } cap ? Math.Min(contentH, cap) : contentH;
        var w = contentW + pad * 2;
        var h = viewH + pad * 2;
        var dv = new DrawingVisual();
        using (var dc = dv.RenderOpen())
        {
            var bg = element.TryFindResource("Surface") as Brush ?? new SolidColorBrush(Color.FromRgb(0x27, 0x27, 0x29));
            dc.DrawRectangle(bg, null, new Rect(0, 0, w, h));
            dc.PushClip(new RectangleGeometry(new Rect(pad, pad, contentW, viewH)));
            dc.DrawRectangle(new VisualBrush(element) { Stretch = Stretch.None, AlignmentX = AlignmentX.Left, AlignmentY = AlignmentY.Top },
                null, new Rect(pad, pad, contentW, contentH));
            dc.Pop();
        }
        var rtb = new RenderTargetBitmap(w, h, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(dv);
        rtb.Freeze();
        return rtb;
    }

    private static BitmapSource RenderInspectorWithMenu(FrameworkElement inspector, FrameworkElement anchor, ContextMenu menu)
    {
        inspector.UpdateLayout();
        menu.UpdateLayout();
        var w = Math.Max(1, (int)Math.Ceiling(inspector.ActualWidth));
        var h = Math.Max(1, (int)Math.Ceiling(inspector.ActualHeight));
        var origin = anchor.TranslatePoint(new Point(0, anchor.ActualHeight + 2), inspector);
        FrameworkElement menuVisual = menu;
        double mw = menu.ActualWidth, mh = menu.ActualHeight;
        if (mw < 20 || mh < 20)
        {
            var stack = new StackPanel();
            foreach (var entry in menu.Items)
            {
                if (entry is Separator)
                {
                    stack.Children.Add(new Border
                    {
                        Height = 1,
                        Margin = new Thickness(5, 4, 5, 4),
                        Background = inspector.TryFindResource("Outline") as Brush ?? Brushes.Gray
                    });
                }
                else if (entry is MenuItem mi)
                {
                    var row = new TextBlock
                    {
                        Text = (mi.IsChecked ? "✓ " : "    ") + mi.Header,
                        Padding = new Thickness(10, 6, 16, 6),
                        Foreground = inspector.TryFindResource("Foreground") as Brush ?? Brushes.White,
                        Opacity = mi.IsEnabled ? 1.0 : 0.4
                    };
                    stack.Children.Add(row);
                }
            }
            var card = new Border
            {
                Background = inspector.TryFindResource("PopupSurface") as Brush ?? new SolidColorBrush(Color.FromRgb(0x2F, 0x2F, 0x33)),
                BorderBrush = inspector.TryFindResource("Outline") as Brush ?? Brushes.Gray,
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(5),
                Padding = new Thickness(5),
                Child = stack
            };
            card.Measure(new Size(w - 8, h - 8));
            card.Arrange(new Rect(0, 0, card.DesiredSize.Width, card.DesiredSize.Height));
            card.UpdateLayout();
            menuVisual = card;
            mw = Math.Max(1, card.ActualWidth);
            mh = Math.Max(1, card.ActualHeight);
        }
        var mx = Math.Clamp(origin.X, 4, Math.Max(4, w - mw - 4));
        var my = Math.Clamp(origin.Y, 4, Math.Max(4, h - mh - 4));
        var dv = new DrawingVisual();
        using (var dc = dv.RenderOpen())
        {
            var bg = inspector.TryFindResource("Surface") as Brush ?? new SolidColorBrush(Color.FromRgb(0x27, 0x27, 0x29));
            dc.DrawRectangle(bg, null, new Rect(0, 0, w, h));
            dc.DrawRectangle(new VisualBrush(inspector), null, new Rect(0, 0, w, h));
            dc.DrawRectangle(new VisualBrush(menuVisual), null, new Rect(mx, my, mw, mh));
        }
        var rtb = new RenderTargetBitmap(w, h, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(dv);
        rtb.Freeze();
        return rtb;
    }

    private static void SavePng(BitmapSource bmp, string path)
    {
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        Assert.True(new FileInfo(path).Length > 2048, "Screenshot PNG too small: " + path);
    }
}
