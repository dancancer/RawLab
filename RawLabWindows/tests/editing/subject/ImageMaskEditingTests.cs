using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class ImageMaskEditingTests
{
    private static readonly LocalMaskComponent ImageMask = new(LocalMaskComponentKind.Raster, id: "image", raster: ImageMaskBrushTests.Raster);

    private static LocalMaskStackSettings Stack(params LocalMaskComponent[] brushes) =>
        new([new LocalMaskLayer(id: "m", name: "S", components: [ImageMask, .. brushes])]);

    private static LocalMaskComponent Brush(int strokes, LocalMaskOp op = LocalMaskOp.Add, int points = 1) => new(LocalMaskComponentKind.Brush, op: op,
        brush: new(Enumerable.Repeat(new LocalMaskBrushStroke(Enumerable.Repeat(new LocalMaskPoint(0.5, 0.5), points)), strokes)));

    private static (PhotoCanvas Canvas, List<LocalMaskStackSettings> Commits) Canvas(LocalMaskStackSettings stack, bool erase)
    {
        var canvas = new PhotoCanvas { Viewport = new Viewport() };
        canvas.SetImage(BitmapSource.Create(400, 200, 96, 96, PixelFormats.Gray8, null, new byte[400 * 200], 400), null);
        canvas.Measure(new Size(400, 200));
        canvas.Arrange(new Rect(0, 0, 400, 200));
        canvas.UpdateLayout();
        canvas.SetLocalOverlayState(LocalCanvasEditMode.LocalMasks, true, stack, 0, 0, new(), -1, new(),
            0.04, 30, 90, 80, erase, false, SpotHealMode.Heal, SpotHealSourceMode.Auto, 0.02, 50, 100);
        canvas.ReleaseMouseCaptureOverride = () =>
            canvas.RaiseEvent(new MouseEventArgs(Mouse.PrimaryDevice, 0) { RoutedEvent = Mouse.LostMouseCaptureEvent });
        var commits = new List<LocalMaskStackSettings>();
        canvas.MaskStackChangedFromCanvas += (next, commit) => { Assert.True(commit); commits.Add(next); };
        return (canvas, commits);
    }

    private static Point At(PhotoCanvas canvas, double x) =>
        new(canvas.ImageBounds.X + canvas.ImageBounds.Width * x, canvas.ImageBounds.Y + canvas.ImageBounds.Height * 0.5);

    [StaFact]
    public void DraggingOverAnImageMaskPaintsAndErases()
    {
        foreach (var erase in new[] { false, true })
        {
            var (canvas, commits) = Canvas(Stack(), erase);
            Assert.True(canvas.HandleLocalDown(At(canvas, 0.2)));
            Assert.True(canvas.LocalDragActive);
            for (var x = 0.25; x < 0.61; x += 0.05) canvas.HandleLocalMove(At(canvas, x));
            Assert.Empty(commits);
            Assert.True(canvas.HandleLocalUp(At(canvas, 0.6)));

            var components = Assert.Single(commits).Layers[0].Components;
            Assert.Equal(ImageMask, components[0]);
            Assert.Equal(erase ? LocalMaskOp.Subtract : LocalMaskOp.Add, components[1].Op);
            var stroke = Assert.Single(components[1].Brush!.Strokes);
            Assert.Equal((0.04, 30.0, 90.0, 80.0, false), (stroke.Radius, stroke.Feather, stroke.Flow, stroke.Density, stroke.Erase));
            Assert.Equal(0.2, stroke.Points[0].X, 3);
            Assert.Equal(0.6, stroke.Points[^1].X, 3);
        }
    }

    [StaFact]
    public void AStrokeCanBeCancelledAndAFullMaskStartsNone()
    {
        var (canvas, commits) = Canvas(Stack(), erase: true);
        Assert.True(canvas.HandleLocalDown(At(canvas, 0.2)));
        canvas.HandleLocalMove(At(canvas, 0.6));
        Assert.True(canvas.CancelLocalDrag());
        Assert.False(canvas.HandleLocalUp(At(canvas, 0.6)));

        (canvas, commits) = Canvas(Stack([.. Enumerable.Range(0, 15).Select(_ => Brush(LocalMaskLimits.MaxBrushStrokesPerComponent))]), erase: false);
        Assert.False(canvas.HandleLocalDown(At(canvas, 0.2)));
        Assert.Empty(commits);
    }

    private static T Find<T>(MaskPanel panel, string id) where T : FrameworkElement =>
        Assert.Single(Logical(panel).OfType<T>(), e => AutomationProperties.GetAutomationId(e) == id);

    private static IEnumerable<DependencyObject> Logical(DependencyObject root) =>
        LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>().SelectMany(child => Logical(child).Prepend(child));

    private static bool Shown(FrameworkElement element)
    {
        for (var e = element; e != null; e = e.Parent as FrameworkElement)
            if (e.Visibility != Visibility.Visible) return false;
        return true;
    }

    [StaFact]
    public void ThePanelOffersFeatherAndBrushForAnImageMask()
    {
        var panel = new MaskPanel();
        var commits = new List<(LocalMaskStackSettings Stack, bool Commit)>();
        panel.StackChanged += (next, commit) => commits.Add((next, commit));
        panel.Refresh(Stack(), "photo", hdrEditing: false);

        var feather = Find<ParameterRow>(panel, "mask.raster.feather");
        Assert.True(Shown(feather) && Shown(Find<TextBlock>(panel, "mask.raster.hint")));
        var erase = Logical(panel).OfType<CheckBox>().Single(c => (string?)c.Content == Loc.Text("擦除"));
        Assert.True(Shown(erase));
        feather.Number.Text = "35";
        Assert.True(feather.Commit());
        var mask = commits[^1].Stack.Layers[0].Components[0];
        Assert.True(commits[^1].Commit);
        Assert.Equal(new LocalMaskRasterParams(3, 2, ImageMask.Raster!.Data, ImageMask.Raster.Source, 35, ImageMaskBrushTests.Part), mask.Raster);

        // 只有画笔组件里的擦除需要说明“擦不掉自动选区”。
        var note = Find<TextBlock>(panel, "mask.brush.eraseHint");
        erase.IsChecked = true;
        Assert.True(panel.ActiveBrushErase);
        Assert.False(Shown(note));
        panel.Refresh(Stack(Brush(1)), "photo", hdrEditing: false);
        panel.SelectLayerAndComponent(0, 1);
        Assert.True(Shown(note));
        Assert.False(Shown(feather));
        erase.IsChecked = false;
        Assert.False(Shown(note));
    }

    [StaFact]
    public void ThePanelSaysWhenNoMoreStrokesFit()
    {
        var panel = new MaskPanel();
        panel.Refresh(Stack(Brush(LocalMaskLimits.MaxBrushStrokesPerComponent - 1)), "photo", hdrEditing: false);
        var note = Find<TextBlock>(panel, "mask.raster.brushFull");
        Assert.False(Shown(note));
        // 去掉还能写进末尾的“减去”画笔，绘制已经没有地方放。
        panel.Refresh(Stack([.. Enumerable.Range(0, 14).Select(_ => Brush(1)), Brush(1, LocalMaskOp.Subtract)]), "photo", hdrEditing: false);
        Assert.False(Shown(note));
        panel.Refresh(Stack([.. Enumerable.Range(0, 14).Select(_ => Brush(LocalMaskLimits.MaxBrushStrokesPerComponent)), Brush(1, LocalMaskOp.Subtract)]), "photo", hdrEditing: false);
        Assert.True(Shown(note));
        Logical(panel).OfType<CheckBox>().Single(c => (string?)c.Content == Loc.Text("擦除")).IsChecked = true;
        Assert.False(Shown(note));
    }

    [StaFact]
    public void TheLayerNameAndSwitchFitInANarrowPanel()
    {
        var panel = new MaskPanel();
        panel.Refresh(new([Stack().Layers[0].With(name: "Main subject")]), "photo", hdrEditing: false);
        panel.Measure(new Size(240, double.PositiveInfinity));
        panel.Arrange(new Rect(0, 0, 240, panel.DesiredSize.Height));
        var name = Logical(panel).OfType<TextBlock>().Single(t => t.Text.StartsWith("Main subject", StringComparison.Ordinal));
        var toggle = ((DockPanel)name.Parent).Children.OfType<CheckBox>().Single();
        Assert.True(name.ActualWidth > 40 && toggle.ActualWidth > 0, $"name {name.ActualWidth}, switch {toggle.ActualWidth}");
    }

    [StaFact]
    public void ALayerThatIsOffSaysSoAndCanBeTurnedOn()
    {
        var panel = new MaskPanel();
        LocalMaskStackSettings? latest = null;
        panel.StackChanged += (next, _) => latest = next;
        panel.Refresh(Stack(), "photo", hdrEditing: false);
        var notice = Find<TextBlock>(panel, "mask.layerOff");
        Assert.False(Shown(notice));
        panel.Refresh(new([Stack().Layers[0].With(enabled: false)]), "photo", hdrEditing: false);
        Assert.True(Shown(notice));
        WpfTestHost.Click(Find<Button>(panel, "mask.layerOn"));
        Assert.True(latest!.Layers[0].Enabled);
        Assert.False(Shown(notice));
    }
}
