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
            _ => 80_000_000, (raster, target) => panel.AddImageLayer(
                target == SubjectMaskTarget.Background ? Loc.Text("背景") : "S",
                raster,
                inverted: target == SubjectMaskTarget.Background),
            () => Task.CompletedTask, _ => { }, panel.RefreshSubject));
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
        Assert.Equal(parts.Order(), new[] { "select", "background", "download", "cancel" }.Where(part => Shown(Button(part))).Concat(
            new[] { "progress", "notice" }.Where(part => Shown(Text(part)))).Order());
    }

    [StaFact]
    public void TheButtonShowsEachStepAndAddsASelectedLayer()
    {
        var commits = new List<LocalMaskStackSettings>();
        panel.StackChanged += (next, commit) => { Assert.True(commit); commits.Add(next); };
        panel.Refresh(new([new LocalMaskLayer(id: "sky", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)])]), "photo", hdrEditing: false);
        AssertShown("select", "background");
        Assert.False(Button("select").IsEnabled);
        Assert.False(Button("background").IsEnabled);
        Bind();
        Assert.True(Button("select").IsEnabled);
        Assert.True(Button("background").IsEnabled);

        WpfTestHost.Click(Button("select"));
        AssertShown("progress", "cancel");
        Assert.Equal(Loc.Text("正在识别主体…"), Text("progress").Text);
        detections[0].SetResult(new(SubjectMaskOutcome.Ok, Raster: ImageMaskBrushTests.Raster));

        AssertShown("select", "background");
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
        AssertShown("select", "background");
    }

    [StaFact]
    public void AFailureIsExplainedUnderTheButton()
    {
        var state = Bind();
        WpfTestHost.Click(Button("select"));
        detections[0].SetResult(new(SubjectMaskOutcome.NoSubject));
        AssertShown("select", "background", "notice");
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
        Assert.False(Button("background").IsEnabled);
    }

    [StaFact]
    public void SelectBackgroundAddsInvertedBackgroundLayer()
    {
        var commits = new List<LocalMaskStackSettings>();
        panel.StackChanged += (next, commit) => { Assert.True(commit); commits.Add(next); };
        Bind();

        WpfTestHost.Click(Button("background"));
        AssertShown("progress", "cancel");
        detections[0].SetResult(new(SubjectMaskOutcome.Ok, Raster: ImageMaskBrushTests.Raster));

        AssertShown("select", "background");
        var layer = Assert.Single(Assert.Single(commits).Layers);
        Assert.Equal(Loc.Text("背景"), layer.Name);
        Assert.True(layer.Inverted);
        Assert.Equal(100.0, layer.Amount);
        Assert.True(layer.Adjustments.IsDefault);
        Assert.Equal(ImageMaskBrushTests.Raster.Data, Assert.Single(layer.Components).Raster!.Data);
    }

    [StaFact]
    public void ThreeSelectButtonsReflowAcrossThreeTiersWithoutTruncation()
    {
        var prevLang = Loc.Preference;
        try
        {
            Loc.Initialize("de");
            var host = new MaskPanel();
            var buttons = new[]
            {
                Logical(host).OfType<Button>().Single(b => AutomationProperties.GetAutomationId(b) == "mask.subject.select"),
                Logical(host).OfType<Button>().Single(b => AutomationProperties.GetAutomationId(b) == "mask.subject.background"),
                Logical(host).OfType<Button>().Single(b => AutomationProperties.GetAutomationId(b) == "mask.object.select")
            };
            var container = Assert.IsType<ThreeTierButtonPanel>(buttons[0].Parent);
            container.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
            var widths = buttons.Select(b => b.DesiredSize.Width).ToArray();
            Assert.All(widths, w => Assert.True(w > 40));

            // 一行排布：三按钮同一行。
            var wide = widths.Sum() + 20;
            container.Measure(new Size(wide, double.PositiveInfinity));
            container.Arrange(new Rect(0, 0, wide, container.DesiredSize.Height));
            var yWide = buttons.Select(b => b.TranslatePoint(new Point(), container).Y).ToArray();
            Assert.Equal(yWide[0], yWide[1], 1);
            Assert.Equal(yWide[0], yWide[2], 1);
            Assert.All(buttons.Select((b, i) => (b.ActualWidth, widths[i])), p => Assert.True(p.ActualWidth >= p.Item2 - 0.1));

            // 两行排布：“选择主体”“选择背景”第一行，“选择物体”第二行。
            var medium = widths[0] + widths[1] + 10;
            container.Measure(new Size(medium, double.PositiveInfinity));
            container.Arrange(new Rect(0, 0, medium, container.DesiredSize.Height));
            var yMed = buttons.Select(b => b.TranslatePoint(new Point(), container).Y).ToArray();
            Assert.Equal(yMed[0], yMed[1], 1);
            Assert.True(yMed[2] > yMed[0] + 10);

            // 三行排布：最窄宽度下各占一行，不截断。
            var narrow = widths.Max() + 4;
            container.Measure(new Size(narrow, double.PositiveInfinity));
            container.Arrange(new Rect(0, 0, narrow, container.DesiredSize.Height));
            var yNarrow = buttons.Select(b => b.TranslatePoint(new Point(), container).Y).ToArray();
            Assert.True(yNarrow[1] > yNarrow[0] + 10);
            Assert.True(yNarrow[2] > yNarrow[1] + 10);
            Assert.All(buttons.Select((b, i) => (b.ActualWidth, widths[i])), p => Assert.True(p.ActualWidth >= p.Item2 - 0.1));
        }
        finally
        {
            Loc.Initialize(prevLang);
        }
    }

    [StaFact]
    public void LayerMoreButtonAndContextMenuExposeActionsTooltipsAndIsolationState()
    {
        var l1 = new LocalMaskLayer(id: "l1", name: "主体", components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.LinearGradient)]);
        var l2 = new LocalMaskLayer(id: "l2", name: "背景", inverted: true, components: [LocalMaskComponent.CreateDefault(LocalMaskComponentKind.RadialGradient)]);
        panel.Refresh(new([l1, l2]), "photo", hdrEditing: false);
        panel.SetLayerActionState("l1", canDuplicate: false, duplicateReason: Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。"));

        var banner = Find<Border>("mask.isolate.banner");
        Assert.Equal(Visibility.Visible, banner.Visibility);
        Assert.Equal(Loc.Format("只显示“{0}”这一层的效果", "主体"), Find<TextBlock>("mask.isolate.bannerText").Text);
        Assert.Equal(Loc.Text("显示全部"), Find<Button>("mask.isolate.showAll").Content);
        Assert.Equal(1.0, Find<Border>("mask.layer.row.0").Opacity);
        Assert.True(Find<Border>("mask.layer.row.1").Opacity < 0.7);
        Assert.NotNull(Find<Border>("mask.layer.isolatedBadge.0"));

        var moreBtn = Find<Button>("mask.layer.more.0");
        Assert.Equal(Loc.Text("更多图层操作"), AutomationProperties.GetName(moreBtn));
        Assert.True(ToolTipService.GetShowOnDisabled(moreBtn));

        var menu = Assert.IsType<ContextMenu>(Find<Border>("mask.layer.row.0").ContextMenu);
        Assert.Equal(4, menu.Items.Count);
        var dup = Assert.IsType<MenuItem>(menu.Items[0]);
        var dupInv = Assert.IsType<MenuItem>(menu.Items[1]);
        Assert.IsType<Separator>(menu.Items[2]);
        var isolate = Assert.IsType<MenuItem>(menu.Items[3]);
        Assert.Equal(Loc.Text("复制图层"), dup.Header);
        Assert.Equal(Loc.Text("复制并反转"), dupInv.Header);
        Assert.Equal(Loc.Text("只看这一层"), isolate.Header);
        Assert.False(dup.IsEnabled);
        Assert.False(dupInv.IsEnabled);
        Assert.True(ToolTipService.GetShowOnDisabled(dup));
        Assert.Equal(Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。"), dup.ToolTip);
        Assert.True(isolate.IsChecked);

        var otherMenu = Assert.IsType<ContextMenu>(Find<Border>("mask.layer.row.1").ContextMenu);
        Assert.False(Assert.IsType<MenuItem>(otherMenu.Items[3]).IsChecked);
    }

    [StaFact]
    public void CreateMaskGridAdaptsColumnsAcrossAllSixLocalesAndThreeWidthsWithoutTruncation()
    {
        var prevLang = Loc.Preference;
        try
        {
            foreach (var locale in new[] { "zh-Hans", "en", "de", "fr", "ja", "es" })
            {
                Loc.Initialize(locale);
                var host = new MaskPanel();
                var grid = Logical(host).OfType<AdaptiveButtonGrid>().First();
                var buttons = grid.Children.OfType<Button>().ToArray();
                Assert.Equal(6, buttons.Length);

                var naturalWidths = new double[buttons.Length];
                for (var i = 0; i < buttons.Length; i++)
                {
                    buttons[i].Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
                    naturalWidths[i] = buttons[i].DesiredSize.Width;
                    Assert.True(naturalWidths[i] > 20, $"{locale}[{i}] width={naturalWidths[i]}");
                }

                foreach (var width in new[] { 230.0, 290.0, 360.0 })
                {
                    grid.Measure(new Size(width, double.PositiveInfinity));
                    grid.Arrange(new Rect(0, 0, width, grid.DesiredSize.Height));
                    for (var i = 0; i < buttons.Length; i++)
                    {
                        var origin = buttons[i].TranslatePoint(new Point(), grid);
                        Assert.True(buttons[i].ActualWidth >= naturalWidths[i] - 0.1,
                            $"{locale}@{width} button[{i}] '{buttons[i].Content}' clipped: actual={buttons[i].ActualWidth}, natural={naturalWidths[i]}");
                        Assert.True(origin.X + buttons[i].ActualWidth <= width + 0.5,
                            $"{locale}@{width} button[{i}] overflows width: right={origin.X + buttons[i].ActualWidth}");
                    }
                    if (locale == "zh-Hans")
                        Assert.Equal(3, grid.ResolvedColumns);
                    if (locale == "en" && width >= 360.0)
                        Assert.Equal(3, grid.ResolvedColumns);
                    if (locale == "de" && width <= 230.0)
                        Assert.Equal(2, grid.ResolvedColumns);
                }
            }
        }
        finally
        {
            Loc.Initialize(prevLang);
        }
    }

    [StaFact]
    public void MenuSeparatorStyleUsesOutlineAndRemainsVisibleInHighContrast()
    {
        var dict = new ResourceDictionary { Source = new Uri("pack://application:,,,/RawLab;component/App/Controls.xaml") };
        var style = Assert.IsType<Style>(dict[MenuItem.SeparatorStyleKey]);
        Assert.Equal(typeof(Separator), style.TargetType);

        EditorAppearance.Apply(dict, high: false, new(System.Windows.Media.Brushes.Black, System.Windows.Media.Brushes.White, System.Windows.Media.Brushes.Yellow, System.Windows.Media.Brushes.Black), 1.0);
        var darkOutline = Assert.IsType<System.Windows.Media.SolidColorBrush>(dict["Outline"]);
        Assert.NotEqual(System.Windows.Media.Colors.White, darkOutline.Color);

        EditorAppearance.Apply(dict, high: true, new(System.Windows.Media.Brushes.Black, System.Windows.Media.Brushes.White, System.Windows.Media.Brushes.Yellow, System.Windows.Media.Brushes.Black), 1.0);
        var hcOutline = Assert.IsType<System.Windows.Media.SolidColorBrush>(dict["Outline"]);
        Assert.Equal(System.Windows.Media.Colors.White, hcOutline.Color);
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
