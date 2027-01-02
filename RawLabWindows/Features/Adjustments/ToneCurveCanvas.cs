using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;

namespace RawLab.Windows;

public sealed partial class ToneCurveCanvas : FrameworkElement
{
    public const double PlotInset = 14.0;
    public const double MaxSide = 340.0;
    public const double HitRadiusDip = 12.0;
    public const double DragOutDeleteMargin = ToneCurveInputSession.DragOutDeleteMargin;

    private static readonly string WindowsPointHintKey =
        "点击曲线添加或拖动控制点；按住 Alt 慢速微调；Ctrl+左右方向键切换控制点，方向键移动；双击、拖出画布或按 Delete 删除控制点。";
    private static readonly string ParametricHintKey =
        "在画布内上下拖动调节对应明暗段；拖动底边三角调节分割位置，双击三角复位。";

    private readonly ToneCurveInputSession pointSession;
    private readonly ToneCurveParametricSession parametricSession;
    private readonly ToneCurveHistogramBackdrop backdrop = new();

    private ToneCurveSettings value = new();
    private ToneCurveSettings beforeGestureValue = new();
    private double legacyPercent;
    private double beforeGestureLegacyPercent;
    private bool usesExposureStops;
    private bool showSplitMarkers;
    private bool allowsPointEditing = true;
    private bool allowsParametricEditing;
    private object? source;
    private int? selectedPoint;
    private ToneCurveParametricSplit? selectedSplit;
    private ToneCurveParametricBand? activeBand;
    private double? hoverX;
    private ToneCurveChannel channel = ToneCurveChannel.Rgb;
    private uint[]? histogramBins;
    private IReadOnlyList<ToneCurvePoint> samples = [];
    private IReadOnlyList<ToneCurveScopeLocus> scopeLoci = [];
    private Point? lastRightClickLocation;
    private bool altHeldMidDrag;
    private bool shiftHeldMidDrag;

    private bool IsParametricView => showSplitMarkers && channel == ToneCurveChannel.Rgb;
    private double EffectiveLegacyPercent => channel == ToneCurveChannel.Rgb ? legacyPercent : 0.0;

    internal IReadOnlyList<ToneCurveScopeLocus> ScopeLociForTests => scopeLoci;
    internal IReadOnlyList<ToneCurvePoint> SampledPoints => samples;
    internal int HistogramComputeCountForTests => backdrop.HistogramComputeCount;
    internal int HistogramGeometryBuildCountForTests => backdrop.HistogramGeometryBuildCount;
    internal bool IsDragging => pointSession.IsActive || parametricSession.IsActive;
    internal bool IsFineDragActive => pointSession.IsFineActive || parametricSession.IsFineActive;
    internal int? SelectedPoint => selectedPoint;
    internal ToneCurveParametricSplit? SelectedSplit => selectedSplit;
    internal ToneCurveParametricBand? ActiveBand => activeBand;
    internal double? HoverNormalizedX => hoverX;

    public Func<bool>? PrepareEditing { get; set; }
    public Func<bool>? CanResetChannel { get; set; }
    public Action? OnResetChannel { get; set; }
    public Func<bool>? CanResetAll { get; set; }
    public Action? OnResetAll { get; set; }
    public Action? OnResetParametricBands { get; set; }
    public Action? OnResetParametricSplits { get; set; }
    internal Action? ClearLegacyCallback { get; set; }

    internal Func<ToneCurveSettings, ToneCurveChannel, bool, double, bool, int, IReadOnlyList<ToneCurvePoint>> DisplaySampler { get; set; } =
        static (next, ch, includeParam, legacyPct, hdr, count) =>
        {
            try
            {
                return ToneCurveSampling.SampledDisplayPoints(next, ch, includeParam, legacyPct, hdr, count);
            }
            catch (DllNotFoundException)
            {
                if (ch == ToneCurveChannel.Rgb && next.Mode == ToneCurveMode.Legacy && Math.Abs(legacyPct) > 1e-6 && !hdr)
                {
                    var pts = new ToneCurvePoint[count];
                    for (var i = 0; i < count; i++)
                    {
                        var px = (double)i / (count - 1);
                        pts[i] = new(px, ToneCurveShape.EvaluateSdrLegacySCurve(px, legacyPct));
                    }
                    return pts;
                }
                return next.Mode == ToneCurveMode.Custom ? next.Points : ToneCurveShape.Identity.Points;
            }
        };
    internal Func<ToneCurveSettings, double, double, bool, double>? PointEvaluatorOverride { get; set; }
    internal Func<bool>? CaptureMouseOverride { get; set; }
    internal Action? ReleaseMouseCaptureOverride { get; set; }

    public event Action<ToneCurveSettings, bool>? Changed;
    public event Action<int?>? SelectedPointChanged;
    public event Action<ToneCurveParametricSplit?>? SelectedSplitChanged;
    public event Action<ToneCurveParametricBand?>? ActiveBandChanged;
    public event Action<double?>? HoverXChanged;

    public ToneCurveCanvas()
    {
        pointSession = new ToneCurveInputSession();
        parametricSession = new ToneCurveParametricSession();
        HorizontalAlignment = HorizontalAlignment.Stretch;
        MaxWidth = MaxSide;
        Focusable = true;
        KeyboardNavigation.SetIsTabStop(this, true);
        if (Application.Current?.TryFindResource("FocusOutline") is Style focusStyle)
            FocusVisualStyle = focusStyle;
        AutomationProperties.SetAutomationId(this, "curve.canvas");

        IsVisibleChanged += (_, _) => { if (!IsVisible) { SetHoverX(null); CancelGesture(); } };
        IsEnabledChanged += (_, _) => { if (!IsEnabled) { SetHoverX(null); CancelGesture(); } InvalidateVisual(); };
        Unloaded += (_, _) => { SetHoverX(null); CancelGesture(); };
        GotKeyboardFocus += (_, _) => InvalidateVisual();
        LostKeyboardFocus += (_, _) => InvalidateVisual();
        ReconfigureSessions();
    }

    public static double InterpolateSampledY(IReadOnlyList<ToneCurvePoint> curveSamples, double x)
    {
        var clamped = Math.Clamp(x, 0.0, 1.0);
        if (curveSamples.Count < 2) return clamped;
        var scaled = clamped * (curveSamples.Count - 1);
        var lo = Math.Clamp((int)scaled, 0, curveSamples.Count - 2);
        var frac = scaled - lo;
        return curveSamples[lo].Y + (curveSamples[lo + 1].Y - curveSamples[lo].Y) * frac;
    }

    protected override Size MeasureOverride(Size availableSize)
    {
        if (!double.IsNaN(Width) && !double.IsNaN(Height))
            return new Size(Width, Height);
        var w = double.IsInfinity(availableSize.Width) ? MaxSide : Math.Min(MaxSide, Math.Max(64.0, availableSize.Width));
        var h = double.IsInfinity(availableSize.Height) ? w : Math.Min(MaxSide, Math.Max(64.0, availableSize.Height));
        var side = Math.Min(w, h);
        return new Size(side, side);
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        if (!double.IsNaN(Width) && !double.IsNaN(Height))
            return finalSize;
        var side = Math.Max(1.0, Math.Min(finalSize.Width, finalSize.Height));
        return new Size(side, side);
    }

    public void SetHistogramBins(uint[]? bins)
    {
        if (ReferenceEquals(histogramBins, bins)) return;
        histogramBins = bins;
        backdrop.InvalidateBins();
        InvalidateVisual();
    }

    internal void SetScopeLoci(IReadOnlyList<ToneCurveScopeLocus>? loci)
    {
        var next = loci ?? [];
        if (ReferenceEquals(scopeLoci, next) || (scopeLoci.Count == 0 && next.Count == 0)) return;
        scopeLoci = next;
        InvalidateVisual();
    }

    public void Refresh(
        ToneCurveSettings next,
        object? identity,
        int? index,
        ToneCurveChannel nextChannel = ToneCurveChannel.Rgb,
        bool nextShowSplitMarkers = false,
        bool nextAllowsPointEditing = true,
        bool nextAllowsParametricEditing = false,
        double nextLegacyPercent = 0,
        bool nextUsesExposureStops = false,
        ToneCurveParametricSplit? nextSelectedSplit = null,
        ToneCurveParametricBand? externalActiveBand = null)
    {
        var scopeChanged = !Equals(source, identity) ||
                           channel != nextChannel ||
                           showSplitMarkers != nextShowSplitMarkers ||
                           usesExposureStops != nextUsesExposureStops;
        if (scopeChanged && IsDragging)
            CancelGesture();

        var resampleNeeded = scopeChanged ||
                             value != next ||
                             Math.Abs(legacyPercent - nextLegacyPercent) > 1e-12 ||
                             samples.Count == 0;

        source = identity;
        channel = nextChannel;
        showSplitMarkers = nextShowSplitMarkers;
        allowsPointEditing = nextAllowsPointEditing;
        allowsParametricEditing = nextAllowsParametricEditing;
        legacyPercent = nextLegacyPercent;
        usesExposureStops = nextUsesExposureStops;
        selectedPoint = (next.Mode == ToneCurveMode.Legacy && Math.Abs(EffectiveLegacyPercent) > 1e-6) ? null : index;
        if (!IsDragging)
        {
            selectedSplit = nextSelectedSplit;
            activeBand = externalActiveBand;
        }
        value = next;
        if (resampleNeeded)
            Resample();
        ReconfigureSessions();
        UpdateAccessibilityMetadata();
        InvalidateVisual();
    }

    private void Resample()
    {
        samples = IsParametricView
            ? DisplaySampler(value, ToneCurveChannel.Rgb, true, EffectiveLegacyPercent, usesExposureStops, 257)
            : DisplaySampler(value, ToneCurveChannel.Rgb, false, EffectiveLegacyPercent, usesExposureStops, 257);
    }

    private void UpdateAccessibilityMetadata()
    {
        var name = Loc.Text(IsParametricView ? "参数曲线" : "曲线");
        var hint = Loc.Text(IsParametricView ? ParametricHintKey : WindowsPointHintKey);
        string status;
        if (IsParametricView)
            status = Loc.Text(value.Parametric.IsDefault ? "未调整" : "已调整");
        else if (value.Mode == ToneCurveMode.Legacy && Math.Abs(EffectiveLegacyPercent) > 1e-6)
            status = Loc.Text("已调整");
        else
            status = Loc.Format("多点曲线（{0} 个控制点）", value.Mode == ToneCurveMode.Custom ? value.Points.Count : 2);

        ToolTip = hint;
        AutomationProperties.SetName(this, name);
        AutomationProperties.SetHelpText(this, hint);
        AutomationProperties.SetItemStatus(this, status);
    }

    private void ReconfigureSessions()
    {
        var scopeToken = (source, channel, showSplitMarkers, usesExposureStops);
        pointSession.Configure(new ToneCurveInputConfiguration(
            Read: () => value,
            Selected: () => (value.Mode == ToneCurveMode.Legacy && Math.Abs(EffectiveLegacyPercent) > 1e-6) ? null : selectedPoint,
            Scope: scopeToken,
            Fine: false,
            Enabled: IsEnabled && allowsPointEditing && !IsParametricView,
            IsHdr: usesExposureStops,
            ReadLegacyPercent: () => EffectiveLegacyPercent,
            ClearLegacy: () =>
            {
                legacyPercent = 0;
                ClearLegacyCallback?.Invoke();
            },
            EvaluateY: EvaluatePointCurveAt,
            IsCurrent: () => IsEnabled,
            Prepare: () => PrepareEditing?.Invoke() != false,
            Begin: BeginCanvasTransaction,
            Select: SetSelectedPointInternal,
            Change: PublishPointChange,
            End: CompleteCanvasTransaction,
            Cancel: AbortCanvasTransaction));

        parametricSession.Configure(new ToneCurveParametricInputConfiguration(
            Read: () => value.Parametric,
            SelectedSplit: () => selectedSplit,
            Scope: (scopeToken, "parametric"),
            Fine: false,
            Enabled: IsEnabled && allowsParametricEditing && IsParametricView,
            IsCurrent: () => IsEnabled,
            Prepare: () => PrepareEditing?.Invoke() != false,
            Begin: BeginCanvasTransaction,
            SelectSplit: SetSelectedSplitInternal,
            ActiveBandChanged: SetActiveBandInternal,
            Change: PublishParametricChange,
            End: CompleteCanvasTransaction,
            Cancel: AbortCanvasTransaction));
    }

    private double EvaluatePointCurveAt(ToneCurveSettings curve, double x)
    {
        if (PointEvaluatorOverride != null)
            return PointEvaluatorOverride(curve, x, EffectiveLegacyPercent, usesExposureStops);
        try
        {
            return ToneCurveSampling.SampledPointCurveValue(curve, x, ToneCurveChannel.Rgb, EffectiveLegacyPercent, usesExposureStops);
        }
        catch (DllNotFoundException)
        {
            return curve.Mode == ToneCurveMode.Legacy && Math.Abs(EffectiveLegacyPercent) > 1e-6 && !usesExposureStops
                ? ToneCurveShape.EvaluateSdrLegacySCurve(x, EffectiveLegacyPercent)
                : ToneCurveInputSession.FallbackEvaluateY(curve, x);
        }
    }

    private bool BeginCanvasTransaction()
    {
        beforeGestureValue = value;
        beforeGestureLegacyPercent = legacyPercent;
        RaiseEvent(new RoutedEventArgs(ParameterRow.GestureStartedEvent));
        return true;
    }

    private void CompleteCanvasTransaction()
    {
        altHeldMidDrag = false;
        shiftHeldMidDrag = false;
        RaiseEvent(new RoutedEventArgs(ParameterRow.GestureCompletedEvent));
    }

    private void AbortCanvasTransaction()
    {
        altHeldMidDrag = false;
        shiftHeldMidDrag = false;
        value = beforeGestureValue;
        legacyPercent = beforeGestureLegacyPercent;
        Resample();
        UpdateAccessibilityMetadata();
        InvalidateVisual();
        RaiseEvent(new RoutedEventArgs(ParameterRow.GestureCancelledEvent));
    }

    private void PublishPointChange(ToneCurveSettings next, bool interactive)
    {
        value = next;
        Resample();
        UpdateAccessibilityMetadata();
        InvalidateVisual();
        Changed?.Invoke(next, interactive);
    }

    private void PublishParametricChange(ToneCurveParametric nextParam, bool interactive)
    {
        var next = new ToneCurveSettings(value.Mode, value.Points, value.Channels, value.ApplyToLuminosity, nextParam);
        value = next;
        Resample();
        UpdateAccessibilityMetadata();
        InvalidateVisual();
        Changed?.Invoke(next, interactive);
    }

    private void SetSelectedPointInternal(int? next)
    {
        if (selectedPoint == next) return;
        selectedPoint = next;
        InvalidateVisual();
        SelectedPointChanged?.Invoke(next);
    }

    private void SetSelectedSplitInternal(ToneCurveParametricSplit? next)
    {
        if (selectedSplit == next) return;
        selectedSplit = next;
        InvalidateVisual();
        SelectedSplitChanged?.Invoke(next);
    }

    private void SetActiveBandInternal(ToneCurveParametricBand? next)
    {
        if (activeBand == next) return;
        activeBand = next;
        InvalidateVisual();
        ActiveBandChanged?.Invoke(next);
    }

    private void SetHoverX(double? next)
    {
        if (hoverX == next) return;
        hoverX = next;
        InvalidateVisual();
        HoverXChanged?.Invoke(next);
    }

    private Rect PlotRect
    {
        get
        {
            var w = Math.Max(1.0, ActualWidth - PlotInset * 2.0);
            var h = Math.Max(1.0, ActualHeight - PlotInset * 2.0);
            return new Rect(PlotInset, PlotInset, w, h);
        }
    }

    private Point Normalized(Point point)
    {
        var rect = PlotRect;
        return new Point((point.X - rect.X) / rect.Width, 1.0 - (point.Y - rect.Y) / rect.Height);
    }

    private Point CanvasPoint(ToneCurvePoint p)
    {
        var rect = PlotRect;
        return new Point(rect.X + p.X * rect.Width, rect.Bottom - p.Y * rect.Height);
    }

    private (double TolX, double TolY) HitTolerance
    {
        get
        {
            var rect = PlotRect;
            return (HitRadiusDip / rect.Width, HitRadiusDip / rect.Height);
        }
    }

    private bool IsCurrentFineModifier() =>
        altHeldMidDrag || shiftHeldMidDrag ||
        (Keyboard.Modifiers & (ModifierKeys.Alt | ModifierKeys.Shift)) != 0;

    private bool AcquirePointerCapture() => CaptureMouseOverride != null ? CaptureMouseOverride() : CaptureMouse();

    private void ReleasePointerCapture()
    {
        if (ReleaseMouseCaptureOverride != null) ReleaseMouseCaptureOverride();
        else ReleaseMouseCapture();
    }

    protected override void OnMouseLeftButtonDown(MouseButtonEventArgs e)
    {
        if (HandleLeftButtonDown(e.GetPosition(this), e.ClickCount, IsCurrentFineModifier(), Environment.TickCount64))
            e.Handled = true;
    }

    internal bool HandleLeftButtonDown(Point location, int clickCount = 1, bool? fine = null, long? nowMsOverride = null)
    {
        if (!IsEnabled) return false;
        ReconfigureSessions();
        var norm = Normalized(location);
        var (tolX, tolY) = HitTolerance;
        var useFine = fine ?? IsCurrentFineModifier();

        if (IsParametricView)
        {
            if (!allowsParametricEditing) return false;
            Focus();
            var started = parametricSession.Begin(norm.X, norm.Y, tolX, tolY, useFine, clickCount, nowMsOverride);
            if (started && !AcquirePointerCapture())
            {
                parametricSession.Cancel();
                return false;
            }
            return true;
        }

        if (!allowsPointEditing) return false;
        var hadArmedOrChanged = value;
        var begun = pointSession.Begin(norm.X, norm.Y, tolX, tolY, useFine, clickCount, nowMsOverride);
        if (begun)
        {
            if (!AcquirePointerCapture())
            {
                pointSession.Cancel();
                return false;
            }
            Focus();
            return true;
        }
        if (value != hadArmedOrChanged)
        {
            Focus();
            return true;
        }
        return false;
    }

    protected override void OnMouseMove(MouseEventArgs e)
    {
        var pos = e.GetPosition(this);
        if (IsDragging)
        {
            if (e.LeftButton != MouseButtonState.Pressed) { CancelGesture(); return; }
            if (HandlePointerMove(pos, IsCurrentFineModifier())) e.Handled = true;
            return;
        }
        UpdateHoverAt(pos);
    }

    internal bool HandlePointerMove(Point location, bool? fine = null)
    {
        if (!IsDragging)
        {
            UpdateHoverAt(location);
            return false;
        }
        var norm = Normalized(location);
        SetHoverX(Math.Clamp(norm.X, 0.0, 1.0));
        var useFine = fine ?? IsCurrentFineModifier();
        if (pointSession.IsActive) pointSession.Move(norm.X, norm.Y, useFine);
        else if (parametricSession.IsActive) parametricSession.Move(norm.X, norm.Y, useFine);
        return true;
    }

    private void UpdateHoverAt(Point location)
    {
        var norm = Normalized(location);
        if (IsParametricView && allowsParametricEditing)
        {
            var (tolX, tolY) = HitTolerance;
            if (parametricSession.HitSplit(norm.X, norm.Y, tolX, tolY) != null)
            {
                SetHoverX(Math.Clamp(norm.X, 0.0, 1.0));
                SetActiveBandInternal(null);
                return;
            }
            if (norm.X is >= 0.0 and <= 1.0 && norm.Y is >= 0.0 and <= 1.0)
            {
                SetHoverX(norm.X);
                SetActiveBandInternal(value.Parametric.BandAt(norm.X));
                return;
            }
            SetHoverX(null);
            SetActiveBandInternal(null);
            return;
        }

        if (norm.X is >= 0.0 and <= 1.0 && norm.Y is >= 0.0 and <= 1.0)
            SetHoverX(norm.X);
        else
            SetHoverX(null);
    }

    protected override void OnMouseLeave(MouseEventArgs e)
    {
        if (!IsDragging)
        {
            SetHoverX(null);
            if (IsParametricView) SetActiveBandInternal(null);
        }
        base.OnMouseLeave(e);
    }

    protected override void OnMouseLeftButtonUp(MouseButtonEventArgs e)
    {
        if (HandleLeftButtonUp(e.GetPosition(this), IsCurrentFineModifier()))
            e.Handled = true;
    }

    internal bool HandleLeftButtonUp(Point location, bool? fine = null)
    {
        if (!IsDragging) return false;
        var norm = Normalized(location);
        var useFine = fine ?? IsCurrentFineModifier();
        if (pointSession.IsActive)
        {
            pointSession.Move(norm.X, norm.Y, useFine);
            // ReleasePointerCapture 在 WPF 中会同步触发 LostMouseCapture，必须先结束会话再释放捕获。
            pointSession.End();
            ReleasePointerCapture();
            return true;
        }
        if (parametricSession.IsActive)
        {
            parametricSession.Move(norm.X, norm.Y, useFine);
            parametricSession.End();
            ReleasePointerCapture();
            UpdateHoverAt(location);
            return true;
        }
        return false;
    }

    protected override void OnMouseRightButtonDown(MouseButtonEventArgs e)
    {
        // 右键按下时先取消正在进行的拖动，再交给上下文菜单流程弹出深色菜单。
        CancelGesture();
        lastRightClickLocation = e.GetPosition(this);
        Focus();
        base.OnMouseRightButtonDown(e);
    }

    protected override void OnMouseRightButtonUp(MouseButtonEventArgs e)
    {
        lastRightClickLocation = e.GetPosition(this);
        OpenCanvasContextMenu(lastRightClickLocation);
        e.Handled = true;
    }

    public void CancelGesture()
    {
        var wasDragging = IsDragging;
        altHeldMidDrag = false;
        shiftHeldMidDrag = false;
        if (pointSession.IsActive) pointSession.Cancel();
        if (parametricSession.IsActive) parametricSession.Cancel();
        if (wasDragging) ReleasePointerCapture();
    }

    protected override void OnLostMouseCapture(MouseEventArgs e)
    {
        if (IsDragging) CancelGesture();
        base.OnLostMouseCapture(e);
    }

    internal static bool IsAltKeyEvent(KeyEventArgs e) =>
        e.Key is Key.LeftAlt or Key.RightAlt ||
        (e.Key == Key.System && e.SystemKey is Key.LeftAlt or Key.RightAlt);

    internal static bool IsShiftKeyEvent(KeyEventArgs e) =>
        e.Key is Key.LeftShift or Key.RightShift;

    internal bool HandleDragModifierKey(KeyEventArgs e, bool isDown)
    {
        if (!IsDragging) return false;
        if (IsAltKeyEvent(e))
        {
            altHeldMidDrag = isDown;
            UpdateActiveSessionFine();
            e.Handled = true;
            return true;
        }
        if (IsShiftKeyEvent(e))
        {
            shiftHeldMidDrag = isDown;
            UpdateActiveSessionFine();
            e.Handled = true;
            return true;
        }
        return false;
    }

    private void UpdateActiveSessionFine()
    {
        var fine = altHeldMidDrag || shiftHeldMidDrag ||
                   (Keyboard.Modifiers & (ModifierKeys.Alt | ModifierKeys.Shift)) != 0;
        if (pointSession.IsActive) pointSession.SetFine(fine);
        if (parametricSession.IsActive) parametricSession.SetFine(fine);
    }

    protected override void OnPreviewKeyDown(KeyEventArgs e)
    {
        if (HandleDragModifierKey(e, isDown: true)) return;
        base.OnPreviewKeyDown(e);
    }

    protected override void OnPreviewKeyUp(KeyEventArgs e)
    {
        if (HandleDragModifierKey(e, isDown: false)) return;
        base.OnPreviewKeyUp(e);
    }

    protected override void OnKeyUp(KeyEventArgs e)
    {
        if (HandleDragModifierKey(e, isDown: false)) return;
        base.OnKeyUp(e);
    }

    protected override void OnKeyDown(KeyEventArgs e)
    {
        if (HandleDragModifierKey(e, isDown: true)) return;
        if (HandleKeyInput(e.Key, Keyboard.Modifiers, e.SystemKey))
        {
            e.Handled = true;
            return;
        }
        base.OnKeyDown(e);
    }

    internal bool HandleKeyInput(Key key, ModifierKeys modifiers, Key systemKey = Key.None)
    {
        if (key == Key.Escape)
        {
            if (!IsDragging) return false;
            CancelGesture();
            return true;
        }
        if (IsContextMenuShortcut(key, modifiers, systemKey))
        {
            CancelGesture();
            OpenCanvasContextMenu(pointerLocation: null);
            return true;
        }
        if (IsDragging || !IsEnabled)
            return IsDragging;

        ReconfigureSessions();
        var ctrl = (modifiers & ModifierKeys.Control) != 0;
        var shift = (modifiers & ModifierKeys.Shift) != 0;

        if (ctrl && key is Key.Left or Key.Right)
        {
            var dir = key == Key.Left ? -1 : 1;
            return IsParametricView
                ? parametricSession.CycleSplitSelection(dir)
                : pointSession.CycleSelection(dir);
        }

        if (IsParametricView)
        {
            return key is Key.Left or Key.Right &&
                   parametricSession.Key(key == Key.Left ? -1.0 : 1.0, coarse: shift);
        }

        if (key is Key.Delete or Key.Back)
        {
            pointSession.Key(remove: true);
            return true;
        }

        if (key is Key.Left or Key.Right or Key.Up or Key.Down)
        {
            var h = key == Key.Left ? -1.0 : (key == Key.Right ? 1.0 : 0.0);
            var v = key == Key.Down ? -1.0 : (key == Key.Up ? 1.0 : 0.0);
            pointSession.Key(h, v, coarse: shift);
            return true;
        }

        return false;
    }

    private static bool IsContextMenuShortcut(Key key, ModifierKeys modifiers, Key systemKey) =>
        key == Key.Apps ||
        ((modifiers & ModifierKeys.Shift) != 0 &&
         (key == Key.F10 || (key == Key.System && systemKey == Key.F10)));

    protected override AutomationPeer OnCreateAutomationPeer() => new FrameworkElementAutomationPeer(this);
}
