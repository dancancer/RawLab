using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;

namespace RawLab.Windows;

internal enum ToneCurveTab
{
    Parametric,
    Rgb,
    Red,
    Green,
    Blue
}

internal static class ToneCurveTabExtensions
{
    public static readonly ToneCurveTab[] All =
        [ToneCurveTab.Parametric, ToneCurveTab.Rgb, ToneCurveTab.Red, ToneCurveTab.Green, ToneCurveTab.Blue];

    public static ToneCurveChannel Channel(this ToneCurveTab tab) => tab switch
    {
        ToneCurveTab.Red => ToneCurveChannel.Red,
        ToneCurveTab.Green => ToneCurveChannel.Green,
        ToneCurveTab.Blue => ToneCurveChannel.Blue,
        _ => ToneCurveChannel.Rgb,
    };

    public static bool IsParametric(this ToneCurveTab tab) => tab == ToneCurveTab.Parametric;

    public static string TitleKey(this ToneCurveTab tab) => tab switch
    {
        ToneCurveTab.Parametric => "参数曲线",
        ToneCurveTab.Rgb => "点曲线",
        ToneCurveTab.Red => "红",
        ToneCurveTab.Green => "绿",
        _ => "蓝",
    };

    public static string AutomationId(this ToneCurveTab tab) => tab switch
    {
        ToneCurveTab.Parametric => "curve.tab.parametric",
        ToneCurveTab.Rgb => "curve.channel.rgb",
        ToneCurveTab.Red => "curve.channel.red",
        ToneCurveTab.Green => "curve.channel.green",
        _ => "curve.channel.blue",
    };
}

internal enum ToneCurveGlyphKind
{
    Target,
    Parametric,
    PointRgb,
    ChannelRed,
    ChannelGreen,
    ChannelBlue,
    Reset
}

/// <summary>纯矢量绘制曲线顶栏圆形按钮及图标，在 100%/125%/150%/200% DPI 与高对比度主题下均清晰可辨。</summary>
internal sealed class ToneCurveHeaderGlyph : FrameworkElement
{
    private static readonly Brush RedDotBrush = CreateFrozenBrush(235, 82, 77);
    private static readonly Brush GreenDotBrush = CreateFrozenBrush(82, 204, 102);
    private static readonly Brush BlueDotBrush = CreateFrozenBrush(87, 148, 245);
    private static readonly Brush NormalSelectedFill = CreateFrozenBrush(38, 242, 206, 72);
    private static readonly Brush NormalUnselectedFill = CreateFrozenBrush(12, 255, 255, 255);
    private static readonly Brush NormalHoverFill = CreateFrozenBrush(34, 255, 255, 255);
    private static readonly Brush NormalUnselectedRing = CreateFrozenBrush(28, 255, 255, 255);
    private static readonly Brush GlyphMutedStroke = CreateFrozenBrush(255, 220, 220, 224);
    private static readonly Brush DarkOutlineBrush = CreateFrozenBrush(218, 0, 0, 0);

    public ToneCurveGlyphKind Kind { get; set; }
    public bool IsSelected { get; set; }
    public bool IsModified { get; set; }
    public bool ShowCircleFrame { get; set; } = true;
    public bool IsHovered { get; set; }

    public ToneCurveHeaderGlyph()
    {
        Width = 26;
        Height = 26;
        IsHitTestVisible = false;
    }

    internal bool IsHighContrastActive =>
        SystemParameters.HighContrast ||
        (TryFindResource("HistogramOutline") is SolidColorBrush { Color.A: > 0 });

    protected override Size MeasureOverride(Size availableSize) => new(Width, Height);

    protected override void OnRender(DrawingContext dc)
    {
        var w = ActualWidth > 0 ? ActualWidth : Width;
        var h = ActualHeight > 0 ? ActualHeight : Height;
        if (w <= 0 || h <= 0) return;

        var highContrast = IsHighContrastActive;
        var accent = TryFindResource("Accent") as Brush ?? Brushes.Gold;
        var indicator = TryFindResource("Indicator") as Brush ?? Brushes.Gold;
        var foreground = TryFindResource("Foreground") as Brush ?? Brushes.White;
        var outline = TryFindResource("Outline") as Brush ?? Brushes.Gray;
        var selectedSurface = TryFindResource("SelectedSurface") as Brush ?? NormalSelectedFill;
        var selectedForeground = TryFindResource("SelectedForeground") as Brush ?? accent;
        var center = new Point(w * 0.5, h * 0.5);

        if (ShowCircleFrame)
        {
            var r = Math.Min(w, h) * 0.5 - 0.75;
            Brush fill;
            Pen borderPen;
            if (IsSelected)
            {
                fill = highContrast ? selectedSurface : NormalSelectedFill;
                borderPen = new Pen(highContrast ? foreground : accent, highContrast ? 2.0 : 1.5);
            }
            else if (IsHovered)
            {
                fill = highContrast ? (TryFindResource("HoverSurface") as Brush ?? NormalHoverFill) : NormalHoverFill;
                borderPen = new Pen(highContrast ? outline : NormalUnselectedRing, 1.0);
            }
            else
            {
                fill = highContrast ? Brushes.Transparent : (Kind == ToneCurveGlyphKind.Target ? Brushes.Transparent : NormalUnselectedFill);
                borderPen = Kind == ToneCurveGlyphKind.Target && !IsSelected
                    ? new Pen(Brushes.Transparent, 0)
                    : new Pen(highContrast ? outline : NormalUnselectedRing, 1.0);
            }
            dc.DrawEllipse(fill, borderPen, center, r, r);
            if (highContrast && IsSelected)
            {
                dc.DrawEllipse(null, new Pen(selectedForeground, 1.2), center, Math.Max(1, r - 2.0), Math.Max(1, r - 2.0));
            }
        }

        DrawGlyph(dc, center, highContrast, accent, foreground, selectedForeground);

        if (IsModified)
        {
            var badgeCenter = new Point(w - 3.2, 3.2);
            var badgeFill = highContrast ? foreground : indicator;
            var badgeBorder = new Pen(highContrast ? (TryFindResource("Surface") as Brush ?? Brushes.Black) : DarkOutlineBrush, 0.9);
            dc.DrawEllipse(badgeFill, badgeBorder, badgeCenter, 2.6, 2.6);
        }
    }

    private void DrawGlyph(DrawingContext dc, Point center, bool highContrast, Brush accent, Brush foreground, Brush selectedForeground)
    {
        var iconSize = 15.0;
        var rect = new Rect(center.X - iconSize * 0.5 + 2.0, center.Y - iconSize * 0.5 + 2.0, iconSize - 4.0, iconSize - 4.0);
        var activeStroke = highContrast && IsSelected
            ? selectedForeground
            : (IsSelected ? Brushes.White : GlyphMutedStroke);

        switch (Kind)
        {
            case ToneCurveGlyphKind.Target:
            {
                var stroke = highContrast
                    ? (IsSelected ? selectedForeground : foreground)
                    : (IsSelected ? accent : foreground);
                var pen = new Pen(stroke, IsSelected ? 1.5 : 1.3) { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round };
                dc.DrawEllipse(null, pen, center, 4.6, 4.6);
                dc.DrawLine(pen, new Point(center.X, center.Y - 7.0), new Point(center.X, center.Y - 3.2));
                dc.DrawLine(pen, new Point(center.X, center.Y + 3.2), new Point(center.X, center.Y + 7.0));
                dc.DrawLine(pen, new Point(center.X - 7.0, center.Y), new Point(center.X - 3.2, center.Y));
                dc.DrawLine(pen, new Point(center.X + 3.2, center.Y), new Point(center.X + 7.0, center.Y));
                break;
            }
            case ToneCurveGlyphKind.Parametric:
            {
                var p0 = new Point(rect.Left, rect.Bottom);
                var p1 = new Point(rect.Right, rect.Top);
                var shade = new StreamGeometry();
                using (var ctx = shade.Open())
                {
                    ctx.BeginFigure(p0, isFilled: true, isClosed: true);
                    ctx.BezierTo(
                        new Point(rect.Left + rect.Width * 0.42, rect.Bottom + rect.Height * 0.16),
                        new Point(rect.Left + rect.Width * 0.58, rect.Top - rect.Height * 0.16),
                        p1,
                        isStroked: false,
                        isSmoothJoin: false);
                    ctx.LineTo(p0, isStroked: false, isSmoothJoin: false);
                }
                var shadeBrush = new SolidColorBrush(IsSelected && !highContrast
                    ? Color.FromArgb(62, 242, 206, 72)
                    : Color.FromArgb(62, 255, 255, 255));
                dc.DrawGeometry(shadeBrush, null, shade);

                var diagBrush = highContrast && IsSelected
                    ? selectedForeground
                    : new SolidColorBrush(Color.FromArgb(82, 255, 255, 255));
                dc.DrawLine(new Pen(diagBrush, 1.0), p0, p1);

                var sCurve = new StreamGeometry();
                using (var ctx = sCurve.Open())
                {
                    ctx.BeginFigure(p0, isFilled: false, isClosed: false);
                    ctx.BezierTo(
                        new Point(rect.Left + rect.Width * 0.45, rect.Bottom + rect.Height * 0.12),
                        new Point(rect.Left + rect.Width * 0.55, rect.Top - rect.Height * 0.12),
                        p1,
                        isStroked: true,
                        isSmoothJoin: true);
                }
                var curvePen = new Pen(activeStroke, 1.5) { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round };
                dc.DrawGeometry(null, curvePen, sCurve);
                break;
            }
            case ToneCurveGlyphKind.PointRgb:
            {
                var p0 = new Point(rect.Left, rect.Bottom);
                var p1 = new Point(rect.Right, rect.Top);
                var quad = new StreamGeometry();
                using (var ctx = quad.Open())
                {
                    ctx.BeginFigure(p0, isFilled: false, isClosed: false);
                    ctx.QuadraticBezierTo(
                        new Point(rect.Left + rect.Width * 0.34, rect.Top + rect.Height * 0.28),
                        p1,
                        isStroked: true,
                        isSmoothJoin: true);
                }
                var curvePen = new Pen(activeStroke, 1.5) { StartLineCap = PenLineCap.Round, EndLineCap = PenLineCap.Round };
                dc.DrawGeometry(null, curvePen, quad);
                var dotCenter = new Point(rect.Left + rect.Width * 0.44, rect.Top + rect.Height * 0.39);
                dc.DrawEllipse(
                    highContrast && IsSelected ? selectedForeground : Brushes.White,
                    new Pen(DarkOutlineBrush, 0.85),
                    dotCenter,
                    2.4,
                    2.4);
                break;
            }
            case ToneCurveGlyphKind.ChannelRed:
            case ToneCurveGlyphKind.ChannelGreen:
            case ToneCurveGlyphKind.ChannelBlue:
            {
                var dotBrush = Kind switch
                {
                    ToneCurveGlyphKind.ChannelRed => RedDotBrush,
                    ToneCurveGlyphKind.ChannelGreen => GreenDotBrush,
                    _ => BlueDotBrush,
                };
                var dotPen = highContrast
                    ? new Pen(IsSelected ? selectedForeground : foreground, 1.2)
                    : null;
                dc.DrawEllipse(dotBrush, dotPen, center, 5.0, 5.0);
                break;
            }
            case ToneCurveGlyphKind.Reset:
            {
                var resetGeom = Geometry.Parse("M4,10 A8,8 0 1 1 5,18 M4,4 V10 H10");
                var scale = 14.0 / 24.0;
                dc.PushTransform(new TranslateTransform(center.X - 7.0, center.Y - 7.0));
                dc.PushTransform(new ScaleTransform(scale, scale));
                var pen = new Pen(foreground, 2.0)
                {
                    StartLineCap = PenLineCap.Round,
                    EndLineCap = PenLineCap.Round,
                    LineJoin = PenLineJoin.Round,
                };
                dc.DrawGeometry(null, pen, resetGeom);
                dc.Pop();
                dc.Pop();
                break;
            }
        }
    }

    private static SolidColorBrush CreateFrozenBrush(byte a, byte r, byte g, byte b)
    {
        var brush = new SolidColorBrush(Color.FromArgb(a, r, g, b));
        brush.Freeze();
        return brush;
    }

    private static SolidColorBrush CreateFrozenBrush(byte r, byte g, byte b) =>
        CreateFrozenBrush(255, r, g, b);
}

/// <summary>曲线面板顶栏：左目标调整、中五项曲线切换（参数 / 白 / 红 / 绿 / 蓝）、右重置（含右键菜单）。</summary>
internal sealed class ToneCurveHeaderBar : Grid
{
    private static ControlTemplate? bareButtonTemplate;
    private static ControlTemplate? bareToggleTemplate;

    public ToggleButton TargetButton { get; }
    public Button ResetButton { get; }
    private readonly ToneCurveHeaderGlyph targetGlyph = new() { Kind = ToneCurveGlyphKind.Target };
    private readonly ToneCurveHeaderGlyph resetGlyph = new() { Kind = ToneCurveGlyphKind.Reset, ShowCircleFrame = false };
    private readonly Button[] tabButtons = new Button[ToneCurveTabExtensions.All.Length];
    private readonly ToneCurveHeaderGlyph[] tabGlyphs = new ToneCurveHeaderGlyph[ToneCurveTabExtensions.All.Length];
    private readonly ContextMenu resetMenu = new();
    private readonly MenuItem resetActiveMenuItem = new();
    private readonly MenuItem resetAllMenuItem = new();
    private bool syncing;
    private bool canResetActive;
    private bool canResetAll;

    public event Action<bool>? TargetToggled;
    public event Action<ToneCurveTab>? TabSelected;
    public event Action? ResetActiveRequested;
    public event Action? ResetAllRequested;

    public ToneCurveHeaderBar()
    {
        MaxWidth = 340;
        Margin = new Thickness(0, 0, 0, 6);
        ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });

        TargetButton = CreateRoundToggle(targetGlyph, "curve.target");
        TargetButton.Click += (_, _) =>
        {
            if (!syncing) TargetToggled?.Invoke(TargetButton.IsChecked == true);
        };
        Children.Add(TargetButton);

        var centerBar = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            HorizontalAlignment = HorizontalAlignment.Center,
            VerticalAlignment = VerticalAlignment.Center,
        };
        for (var i = 0; i < ToneCurveTabExtensions.All.Length; i++)
        {
            var tab = ToneCurveTabExtensions.All[i];
            var glyph = new ToneCurveHeaderGlyph
            {
                Kind = tab switch
                {
                    ToneCurveTab.Parametric => ToneCurveGlyphKind.Parametric,
                    ToneCurveTab.Rgb => ToneCurveGlyphKind.PointRgb,
                    ToneCurveTab.Red => ToneCurveGlyphKind.ChannelRed,
                    ToneCurveTab.Green => ToneCurveGlyphKind.ChannelGreen,
                    _ => ToneCurveGlyphKind.ChannelBlue,
                }
            };
            var btn = CreateRoundButton(glyph, tab.AutomationId());
            btn.Margin = new Thickness(2.5, 0, 2.5, 0);
            btn.Click += (_, _) =>
            {
                if (!syncing) TabSelected?.Invoke(tab);
            };
            tabGlyphs[i] = glyph;
            tabButtons[i] = btn;
            centerBar.Children.Add(btn);
        }
        SetColumn(centerBar, 1);
        Children.Add(centerBar);

        ResetButton = CreateRoundButton(resetGlyph, "curve.reset");
        ResetButton.Click += (_, _) =>
        {
            if (!syncing) ResetActiveRequested?.Invoke();
        };
        resetActiveMenuItem.Click += (_, _) => ResetActiveRequested?.Invoke();
        resetAllMenuItem.Click += (_, _) => ResetAllRequested?.Invoke();
        resetMenu.Items.Add(resetActiveMenuItem);
        resetMenu.Items.Add(resetAllMenuItem);
        resetMenu.Opened += (_, _) => SyncResetMenuState();

        var resetHost = new Border
        {
            Background = Brushes.Transparent,
            Child = ResetButton,
            ContextMenu = resetMenu,
        };
        ResetButton.ContextMenu = resetMenu;
        ContextMenuService.SetShowOnDisabled(ResetButton, true);
        ToolTipService.SetShowOnDisabled(ResetButton, true);
        ResetButton.PreviewKeyDown += (_, e) =>
        {
            if (HandleResetContextMenuKey(e.Key, Keyboard.Modifiers, e.SystemKey))
                e.Handled = true;
        };
        SetColumn(resetHost, 2);
        Children.Add(resetHost);
    }

    internal Button GetTabButton(ToneCurveTab tab) => tabButtons[(int)tab];
    internal ToneCurveHeaderGlyph GetTabGlyph(ToneCurveTab tab) => tabGlyphs[(int)tab];
    internal ContextMenu ResetContextMenuForTests => resetMenu;

    internal bool HandleResetContextMenuKey(Key key, ModifierKeys modifiers, Key systemKey = Key.None)
    {
        if (key != Key.Apps &&
            ((modifiers & ModifierKeys.Shift) == 0 ||
             (key != Key.F10 && (key != Key.System || systemKey != Key.F10))))
            return false;
        SyncResetMenuState();
        resetMenu.PlacementTarget = ResetButton;
        resetMenu.Placement = PlacementMode.Bottom;
        resetMenu.IsOpen = true;
        return true;
    }

    public void Refresh(
        ToneCurveTab activeTab,
        bool targetEnabled,
        Func<ToneCurveTab, bool> isTabModified,
        bool anyCurveModified,
        bool panelEnabled)
    {
        syncing = true;
        try
        {
            TargetButton.IsChecked = targetEnabled;
            TargetButton.ToolTip = Loc.Text("目标调整") + " — " + Loc.Text("在照片上取色并上下拖动");
            AutomationProperties.SetName(TargetButton, Loc.Text("目标调整"));
            AutomationProperties.SetItemStatus(TargetButton, Loc.Text(targetEnabled ? "开启" : "关闭"));
            targetGlyph.IsSelected = targetEnabled;
            targetGlyph.InvalidateVisual();

            for (var i = 0; i < ToneCurveTabExtensions.All.Length; i++)
            {
                var tab = ToneCurveTabExtensions.All[i];
                var selected = tab == activeTab;
                var modified = isTabModified(tab);
                var title = Loc.Text(tab.TitleKey());
                var btn = tabButtons[i];
                btn.Tag = selected ? "selected" : null;
                btn.ToolTip = title;
                AutomationProperties.SetName(btn, title);
                AutomationProperties.SetItemStatus(btn, Loc.Text(modified ? "已调整" : "未调整"));

                var glyph = tabGlyphs[i];
                glyph.IsSelected = selected;
                glyph.IsModified = modified;
                glyph.InvalidateVisual();
            }

            var currentModified = isTabModified(activeTab);
            canResetActive = currentModified && panelEnabled;
            canResetAll = anyCurveModified && panelEnabled;
            ResetButton.IsEnabled = canResetActive;
            ResetButton.Opacity = canResetActive ? 1.0 : 0.4;
            ResetButton.ToolTip = Loc.Text("重置这条曲线");
            AutomationProperties.SetName(ResetButton, Loc.Text("重置这条曲线"));
            AutomationProperties.SetItemStatus(ResetButton, Loc.Text(currentModified ? "已调整" : "未调整"));
            resetGlyph.InvalidateVisual();
            SyncResetMenuState();
        }
        finally
        {
            syncing = false;
        }
    }

    internal void SyncResetMenuState()
    {
        resetActiveMenuItem.Header = Loc.Text("重置这条曲线");
        resetActiveMenuItem.IsEnabled = canResetActive;
        resetAllMenuItem.Header = Loc.Text("重置全部曲线");
        resetAllMenuItem.IsEnabled = canResetAll;
    }

    private static Button CreateRoundButton(ToneCurveHeaderGlyph glyph, string automationId)
    {
        bareButtonTemplate ??= CreateContentPresenterTemplate(typeof(Button));
        var btn = new Button
        {
            Width = 28,
            Height = 28,
            MinHeight = 28,
            Padding = new Thickness(1),
            Margin = new Thickness(0),
            Background = Brushes.Transparent,
            BorderThickness = new Thickness(0),
            Cursor = Cursors.Hand,
            Template = bareButtonTemplate,
            Content = glyph,
        };
        if (Application.Current?.TryFindResource("FocusOutline") is Style focusStyle)
            btn.FocusVisualStyle = focusStyle;
        AutomationProperties.SetAutomationId(btn, automationId);
        btn.MouseEnter += (_, _) => { glyph.IsHovered = true; glyph.InvalidateVisual(); };
        btn.MouseLeave += (_, _) => { glyph.IsHovered = false; glyph.InvalidateVisual(); };
        return btn;
    }

    private static ToggleButton CreateRoundToggle(ToneCurveHeaderGlyph glyph, string automationId)
    {
        bareToggleTemplate ??= CreateContentPresenterTemplate(typeof(ToggleButton));
        var toggle = new ToggleButton
        {
            Width = 28,
            Height = 28,
            MinHeight = 28,
            Padding = new Thickness(1),
            Margin = new Thickness(0),
            Background = Brushes.Transparent,
            BorderThickness = new Thickness(0),
            Cursor = Cursors.Hand,
            Template = bareToggleTemplate,
            Content = glyph,
        };
        if (Application.Current?.TryFindResource("FocusOutline") is Style focusStyle)
            toggle.FocusVisualStyle = focusStyle;
        AutomationProperties.SetAutomationId(toggle, automationId);
        toggle.MouseEnter += (_, _) => { glyph.IsHovered = true; glyph.InvalidateVisual(); };
        toggle.MouseLeave += (_, _) => { glyph.IsHovered = false; glyph.InvalidateVisual(); };
        return toggle;
    }

    private static ControlTemplate CreateContentPresenterTemplate(Type targetType)
    {
        var template = new ControlTemplate(targetType);
        var border = new FrameworkElementFactory(typeof(Border));
        border.SetValue(Border.BackgroundProperty, Brushes.Transparent);
        var presenter = new FrameworkElementFactory(typeof(ContentPresenter));
        presenter.SetValue(HorizontalAlignmentProperty, HorizontalAlignment.Center);
        presenter.SetValue(VerticalAlignmentProperty, VerticalAlignment.Center);
        border.AppendChild(presenter);
        template.VisualTree = border;
        template.Seal();
        return template;
    }
}
