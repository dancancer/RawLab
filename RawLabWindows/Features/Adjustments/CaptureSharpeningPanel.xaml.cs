using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

public sealed partial class CaptureSharpeningPanel : UserControl
{
    private static readonly NumericRange RadiusRange = new(
        CaptureSharpeningSettings.RadiusMin,
        CaptureSharpeningSettings.RadiusMax,
        Grid: 0.01,
        Wheel: 0.05,
        FineWheel: 0.01,
        FixedDecimals: 2);

    private static readonly NumericRange ThresholdRange = new(
        CaptureSharpeningSettings.ThresholdMin,
        CaptureSharpeningSettings.ThresholdMax,
        Grid: 1,
        Wheel: 1,
        FineWheel: 1,
        FixedDecimals: 0);

    private static readonly NumericRange IterationsRange = new(
        CaptureSharpeningSettings.IterationsMin,
        CaptureSharpeningSettings.IterationsMax,
        Grid: 1,
        Wheel: 1,
        FineWheel: 1,
        FixedDecimals: 0);

    private static readonly NumericRange CornerBoostRange = new(
        CaptureSharpeningSettings.CornerBoostMin,
        CaptureSharpeningSettings.CornerBoostMax,
        Grid: 0.01,
        Wheel: 0.05,
        FineWheel: 0.01,
        FixedDecimals: 2);

    private CaptureSharpeningSettings current = CaptureSharpeningSettings.Default;
    private CaptureSharpeningReport? lastReport;
    private bool syncing;
    private bool wasFineModified;
    private object? boundSource;

    public event Action<CaptureSharpeningSettings, bool>? Changed;
    public event Action? ResetRequested;
    public event Action? SwitchToV4Requested;
    public event Action? Zoom100Requested;
    public event Action? MaskPreviewToggled;
    public event Action<bool>? MaskPreviewHoldChanged;

    public CaptureSharpeningPanel()
    {
        InitializeComponent();

        RadiusRow.Changed += (value, dragging) =>
        {
            if (syncing) return;
            var clamped = Math.Clamp(Math.Round(value, 2, MidpointRounding.AwayFromZero),
                CaptureSharpeningSettings.RadiusMin, CaptureSharpeningSettings.RadiusMax);
            Publish(current with
            {
                RadiusMode = CaptureSharpeningRadiusMode.Manual,
                Radius = clamped
            }, dragging);
        };
        ThresholdRow.Changed += (value, dragging) =>
        {
            if (syncing) return;
            var clamped = Math.Clamp(Math.Round(value, 0, MidpointRounding.AwayFromZero),
                CaptureSharpeningSettings.ThresholdMin, CaptureSharpeningSettings.ThresholdMax);
            Publish(current with
            {
                ThresholdMode = CaptureSharpeningThresholdMode.Manual,
                Threshold = clamped
            }, dragging);
        };
        ThresholdRow.AltDraggingChanged += active =>
        {
            if (!syncing) MaskPreviewHoldChanged?.Invoke(active);
        };
        IterationsRow.Changed += (value, dragging) =>
        {
            if (syncing) return;
            var clamped = Math.Clamp((int)Math.Round(value, MidpointRounding.AwayFromZero),
                CaptureSharpeningSettings.IterationsMin, CaptureSharpeningSettings.IterationsMax);
            Publish(current with { Iterations = clamped }, dragging);
        };
        CornerBoostRow.Changed += (value, dragging) =>
        {
            if (syncing) return;
            var clamped = Math.Clamp(Math.Round(value, 2, MidpointRounding.AwayFromZero),
                CaptureSharpeningSettings.CornerBoostMin, CaptureSharpeningSettings.CornerBoostMax);
            Publish(current with { CornerBoost = clamped }, dragging);
        };
    }

    internal static bool HasNonDefaultFineAdjustments(CaptureSharpeningSettings s) =>
        s.HasFineAdjustmentsModified;

    internal void CancelInputs()
    {
        RadiusRow.CancelInput();
        ThresholdRow.CancelInput();
        IterationsRow.CancelInput();
        CornerBoostRow.CancelInput();
    }

    internal void Refresh(
        CaptureSharpeningSettings settings,
        CaptureSharpeningReport? report,
        bool isV4,
        bool aiDenoiseActive,
        bool canEdit,
        bool showZoomHint,
        bool maskPreviewActive,
        object? sourceIdentity,
        bool canSwitchToV4 = true,
        CaptureSharpeningSettings? baseline = null)
    {
        current = settings;
        lastReport = report;
        syncing = true;
        try
        {
            var fineModified = isV4 && HasNonDefaultFineAdjustments(settings);
            if (!Equals(boundSource, sourceIdentity))
            {
                boundSource = sourceIdentity;
                RadiusRow.SourceIdentity = sourceIdentity;
                ThresholdRow.SourceIdentity = sourceIdentity;
                IterationsRow.SourceIdentity = sourceIdentity;
                CornerBoostRow.SourceIdentity = sourceIdentity;
                wasFineModified = fineModified;
                FineExpander.IsExpanded = fineModified;
            }
            else if (fineModified != wasFineModified)
            {
                wasFineModified = fineModified;
                if (fineModified && !FineExpander.IsExpanded)
                    FineExpander.IsExpanded = true;
            }

            SwitchToV4Banner.Visibility = isV4 ? Visibility.Collapsed : Visibility.Visible;
            SwitchToV4Button.IsEnabled = !isV4 && canSwitchToV4;
            AiDenoiseBanner.Visibility = isV4 && aiDenoiseActive ? Visibility.Visible : Visibility.Collapsed;

            EnabledBox.Visibility = isV4 ? Visibility.Visible : Visibility.Collapsed;
            EnabledBox.IsChecked = settings.Enabled;
            EnabledBox.IsEnabled = isV4 && canEdit;

            ResetButton.Visibility = isV4 ? Visibility.Visible : Visibility.Collapsed;
            ResetButton.IsEnabled = isV4 && canEdit && !EditorAdjustmentRules.IsCaptureSharpeningBaseline(settings, baseline);

            ControlsPanel.Visibility = isV4 ? Visibility.Visible : Visibility.Collapsed;
            var interactiveControls = isV4 && canEdit && settings.Enabled;
            ControlsPanel.IsEnabled = interactiveControls;

            ZoomHintBanner.Visibility = isV4 && !aiDenoiseActive && settings.Enabled && showZoomHint
                ? Visibility.Visible
                : Visibility.Collapsed;
            Zoom100Button.IsEnabled = ZoomHintBanner.Visibility == Visibility.Visible;

            var isAutoRadius = settings.RadiusMode == CaptureSharpeningRadiusMode.Auto;
            var displayRadius = isAutoRadius && report is { EstimatedAutoSigma: > 0f } r
                ? Math.Clamp(Math.Round((double)r.EstimatedAutoSigma, 2, MidpointRounding.AwayFromZero),
                    CaptureSharpeningSettings.RadiusMin, CaptureSharpeningSettings.RadiusMax)
                : settings.Radius;

            RadiusAutoCheck.IsChecked = isAutoRadius;
            RadiusRow.Refresh(
                Loc.Text("半径"),
                RadiusRange,
                displayRadius,
                CaptureSharpeningSettings.DefaultRadius,
                "px",
                enabled: interactiveControls,
                inputScope: "captureSharpening.radius");

            var autoCaption = FormatAutoCaption(settings, report);
            AutoEstimateCaption.Text = autoCaption ?? "";
            AutoEstimateCaption.Visibility = string.IsNullOrEmpty(autoCaption) ? Visibility.Collapsed : Visibility.Visible;

            var isAutoThreshold = settings.ThresholdMode == CaptureSharpeningThresholdMode.Auto;
            ThresholdAutoCheck.IsChecked = isAutoThreshold;
            ThresholdRow.Refresh(
                Loc.Text("噪点保护"),
                ThresholdRange,
                settings.Threshold,
                CaptureSharpeningSettings.DefaultThreshold,
                "",
                enabled: interactiveControls,
                inputScope: "captureSharpening.threshold");

            MaskPreviewButton.IsEnabled = interactiveControls;
            MaskPreviewButton.Tag = maskPreviewActive ? "selected" : null;
            AutomationProperties.SetItemStatus(MaskPreviewButton, maskPreviewActive ? Loc.Text("已开启") : "");
            MaskLegendText.Visibility = maskPreviewActive ? Visibility.Visible : Visibility.Collapsed;

            IterationsRow.Refresh(
                Loc.Text("迭代次数"),
                IterationsRange,
                settings.Iterations,
                CaptureSharpeningSettings.DefaultIterations,
                "",
                enabled: interactiveControls,
                inputScope: "captureSharpening.iterations");

            AntiRingingCheck.IsChecked = settings.AntiRinging;
            CornerBoostRow.Refresh(
                Loc.Text("边缘半径补偿"),
                CornerBoostRange,
                settings.CornerBoost,
                CaptureSharpeningSettings.DefaultCornerBoost,
                "px",
                enabled: interactiveControls,
                inputScope: "captureSharpening.cornerBoost");
        }
        finally
        {
            syncing = false;
        }
    }

    internal void RefreshReport(CaptureSharpeningReport? report)
    {
        lastReport = report;
        syncing = true;
        try
        {
            if (current.RadiusMode == CaptureSharpeningRadiusMode.Auto && report is { EstimatedAutoSigma: > 0f } r)
            {
                var displayRadius = Math.Clamp(Math.Round((double)r.EstimatedAutoSigma, 2, MidpointRounding.AwayFromZero),
                    CaptureSharpeningSettings.RadiusMin, CaptureSharpeningSettings.RadiusMax);
                RadiusRow.Refresh(
                    Loc.Text("半径"),
                    RadiusRange,
                    displayRadius,
                    CaptureSharpeningSettings.DefaultRadius,
                    "px",
                    enabled: ControlsPanel.IsEnabled,
                    inputScope: "captureSharpening.radius");
            }
            var caption = FormatAutoCaption(current, report);
            AutoEstimateCaption.Text = caption ?? "";
            AutoEstimateCaption.Visibility = string.IsNullOrEmpty(caption) ? Visibility.Collapsed : Visibility.Visible;
        }
        finally
        {
            syncing = false;
        }
    }

    internal static string? FormatAutoCaption(CaptureSharpeningSettings settings, CaptureSharpeningReport? report)
    {
        var culture = CultureInfo.GetCultureInfo(Loc.Language);
        if (settings.RadiusMode == CaptureSharpeningRadiusMode.V4Legacy)
            return Loc.Text("兼容模式：固定 0.80 px（处理 v4 默认）");
        if (settings.RadiusMode != CaptureSharpeningRadiusMode.Auto)
            return null;
        if (report == null || report.EstimatedAutoSigma <= 0f)
            return Loc.Text("自动模式：显影完成后显示估计半径");

        var sigmaText = report.EstimatedAutoSigma.ToString("0.00", culture);
        return report.AutoSource switch
        {
            CaptureSharpeningAutoSource.ExifAndImage when report.Aperture > 0f =>
                Loc.Format("自动估计：{0} px（EXIF f/{1} + 图像）", sigmaText, report.Aperture.ToString("0.#", culture)),
            CaptureSharpeningAutoSource.ExifAndImage =>
                Loc.Format("自动估计：{0} px（EXIF + 图像）", sigmaText),
            CaptureSharpeningAutoSource.ExifOnly when report.Aperture > 0f =>
                Loc.Format("自动估计：{0} px（EXIF f/{1}）", sigmaText, report.Aperture.ToString("0.#", culture)),
            CaptureSharpeningAutoSource.ExifOnly =>
                Loc.Format("自动估计：{0} px（EXIF 衍射）", sigmaText),
            CaptureSharpeningAutoSource.ImageOnly =>
                Loc.Format("自动估计：{0} px（图像测量）", sigmaText),
            CaptureSharpeningAutoSource.Fallback =>
                Loc.Format("自动估计：{0} px（默认基准）", sigmaText),
            _ => Loc.Format("自动估计：{0} px", sigmaText)
        };
    }

    private void Publish(CaptureSharpeningSettings next, bool dragging)
    {
        current = next;
        Changed?.Invoke(next, dragging);
    }

    private void EnabledChanged(object sender, RoutedEventArgs e)
    {
        if (syncing) return;
        Publish(current with { Enabled = EnabledBox.IsChecked == true }, false);
    }

    private void RadiusAutoChanged(object sender, RoutedEventArgs e)
    {
        if (syncing) return;
        var auto = RadiusAutoCheck.IsChecked == true;
        var nextRadius = !auto && lastReport is { EstimatedAutoSigma: > 0f } r
            ? Math.Clamp(Math.Round((double)r.EstimatedAutoSigma, 2, MidpointRounding.AwayFromZero),
                CaptureSharpeningSettings.RadiusMin, CaptureSharpeningSettings.RadiusMax)
            : current.Radius;
        Publish(current with
        {
            RadiusMode = auto ? CaptureSharpeningRadiusMode.Auto : CaptureSharpeningRadiusMode.Manual,
            Radius = nextRadius
        }, false);
    }

    private void ThresholdAutoChanged(object sender, RoutedEventArgs e)
    {
        if (syncing) return;
        var auto = ThresholdAutoCheck.IsChecked == true;
        Publish(current with
        {
            ThresholdMode = auto ? CaptureSharpeningThresholdMode.Auto : CaptureSharpeningThresholdMode.Manual
        }, false);
    }

    private void AntiRingingChanged(object sender, RoutedEventArgs e)
    {
        if (syncing) return;
        Publish(current with { AntiRinging = AntiRingingCheck.IsChecked == true }, false);
    }

    private void ResetClicked(object sender, RoutedEventArgs e)
    {
        if (!syncing) ResetRequested?.Invoke();
    }

    private void SwitchToV4Clicked(object sender, RoutedEventArgs e)
    {
        if (!syncing) SwitchToV4Requested?.Invoke();
    }

    private void Zoom100Clicked(object sender, RoutedEventArgs e)
    {
        if (!syncing) Zoom100Requested?.Invoke();
    }

    private void MaskPreviewClicked(object sender, RoutedEventArgs e)
    {
        if (!syncing) MaskPreviewToggled?.Invoke();
    }
}
