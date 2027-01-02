using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Input;

namespace RawLab.Windows;

public sealed class ToneCurvePanel : StackPanel
{
    private readonly ToneCurveHeaderBar headerBar = new();
    private readonly TextBlock targetStatus = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 0, 0, 6), Visibility = Visibility.Collapsed };
    private readonly ToneCurveCanvas canvas = new();
    private readonly Grid exposureAxis = new() { Margin = new Thickness(ToneCurveCanvas.PlotInset, 2, ToneCurveCanvas.PlotInset, 0), Visibility = Visibility.Collapsed };
    private readonly TextBlock referenceWhite = new() { TextAlignment = TextAlignment.Center, TextWrapping = TextWrapping.Wrap };
    private readonly ToneCurveCoordinateBar coordinateBar = new();
    private readonly StackPanel rgbExtraPanel = new() { Margin = new Thickness(0, 4, 0, 0) };
    private readonly ToneCurveAdaptivePairPanel presetRow = new() { Margin = new Thickness(0, 0, 0, 4) };
    private readonly TextBlock presetLabel = new() { VerticalAlignment = VerticalAlignment.Center };
    private readonly ComboBox presetCombo = new() { MinHeight = 28, MinWidth = 116 };
    private readonly CheckBox luminosityToggle = new() { Margin = new Thickness(0, 2, 0, 2) };
    private readonly TextBlock luminosityText = new() { TextWrapping = TextWrapping.Wrap };
    private readonly Grid parametricReadoutRow = new() { MinHeight = 24, Margin = new Thickness(0, 4, 0, 2), Visibility = Visibility.Collapsed };
    private readonly TextBlock parametricReadoutTitle = new() { VerticalAlignment = VerticalAlignment.Center };
    private readonly TextBlock parametricReadoutValue = new() { VerticalAlignment = VerticalAlignment.Center, HorizontalAlignment = HorizontalAlignment.Right };
    private readonly StackPanel parametricSliders = new() { Visibility = Visibility.Collapsed };
    private readonly ParameterRow highlightsRow = new();
    private readonly ParameterRow lightsRow = new();
    private readonly ParameterRow darksRow = new();
    private readonly ParameterRow shadowsRow = new();

    private ToneCurveSettings settings = new();
    private ToneCurveTab activeTab = ToneCurveTab.Rgb;
    private double legacyScalar;
    private (string Language, bool HasCustom)? presetItemsKey;
    private object? source;
    private bool syncing;
    private bool usesExposureStops;
    private bool targetWaiting;
    private HslTargetSample? targetSample;
    private HslTargetAvailability? targetNotice;
    private ToneCurveParametricBand? targetActiveBand;
    private int? selectedPoint;
    private ToneCurveParametricSplit? selectedSplit;
    private ToneCurveParametricBand? canvasActiveBand;
    private double? hoverX;

    internal ToneCurveHeaderBar HeaderBar => headerBar;
    internal ToneCurveCanvas CanvasControl => canvas;
    internal ToneCurveCoordinateBar CoordinateBar => coordinateBar;
    internal Grid ExposureAxis => exposureAxis;
    internal TextBlock ReferenceWhiteText => referenceWhite;
    internal ComboBox PresetCombo => presetCombo;
    internal CheckBox LuminosityToggle => luminosityToggle;
    internal ParameterRow XRow => coordinateBar.XRow;
    internal ParameterRow YRow => coordinateBar.YRow;
    internal ParameterRow HighlightsRow => highlightsRow;
    internal ParameterRow LightsRow => lightsRow;
    internal ParameterRow DarksRow => darksRow;
    internal ParameterRow ShadowsRow => shadowsRow;
    internal ToneCurveChannel ActiveChannel => activeTab.Channel();
    internal bool IsParametricTab => activeTab.IsParametric();
    internal bool TargetEnabled { get; private set; }
    internal bool IsCanvasDragging => canvas.IsDragging;
    internal IReadOnlyList<ToneCurveScopeLocus> ScopeLociForTests => canvas.ScopeLociForTests;

    /// <summary>曲线与旧 S 曲线数值统一原子事件：(nextCurve, nextLegacyPercent, dragging)。</summary>
    public event Action<ToneCurveSettings, double, bool>? Changed;
    internal event Action<bool, ToneCurveChannel, bool>? TargetChanged;
    internal event Action? TargetInputCancelled;

    public ToneCurvePanel()
    {
        MaxWidth = ToneCurveCanvas.MaxSide;
        Margin = new Thickness(4);

        BuildLayout();
        WireEvents();
        IsVisibleChanged += (_, _) => { if (!IsVisible) CancelInputs(); };
        IsEnabledChanged += (_, _) =>
        {
            if (!IsEnabled) CancelInputs();
            RefreshHeaderAndSubControls();
        };
        RefreshLanguage();
    }

    internal void SetScopeLoci(IReadOnlyList<ToneCurveScopeLocus>? loci) => canvas.SetScopeLoci(loci);

    internal void SetHistogramBins(uint[]? bins) => canvas.SetHistogramBins(bins);

    internal bool HandleWindowDragModifierKey(KeyEventArgs e, bool isDown) =>
        canvas.IsDragging && canvas.HandleDragModifierKey(e, isDown);

    private void BuildLayout()
    {
        Children.Add(headerBar);

        targetStatus.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        AutomationProperties.SetAutomationId(targetStatus, "curve.target.status");
        Children.Add(targetStatus);

        Children.Add(canvas);

        exposureAxis.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        exposureAxis.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        exposureAxis.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var minEv = new TextBlock { Text = "−8 EV", FontSize = 11 };
        var maxEv = new TextBlock { Text = "+8 EV", FontSize = 11 };
        minEv.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        maxEv.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        referenceWhite.FontSize = 11;
        referenceWhite.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        exposureAxis.Children.Add(minEv);
        Grid.SetColumn(referenceWhite, 1);
        exposureAxis.Children.Add(referenceWhite);
        Grid.SetColumn(maxEv, 2);
        exposureAxis.Children.Add(maxEv);
        AutomationProperties.SetAutomationId(exposureAxis, "curve.hdr.ev-axis");
        Children.Add(exposureAxis);

        Children.Add(coordinateBar);

        AutomationProperties.SetAutomationId(presetCombo, "curve.preset");
        presetLabel.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");
        presetRow.Children.Add(presetLabel);
        presetRow.Children.Add(presetCombo);
        rgbExtraPanel.Children.Add(presetRow);

        luminosityToggle.Content = luminosityText;
        AutomationProperties.SetAutomationId(luminosityToggle, "curve.luminosity");
        rgbExtraPanel.Children.Add(luminosityToggle);
        Children.Add(rgbExtraPanel);

        parametricReadoutRow.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        parametricReadoutRow.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        Typography.SetNumeralAlignment(parametricReadoutValue, FontNumeralAlignment.Tabular);
        Grid.SetColumn(parametricReadoutValue, 1);
        parametricReadoutRow.Children.Add(parametricReadoutTitle);
        parametricReadoutRow.Children.Add(parametricReadoutValue);
        AutomationProperties.SetAutomationId(parametricReadoutRow, "curve.parametric.readout");
        Children.Add(parametricReadoutRow);

        AutomationProperties.SetAutomationId(highlightsRow.Number, "curve.parametric.highlights");
        AutomationProperties.SetAutomationId(lightsRow.Number, "curve.parametric.lights");
        AutomationProperties.SetAutomationId(darksRow.Number, "curve.parametric.darks");
        AutomationProperties.SetAutomationId(shadowsRow.Number, "curve.parametric.shadows");
        parametricSliders.Children.Add(highlightsRow);
        parametricSliders.Children.Add(lightsRow);
        parametricSliders.Children.Add(darksRow);
        parametricSliders.Children.Add(shadowsRow);
        Children.Add(parametricSliders);
    }

    private void WireEvents()
    {
        headerBar.TargetToggled += enabled =>
        {
            if (syncing) return;
            CancelInputs();
            TargetInputCancelled?.Invoke();
            if (!CommitInputs()) { RefreshHeaderAndSubControls(); return; }
            TargetChanged?.Invoke(enabled, activeTab.Channel(), activeTab.IsParametric());
        };
        headerBar.TabSelected += SelectTab;
        headerBar.ResetActiveRequested += ResetActiveTab;
        headerBar.ResetAllRequested += ResetAllCurves;

        canvas.PrepareEditing = CommitInputs;
        canvas.ClearLegacyCallback = () => legacyScalar = 0;
        canvas.CanResetChannel = () => IsTabModified(activeTab);
        canvas.OnResetChannel = ResetActiveTab;
        canvas.CanResetAll = () => AnyCurveModified;
        canvas.OnResetAll = ResetAllCurves;
        canvas.OnResetParametricBands = ResetParametricBands;
        canvas.OnResetParametricSplits = ResetParametricSplits;

        canvas.SelectedPointChanged += idx =>
        {
            selectedPoint = idx;
            RefreshCoordinateBar();
        };
        canvas.SelectedSplitChanged += split =>
        {
            selectedSplit = split;
            RefreshParametricReadout();
        };
        canvas.ActiveBandChanged += band =>
        {
            canvasActiveBand = band;
            RefreshParametricReadout();
        };
        canvas.HoverXChanged += nextHover =>
        {
            hoverX = nextHover;
            if (!activeTab.IsParametric())
                coordinateBar.RefreshHoverOnly(hoverX, canvas.SampledPoints);
        };
        canvas.Changed += HandleCanvasChanged;

        coordinateBar.ShapeChanged += (updatedShape, dragging) =>
        {
            if (syncing || !IsEnabled) return;
            TargetInputCancelled?.Invoke();
            ApplyChannelShape(activeTab.Channel(), updatedShape, legacyScalar, dragging);
        };

        presetCombo.SelectionChanged += (_, _) =>
        {
            if (syncing || !IsEnabled || presetCombo.SelectedItem is not ComboBoxItem { Tag: ToneCurvePointPreset preset })
                return;
            ApplyPointPreset(preset);
        };

        luminosityToggle.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            canvas.CancelGesture();
            TargetInputCancelled?.Invoke();
            if (!CommitInputs()) { luminosityToggle.IsChecked = settings.ApplyToLuminosity; return; }
            var next = new ToneCurveSettings(settings.Mode, settings.Points, settings.Channels, luminosityToggle.IsChecked == true, settings.Parametric);
            Publish(next, legacyScalar, dragging: false);
        };

        highlightsRow.Changed += (next, dragging) => UpdateParametric(settings.Parametric.SettingBand(ToneCurveParametricBand.Highlights, next), dragging);
        lightsRow.Changed += (next, dragging) => UpdateParametric(settings.Parametric.SettingBand(ToneCurveParametricBand.Lights, next), dragging);
        darksRow.Changed += (next, dragging) => UpdateParametric(settings.Parametric.SettingBand(ToneCurveParametricBand.Darks, next), dragging);
        shadowsRow.Changed += (next, dragging) => UpdateParametric(settings.Parametric.SettingBand(ToneCurveParametricBand.Shadows, next), dragging);
    }

    private bool PointCurveIsModified =>
        !settings.Shape(ToneCurveChannel.Rgb).IsIdentity ||
        (settings.Mode == ToneCurveMode.Legacy && Math.Abs(legacyScalar) > 1e-6);

    private bool ParametricIsModified => !settings.Parametric.IsDefault;

    private bool AnyCurveModified =>
        PointCurveIsModified || ParametricIsModified || !settings.Channels.IsDefault || settings.ApplyToLuminosity;

    internal bool IsTabModified(ToneCurveTab tab) => tab switch
    {
        ToneCurveTab.Parametric => ParametricIsModified,
        ToneCurveTab.Rgb => PointCurveIsModified,
        ToneCurveTab.Red => !settings.Shape(ToneCurveChannel.Red).IsIdentity,
        ToneCurveTab.Green => !settings.Shape(ToneCurveChannel.Green).IsIdentity,
        _ => !settings.Shape(ToneCurveChannel.Blue).IsIdentity,
    };

    private static ToneCurveTab PreferredInitialTab(ToneCurveSettings next, double legacyVal)
    {
        var pointMod = !next.Shape(ToneCurveChannel.Rgb).IsIdentity ||
                       (next.Mode == ToneCurveMode.Legacy && Math.Abs(legacyVal) > 1e-6);
        return !next.Parametric.IsDefault && !pointMod && next.Channels.IsDefault
            ? ToneCurveTab.Parametric
            : ToneCurveTab.Rgb;
    }

    internal void SelectTab(ToneCurveTab next)
    {
        if (syncing || activeTab == next) return;
        canvas.CancelGesture();
        TargetInputCancelled?.Invoke();
        if (!CommitInputs()) return;
        activeTab = next;
        selectedPoint = null;
        selectedSplit = null;
        hoverX = null;
        canvasActiveBand = null;
        if (TargetEnabled)
            TargetChanged?.Invoke(true, activeTab.Channel(), activeTab.IsParametric());
        Refresh(settings, legacyScalar, source, usesExposureStops);
    }

    private void HandleCanvasChanged(ToneCurveSettings nextCanvasValue, bool dragging)
    {
        if (syncing || !IsEnabled) return;
        TargetInputCancelled?.Invoke();
        if (activeTab.IsParametric())
        {
            var next = new ToneCurveSettings(settings.Mode, settings.Points, settings.Channels, settings.ApplyToLuminosity, nextCanvasValue.Parametric);
            Publish(next, legacyScalar, dragging);
            return;
        }
        ApplyChannelShape(activeTab.Channel(), nextCanvasValue.Master, legacyScalar, dragging);
    }

    private void ApplyChannelShape(ToneCurveChannel owner, ToneCurveShape incoming, double nextLegacy, bool dragging)
    {
        var shapeToStore = !dragging &&
                           incoming.Mode == ToneCurveMode.Custom &&
                           incoming.Points.Count == 2 &&
                           incoming.IsIdentity &&
                           (owner != ToneCurveChannel.Rgb || Math.Abs(nextLegacy) <= 1e-6)
            ? new ToneCurveShape()
            : incoming;
        if (!dragging && shapeToStore.IsIdentity && (owner != ToneCurveChannel.Rgb || Math.Abs(nextLegacy) <= 1e-6))
            selectedPoint = null;
        var next = settings.Replacing(owner, shapeToStore);
        Publish(next, nextLegacy, dragging);
    }

    private void UpdateParametric(ToneCurveParametric nextParam, bool dragging)
    {
        if (syncing || !IsEnabled || !nextParam.IsValid) return;
        TargetInputCancelled?.Invoke();
        var next = new ToneCurveSettings(settings.Mode, settings.Points, settings.Channels, settings.ApplyToLuminosity, nextParam);
        Publish(next, legacyScalar, dragging);
    }

    private void ApplyPointPreset(ToneCurvePointPreset preset)
    {
        canvas.CancelGesture();
        TargetInputCancelled?.Invoke();
        if (!CommitInputs() || ToneCurvePointPresets.ShapeFor(preset) is not { } targetShape) return;
        var curShape = settings.Shape(ToneCurveChannel.Rgb);
        if (curShape == targetShape && Math.Abs(legacyScalar) <= 1e-6) return;
        selectedPoint = null;
        Publish(settings.Replacing(ToneCurveChannel.Rgb, targetShape), 0.0, dragging: false);
    }

    internal void ResetActiveTab()
    {
        canvas.CancelGesture();
        TargetInputCancelled?.Invoke();
        if (!IsEnabled || !CommitInputs() || !IsTabModified(activeTab)) return;
        if (activeTab == ToneCurveTab.Parametric)
        {
            selectedSplit = null;
            canvasActiveBand = null;
            var next = new ToneCurveSettings(settings.Mode, settings.Points, settings.Channels, settings.ApplyToLuminosity, new());
            Publish(next, legacyScalar, dragging: false);
            return;
        }
        selectedPoint = null;
        var nextLegacy = activeTab == ToneCurveTab.Rgb ? 0.0 : legacyScalar;
        Publish(settings.Replacing(activeTab.Channel(), new ToneCurveShape()), nextLegacy, dragging: false);
    }

    internal void ResetParametricBands()
    {
        canvas.CancelGesture();
        TargetInputCancelled?.Invoke();
        if (!IsEnabled || !CommitInputs() || settings.Parametric.IsIdentity) return;
        var next = new ToneCurveSettings(settings.Mode, settings.Points, settings.Channels, settings.ApplyToLuminosity, settings.Parametric.ResettingBands());
        Publish(next, legacyScalar, dragging: false);
    }

    internal void ResetParametricSplits()
    {
        canvas.CancelGesture();
        TargetInputCancelled?.Invoke();
        if (!IsEnabled || !CommitInputs() || settings.Parametric.AreSplitsDefault) return;
        selectedSplit = null;
        var next = new ToneCurveSettings(settings.Mode, settings.Points, settings.Channels, settings.ApplyToLuminosity, settings.Parametric.ResettingSplits());
        Publish(next, legacyScalar, dragging: false);
    }

    internal void ResetAllCurves()
    {
        canvas.CancelGesture();
        TargetInputCancelled?.Invoke();
        if (!IsEnabled || !CommitInputs() || !AnyCurveModified) return;
        selectedPoint = null;
        selectedSplit = null;
        canvasActiveBand = null;
        Publish(new ToneCurveSettings(), 0.0, dragging: false);
    }

    private void Publish(ToneCurveSettings next, double nextLegacy, bool dragging)
    {
        settings = next;
        legacyScalar = nextLegacy;
        Changed?.Invoke(settings, legacyScalar, dragging);
        Refresh(settings, legacyScalar, source, usesExposureStops);
    }

    internal void SetTarget(
        bool enabled,
        ToneCurveChannel targetChannel,
        bool isParametric,
        bool waiting,
        HslTargetSample? sample,
        HslTargetAvailability? notice,
        ToneCurveParametricBand? draggingBand = null)
    {
        TargetEnabled = enabled;
        targetWaiting = waiting;
        targetSample = sample;
        targetNotice = notice;
        targetActiveBand = draggingBand;
        if (enabled)
        {
            var desiredTab = isParametric
                ? ToneCurveTab.Parametric
                : targetChannel switch
                {
                    ToneCurveChannel.Red => ToneCurveTab.Red,
                    ToneCurveChannel.Green => ToneCurveTab.Green,
                    ToneCurveChannel.Blue => ToneCurveTab.Blue,
                    _ => ToneCurveTab.Rgb,
                };
            if (activeTab != desiredTab)
            {
                activeTab = desiredTab;
                Refresh(settings, legacyScalar, source, usesExposureStops);
                return;
            }
        }
        RefreshTargetControls();
        RefreshHeaderAndSubControls();
        RefreshCanvas();
        RefreshParametricReadout();
    }

    public void CancelInputs()
    {
        canvas.CancelGesture();
        coordinateBar.CancelInput();
        highlightsRow.CancelInput();
        lightsRow.CancelInput();
        darksRow.CancelInput();
        shadowsRow.CancelInput();
    }

    public bool CommitInputs() =>
        activeTab.IsParametric()
            ? highlightsRow.Commit() && lightsRow.Commit() && darksRow.Commit() && shadowsRow.Commit()
            : coordinateBar.Commit();

    public void RefreshLanguage()
    {
        presetLabel.Text = Loc.Text("点曲线");
        AutomationProperties.SetName(presetCombo, Loc.Text("点曲线"));
        luminosityText.Text = Loc.Text("仅作用于明度");
        AutomationProperties.SetName(luminosityToggle, Loc.Text("仅作用于明度"));
        referenceWhite.Text = "0 EV\n" + Loc.Text("参考白");
        Refresh(settings, legacyScalar, source, usesExposureStops);
    }

    public void Refresh(ToneCurveSettings next, double legacyValue, object? identity, bool hdr = false)
    {
        var wasSyncing = syncing;
        syncing = true;
        try
        {
            if (!Equals(source, identity) || usesExposureStops != hdr)
            {
                // 换照片时只重置面板自身的局部选中与草稿状态，不主动关闭目标工具或取消旧照片上的外部操作。
                CancelInputs();
                activeTab = PreferredInitialTab(next, legacyValue);
                selectedPoint = null;
                selectedSplit = null;
                hoverX = null;
                canvasActiveBand = null;
            }

            source = identity;
            settings = next;
            legacyScalar = legacyValue;
            usesExposureStops = hdr;

            ValidatePointSelection();
            RefreshTargetControls();
            RefreshHeaderAndSubControls();
            RefreshCanvas();
            if (activeTab.IsParametric())
            {
                coordinateBar.Visibility = Visibility.Collapsed;
                rgbExtraPanel.Visibility = Visibility.Collapsed;
                parametricReadoutRow.Visibility = Visibility.Visible;
                parametricSliders.Visibility = Visibility.Visible;
                RefreshParametricReadout();
                RefreshParametricRows();
            }
            else
            {
                parametricReadoutRow.Visibility = Visibility.Collapsed;
                parametricSliders.Visibility = Visibility.Collapsed;
                coordinateBar.Visibility = Visibility.Visible;
                rgbExtraPanel.Visibility = activeTab == ToneCurveTab.Rgb ? Visibility.Visible : Visibility.Collapsed;
                RefreshCoordinateBar();
                if (activeTab == ToneCurveTab.Rgb) RefreshRgbExtras();
            }
            exposureAxis.Visibility = hdr ? Visibility.Visible : Visibility.Collapsed;
        }
        finally
        {
            syncing = wasSyncing;
        }
    }

    private void ValidatePointSelection()
    {
        if (activeTab.IsParametric())
        {
            selectedPoint = null;
            return;
        }
        var ch = activeTab.Channel();
        var shape = settings.Shape(ch);
        var hasLegacy = ch == ToneCurveChannel.Rgb && shape.Mode == ToneCurveMode.Legacy && Math.Abs(legacyScalar) > 1e-6;
        if (hasLegacy)
        {
            selectedPoint = null;
            return;
        }
        var pts = shape.Mode == ToneCurveMode.Custom ? shape.Points : ToneCurveShape.Identity.Points;
        if (selectedPoint is { } sel && (sel < 0 || sel >= pts.Count))
            selectedPoint = null;
    }

    private void RefreshHeaderAndSubControls() =>
        headerBar.Refresh(activeTab, TargetEnabled, IsTabModified, AnyCurveModified, IsEnabled);

    private void RefreshTargetControls()
    {
        string? statusText = null;
        if (TargetEnabled)
        {
            if (targetWaiting) statusText = Loc.Text("正在取色…");
            else statusText = targetNotice switch
            {
                HslTargetAvailability.Outside => Loc.Text("请在调整后的照片区域取色。"),
                HslTargetAvailability.Stale => Loc.Text("预览已变化，请重新取色。"),
                HslTargetAvailability.Nonfinite => Loc.Text("此像素不可取样。"),
                HslTargetAvailability.Failed => Loc.Text("取色失败，请重试。"),
                _ => null,
            };
        }
        targetStatus.Text = statusText ?? "";
        targetStatus.Visibility = string.IsNullOrEmpty(statusText) ? Visibility.Collapsed : Visibility.Visible;
    }

    private void RefreshCanvas()
    {
        var ch = activeTab.Channel();
        var shape = settings.Shape(ch);
        var canvasValue = new ToneCurveSettings(shape.Mode, shape.Points, settings.Channels, settings.ApplyToLuminosity, settings.Parametric);
        var effectiveLegacy = (activeTab == ToneCurveTab.Rgb || activeTab.IsParametric()) ? legacyScalar : 0.0;
        canvas.Refresh(
            canvasValue,
            source,
            selectedPoint,
            ch,
            nextShowSplitMarkers: activeTab.IsParametric(),
            nextAllowsPointEditing: !activeTab.IsParametric(),
            nextAllowsParametricEditing: activeTab.IsParametric(),
            nextLegacyPercent: effectiveLegacy,
            nextUsesExposureStops: usesExposureStops,
            nextSelectedSplit: selectedSplit,
            externalActiveBand: canvasActiveBand ?? targetActiveBand);
    }

    private void RefreshCoordinateBar()
    {
        var ch = activeTab.Channel();
        var shape = settings.Shape(ch);
        var hasLegacy = activeTab == ToneCurveTab.Rgb && shape.Mode == ToneCurveMode.Legacy && Math.Abs(legacyScalar) > 1e-6;
        coordinateBar.Refresh(
            shape,
            selectedPoint,
            hoverX,
            canvas.SampledPoints,
            usesExposureStops,
            hasLegacy,
            source,
            (source, activeTab));
    }

    private void RefreshRgbExtras()
    {
        presetRow.Visibility = usesExposureStops ? Visibility.Collapsed : Visibility.Visible;
        if (!usesExposureStops)
        {
            var detected = ToneCurvePointPresets.Detect(settings.Shape(ToneCurveChannel.Rgb), legacyScalar);
            EnsurePresetItems(includeCustom: detected == ToneCurvePointPreset.Custom);
            presetCombo.SelectedItem = presetCombo.Items.OfType<ComboBoxItem>()
                .First(item => item.Tag is ToneCurvePointPreset preset && preset == detected);
            AutomationProperties.SetItemStatus(presetCombo, PointPresetTitle(detected));
        }
        luminosityToggle.IsChecked = settings.ApplyToLuminosity;
    }

    // 拖动的每一帧和每次渲染完成都会刷新到这里；条目只在换语言或“自定义”出现、消失时重建，打开着的列表才不会被清空。
    private void EnsurePresetItems(bool includeCustom)
    {
        if (presetItemsKey == (Loc.Language, includeCustom)) return;
        presetItemsKey = (Loc.Language, includeCustom);
        presetCombo.Items.Clear();
        foreach (var preset in ToneCurvePointPresets.SelectableCases)
            presetCombo.Items.Add(new ComboBoxItem { Content = PointPresetTitle(preset), Tag = preset });
        if (!includeCustom) return;
        presetCombo.Items.Add(new Separator());
        presetCombo.Items.Add(new ComboBoxItem
        {
            Content = PointPresetTitle(ToneCurvePointPreset.Custom),
            Tag = ToneCurvePointPreset.Custom,
            IsEnabled = false,
        });
    }

    private void RefreshParametricReadout()
    {
        var band = canvasActiveBand ?? targetActiveBand;
        if (band is { } activeBand)
        {
            var val = settings.Parametric.ValueFor(activeBand);
            var rounded = (int)Math.Round(val, MidpointRounding.AwayFromZero);
            var text = rounded > 0
                ? "+" + rounded.ToString(CultureInfo.InvariantCulture)
                : rounded.ToString(CultureInfo.InvariantCulture);
            parametricReadoutTitle.Text = BandTitle(activeBand);
            parametricReadoutTitle.FontWeight = FontWeights.Medium;
            parametricReadoutTitle.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");
            parametricReadoutValue.Text = text;
            parametricReadoutValue.SetResourceReference(TextBlock.ForegroundProperty, rounded == 0 ? "Muted" : "Indicator");
        }
        else if (selectedSplit is { } split)
        {
            var pct = (int)Math.Round(settings.Parametric.ValueFor(split) * 100.0, MidpointRounding.AwayFromZero);
            parametricReadoutTitle.Text = SplitTitle(split);
            parametricReadoutTitle.FontWeight = FontWeights.Normal;
            parametricReadoutTitle.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            parametricReadoutValue.Text = pct.ToString(CultureInfo.InvariantCulture) + "%";
            parametricReadoutValue.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        }
        else
        {
            parametricReadoutTitle.Text = Loc.Text("参数曲线");
            parametricReadoutTitle.FontWeight = FontWeights.Normal;
            parametricReadoutTitle.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            parametricReadoutValue.Text = "—";
            parametricReadoutValue.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        }
        AutomationProperties.SetName(parametricReadoutRow, parametricReadoutTitle.Text + " " + parametricReadoutValue.Text);
    }

    private void RefreshParametricRows()
    {
        var p = settings.Parametric;
        var bandRange = new NumericRange(
            AdjustmentFieldSpec.SubFields.LightCurveParametric.BandMin,
            AdjustmentFieldSpec.SubFields.LightCurveParametric.BandMax, 1, 5, .1, SignedPlus: true);
        highlightsRow.SourceIdentity = lightsRow.SourceIdentity = darksRow.SourceIdentity = shadowsRow.SourceIdentity = source;
        highlightsRow.Refresh(Loc.Text("高光"), bandRange, p.Highlights, AdjustmentFieldSpec.SubFields.LightCurveParametric.BandDefault, "");
        lightsRow.Refresh(Loc.Text("亮部"), bandRange, p.Lights, AdjustmentFieldSpec.SubFields.LightCurveParametric.BandDefault, "");
        darksRow.Refresh(Loc.Text("暗部"), bandRange, p.Darks, AdjustmentFieldSpec.SubFields.LightCurveParametric.BandDefault, "");
        shadowsRow.Refresh(Loc.Text("阴影"), bandRange, p.Shadows, AdjustmentFieldSpec.SubFields.LightCurveParametric.BandDefault, "");
    }

    private static string PointPresetTitle(ToneCurvePointPreset preset) => preset switch
    {
        ToneCurvePointPreset.Linear => Loc.Text("线性"),
        ToneCurvePointPreset.MediumContrast => Loc.Text("中对比度"),
        ToneCurvePointPreset.StrongContrast => Loc.Text("强对比度"),
        _ => Loc.Text("自定义"),
    };

    private static string BandTitle(ToneCurveParametricBand band) => band switch
    {
        ToneCurveParametricBand.Shadows => Loc.Text("阴影"),
        ToneCurveParametricBand.Darks => Loc.Text("暗部"),
        ToneCurveParametricBand.Lights => Loc.Text("亮部"),
        _ => Loc.Text("高光"),
    };

    private static string SplitTitle(ToneCurveParametricSplit split) => split switch
    {
        ToneCurveParametricSplit.Shadow => Loc.Text("阴影拆分"),
        ToneCurveParametricSplit.Midtone => Loc.Text("中间调拆分"),
        _ => Loc.Text("高光拆分"),
    };
}
