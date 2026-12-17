using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;

namespace RawLab.Windows;

public sealed class ScopesPanel : StackPanel
{
    private const string DragCardFormat = "RawLab.Windows.ScopeCardKind";

    private readonly Button toggleButton = new() { HorizontalContentAlignment = HorizontalAlignment.Stretch };
    private readonly EditorIcon chevron = new() { Kind = "ChevronDown", Width = 14, Height = 14, RenderTransformOrigin = new Point(0.5, 0.5) };
    private readonly TextBlock headerTitle = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(6, 0, 0, 0) };
    private readonly TextBlock collapsedAnchorBadge = new() { FontSize = 11, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(6, 0, 0, 0) };

    private readonly StackPanel bodyHost = new() { Margin = new Thickness(2, 3, 2, 2) };
    private readonly Border placeholderCard = new() { CornerRadius = new CornerRadius(5), BorderThickness = new Thickness(1), Padding = new Thickness(8, 8, 8, 8), Margin = new Thickness(0, 2, 0, 0) };
    private readonly TextBlock placeholderText = new() { FontSize = 11.5, TextWrapping = TextWrapping.Wrap, HorizontalAlignment = HorizontalAlignment.Center };

    private readonly StackPanel activeContent = new();
    private readonly Border sidePickerContainer = new() { CornerRadius = new CornerRadius(4), BorderThickness = new Thickness(1), Padding = new Thickness(1), HorizontalAlignment = HorizontalAlignment.Right, VerticalAlignment = VerticalAlignment.Center };
    private readonly Button beforeSideButton = new() { MinHeight = 20, Padding = new Thickness(7, 1, 7, 1), Margin = new Thickness(0) };
    private readonly Button afterSideButton = new() { MinHeight = 20, Padding = new Thickness(7, 1, 7, 1), Margin = new Thickness(0) };
    private readonly ToggleButton pinModeButton = new() { Width = 22, Height = 20, MinHeight = 20, Padding = new Thickness(3), Margin = new Thickness(0, 0, 5, 0) };
    private readonly EditorIcon pinModeIcon = new() { Kind = "Inspection", Width = 12, Height = 12 };

    private readonly Border anchorStrip = new() { CornerRadius = new CornerRadius(4), BorderThickness = new Thickness(1), Padding = new Thickness(5, 3, 5, 3), Margin = new Thickness(0, 1, 0, 0) };
    private readonly Border liveSwatch = new() { Width = 8, Height = 8, CornerRadius = new CornerRadius(2), BorderThickness = new Thickness(1), VerticalAlignment = VerticalAlignment.Center };
    private readonly TextBlock liveReadout = new() { FontSize = 10.5, Margin = new Thickness(4, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center };
    private readonly Button clearAnchorsButton = new() { Width = 18, Height = 18, MinHeight = 18, Padding = new Thickness(2), Margin = new Thickness(4, 0, 0, 0) };
    private readonly WrapPanel anchorChipsHost = new() { VerticalAlignment = VerticalAlignment.Center };
    private readonly TextBlock anchorEmptyHint = new() { FontSize = 10.5, TextWrapping = TextWrapping.NoWrap, TextTrimming = TextTrimming.CharacterEllipsis, VerticalAlignment = VerticalAlignment.Center };

    private readonly StackPanel cardsHost = new();
    private readonly Dictionary<ScopeCardKind, CardView> cardViews = new();

    private readonly LumaWaveformScopePlot waveformPlot = new() { Height = 66 };
    private readonly RGBParadeScopePlot paradePlot = new() { Height = 66 };
    private readonly VectorscopeScopePlot vectorscopePlot = new() { Height = 104 };

    private ScopeCardPreferences preferences = new();
    private IReadOnlyList<ScopeAnchorDisplayInfo> anchors = [];
    private ScopeProbeLocus? liveProbe;
    private IReadOnlyList<ToneCurveScopeLocus> loci = [];
    private ScopesSnapshot? snapshot;
    private ScopesRenderedImages? renderedImages;
    private bool hasPhoto;
    private bool isTransformEditing;
    private bool canSelectBefore = true;
    private ScopeCardKind? dragSourceCard;
    private Point dragStartPoint;

    internal event Action? ToggleExpandedRequested;
    internal event Action<ScopeComparisonSide>? ComparisonSideChanged;
    internal event Action? PinModeToggled;
    internal event Action<Guid>? AnchorSelected;
    internal event Action<Guid>? AnchorRemoved;
    internal event Action? ClearAnchorsRequested;
    internal event Action<ScopeCardKind>? CardCollapseToggled;
    internal event Action<ScopeCardKind, int>? CardMoveRequested;

    public ScopesPanel()
    {
        AutomationProperties.SetAutomationId(this, "scopes.panel");
        BuildVisualTree();
        RefreshLocalization();
        ApplyState();
    }

    internal LumaWaveformScopePlot WaveformPlotForTests => waveformPlot;
    internal RGBParadeScopePlot ParadePlotForTests => paradePlot;
    internal VectorscopeScopePlot VectorscopePlotForTests => vectorscopePlot;
    internal Button ToggleButtonForTests => toggleButton;
    internal Button BeforeSideButtonForTests => beforeSideButton;
    internal Button AfterSideButtonForTests => afterSideButton;
    internal ToggleButton PinModeButtonForTests => pinModeButton;
    internal Button ClearAnchorsButtonForTests => clearAnchorsButton;
    internal TextBlock LiveReadoutForTests => liveReadout;
    internal IReadOnlyList<ScopeCardKind> RenderedCardOrderForTests =>
        cardsHost.Children.OfType<Border>().Select(b => (ScopeCardKind)b.Tag).ToArray();

    internal Button CardCollapseButtonForTests(ScopeCardKind card) => cardViews[card].CollapseButton;
    internal Button CardMoveUpButtonForTests(ScopeCardKind card) => cardViews[card].MoveUpButton;
    internal Button CardMoveDownButtonForTests(ScopeCardKind card) => cardViews[card].MoveDownButton;
    internal UIElement CardBodyForTests(ScopeCardKind card) => cardViews[card].PlotContainer;

    internal void SetState(
        ScopeCardPreferences nextPreferences,
        bool nextHasPhoto,
        bool nextTransformEditing,
        bool nextCanSelectBefore,
        bool pinModeActive,
        IReadOnlyList<ScopeAnchorDisplayInfo> nextAnchors,
        ScopeProbeLocus? nextLiveProbe,
        IReadOnlyList<ToneCurveScopeLocus> nextLoci,
        ScopesSnapshot? nextSnapshot,
        ScopesRenderedImages? nextImages)
    {
        preferences = nextPreferences;
        hasPhoto = nextHasPhoto;
        isTransformEditing = nextTransformEditing;
        canSelectBefore = nextCanSelectBefore;
        pinModeButton.IsChecked = pinModeActive;
        anchors = nextAnchors;
        liveProbe = nextLiveProbe;
        loci = nextLoci;
        snapshot = nextSnapshot;
        renderedImages = nextImages;
        ApplyState();
    }

    internal void RefreshLocalization()
    {
        headerTitle.Text = Loc.Text("专业示波器");
        beforeSideButton.Content = Loc.Text("调整前");
        afterSideButton.Content = Loc.Text("调整后");
        sidePickerContainer.ToolTip = Loc.Text("切换示波器分析调整前或调整后画面");
        AutomationProperties.SetName(sidePickerContainer, Loc.Text("采样来源"));
        pinModeButton.ToolTip = Loc.Text("点选添加锚点");
        AutomationProperties.SetName(pinModeButton, Loc.Text("点选添加锚点"));
        clearAnchorsButton.ToolTip = Loc.Text("清除锚点");
        AutomationProperties.SetName(clearAnchorsButton, Loc.Text("清除锚点"));
        anchorEmptyHint.Text = Loc.Text("最多固定 4 个颜色锚点");

        foreach (var (kind, view) in cardViews)
        {
            view.Title.Text = CardTitle(kind);
            view.MoveUpButton.ToolTip = Loc.Text("上移示波器卡片");
            AutomationProperties.SetName(view.MoveUpButton, Loc.Text("上移示波器卡片"));
            view.MoveDownButton.ToolTip = Loc.Text("下移示波器卡片");
            AutomationProperties.SetName(view.MoveDownButton, Loc.Text("下移示波器卡片"));
        }

        UpdateDynamicAccessibilityAndPlaceholders();
        RebuildAnchorChips();
    }

    private void BuildVisualTree()
    {
        toggleButton.SetResourceReference(StyleProperty, "ToolButton");
        toggleButton.MinHeight = 24;
        toggleButton.Padding = new Thickness(6, 2, 6, 2);
        AutomationProperties.SetAutomationId(toggleButton, "scopes.toggle");
        toggleButton.Click += (_, _) => ToggleExpandedRequested?.Invoke();

        collapsedAnchorBadge.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        Typography.SetNumeralAlignment(collapsedAnchorBadge, FontNumeralAlignment.Tabular);

        var headerDock = new DockPanel();
        DockPanel.SetDock(collapsedAnchorBadge, Dock.Right);
        headerDock.Children.Add(collapsedAnchorBadge);

        var titleStack = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        titleStack.Children.Add(chevron);
        titleStack.Children.Add(headerTitle);
        headerDock.Children.Add(titleStack);
        toggleButton.Content = headerDock;

        // Top bar: collapsible header on left, A/B segmented toggle on right when expanded
        var topRowDock = new DockPanel();
        sidePickerContainer.SetResourceReference(Border.BackgroundProperty, "InputSurface");
        sidePickerContainer.SetResourceReference(Border.BorderBrushProperty, "Outline");
        AutomationProperties.SetAutomationId(sidePickerContainer, "scopes.sidePicker");
        var sideRow = new StackPanel { Orientation = Orientation.Horizontal };

        beforeSideButton.SetResourceReference(StyleProperty, "QuietButton");
        afterSideButton.SetResourceReference(StyleProperty, "QuietButton");
        beforeSideButton.FontSize = 11.0;
        afterSideButton.FontSize = 11.0;
        AutomationProperties.SetAutomationId(beforeSideButton, "scopes.side.before");
        AutomationProperties.SetAutomationId(afterSideButton, "scopes.side.after");
        beforeSideButton.Click += (_, _) => ComparisonSideChanged?.Invoke(ScopeComparisonSide.Before);
        afterSideButton.Click += (_, _) => ComparisonSideChanged?.Invoke(ScopeComparisonSide.After);
        sideRow.Children.Add(beforeSideButton);
        sideRow.Children.Add(afterSideButton);
        sidePickerContainer.Child = sideRow;
        DockPanel.SetDock(sidePickerContainer, Dock.Right);
        topRowDock.Children.Add(sidePickerContainer);
        topRowDock.Children.Add(toggleButton);
        Children.Add(topRowDock);

        placeholderCard.SetResourceReference(Border.BackgroundProperty, "InputSurface");
        placeholderCard.SetResourceReference(Border.BorderBrushProperty, "Outline");
        placeholderText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        placeholderCard.Child = placeholderText;

        // Single compact row: pin button + live readout + 1..4 anchor chips + clear button
        anchorStrip.SetResourceReference(Border.BackgroundProperty, "InputSurface");
        anchorStrip.SetResourceReference(Border.BorderBrushProperty, "Outline");
        var stripDock = new DockPanel { LastChildFill = true };

        clearAnchorsButton.SetResourceReference(StyleProperty, "QuietButton");
        clearAnchorsButton.Content = new EditorIcon { Kind = "Dismiss", Width = 9, Height = 9 };
        AutomationProperties.SetAutomationId(clearAnchorsButton, "scopes.clearAnchors");
        clearAnchorsButton.Click += (_, _) => ClearAnchorsRequested?.Invoke();
        DockPanel.SetDock(clearAnchorsButton, Dock.Right);
        stripDock.Children.Add(clearAnchorsButton);

        var liveLeft = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(0, 0, 6, 0),
        };
        AutomationProperties.SetAutomationId(pinModeButton, "scopes.pinMode");
        pinModeButton.Content = pinModeIcon;
        pinModeButton.Click += (_, _) => PinModeToggled?.Invoke();
        liveLeft.Children.Add(pinModeButton);

        liveSwatch.BorderBrush = new SolidColorBrush(Color.FromArgb(95, 255, 255, 255));
        Typography.SetNumeralAlignment(liveReadout, FontNumeralAlignment.Tabular);
        AutomationProperties.SetAutomationId(liveReadout, "scopes.liveReadout");
        liveLeft.Children.Add(liveSwatch);
        liveLeft.Children.Add(liveReadout);
        DockPanel.SetDock(liveLeft, Dock.Left);
        stripDock.Children.Add(liveLeft);

        anchorEmptyHint.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        stripDock.Children.Add(anchorChipsHost);
        anchorStrip.Child = stripDock;
        activeContent.Children.Add(anchorStrip);

        // Prebuild all 3 scope cards cleanly
        AutomationProperties.SetAutomationId(waveformPlot, "scopes.plot.waveform");
        AutomationProperties.SetAutomationId(paradePlot, "scopes.plot.parade");
        AutomationProperties.SetAutomationId(vectorscopePlot, "scopes.plot.vectorscope");
        cardViews[ScopeCardKind.LumaWaveform] = BuildCard(ScopeCardKind.LumaWaveform, "scopes.card.waveform", waveformPlot);
        cardViews[ScopeCardKind.RgbParade] = BuildCard(ScopeCardKind.RgbParade, "scopes.card.parade", paradePlot);
        cardViews[ScopeCardKind.Vectorscope] = BuildCard(ScopeCardKind.Vectorscope, "scopes.card.vectorscope", vectorscopePlot);
        activeContent.Children.Add(cardsHost);

        bodyHost.Children.Add(placeholderCard);
        bodyHost.Children.Add(activeContent);
        Children.Add(bodyHost);
    }

    private CardView BuildCard(ScopeCardKind kind, string automationId, ScopePlotBase plot)
    {
        var cardBorder = new Border
        {
            CornerRadius = new CornerRadius(5),
            BorderThickness = new Thickness(1),
            Margin = new Thickness(0, 4, 0, 0),
            Tag = kind,
            AllowDrop = true,
        };
        cardBorder.SetResourceReference(Border.BackgroundProperty, "Surface");
        cardBorder.SetResourceReference(Border.BorderBrushProperty, "Outline");
        AutomationProperties.SetAutomationId(cardBorder, automationId);

        cardBorder.DragOver += (_, e) =>
        {
            if (e.Data.GetDataPresent(DragCardFormat))
            {
                e.Effects = DragDropEffects.Move;
                e.Handled = true;
            }
        };
        cardBorder.Drop += (_, e) =>
        {
            if (e.Data.GetData(DragCardFormat) is ScopeCardKind dragged && dragged != kind)
            {
                var from = preferences.Order.ToList().IndexOf(dragged);
                var to = preferences.Order.ToList().IndexOf(kind);
                if (from >= 0 && to >= 0 && from != to)
                {
                    CardMoveRequested?.Invoke(dragged, to - from);
                }
                e.Handled = true;
            }
        };

        var root = new StackPanel();
        var headerDock = new DockPanel { Margin = new Thickness(4, 2, 4, 1) };

        var moveUp = new Button { Width = 20, Height = 20, MinHeight = 20, Padding = new Thickness(3), Margin = new Thickness(0, 0, 2, 0) };
        moveUp.SetResourceReference(StyleProperty, "QuietButton");
        moveUp.Content = new EditorIcon { Kind = "ArrowUp", Width = 10, Height = 10 };
        AutomationProperties.SetAutomationId(moveUp, automationId + ".up");
        moveUp.Click += (_, _) => CardMoveRequested?.Invoke(kind, -1);

        var moveDown = new Button { Width = 20, Height = 20, MinHeight = 20, Padding = new Thickness(3), Margin = new Thickness(0) };
        moveDown.SetResourceReference(StyleProperty, "QuietButton");
        moveDown.Content = new EditorIcon { Kind = "ArrowDown", Width = 10, Height = 10 };
        AutomationProperties.SetAutomationId(moveDown, automationId + ".down");
        moveDown.Click += (_, _) => CardMoveRequested?.Invoke(kind, 1);

        var moveStack = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        moveStack.Children.Add(moveUp);
        moveStack.Children.Add(moveDown);
        DockPanel.SetDock(moveStack, Dock.Right);
        headerDock.Children.Add(moveStack);

        var cardChevron = new EditorIcon { Kind = "ChevronDown", Width = 11, Height = 11, RenderTransformOrigin = new Point(0.5, 0.5) };
        var cardTitle = new TextBlock { FontSize = 11.0, FontWeight = FontWeights.SemiBold, Margin = new Thickness(4, 0, 0, 0), VerticalAlignment = VerticalAlignment.Center };
        var collapseRow = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
        collapseRow.Children.Add(cardChevron);
        collapseRow.Children.Add(cardTitle);

        var collapseButton = new Button
        {
            HorizontalContentAlignment = HorizontalAlignment.Left,
            MinHeight = 20,
            Padding = new Thickness(2, 1, 6, 1),
            Margin = new Thickness(0),
            Content = collapseRow,
        };
        collapseButton.SetResourceReference(StyleProperty, "QuietButton");
        AutomationProperties.SetAutomationId(collapseButton, automationId + ".toggle");
        collapseButton.Click += (_, _) => CardCollapseToggled?.Invoke(kind);

        collapseButton.PreviewMouseLeftButtonDown += (_, e) =>
        {
            dragSourceCard = kind;
            dragStartPoint = e.GetPosition(this);
        };
        collapseButton.PreviewMouseMove += (_, e) =>
        {
            if (dragSourceCard != kind || e.LeftButton != MouseButtonState.Pressed)
            {
                return;
            }
            var delta = e.GetPosition(this) - dragStartPoint;
            if (Math.Abs(delta.X) > SystemParameters.MinimumHorizontalDragDistance ||
                Math.Abs(delta.Y) > SystemParameters.MinimumVerticalDragDistance)
            {
                dragSourceCard = null;
                var data = new DataObject(DragCardFormat, kind);
                DragDrop.DoDragDrop(cardBorder, data, DragDropEffects.Move);
            }
        };
        collapseButton.PreviewMouseLeftButtonUp += (_, _) => dragSourceCard = null;

        headerDock.Children.Add(collapseButton);
        root.Children.Add(headerDock);

        var plotContainer = new Border { Padding = new Thickness(4, 0, 4, 4), Child = plot };
        root.Children.Add(plotContainer);
        cardBorder.Child = root;

        return new CardView(cardBorder, collapseButton, cardChevron, cardTitle, moveUp, moveDown, plotContainer);
    }

    private void ApplyState()
    {
        chevron.RenderTransform = new RotateTransform(preferences.IsPanelExpanded ? 0 : -90);
        collapsedAnchorBadge.Text = !preferences.IsPanelExpanded && anchors.Count > 0
            ? $"{anchors.Count}/4"
            : string.Empty;
        collapsedAnchorBadge.Visibility = string.IsNullOrEmpty(collapsedAnchorBadge.Text)
            ? Visibility.Collapsed
            : Visibility.Visible;

        bodyHost.Visibility = preferences.IsPanelExpanded ? Visibility.Visible : Visibility.Collapsed;
        sidePickerContainer.Visibility = preferences.IsPanelExpanded && hasPhoto && !isTransformEditing
            ? Visibility.Visible
            : Visibility.Collapsed;
        UpdateDynamicAccessibilityAndPlaceholders();

        if (!preferences.IsPanelExpanded)
        {
            return;
        }

        var showPlaceholder = !hasPhoto || isTransformEditing;
        placeholderCard.Visibility = showPlaceholder ? Visibility.Visible : Visibility.Collapsed;
        activeContent.Visibility = showPlaceholder ? Visibility.Collapsed : Visibility.Visible;
        if (showPlaceholder)
        {
            return;
        }

        beforeSideButton.IsEnabled = canSelectBefore;
        var beforeSelected = preferences.ComparisonSide == ScopeComparisonSide.Before;
        ApplySegmentedState(beforeSideButton, beforeSelected);
        ApplySegmentedState(afterSideButton, !beforeSelected);

        if (liveProbe is { } live)
        {
            var r = ToByte(live.R);
            var g = ToByte(live.G);
            var b = ToByte(live.B);
            liveSwatch.Background = new SolidColorBrush(Color.FromRgb(r, g, b));
            var pct = Math.Clamp((int)Math.Round(live.Luma * 100.0), 0, 100);
            liveReadout.Text = $"Y' {pct}%";
            liveReadout.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");
        }
        else
        {
            liveSwatch.Background = new SolidColorBrush(Color.FromRgb(38, 40, 46));
            liveReadout.Text = "Y' --";
            liveReadout.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        }

        clearAnchorsButton.Visibility = anchors.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        RebuildAnchorChips();

        // Sync card order, collapse states, and move enablement
        var order = preferences.Order;
        cardsHost.Children.Clear();
        for (var i = 0; i < order.Count; i++)
        {
            var kind = order[i];
            var view = cardViews[kind];
            var collapsed = preferences.CollapsedCards.Contains(kind);
            view.Chevron.RenderTransform = new RotateTransform(collapsed ? -90 : 0);
            view.PlotContainer.Visibility = collapsed ? Visibility.Collapsed : Visibility.Visible;
            view.MoveUpButton.IsEnabled = i > 0;
            view.MoveDownButton.IsEnabled = i < order.Count - 1;
            AutomationProperties.SetHelpText(view.CollapseButton, Loc.Text(collapsed ? "已收起" : "已展开"));
            cardsHost.Children.Add(view.Root);
        }

        // Update plot visuals
        waveformPlot.Update(
            renderedImages?.LumaWaveform,
            snapshot?.WaveformColStats ?? [],
            loci);
        paradePlot.Update(
            renderedImages?.RgbParade,
            loci);
        vectorscopePlot.Update(
            renderedImages?.Vectorscope,
            snapshot?.VectorscopeTargets ?? [],
            snapshot?.SkinLine.Start ?? default,
            snapshot?.SkinLine.End ?? default,
            loci);
    }

    private void RebuildAnchorChips()
    {
        anchorChipsHost.Children.Clear();
        if (anchors.Count == 0)
        {
            anchorChipsHost.Children.Add(anchorEmptyHint);
            return;
        }

        foreach (var anchor in anchors)
        {
            var lumaPct = Math.Clamp((int)Math.Round(anchor.Luma * 100.0), 0, 100);
            var chipBorder = new Border
            {
                CornerRadius = new CornerRadius(4),
                BorderThickness = new Thickness(1),
                Margin = new Thickness(0, 1, 3, 1),
                Padding = new Thickness(4, 1, 2, 1),
                Cursor = Cursors.Hand,
                ToolTip = $"#{anchor.Number} · Y' {lumaPct}%",
            };
            chipBorder.SetResourceReference(Border.BackgroundProperty, anchor.IsSelected ? "SelectedSurface" : "RaisedSurface");
            chipBorder.SetResourceReference(Border.BorderBrushProperty, anchor.IsSelected ? "Accent" : "Outline");
            AutomationProperties.SetAutomationId(chipBorder, $"scopes.anchor.{anchor.Number}");

            var row = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
            var swatch = new Border
            {
                Width = 8,
                Height = 8,
                CornerRadius = new CornerRadius(2),
                BorderThickness = new Thickness(1),
                BorderBrush = new SolidColorBrush(Color.FromArgb(110, 255, 255, 255)),
                Background = new SolidColorBrush(Color.FromRgb(ToByte(anchor.R), ToByte(anchor.G), ToByte(anchor.B))),
                VerticalAlignment = VerticalAlignment.Center,
            };
            var label = new TextBlock
            {
                Text = anchor.Number.ToString(CultureInfo.InvariantCulture),
                FontSize = 10.5,
                FontWeight = FontWeights.Bold,
                Margin = new Thickness(3, 0, 1, 0),
                VerticalAlignment = VerticalAlignment.Center,
            };
            label.SetResourceReference(TextBlock.ForegroundProperty, anchor.IsSelected ? "SelectedForeground" : "Foreground");
            Typography.SetNumeralAlignment(label, FontNumeralAlignment.Tabular);

            var removeBtn = new Button
            {
                Width = 14,
                Height = 14,
                MinHeight = 14,
                Padding = new Thickness(2),
                Margin = new Thickness(1, 0, 0, 0),
                Content = new EditorIcon { Kind = "Dismiss", Width = 7, Height = 7 },
                ToolTip = Loc.Format("移除锚点 {0}", anchor.Number),
            };
            removeBtn.SetResourceReference(StyleProperty, "QuietButton");
            AutomationProperties.SetAutomationId(removeBtn, $"scopes.anchor.{anchor.Number}.remove");
            AutomationProperties.SetName(removeBtn, Loc.Format("移除锚点 {0}", anchor.Number));
            var anchorId = anchor.Id;
            removeBtn.Click += (_, e) =>
            {
                e.Handled = true;
                AnchorRemoved?.Invoke(anchorId);
            };

            row.Children.Add(swatch);
            row.Children.Add(label);
            row.Children.Add(removeBtn);
            chipBorder.Child = row;
            chipBorder.MouseLeftButtonDown += (_, _) => AnchorSelected?.Invoke(anchorId);
            anchorChipsHost.Children.Add(chipBorder);
        }
    }

    private void UpdateDynamicAccessibilityAndPlaceholders()
    {
        var toggleLabel = Loc.Text(preferences.IsPanelExpanded ? "收起示波器" : "展开示波器");
        toggleButton.ToolTip = toggleLabel;
        AutomationProperties.SetName(toggleButton, toggleLabel);
        placeholderText.Text = Loc.Text(isTransformEditing ? "几何编辑期间暂不显示示波器" : "打开照片后显示示波器");
    }

    private static void ApplySegmentedState(Button button, bool selected)
    {
        button.Tag = selected ? "selected" : null;
        button.FontWeight = selected ? FontWeights.SemiBold : FontWeights.Normal;
    }

    private static string CardTitle(ScopeCardKind card) => card switch
    {
        ScopeCardKind.LumaWaveform => Loc.Text("亮度波形"),
        ScopeCardKind.RgbParade => Loc.Text("RGB 分量"),
        ScopeCardKind.Vectorscope => Loc.Text("矢量示波器"),
        _ => Loc.Text("亮度波形"),
    };

    private static byte ToByte(float v) => (byte)Math.Clamp((int)MathF.Round(v * 255f), 0, 255);

    private sealed record CardView(
        Border Root,
        Button CollapseButton,
        EditorIcon Chevron,
        TextBlock Title,
        Button MoveUpButton,
        Button MoveDownButton,
        Border PlotContainer);
}
