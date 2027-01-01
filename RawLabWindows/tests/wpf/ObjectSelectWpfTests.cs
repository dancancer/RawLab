using System.Diagnostics;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed partial class ObjectSelectWpfTests
{
    /// <summary>识别替身：记录每次调用并支持按需卡住，可按图中亮区域判定是否选中。</summary>
    private sealed class FakeCore : IObjectMaskCore
    {
        private readonly object gateLock = new();
        private readonly List<string> log = [];
        private readonly List<ObjectPrompt> prompts = [];
        private readonly Dictionary<string, ManualResetEventSlim> gates = new(StringComparer.Ordinal);
        private byte[] brightMask = [];
        private int width, height;

        internal bool FineEdge = true;
        internal bool UseBrightRegion;
        internal ObjectMaskFailure? OpenFailure;
        internal ObjectMaskFailure? SelectFailure;
        internal string? Directory = "/model";
        internal string MaskSourcePrefix = "sam2.1-small/object/1;edge=birefnet-1024";
        internal int MaskSerial;

        internal string[] Calls { get { lock (gateLock) return [.. log]; } }
        internal ObjectPrompt[] Prompts { get { lock (gateLock) return [.. prompts]; } }

        internal ManualResetEventSlim Hold(string name)
        {
            var gate = new ManualResetEventSlim(false);
            lock (gateLock) gates[name] = gate;
            return gate;
        }

        private void Note(string name)
        {
            ManualResetEventSlim? gate;
            lock (gateLock)
            {
                log.Add(name);
                gates.Remove(name, out gate);
            }
            gate?.Wait(TimeSpan.FromSeconds(5));
        }

        public string ModelDirectory(CancellationToken token)
        {
            Note("model");
            if (OpenFailure is { } fail) throw new ObjectMaskFailureException(fail);
            return Directory ?? throw new ObjectMaskFailureException(ObjectMaskFailure.ModelMissing);
        }

        public void Open(SubjectMaskPicture image, string modelDirectory, CancellationToken token)
        {
            Note("open");
            width = image.Width;
            height = image.Height;
            brightMask = new byte[width * height];
            for (var y = 0; y < height; y++)
            {
                for (var x = 0; x < width; x++)
                {
                    var offset = y * image.RowBytes + x * 4;
                    var gray = image.Pixels[offset + 2];
                    brightMask[y * width + x] = gray > 110 ? (byte)255 : (byte)0;
                }
            }
        }

        public ObjectSelection? Select(ObjectPrompt prompt, CancellationToken token) =>
            RunSelection("select", prompt, token, fine: false);

        public ObjectSelection? Refine(ObjectPrompt prompt, long freePixels, long freeCharacters, CancellationToken token) =>
            RunSelection("refine", prompt, token, fine: FineEdge);

        private ObjectSelection? RunSelection(string kind, ObjectPrompt prompt, CancellationToken token, bool fine)
        {
            lock (gateLock) prompts.Add(prompt);
            Note(kind);
            token.ThrowIfCancellationRequested();
            if (SelectFailure is { } fail) throw new ObjectMaskFailureException(fail);

            if (UseBrightRegion)
            {
                bool IsBright(double x, double y)
                {
                    var px = Math.Clamp((int)(x * width), 0, width - 1);
                    var py = Math.Clamp((int)(y * height), 0, height - 1);
                    return brightMask[py * width + px] != 0;
                }
                var hits = prompt.Box is { } b
                    ? IsBright((b.X0 + b.X1) * 0.5, (b.Y0 + b.Y1) * 0.5)
                    : prompt.Points.Count > 0 && IsBright(prompt.Points[0].X, prompt.Points[0].Y);
                if (!hits) return null;
            }

            var id = Interlocked.Increment(ref MaskSerial);
            var raster = new LocalMaskRasterParams(
                ImageMaskBrushTests.Raster.Width,
                ImageMaskBrushTests.Raster.Height,
                ImageMaskBrushTests.Raster.Data,
                $"{MaskSourcePrefix}");
            var coverage = new byte[raster.Width * raster.Height];
            Array.Fill(coverage, (byte)255);
            _ = id;
            return new ObjectSelection(raster, coverage, hasFineEdge: fine);
        }

        public void Idle() => Note("idle");
        public void Close() => Note("close");
    }

    private sealed class Editor : IDisposable
    {
        private readonly string root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-object-" + Guid.NewGuid().ToString("N"));
        internal readonly MainWindow Window;
        internal readonly FakeCore Core = new();
        internal readonly SubjectMaskPicture Picture;
        internal readonly BitmapSource OverlayBitmap;

        internal Editor(bool markedBrightBox = false)
        {
            Directory.CreateDirectory(root);
            Window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "state"), width: 1200, height: 800);
            Window.GpuMode.SelectedIndex = 1;

            var width = 240;
            var height = 160;
            var stride = width * 4;
            var pixels = new byte[stride * height];
            for (var y = 0; y < height; y++)
            {
                for (var x = 0; x < width; x++)
                {
                    var bright = !markedBrightBox || (x is >= 30 and < 90 && y is >= 20 and < 60);
                    byte v = bright ? (byte)230 : (byte)20;
                    var o = y * stride + x * 4;
                    pixels[o] = v;
                    pixels[o + 1] = v;
                    pixels[o + 2] = v;
                    pixels[o + 3] = 255;
                }
            }
            Picture = new SubjectMaskPicture(pixels, width, height, stride);
            var image = BitmapSource.Create(width, height, 96, 96, PixelFormats.Pbgra32, null, pixels, stride);
            image.Freeze();
            OverlayBitmap = image;

            foreach (var name in new[] { "a.png", "b.png" })
            {
                var encoder = new PngBitmapEncoder();
                encoder.Frames.Add(BitmapFrame.Create(image));
                using var stream = File.Create(Photo(name));
                encoder.Save(stream);
            }

            var rendered = new RenderedImage(image, null, new uint[768], 0, 0, 0, null, 0, NativeWidth: width, NativeHeight: height);
            Window.RenderPreviewHook = (_, _, _, _, _, _, _) => new PreviewFrame(rendered, rendered);
            Window.ObjectMaskCoreFactoryForTests = () => Core;
            Window.ObjectMaskPictureOverrideForTests = () => Picture;
            Window.ObjectMaskOverlayOverrideForTests = _ => OverlayBitmap;
            Window.ObjectMaskSettleDelayForTests = TimeSpan.FromMilliseconds(40);
            // 真实鼠标松开时 WPF 同步触发 LostMouseCapture；测试里按同样顺序触发以验证先结束拖动再释放捕获。
            Window.ResultCanvas.ReleaseMouseCaptureOverride = () =>
                Window.ResultCanvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0) { RoutedEvent = Mouse.LostMouseCaptureEvent });

            Window.Show();
            Open("a.png");
            Window.SelectLocalCategory();
            Settle();
        }

        internal string Photo(string name) => Path.Combine(root, name);

        internal void Open(string name)
        {
            Window.OpenFile(Photo(name));
            Settle();
        }

        internal void Settle() => WpfTestHost.PumpUntil(() => Window.ExactReady && !Window.SchedulerBusy && !Window.PreviewResizeTimer.IsEnabled);

        internal static void Pump(int ms)
        {
            var clock = Stopwatch.StartNew();
            WpfTestHost.PumpUntil(() => clock.ElapsedMilliseconds >= ms);
        }

        internal Button FindButton(string id) =>
            WpfTestHost.Descendants<Button>(Window.MaskEditor).Single(b => AutomationProperties.GetAutomationId(b) == id);

        internal TextBlock FindText(string id) =>
            WpfTestHost.Descendants<TextBlock>(Window.MaskEditor).Single(t => AutomationProperties.GetAutomationId(t) == id);

        internal void OpenObjectTool()
        {
            WpfTestHost.Click(FindButton("mask.object.select"));
            WpfTestHost.PumpUntil(() => Window.ObjectSelectStateForTests.GetHint(slow: true) == ObjectSelectState.Hint.Draw);
        }

        internal Point CanvasAt(double normX, double normY)
        {
            var b = Window.ResultCanvas.ImageBounds;
            return new Point(b.X + b.Width * normX, b.Y + b.Height * normY);
        }

        internal void ClickAt(double normX, double normY)
        {
            var pt = CanvasAt(normX, normY);
            Assert.True(Window.ResultCanvas.HandleLocalDown(pt));
            Assert.True(Window.ResultCanvas.HandleLocalUp(pt));
        }

        internal void DragBox(double x0, double y0, double x1, double y1)
        {
            var p0 = CanvasAt(x0, y0);
            var p1 = CanvasAt(x1, y1);
            Assert.True(Window.ResultCanvas.HandleLocalDown(p0));
            Assert.True(Window.ResultCanvas.HandleLocalMove(p1));
            Assert.True(Window.ResultCanvas.HandleLocalUp(p1));
        }

        internal void Press(Key key, ModifierKeys mods = ModifierKeys.None)
        {
            Window.ModifierKeysOverrideForTests = mods;
            Window.ResultCanvas.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(Window.ResultCanvas)!, Environment.TickCount, key)
            { RoutedEvent = Keyboard.PreviewKeyDownEvent });
            Window.ModifierKeysOverrideForTests = null;
        }

        internal IReadOnlyList<LocalMaskLayer> Layers => Window.Settings.LocalMasks.Layers;

        public void Dispose()
        {
            Window.UpdateQuitApproved = true;
            Window.Close();
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void ClickWithImageMaskSelectedIsPointNotBrushStroke() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        // 先选中一个已有图像蒙版图层；没有转发时点击会画出画笔笔触。
        Assert.True(window.MaskEditor.AddImageLayer("existing", ImageMaskBrushTests.Raster));
        Assert.True(window.SaveEditsForTests());
        Assert.Single(editor.Layers[0].Components);

        // 即使关闭「蒙版叠加」，工具打开后仍应显示物体选区且不显示其它图层叠加。
        var eye = WpfTestHost.Descendants<CheckBox>(window.MaskEditor).Single(b => AutomationProperties.GetAutomationId(b) == "mask.showOverlay");
        eye.IsChecked = false;
        window.RefreshControlsForTests();

        editor.OpenObjectTool();
        Assert.True(window.ResultCanvas.IsKeyboardFocused);
        editor.ClickAt(0.5, 0.5);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        Assert.Single(window.ObjectSelectStateForTests.Prompt.Points);
        Assert.Single(editor.Layers[0].Components);
        Assert.NotNull(window.ResultCanvas.ObjectSelectOverlayBitmapForTests);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void BoxKeptOnReleaseAndTwoClicksAreTwoPoints() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();

        // 拖框松开后即使 ReleaseMouseCapture 同步触发 LostMouseCapture，框也必须保留。
        editor.DragBox(0.15, 0.2, 0.55, 0.7);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        Assert.NotNull(window.ObjectSelectStateForTests.Prompt.Box);

        // 两次点击得到两个点（非双击缩放或吞点）。
        editor.ClickAt(0.25, 0.3);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Prompt.Points.Count == 1 && !window.ObjectSelectStateForTests.IsFinding);
        editor.ClickAt(0.75, 0.7);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Prompt.Points.Count == 2 && !window.ObjectSelectStateForTests.IsFinding);
        Assert.Equal(2, window.ObjectSelectStateForTests.Prompt.Points.Count);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void SpaceLostFocusCaptureAndSmallBoxLeaveNothing() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();

        // 空格平移优先：按住空格期间点击不得启动框选或留下点。
        window.ResultCanvas.SetSpacePanActive(true);
        window.ResultCanvas.RaiseEvent(new MouseButtonEventArgs(Mouse.PrimaryDevice, Environment.TickCount, MouseButton.Left)
        { RoutedEvent = UIElement.MouseLeftButtonDownEvent });
        Assert.False(window.ResultCanvas.ObjectSelectDragActive);
        window.ResultCanvas.SetSpacePanActive(false);
        Assert.True(window.ObjectSelectStateForTests.Prompt.IsEmpty);

        // 拖动中途失去捕获与失去焦点：丢弃框，不留任何提示。
        var start = editor.CanvasAt(0.2, 0.2);
        var mid = editor.CanvasAt(0.6, 0.6);
        Assert.True(window.ResultCanvas.HandleLocalDown(start));
        Assert.True(window.ResultCanvas.HandleLocalMove(mid));
        window.ResultCanvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0) { RoutedEvent = Mouse.LostMouseCaptureEvent });
        Assert.False(window.ResultCanvas.ObjectSelectDragActive);
        Assert.False(window.ResultCanvas.HandleLocalUp(mid));
        Assert.True(window.ObjectSelectStateForTests.Prompt.IsEmpty);

        Assert.True(window.ResultCanvas.HandleLocalDown(start));
        Assert.True(window.ResultCanvas.HandleLocalMove(mid));
        window.ResultCanvas.RaiseEvent(new KeyboardFocusChangedEventArgs(Keyboard.PrimaryDevice, Environment.TickCount, window.ResultCanvas, window)
        { RoutedEvent = UIElement.LostKeyboardFocusEvent });
        Assert.False(window.ResultCanvas.ObjectSelectDragActive);
        Assert.True(window.ObjectSelectStateForTests.Prompt.IsEmpty);

        // 任一边小于 24 逻辑像素的框被忽略。
        var p0 = editor.CanvasAt(0.5, 0.5);
        var pSmall = new Point(p0.X + 12, p0.Y + 12);
        Assert.True(window.ResultCanvas.HandleLocalDown(p0));
        Assert.True(window.ResultCanvas.HandleLocalMove(pSmall));
        Assert.True(window.ResultCanvas.HandleLocalUp(pSmall));
        Assert.True(window.ObjectSelectStateForTests.Prompt.IsEmpty);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    [Trait("Suite", "agent-hot-reload")]
    public void EscapeDuringDragThenAgainAndSliderEditSurvives() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();

        // 模拟正在进行的滑块调整：取消物体框选拖动绝不能触发 LocalDragCancelled 误撤滑块。
        var beforeExposure = window.Settings[Parameter.Exposure];
        window.Settings.Set(Parameter.Exposure, 0.6);
        window.Interacting = true;

        var p0 = editor.CanvasAt(0.2, 0.2);
        var p1 = editor.CanvasAt(0.6, 0.6);
        Assert.True(window.ResultCanvas.HandleLocalDown(p0));
        Assert.True(window.ResultCanvas.HandleLocalMove(p1));
        Assert.True(window.ResultCanvas.ObjectSelectDragActive);
        Assert.False(window.ResultCanvas.LocalDragActive);

        // 第一次 Esc：只取消拖动，工具保持打开，滑块值不被撤销。
        editor.Press(Key.Escape);
        Assert.False(window.ResultCanvas.ObjectSelectDragActive);
        Assert.True(window.ObjectSelectStateForTests.IsOpen);
        Assert.Equal(0.6, window.Settings[Parameter.Exposure]);

        // 第二次 Esc：关闭工具。
        editor.Press(Key.Escape);
        Assert.False(window.ObjectSelectStateForTests.IsOpen);
        Assert.Equal(0.6, window.Settings[Parameter.Exposure]);
        Assert.NotEqual(beforeExposure, window.Settings[Parameter.Exposure]);
        window.Interacting = false;
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void DeleteLayerKeepsToolWhileSelectOrNewLayerClosesIt() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        Assert.True(window.MaskEditor.AddImageLayer("m1", ImageMaskBrushTests.Raster));
        Assert.True(window.MaskEditor.AddImageLayer("m2", ImageMaskBrushTests.Raster));
        Assert.True(window.SaveEditsForTests());

        editor.OpenObjectTool();
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);

        // 删除图层必须保持工具和选区打开（栈满时用户要靠删图层腾空间）。
        var deleteBtn = WpfTestHost.Descendants<Button>(window.MaskEditor).First(b => (string?)b.Content == Loc.Text("删除"));
        WpfTestHost.Click(deleteBtn);
        Assert.True(window.ObjectSelectStateForTests.IsOpen);
        Assert.NotNull(window.ObjectSelectStateForTests.Selection);
        Assert.Single(editor.Layers);

        // 点选已有图层必须关闭工具。
        window.MaskEditor.SelectLayerAndComponent(0, 0);
        Assert.False(window.ObjectSelectStateForTests.IsOpen);

        // 再次打开后，点击新建图层或启用画布吸管必须关闭工具。
        editor.OpenObjectTool();
        window.MaskEditor.ActivateComponentKind(LocalMaskComponentKind.LinearGradient);
        Assert.False(window.ObjectSelectStateForTests.IsOpen);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void FinishIsOneLayerOneUndoAndCancelLeavesRecordUnchanged() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.Settings.Set(Parameter.Exposure, 0.35);
        window.MarkEditedForTests();
        Assert.True(window.SaveEditsForTests());
        WpfTestHost.PumpUntil(() => !window.EditDirty && !window.HasPendingBackgroundSave);

        static byte[] ReadSharedBytes(string path)
        {
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            using var ms = new MemoryStream();
            fs.CopyTo(ms);
            return ms.ToArray();
        }
        static Dictionary<string, byte[]> SnapshotEdits(string dir) =>
            Directory.Exists(dir)
                ? Directory.GetFiles(dir, "*", SearchOption.AllDirectories)
                    .Where(p => !Path.GetRelativePath(dir, p).StartsWith("Backups" + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase) &&
                                !p.EndsWith(".lock", StringComparison.OrdinalIgnoreCase) &&
                                !p.EndsWith("-shm", StringComparison.OrdinalIgnoreCase) &&
                                !(p.EndsWith("-wal", StringComparison.OrdinalIgnoreCase) && new FileInfo(p).Length == 0))
                    .OrderBy(p => p, StringComparer.OrdinalIgnoreCase)
                    .ToDictionary(p => Path.GetRelativePath(dir, p), ReadSharedBytes, StringComparer.OrdinalIgnoreCase)
                : new Dictionary<string, byte[]>(StringComparer.OrdinalIgnoreCase);

        window.EditStoreInstance!.WaitForPendingBackup();
        var beforeRecord = window.EditStoreInstance!.ReadState(editor.Photo("a.png"));
        var beforeHistoryId = window.TransferSessionForTests.PhotoHistoryID(editor.Photo("a.png"), undo: true);
        var beforeSnapshot = SnapshotEdits(window.Paths.EditsDirectory);
        Assert.NotEmpty(beforeSnapshot);
        editor.OpenObjectTool();
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        WpfTestHost.Click(editor.FindButton("mask.object.cancel"));
        Assert.False(window.ObjectSelectStateForTests.IsOpen);
        Assert.Empty(editor.Layers);
        WpfTestHost.PumpUntil(() => !window.HasPendingBackgroundSave);
        var afterSnapshot = SnapshotEdits(window.Paths.EditsDirectory);
        var afterRecord = window.EditStoreInstance.ReadState(editor.Photo("a.png"));
        Assert.Equal(beforeHistoryId, window.TransferSessionForTests.PhotoHistoryID(editor.Photo("a.png"), undo: true));
        Assert.True(beforeRecord.SameAs(afterRecord));
        Assert.Equal(beforeSnapshot.Keys, afterSnapshot.Keys);
        foreach (var (name, bytes) in beforeSnapshot)
            Assert.Equal(bytes, afterSnapshot[name]);

        // 再次打开，画框后用回车完成（焦点在画布上），恰好增加一层「物体」和一步撤销。
        editor.OpenObjectTool();
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        window.ResultCanvas.Focus();
        editor.Press(Key.Enter);
        WpfTestHost.PumpUntil(() => !window.ObjectSelectStateForTests.IsOpen && editor.Layers.Count == 1);
        Assert.Equal(Loc.Text("物体"), editor.Layers[0].Name);
        Assert.Equal((0, 0), (window.MaskEditor.SelectedLayerIndex, window.MaskEditor.SelectedComponentIndex));
        Assert.True(window.SaveEditsForTests());

        window.RunPhotoHistoryForTests(undo: true);
        Assert.Empty(editor.Layers);
        Assert.Equal(0.35, window.Settings[Parameter.Exposure]);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void UndoInToolStepsBackFirstThenPhotoHistory() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.Settings.Set(Parameter.Exposure, 0.5);
        window.MarkEditedForTests();
        Assert.True(window.SaveEditsForTests());

        editor.OpenObjectTool();
        editor.DragBox(0.15, 0.2, 0.55, 0.7);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        editor.ClickAt(0.75, 0.5);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Prompt.Points.Count == 1);

        // Ctrl+Z 先退工具里的点，再退框，不撤照片曝光；且「退一步」点击后焦点回到画布。
        editor.Press(Key.Z, ModifierKeys.Control);
        Assert.Empty(window.ObjectSelectStateForTests.Prompt.Points);
        Assert.NotNull(window.ObjectSelectStateForTests.Prompt.Box);
        Assert.Equal(0.5, window.Settings[Parameter.Exposure]);

        WpfTestHost.Click(editor.FindButton("mask.object.stepBack"));
        Assert.True(window.ObjectSelectStateForTests.Prompt.IsEmpty);
        Assert.True(window.ResultCanvas.IsKeyboardFocused);
        Assert.Equal(0.5, window.Settings[Parameter.Exposure]);

        // 工具里没有步骤后，Ctrl+Z 照常撤销照片曝光且工具保持打开。
        editor.Press(Key.Z, ModifierKeys.Control);
        Assert.Equal(0.0, window.Settings[Parameter.Exposure]);
        Assert.True(window.ObjectSelectStateForTests.IsOpen);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void RedoSelectsRestoredLayerWhileExternalReloadKeepsSelection() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;

        // 创建第一个物体图层并保存。
        editor.OpenObjectTool();
        editor.DragBox(0.15, 0.2, 0.45, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        WpfTestHost.Click(editor.FindButton("mask.object.done"));
        WpfTestHost.PumpUntil(() => !window.ObjectSelectStateForTests.IsOpen && editor.Layers.Count == 1);
        Assert.True(window.SaveEditsForTests());

        // 创建第二个物体图层并保存。
        editor.OpenObjectTool();
        editor.DragBox(0.5, 0.2, 0.85, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        WpfTestHost.Click(editor.FindButton("mask.object.done"));
        WpfTestHost.PumpUntil(() => !window.ObjectSelectStateForTests.IsOpen && editor.Layers.Count == 2);
        Assert.True(window.SaveEditsForTests());
        Assert.Equal(1, window.MaskEditor.SelectedLayerIndex);

        // 撤销第二个物体图层，选中回落到第 0 层；重做后必须选中刚恢复的第 1 层。
        window.RunPhotoHistoryForTests(undo: true);
        Assert.Single(editor.Layers);
        Assert.Equal(0, window.MaskEditor.SelectedLayerIndex);

        window.RunPhotoHistoryForTests(undo: false);
        Assert.Equal(2, editor.Layers.Count);
        Assert.Equal(1, window.MaskEditor.SelectedLayerIndex);

        // 外部写回新图层（ApplyAdoptedEditToUi）不能抢走用户当前的图层选中。
        window.MaskEditor.SelectLayerAndComponent(0, 0);
        Assert.Equal(0, window.MaskEditor.SelectedLayerIndex);
        var current = window.EditStoreInstance!.ReadState(editor.Photo("a.png")).Edit!;
        var withExternalLayer = current.Settings with
        {
            LocalMasks = new([.. (current.Settings.LocalMasks ?? new()).Layers, new LocalMaskLayer(id: "ext-layer")])
        };
        window.EditStoreInstance.Save(editor.Photo("a.png"), withExternalLayer, current.Look);
        var externalSaved = window.EditStoreInstance.ReadState(editor.Photo("a.png"));
        window.ApplyAdoptedEditToUiForTests(externalSaved);
        Assert.Equal(3, editor.Layers.Count);
        Assert.Equal(0, window.MaskEditor.SelectedLayerIndex);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ClosingWaitsUntilObjectSelectQueueDrains() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();

        using var gate = editor.Core.Hold("select");
        editor.ClickAt(0.5, 0.5);
        WpfTestHost.PumpUntil(() => editor.Core.Calls.Contains("select"));

        window.UpdateQuitApproved = true;
        window.Close();
        Editor.Pump(250);
        Assert.False(window.CloseFinished);

        gate.Set();
        WpfTestHost.PumpUntil(() => window.CloseFinished);
        Assert.Equal("close", editor.Core.Calls[^1]);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void MarkedPictureWithDistortionCropStraightenRotateMirrorAndZoom300() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor(markedBrightBox: true);
        editor.Core.UseBrightRegion = true;
        var window = editor.Window;

        window.Settings.Lens = new LensSettings(Distortion: true);
        window.Settings.Geometry = new GeometrySettings(
            CropX: 0.05, CropY: 0.05, CropWidth: 0.85, CropHeight: 0.85,
            StraightenDegrees: 7.5, QuarterTurns: 1, FlipHorizontal: true);
        window.RefreshControlsForTests();
        window.ResultCanvas.Viewport!.Magnify(3.0);
        window.UpdateLayout();

        // 把亮块四角（源图 [30..90]×[20..60] = [0.125..0.375]×[0.125..0.375]）投影到当前画布坐标。
        Point Project(double sx, double sy)
        {
            var (ox, oy) = LocalMaskCanvasMath.SourceNormToOutputNorm(sx, sy, 240, 160, window.Settings.Geometry);
            var b = window.ResultCanvas.ImageBounds;
            return new Point(b.X + ox * b.Width, b.Y + oy * b.Height);
        }

        editor.OpenObjectTool();
        var corners = new[]
        {
            Project(0.125, 0.125), Project(0.375, 0.125),
            Project(0.375, 0.375), Project(0.125, 0.375)
        };
        var pMin = new Point(corners.Min(p => p.X), corners.Min(p => p.Y));
        var pMax = new Point(corners.Max(p => p.X), corners.Max(p => p.Y));
        Assert.True(window.ResultCanvas.HandleLocalDown(pMin));
        Assert.True(window.ResultCanvas.HandleLocalMove(pMax));
        Assert.True(window.ResultCanvas.HandleLocalUp(pMax));

        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        Assert.NotNull(window.ObjectSelectStateForTests.Prompt.Box);

        // 再单点亮块中心，仍然命中。
        WpfTestHost.Click(editor.FindButton("mask.object.stepBack"));
        var center = Project(0.25, 0.25);
        Assert.True(window.ResultCanvas.HandleLocalDown(center));
        Assert.True(window.ResultCanvas.HandleLocalUp(center));
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        Assert.Single(window.ObjectSelectStateForTests.Prompt.Points);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void SettingsRemovesObjectModelAsyncWithoutBlocking() => WpfTestHost.Run(() =>
    {
        long used = 73_400_000;
        var inUse = true;
        var confirm = false;
        var removeGate = new TaskCompletionSource();
        var questions = new List<string>();
        var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-obj-settings-" + Guid.NewGuid().ToString("N"));
        var paths = TestWindowState.CreateIsolatedPaths(root);
        var window = new SettingsWindow(0, new AIGpuPreference(), new AIDeviceInventory(), false, null, false,
            languagePreferencePath: paths.LanguagePreferencePath, usageAnalytics: TestWindowState.CreateDisabledAnalytics(paths), appPaths: paths)
        {
            ObjectModels = new(
                () => used,
                async () =>
                {
                    await removeGate.Task;
                    used = 0;
                },
                () => inUse),
            ConfirmRemoveObjectModels = message => { questions.Add(message); return confirm; }
        };
        try
        {
            window.SelectedCategoryIndex = 1;
            window.Show();
            T Find<T>(string id) where T : FrameworkElement =>
                WpfTestHost.Descendants<T>(window).Single(e => AutomationProperties.GetAutomationId(e) == id);
            var remove = Find<Button>("settings.objectModel.remove");
            var status = Find<TextBlock>("settings.objectModel.status");
            Assert.True(remove.IsVisible && !remove.IsEnabled);
            Assert.Equal("73 MB", status.Text);

            inUse = false;
            window.SimulateActivatedForTests();
            Assert.True(remove.IsEnabled);

            WpfTestHost.Click(remove);
            Assert.Equal((73_400_000, 1), (used, questions.Count));

            confirm = true;
            WpfTestHost.Click(remove);
            // 异步删除期间按钮变灰且界面不卡死。
            Assert.False(remove.IsEnabled);
            removeGate.SetResult();
            WpfTestHost.PumpUntil(() => used == 0 && !remove.IsVisible);
        }
        finally
        {
            window.Close();
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void DeviceMissingOutOfMemoryAndUnsupportedShowExpectedNotices() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;

        // C11：选定 AI 显卡消失，显示显卡不可用，不自动重开，用户下次动作再试。
        editor.Core.OpenFailure = ObjectMaskFailure.DeviceMissing;
        WpfTestHost.Click(editor.FindButton("mask.object.select"));
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Notice == ObjectSelectState.NoticeKind.DeviceMissing);
        Assert.True(window.ObjectSelectStateForTests.IsOpen);
        Assert.Equal(Loc.Text("所选 AI 显卡不可用，请在设置中重新选择。"), editor.FindText("mask.object.hint").Text);

        // 恢复正常后再操作自动重开；Select 报内存不足时保留步骤。
        editor.Core.OpenFailure = null;
        editor.Core.SelectFailure = ObjectMaskFailure.OutOfMemory;
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Notice == ObjectSelectState.NoticeKind.OutOfMemory);
        Assert.NotNull(window.ObjectSelectStateForTests.Prompt.Box);
        Assert.Equal(Loc.Text("可用内存不够。请关掉一些应用后再试。"), editor.FindText("mask.object.hint").Text);

        // 换照片关闭已缓存会话后再遇不支持：关闭工具、记住不支持、按钮变灰并保留提示。
        editor.Open("b.png");
        editor.Core.SelectFailure = null;
        editor.Core.OpenFailure = ObjectMaskFailure.Unsupported;
        WpfTestHost.Click(editor.FindButton("mask.object.select"));
        WpfTestHost.PumpUntil(() => !window.ObjectSelectStateForTests.IsOpen && !window.CanSelectObjectForTests);
        Assert.False(editor.FindButton("mask.object.select").IsEnabled);
        Assert.Equal(Loc.Text("此设备不支持选择物体。"), editor.FindText("mask.object.notice").Text);
    });
}
