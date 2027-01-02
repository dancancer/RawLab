using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;

namespace RawLab.Windows;

/// <summary>两项自适应横排/双行容器：常规宽度排单行；空间不足或大字号（&gt;= 20）时自动排成两行防截断。</summary>
internal sealed class ToneCurveAdaptivePairPanel : Panel
{
    public double HorizontalGap { get; set; } = 10.0;
    public double VerticalGap { get; set; } = 4.0;
    public bool CollapseWhenWidthInsufficient { get; set; } = true;
    public bool IsStacked { get; private set; }

    protected override Size MeasureOverride(Size availableSize)
    {
        if (InternalChildren.Count < 2)
        {
            if (InternalChildren.Count == 1)
            {
                InternalChildren[0].Measure(availableSize);
                return InternalChildren[0].DesiredSize;
            }
            return default;
        }

        var c0 = InternalChildren[0];
        var c1 = InternalChildren[1];
        var unconstrained = new Size(double.PositiveInfinity, double.PositiveInfinity);
        c0.Measure(unconstrained);
        c1.Measure(unconstrained);

        var fontSize = TextElement.GetFontSize(this);
        var availW = double.IsInfinity(availableSize.Width) ? 340.0 : availableSize.Width;
        var neededInline = c0.DesiredSize.Width + HorizontalGap + c1.DesiredSize.Width;
        IsStacked = fontSize >= 20.0 || (CollapseWhenWidthInsufficient && neededInline > availW + 0.5);

        if (IsStacked)
        {
            var rowSize = new Size(availW, double.PositiveInfinity);
            c0.Measure(rowSize);
            c1.Measure(rowSize);
            var w = double.IsInfinity(availableSize.Width)
                ? Math.Max(c0.DesiredSize.Width, c1.DesiredSize.Width)
                : availW;
            return new Size(w, c0.DesiredSize.Height + VerticalGap + c1.DesiredSize.Height);
        }

        var totalW = double.IsInfinity(availableSize.Width) ? Math.Max(neededInline, 220.0) : availW;
        return new Size(totalW, Math.Max(c0.DesiredSize.Height, c1.DesiredSize.Height));
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        if (InternalChildren.Count < 2)
        {
            if (InternalChildren.Count == 1)
                InternalChildren[0].Arrange(new Rect(finalSize));
            return finalSize;
        }

        var c0 = InternalChildren[0];
        var c1 = InternalChildren[1];
        if (IsStacked)
        {
            var h0 = c0.DesiredSize.Height;
            var h1 = c1.DesiredSize.Height;
            c0.Arrange(new Rect(0, 0, finalSize.Width, h0));
            c1.Arrange(new Rect(0, h0 + VerticalGap, finalSize.Width, h1));
            return new Size(finalSize.Width, h0 + VerticalGap + h1);
        }

        var w0 = Math.Min(c0.DesiredSize.Width, finalSize.Width);
        var w1 = Math.Min(c1.DesiredSize.Width, Math.Max(0, finalSize.Width - w0 - HorizontalGap));
        var h = Math.Max(c0.DesiredSize.Height, c1.DesiredSize.Height);
        c0.Arrange(new Rect(0, (h - c0.DesiredSize.Height) * 0.5, w0, c0.DesiredSize.Height));
        c1.Arrange(new Rect(Math.Max(w0 + HorizontalGap, finalSize.Width - w1), (h - c1.DesiredSize.Height) * 0.5, w1, c1.DesiredSize.Height));
        return new Size(finalSize.Width, h);
    }
}

/// <summary>点曲线图下方的“输入 / 输出”坐标栏（全局曲线与局部蒙版曲线共用）：SDR 为 0–255 整数，HDR 为 -8.00..+8.00 EV。</summary>
internal sealed class ToneCurveCoordinateBar : Grid
{
    private static readonly NumericRange SdrByteRange = new(0, 255, Grid: 1, Wheel: 10, FineWheel: 1, FixedDecimals: 0);
    private static readonly NumericRange HdrEvRange = new(-8, 8, Grid: 0.01, Wheel: 0.10, FineWheel: 0.01, FixedDecimals: 2, AllowOffGrid: true);

    public const double HdrMinEv = -8.0;
    public const double HdrMaxEv = 8.0;
    public const double HdrSpanEv = 16.0;

    internal ParameterRow XRow { get; } = new() { Compact = true, MinHeight = 28 };
    internal ParameterRow YRow { get; } = new() { Compact = true, MinHeight = 28 };
    internal ToneCurveAdaptivePairPanel PairPanel { get; } = new();

    private readonly StackPanel xReadoutItem = new() { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
    private readonly StackPanel yReadoutItem = new() { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
    private readonly TextBlock xReadoutLabel = new() { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 6, 0) };
    private readonly TextBlock yReadoutLabel = new() { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 6, 0) };
    private readonly Border xReadoutBorder = CreateReadoutBorder();
    private readonly Border yReadoutBorder = CreateReadoutBorder();
    private readonly TextBlock xReadoutText = CreateReadoutValueText();
    private readonly TextBlock yReadoutText = CreateReadoutValueText();
    private readonly TextBlock xReadoutUnit = CreateReadoutUnitText();
    private readonly TextBlock yReadoutUnit = CreateReadoutUnitText();
    private readonly Grid xSlot = new();
    private readonly Grid ySlot = new();

    private ToneCurveShape currentShape = new();
    private int? activeIndex;
    private bool usesExposureStops;
    private bool syncing;

    public event Action<ToneCurveShape, bool>? ShapeChanged;

    public ToneCurveCoordinateBar()
    {
        MaxWidth = 340;
        Margin = new Thickness(0, 4, 0, 2);

        xReadoutBorder.Child = xReadoutText;
        yReadoutBorder.Child = yReadoutText;
        xReadoutItem.Children.Add(xReadoutLabel);
        xReadoutItem.Children.Add(xReadoutBorder);
        xReadoutItem.Children.Add(xReadoutUnit);

        yReadoutItem.Children.Add(yReadoutLabel);
        yReadoutItem.Children.Add(yReadoutBorder);
        yReadoutItem.Children.Add(yReadoutUnit);

        xReadoutLabel.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        yReadoutLabel.SetResourceReference(TextBlock.ForegroundProperty, "Muted");

        xSlot.Children.Add(XRow);
        xSlot.Children.Add(xReadoutItem);
        ySlot.Children.Add(YRow);
        ySlot.Children.Add(yReadoutItem);

        PairPanel.Children.Add(xSlot);
        PairPanel.Children.Add(ySlot);
        Children.Add(PairPanel);

        // 拦截上下方向键：不按 Shift 用细步长（1 / 0.01 EV），按住 Shift 用粗步长（10 / 0.10 EV）。
        XRow.AddHandler(PreviewKeyDownEvent, new KeyEventHandler((_, e) => HandleStepKey(XRow, e)), handledEventsToo: false);
        YRow.AddHandler(PreviewKeyDownEvent, new KeyEventHandler((_, e) => HandleStepKey(YRow, e)), handledEventsToo: false);

        XRow.Changed += (next, dragging) =>
        {
            if (syncing || activeIndex is not { } idx) return;
            var editing = EditingShape;
            if (!editing.CanMoveX(idx)) return;
            var norm = DisplayToNormalized(next, usesExposureStops);
            ShapeChanged?.Invoke(editing.Moving(idx, norm, editing.Points[idx].Y), dragging);
        };
        YRow.Changed += (next, dragging) =>
        {
            if (syncing || activeIndex is not { } idx) return;
            var editing = EditingShape;
            if (!editing.CanMoveY(idx)) return;
            var norm = DisplayToNormalized(next, usesExposureStops);
            ShapeChanged?.Invoke(editing.Moving(idx, editing.Points[idx].X, norm), dragging);
        };
    }

    public bool IsStackedLayout => PairPanel.IsStacked;

    private ToneCurveShape EditingShape =>
        currentShape.Mode == ToneCurveMode.Custom ? currentShape : ToneCurveShape.Identity;

    public static int NormalizedToSdrByte(double norm)
    {
        var clamped = Math.Clamp(norm, 0.0, 1.0);
        // 先消除 1/255 累加产生的 ~1e-14 双精度尾差，再按 half-away-from-zero 取整到 0..255。
        var scaled = Math.Round(clamped * 255.0, 12, MidpointRounding.AwayFromZero);
        var rounded = (int)Math.Round(scaled, MidpointRounding.AwayFromZero);
        return Math.Clamp(rounded, 0, 255);
    }

    public static double SdrByteToNormalized(double byteVal) =>
        Math.Clamp(byteVal / 255.0, 0.0, 1.0);

    public static double NormalizedToHdrEv(double norm)
    {
        var ev = HdrMinEv + Math.Clamp(norm, 0.0, 1.0) * HdrSpanEv;
        return Math.Abs(ev) < 0.005 ? 0.0 : ev;
    }

    public static double HdrEvToNormalized(double ev) =>
        Math.Clamp((ev - HdrMinEv) / HdrSpanEv, 0.0, 1.0);

    public static double NormalizedToDisplay(double norm, bool hdr) =>
        hdr ? NormalizedToHdrEv(norm) : NormalizedToSdrByte(norm);

    public static double DisplayToNormalized(double val, bool hdr) =>
        hdr ? HdrEvToNormalized(val) : SdrByteToNormalized(val);

    public static string FormatHoverReadout(double? hoverX, IReadOnlyList<ToneCurvePoint> sampledCurve, bool horizontal, bool hdr)
    {
        if (hoverX is not { } hx || !double.IsFinite(hx)) return "—";
        var clampedX = Math.Clamp(hx, 0.0, 1.0);
        var norm = horizontal ? clampedX : ToneCurveCanvas.InterpolateSampledY(sampledCurve, clampedX);
        if (hdr)
        {
            var clean = NormalizedToHdrEv(norm);
            var text = clean.ToString("F2", CultureInfo.InvariantCulture);
            return clean > 0 ? "+" + text : text;
        }
        return NormalizedToSdrByte(norm).ToString(CultureInfo.InvariantCulture);
    }

    public bool Commit() =>
        activeIndex == null || (XRow.Commit() && YRow.Commit());

    public void CancelInput()
    {
        XRow.CancelInput();
        YRow.CancelInput();
    }

    public void Refresh(
        ToneCurveShape shape,
        int? selectedPoint,
        double? hoverX,
        IReadOnlyList<ToneCurvePoint> sampledCurve,
        bool hdr,
        bool hasActiveLegacySCurve,
        object? sourceIdentity,
        object? inputScopePrefix,
        bool assignGlobalAutomationIds = true)
    {
        var wasSyncing = syncing;
        syncing = true;
        try
        {
            currentShape = shape;
            usesExposureStops = hdr;
            var editing = EditingShape;
            activeIndex = !hasActiveLegacySCurve &&
                          selectedPoint is { } idx &&
                          idx >= 0 && idx < editing.Points.Count
                ? idx
                : null;

            var inTitle = Loc.Text("输入");
            var outTitle = Loc.Text("输出");
            var xId = assignGlobalAutomationIds ? "curve.value.x" : "mask.curve.value.x";
            var yId = assignGlobalAutomationIds ? "curve.value.y" : "mask.curve.value.y";

            if (activeIndex is { } pointIdx)
            {
                XRow.Visibility = YRow.Visibility = Visibility.Visible;
                xReadoutItem.Visibility = yReadoutItem.Visibility = Visibility.Collapsed;
                AutomationProperties.SetAutomationId(xReadoutBorder, "");
                AutomationProperties.SetAutomationId(yReadoutBorder, "");
                AutomationProperties.SetAutomationId(XRow.Number, xId);
                AutomationProperties.SetAutomationId(YRow.Number, yId);

                var pt = editing.Points[pointIdx];
                var range = hdr ? HdrEvRange : SdrByteRange;
                var unit = hdr ? "EV" : "";
                var defaultXNorm = pointIdx == 0 ? 0.0 : (pointIdx == editing.Points.Count - 1 ? 1.0 : pt.X);
                XRow.SourceIdentity = YRow.SourceIdentity = sourceIdentity;
                XRow.Refresh(
                    inTitle,
                    range,
                    NormalizedToDisplay(pt.X, hdr),
                    NormalizedToDisplay(defaultXNorm, hdr),
                    unit,
                    enabled: editing.CanMoveX(pointIdx),
                    inputScope: (inputScopePrefix, pointIdx, "x"));
                YRow.Refresh(
                    outTitle,
                    range,
                    NormalizedToDisplay(pt.Y, hdr),
                    NormalizedToDisplay(pt.X, hdr),
                    unit,
                    enabled: editing.CanMoveY(pointIdx),
                    inputScope: (inputScopePrefix, pointIdx, "y"));
            }
            else
            {
                XRow.CancelInput();
                YRow.CancelInput();
                XRow.Visibility = YRow.Visibility = Visibility.Collapsed;
                xReadoutItem.Visibility = yReadoutItem.Visibility = Visibility.Visible;
                AutomationProperties.SetAutomationId(XRow.Number, "");
                AutomationProperties.SetAutomationId(YRow.Number, "");
                AutomationProperties.SetAutomationId(xReadoutBorder, xId);
                AutomationProperties.SetAutomationId(yReadoutBorder, yId);

                var xVal = FormatHoverReadout(hoverX, sampledCurve, horizontal: true, hdr);
                var yVal = FormatHoverReadout(hoverX, sampledCurve, horizontal: false, hdr);
                var boxWidth = hdr ? 68.0 : 56.0;
                xReadoutBorder.Width = yReadoutBorder.Width = boxWidth;
                xReadoutLabel.Text = inTitle;
                yReadoutLabel.Text = outTitle;
                xReadoutText.Text = xVal;
                yReadoutText.Text = yVal;
                xReadoutUnit.Visibility = yReadoutUnit.Visibility = hdr ? Visibility.Visible : Visibility.Collapsed;

                AutomationProperties.SetName(xReadoutBorder, Loc.Format("{0}数值", inTitle));
                AutomationProperties.SetItemStatus(xReadoutBorder, xVal);
                AutomationProperties.SetName(yReadoutBorder, Loc.Format("{0}数值", outTitle));
                AutomationProperties.SetItemStatus(yReadoutBorder, yVal);
            }
        }
        finally
        {
            syncing = wasSyncing;
        }
    }

    public void RefreshHoverOnly(double? hoverX, IReadOnlyList<ToneCurvePoint> sampledCurve)
    {
        if (activeIndex != null) return;
        var xVal = FormatHoverReadout(hoverX, sampledCurve, horizontal: true, usesExposureStops);
        var yVal = FormatHoverReadout(hoverX, sampledCurve, horizontal: false, usesExposureStops);
        xReadoutText.Text = xVal;
        yReadoutText.Text = yVal;
        AutomationProperties.SetItemStatus(xReadoutBorder, xVal);
        AutomationProperties.SetItemStatus(yReadoutBorder, yVal);
    }

    private void HandleStepKey(ParameterRow row, KeyEventArgs e)
    {
        if (HandleStepKeyInput(row, e.Key, Keyboard.Modifiers))
            e.Handled = true;
    }

    internal bool HandleStepKeyInput(ParameterRow row, Key key, ModifierKeys modifiers)
    {
        if (key is not (Key.Up or Key.Down) || !row.IsEnabled || row.Number.IsReadOnly)
            return false;
        if (!row.Commit())
            return true;
        var coarse = (modifiers & ModifierKeys.Shift) != 0;
        var step = usesExposureStops ? (coarse ? 0.10 : 0.01) : (coarse ? 10.0 : 1.0);
        var dir = key == Key.Up ? 1.0 : -1.0;
        var range = usesExposureStops ? HdrEvRange : SdrByteRange;
        row.Number.SetNumericValue?.Invoke(range.Clamp(row.Number.ActualValue + dir * step));
        return true;
    }

    private static Border CreateReadoutBorder()
    {
        var border = new Border
        {
            Height = 26,
            Padding = new Thickness(6, 2, 6, 2),
            CornerRadius = new CornerRadius(4),
            BorderThickness = new Thickness(1),
            Opacity = 0.65,
            VerticalAlignment = VerticalAlignment.Center,
        };
        border.SetResourceReference(Border.BackgroundProperty, "InputSurface");
        border.SetResourceReference(Border.BorderBrushProperty, "Outline");
        return border;
    }

    private static TextBlock CreateReadoutValueText()
    {
        var tb = new TextBlock
        {
            Text = "—",
            HorizontalAlignment = HorizontalAlignment.Right,
            VerticalAlignment = VerticalAlignment.Center,
        };
        Typography.SetNumeralAlignment(tb, FontNumeralAlignment.Tabular);
        tb.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        return tb;
    }

    private static TextBlock CreateReadoutUnitText()
    {
        var tb = new TextBlock
        {
            Text = "EV",
            Margin = new Thickness(4, 0, 0, 0),
            VerticalAlignment = VerticalAlignment.Center,
            Opacity = 0.7,
            Visibility = Visibility.Collapsed,
        };
        tb.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        return tb;
    }
}
