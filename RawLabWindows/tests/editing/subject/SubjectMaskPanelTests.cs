using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Suite", "editing")]
[Trait("Category", "Model")]
public sealed class SubjectMaskPanelTests
{
    private readonly MaskPanel panel = new();
    private readonly List<TaskCompletionSource<SubjectMaskDetection>> detections = [];
    private readonly TaskCompletionSource download = new();
    private Action<AIModelInstallPhase>? report;
    private bool canSelect = true;

    private SubjectMaskState Bind()
    {
        var state = new SubjectMaskState(new(
            () => new("a.dng", 1, new LensSettings(), X3fMode.Normal), _ => ";lens=off", () => canSelect, () => true,
            (_, _, _) => { detections.Add(new()); return detections[^1].Task; },
            (_, _, progress) => { report = progress; return download.Task; },
            _ => 80_000_000, raster => panel.AddImageLayer("S", raster), () => Task.CompletedTask, _ => { }, panel.RefreshSubject));
        panel.BindSubject(state);
        return state;
    }

    private T Find<T>(string id) where T : FrameworkElement =>
        Assert.Single(Logical(panel).OfType<T>(), e => AutomationProperties.GetAutomationId(e) == id);
    private Button Button(string part) => Find<Button>("mask.subject." + part);
    private TextBlock Text(string part) => Find<TextBlock>("mask.subject." + part);

    private static IEnumerable<DependencyObject> Logical(DependencyObject root) =>
        LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>().SelectMany(child => Logical(child).Prepend(child));

    private static bool Shown(FrameworkElement element)
    {
        for (var e = element; e != null; e = e.Parent as FrameworkElement)
            if (e.Visibility != Visibility.Visible) return false;
        return true;
    }

    private void AssertShown(params string[] parts)
    {
        Assert.Equal(parts.Order(), new[] { "select", "download", "cancel" }.Where(part => Shown(Button(part))).Concat(
            new[] { "progress", "notice" }.Where(part => Shown(Text(part)))).Order());
    }

    [StaFact]
    public void TheButtonShowsEachStepAndAddsASelectedLayer()
    {
        var commits = new List<LocalMaskStackSettings>();
        panel.StackChanged += (next, commit) => { Assert.True(commit); commits.Add(next); };
        panel.Refresh(new([new LocalMaskLayer(id: "sky", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)])]), "photo", hdrEditing: false);
        AssertShown("select");
        Assert.False(Button("select").IsEnabled);
        Bind();
        Assert.True(Button("select").IsEnabled);

        WpfTestHost.Click(Button("select"));
        AssertShown("progress", "cancel");
        Assert.Equal(Loc.Text("正在识别主体…"), Text("progress").Text);
        detections[0].SetResult(new(SubjectMaskOutcome.Ok, Raster: ImageMaskBrushTests.Raster));

        AssertShown("select");
        var layer = Assert.Single(commits).Layers[1];
        Assert.Equal(("S", 1, 0), (layer.Name, panel.SelectedLayerIndex, panel.SelectedComponentIndex));
        Assert.Equal("apple-vision/subject/1;lens=off", Assert.Single(layer.Components).Raster!.Source);
        Assert.Equal("sky", commits[0].Layers[0].Id);
        Assert.DoesNotContain("", new[] { layer.Id, layer.Components[0].Id });
    }

    [StaFact]
    public void AMissingModelOffersTheDownloadWithProgress()
    {
        Bind();
        WpfTestHost.Click(Button("select"));
        detections[0].SetResult(new(SubjectMaskOutcome.ModelMissing));
        AssertShown("progress", "download", "cancel");
        var bar = Assert.Single(Logical(panel).OfType<ProgressBar>());
        Assert.False(Shown(bar));

        WpfTestHost.Click(Button("download"));
        report!(new(AIModelInstallPhaseKind.Downloading, 20_000_000, 80_000_000));
        AssertShown("progress", "cancel");
        Assert.Equal((true, false, 20.0, 80.0), (Shown(bar), bar.IsIndeterminate, bar.Value, bar.Maximum));
        report(new(AIModelInstallPhaseKind.Verifying));
        Assert.True(bar.IsIndeterminate);
        WpfTestHost.Click(Button("cancel"));
        AssertShown("select");
    }

    [StaFact]
    public void AFailureIsExplainedUnderTheButton()
    {
        var state = Bind();
        WpfTestHost.Click(Button("select"));
        detections[0].SetResult(new(SubjectMaskOutcome.NoSubject));
        AssertShown("select", "notice");
        Assert.Equal(Loc.Text("没有找到明显的主体。"), Text("notice").Text);

        // 别的平台做的蒙版记着另一种镜头设置。
        state.Cancel();
        state.Sync(new([new LocalMaskLayer(id: "m", components: [new(LocalMaskComponentKind.Raster,
            raster: new(3, 2, ImageMaskBrushTests.Raster.Data, "birefnet-lite/1;lens=0a1b2c3d"))])]));
        panel.RefreshSubject();
        Assert.Equal(Loc.Text("照片设置已变化，请重新选择主体。"), Text("notice").Text);
        canSelect = false;
        panel.RefreshSubject();
        Assert.False(Button("select").IsEnabled);
    }

    [StaFact]
    public void ALayerThatDoesNotFitIsNotAdded()
    {
        panel.StackChanged += (_, _) => Assert.Fail("nothing may change");
        panel.Refresh(new(Enumerable.Range(0, LocalMaskLimits.MaxLayers).Select(i => new LocalMaskLayer(id: $"m{i}",
            components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)]))), "photo", hdrEditing: false);
        Assert.False(panel.AddImageLayer("S", ImageMaskBrushTests.Raster));
        panel.Refresh(new(), "photo", hdrEditing: true);
        Assert.False(panel.AddImageLayer("S", ImageMaskBrushTests.Raster));
    }
}
