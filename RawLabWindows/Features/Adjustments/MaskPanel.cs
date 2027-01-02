using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;

namespace RawLab.Windows;

public sealed partial class MaskPanel : StackPanel
{
    private readonly Border hdrBanner = new()
    {
        Margin = new Thickness(0, 0, 0, 8),
        Padding = new Thickness(8, 6, 8, 6),
        CornerRadius = new CornerRadius(6),
        Visibility = Visibility.Collapsed
    };
    private readonly TextBlock hdrBannerText = new() { TextWrapping = TextWrapping.Wrap, FontSize = 11 };

    private readonly TextBlock titleLabel = new() { FontWeight = FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
    private readonly CheckBox showOverlayCheck = new() { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(8, 0, 8, 0) };
    private readonly Button resetAllButton = new() { Padding = new Thickness(8, 3, 8, 3) };

    private readonly TextBlock createLabel = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 6, 0, 4) };
    private readonly AdaptiveButtonGrid createGrid = new() { Margin = new Thickness(0, 0, 0, 8) };
    private readonly StackPanel layerList = new() { Margin = new Thickness(0, 0, 0, 8) };
    private readonly TextBlock emptyLabel = new() { Opacity = 0.7, FontSize = 12, Margin = new Thickness(0, 4, 0, 8) };

    private readonly StackPanel layerDetailHost = new();
    private readonly ParameterRow amountRow = new();

    private readonly TextBlock componentsLabel = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 8, 0, 4) };
    private readonly AdaptiveButtonGrid addCompGrid = new() { Margin = new Thickness(0, 0, 0, 6) };
    private readonly StackPanel componentList = new() { Margin = new Thickness(0, 0, 0, 6) };
    private readonly StackPanel componentDetailHost = new();
    private readonly ParameterRow compOpacityRow = new();

    private readonly StackPanel linearSection = new();
    private readonly ParameterRow linearFeatherRow = new();

    private readonly StackPanel radialSection = new();
    private readonly ParameterRow radialRxRow = new();
    private readonly ParameterRow radialRyRow = new();
    private readonly ParameterRow radialRotRow = new();
    private readonly ParameterRow radialFeatherRow = new();
    private readonly ParameterRow radialMidpointRow = new();

    private readonly StackPanel brushSection = new();
    private readonly ParameterRow brushRadiusRow = new();
    private readonly ParameterRow brushFeatherRow = new();
    private readonly ParameterRow brushFlowRow = new();
    private readonly ParameterRow brushDensityRow = new();
    private readonly CheckBox brushEraseCheck = new() { Margin = new Thickness(0, 4, 10, 4) };
    private readonly CheckBox brushAutoMaskCheck = new() { Margin = new Thickness(0, 4, 0, 4) };
    private readonly StackPanel brushStrokeList = new() { Margin = new Thickness(0, 4, 0, 0) };

    private readonly StackPanel lumSection = new();
    private readonly ToggleButton lumEyedropperButton = new() { Padding = new Thickness(8, 3, 8, 3), Margin = new Thickness(0, 2, 0, 6), HorizontalAlignment = HorizontalAlignment.Left };
    private readonly ParameterRow lumLowRow = new();
    private readonly ParameterRow lumHighRow = new();
    private readonly ParameterRow lumLowFeatherRow = new();
    private readonly ParameterRow lumHighFeatherRow = new();

    private readonly StackPanel colorSection = new();
    private readonly ToggleButton colorEyedropperButton = new() { Padding = new Thickness(8, 3, 8, 3), Margin = new Thickness(0, 2, 0, 6), HorizontalAlignment = HorizontalAlignment.Left };
    private readonly ParameterRow colorHueRow = new();
    private readonly ParameterRow colorSatRow = new();
    private readonly ParameterRow colorLumRow = new();
    private readonly ParameterRow colorRangeRow = new();
    private readonly ParameterRow colorHueRangeRow = new();
    private readonly ParameterRow colorSatRangeRow = new();
    private readonly ParameterRow colorLumRangeRow = new();

    private readonly StackPanel lowSatSection = new();
    private readonly ParameterRow lowSatThresholdRow = new();
    private readonly ParameterRow lowSatFeatherRow = new();
    private readonly ParameterRow lowSatStrengthRow = new();

    private readonly TextBlock adjustmentsLabel = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 10, 0, 4) };
    private readonly ParameterRow expRow = new();
    private readonly ParameterRow contrastRow = new();
    private readonly ParameterRow highlightsRow = new();
    private readonly ParameterRow shadowsRow = new();
    private readonly ParameterRow blackPointRow = new();
    private readonly ParameterRow whitePointRow = new();
    private readonly ParameterRow tempRow = new();
    private readonly ParameterRow tintRow = new();
    private readonly ParameterRow satRow = new();
    private readonly ParameterRow hueShiftRow = new();
    private readonly ParameterRow textureRow = new();
    private readonly ParameterRow clarityRow = new();
    private readonly ParameterRow dehazeRow = new();
    private readonly ParameterRow sharpenRow = new();
    private readonly ParameterRow denoiseRow = new();
    private readonly TextBlock curveTitleLabel = new() { Margin = new Thickness(0, 8, 0, 2) };
    private readonly ToneCurveCanvas curveCanvas = new() { Margin = new Thickness(0, 2, 0, 2) };
    private readonly ToneCurveCoordinateBar curveCoordinateBar = new() { Margin = new Thickness(0, 2, 0, 8) };
    private int? maskCurveSelectedPoint;
    private double? maskCurveHoverX;
    private object? maskCurveScope;

    internal ToneCurveCanvas CurveCanvasForTests => curveCanvas;
    internal ToneCurveCoordinateBar CurveCoordinateBarForTests => curveCoordinateBar;
    internal bool IsCurveDragging => curveCanvas.IsDragging;
    internal void SetHistogramBins(uint[]? bins) => curveCanvas.SetHistogramBins(bins);
    internal bool HandleWindowDragModifierKey(KeyEventArgs e, bool isDown) =>
        curveCanvas.IsDragging && curveCanvas.HandleDragModifierKey(e, isDown);
    public void CancelInputs()
    {
        curveCanvas.CancelGesture();
        curveCoordinateBar.CancelInput();
    }

    private static readonly NumericRange PercentRange = new(0, 100, 1, 5, 1, FixedDecimals: 0);
    private static readonly NumericRange SignedBipolarUnitRange = new(-1, 1, 0.01, 0.05, 0.01, FixedDecimals: 2);
    private static readonly NumericRange ExposureRange = new(-4, 4, 0.05, 0.25, 0.05, FixedDecimals: 2);
    private static readonly NumericRange TempTintRange = new(-100, 100, 1, 5, 1, FixedDecimals: 0);
    private static readonly NumericRange HueShiftRange = new(-180, 180, 1, 5, 1, FixedDecimals: 0);
    private static readonly NumericRange UnitRange = new(0, 1, 0.01, 0.05, 0.01, FixedDecimals: 2);
    private static readonly NumericRange RadialRadiusRange = new(0.0001, 4.0, 0.01, 0.05, 0.005, FixedDecimals: 3);
    private static readonly NumericRange BrushRadiusRange = new(0.0005, 0.5, 0.005, 0.02, 0.002, FixedDecimals: 3);
    private static readonly NumericRange ColorHueRange = new(0, 359.9, 1, 5, 0.5, FixedDecimals: 1);

    private LocalMaskStackSettings stack = new();
    private object? sourceIdentity;
    private bool isHdr;
    private bool refreshing;
    private int selectedLayerIndex = -1;
    private int selectedComponentIndex = -1;
    private int? editingLayerNameIndex;
    private string? editingLayerDraft;

    public int SelectedLayerIndex => selectedLayerIndex;
    public int SelectedComponentIndex => selectedComponentIndex;
    public double ActiveBrushRadius { get; private set; } = 0.05;
    public double ActiveBrushFeather { get; private set; } = 50.0;
    public double ActiveBrushFlow { get; private set; } = 100.0;
    public double ActiveBrushDensity { get; private set; } = 100.0;
    public bool ActiveBrushErase { get; private set; }
    public bool ActiveBrushAutoMask { get; private set; }

    public event Action<LocalMaskStackSettings, bool>? StackChanged;
    public event Action<bool>? ShowOverlayChanged;
    public event Action? ResetAllRequested;
    /// <summary>图层或组件即将增减、换位。窗口借此撤回画布上没松手的拖动，免得它的预览跟着保存。</summary>
    public event Action? SelectionChanging;
    internal event Action? ObjectSelectDismissRequested;
    public event Action<int, int>? SelectionChanged;
    internal event Action<CanvasProbeMode?>? RangeEyedropperRequested;
    public event Action? BrushToolChanged;

    public MaskPanel()
    {
        Margin = new Thickness(0, 4, 0, 8);
        AutomationProperties.SetAutomationId(this, "mask.panel");

        hdrBanner.SetResourceReference(Border.BackgroundProperty, "HoverBackground");
        hdrBanner.SetResourceReference(Border.BorderBrushProperty, "OutlineSubtle");
        hdrBanner.BorderThickness = new Thickness(1);
        hdrBanner.Child = hdrBannerText;
        Children.Add(hdrBanner);

        var headerBar = new DockPanel { Margin = new Thickness(0, 0, 0, 6) };
        DockPanel.SetDock(resetAllButton, Dock.Right);
        resetAllButton.Click += (_, _) => ResetAllRequested?.Invoke();
        AutomationProperties.SetAutomationId(resetAllButton, "mask.resetAll");
        headerBar.Children.Add(resetAllButton);
        headerBar.Children.Add(titleLabel);
        Children.Add(headerBar);

        showOverlayCheck.Checked += (_, _) => { if (!refreshing) ShowOverlayChanged?.Invoke(true); };
        showOverlayCheck.Unchecked += (_, _) => { if (!refreshing) ShowOverlayChanged?.Invoke(false); };
        AutomationProperties.SetAutomationId(showOverlayCheck, "mask.showOverlay");
        Children.Add(showOverlayCheck);

        Children.Add(createLabel);
        Children.Add(createGrid);
        Children.Add(BuildSubjectSection());
        Children.Add(emptyLabel);
        Children.Add(BuildIsolationBanner());
        Children.Add(layerList);
        Children.Add(layerDetailHost);

        WireParameterRows();
        BuildDetailSections();
        ApplyLocalization();
        Loc.Changed += ApplyLocalization;
    }

    public void SetOverlayChecked(bool show)
    {
        refreshing = true;
        showOverlayCheck.IsChecked = show;
        refreshing = false;
    }

    internal void SetEyedropperState(CanvasProbeMode mode)
    {
        refreshing = true;
        lumEyedropperButton.IsChecked = mode == CanvasProbeMode.MaskLuminanceRange;
        colorEyedropperButton.IsChecked = mode == CanvasProbeMode.MaskColorRange;
        refreshing = false;
    }

    public void StepBrushRadius(bool increase)
    {
        ActiveBrushRadius = LocalMaskCanvasMath.StepRadius(ActiveBrushRadius, increase, 0.0005, 0.5);
        Refresh(stack, sourceIdentity, isHdr);
        BrushToolChanged?.Invoke();
    }

    public void StepBrushFeather(bool increase)
    {
        ActiveBrushFeather = LocalMaskCanvasMath.StepFeather(ActiveBrushFeather, increase);
        Refresh(stack, sourceIdentity, isHdr);
        BrushToolChanged?.Invoke();
    }

    public void Refresh(LocalMaskStackSettings nextStack, object? identity, bool hdrEditing)
    {
        var selection = (selectedLayerIndex, selectedComponentIndex);
        refreshing = true;
        try
        {
            var identityChanged = !Equals(sourceIdentity, identity);
            sourceIdentity = identity;
            isHdr = hdrEditing;
            stack = nextStack.Copy();
            if (identityChanged)
            {
                editingLayerNameIndex = null;
                editingLayerDraft = null;
            }

            if (stack.Layers.Count == 0)
            {
                selectedLayerIndex = -1;
                selectedComponentIndex = -1;
            }
            else
            {
                selectedLayerIndex = Math.Clamp(selectedLayerIndex < 0 ? 0 : selectedLayerIndex, 0, stack.Layers.Count - 1);
                var comps = stack.Layers[selectedLayerIndex].Components;
                selectedComponentIndex = comps.Count == 0
                    ? -1
                    : Math.Clamp(selectedComponentIndex < 0 ? 0 : selectedComponentIndex, 0, comps.Count - 1);
            }

            hdrBanner.Visibility = isHdr ? Visibility.Visible : Visibility.Collapsed;
            var controlsEnabled = !isHdr;
            showOverlayCheck.IsEnabled = controlsEnabled;
            resetAllButton.IsEnabled = controlsEnabled && !stack.IsDefault;
            createGrid.IsEnabled = controlsEnabled && stack.Layers.Count < LocalMaskLimits.MaxLayers;
            layerDetailHost.IsEnabled = controlsEnabled;

            RebuildCreateButtons();
            RebuildLayerList();
            RefreshSelectedLayer();
        }
        finally
        {
            refreshing = false;
        }
        // 撤销、重做或外部更新增减图层后，原来的选择可能被改正；画布还拿着旧选择，照片又不一定重新渲染，必须通知。
        if (selection != (selectedLayerIndex, selectedComponentIndex))
            SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    public LocalMaskComponentKind? SelectedComponentKind => CurrentComponent?.Kind;

    public void ActivateComponentKind(LocalMaskComponentKind kind)
    {
        if (isHdr) return;
        if (CurrentComponent?.Kind == kind) return;
        if (CurrentLayer is { } currentLayer)
        {
            for (var cIdx = 0; cIdx < currentLayer.Components.Count; cIdx++)
            {
                if (currentLayer.Components[cIdx].Kind == kind)
                {
                    SelectLayerAndComponent(selectedLayerIndex, cIdx);
                    return;
                }
            }
        }
        for (var lIdx = 0; lIdx < stack.Layers.Count; lIdx++)
        {
            var comps = stack.Layers[lIdx].Components;
            for (var cIdx = 0; cIdx < comps.Count; cIdx++)
            {
                if (comps[cIdx].Kind == kind)
                {
                    SelectLayerAndComponent(lIdx, cIdx);
                    return;
                }
            }
        }
        CreateLayerWithComponent(kind);
    }

    public void SelectLayerAndComponent(int layerIndex, int componentIndex)
    {
        ObjectSelectDismissRequested?.Invoke();
        if (stack.Layers.Count == 0)
        {
            selectedLayerIndex = -1;
            selectedComponentIndex = -1;
        }
        else
        {
            selectedLayerIndex = Math.Clamp(layerIndex, 0, stack.Layers.Count - 1);
            var comps = stack.Layers[selectedLayerIndex].Components;
            selectedComponentIndex = comps.Count == 0
                ? -1
                : Math.Clamp(componentIndex, 0, comps.Count - 1);
        }
        Refresh(stack, sourceIdentity, isHdr);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    /// <summary>供 Undo/Redo 选中恢复回来的图层，不触发关闭「选择物体」工具。</summary>
    internal void SelectLayerFromHistory(int layerIndex, LocalMaskStackSettings currentStack)
    {
        if (layerIndex < 0 || layerIndex >= currentStack.Layers.Count) return;
        selectedLayerIndex = layerIndex;
        selectedComponentIndex = currentStack.Layers[layerIndex].Components.Count > 0 ? 0 : -1;
        if (!stack.Equals(currentStack)) return;
        Refresh(stack, sourceIdentity, isHdr);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    private void WireParameterRows()
    {
        amountRow.Changed += (val, interactive) => UpdateLayer(l => l.With(amount: val), commit: !interactive);
        compOpacityRow.Changed += (val, interactive) => UpdateComponentAt(selectedComponentIndex, c => c.With(opacity: val), commit: !interactive);
        AutomationProperties.SetAutomationId(compOpacityRow, "mask.component.opacity");

        linearFeatherRow.Changed += (val, interactive) => UpdateLinear(p => p with { Feather = val }, commit: !interactive);

        radialRxRow.Changed += (val, interactive) => UpdateRadial(p => p with { RadiusX = val }, commit: !interactive);
        radialRyRow.Changed += (val, interactive) => UpdateRadial(p => p with { RadiusY = val }, commit: !interactive);
        radialRotRow.Changed += (val, interactive) => UpdateRadial(p => p with { RotationDeg = val }, commit: !interactive);
        radialFeatherRow.Changed += (val, interactive) => UpdateRadial(p => p with { Feather = val }, commit: !interactive);
        radialMidpointRow.Changed += (val, interactive) => UpdateRadial(p => p with { Midpoint = val }, commit: !interactive);

        brushRadiusRow.Changed += (val, _) =>
        {
            ActiveBrushRadius = Math.Clamp(val, 0.0005, 0.5);
            BrushToolChanged?.Invoke();
        };
        brushFeatherRow.Changed += (val, _) =>
        {
            ActiveBrushFeather = Math.Clamp(val, 0.0, 100.0);
            BrushToolChanged?.Invoke();
        };
        brushFlowRow.Changed += (val, _) =>
        {
            ActiveBrushFlow = Math.Clamp(val, 0.0, 100.0);
            BrushToolChanged?.Invoke();
        };
        brushDensityRow.Changed += (val, _) =>
        {
            ActiveBrushDensity = Math.Clamp(val, 0.0, 100.0);
            BrushToolChanged?.Invoke();
        };
        brushEraseCheck.Checked += (_, _) => { if (!refreshing) { ActiveBrushErase = true; BrushToolChanged?.Invoke(); } };
        brushEraseCheck.Unchecked += (_, _) => { if (!refreshing) { ActiveBrushErase = false; BrushToolChanged?.Invoke(); } };
        brushAutoMaskCheck.Checked += (_, _) => { if (!refreshing) { ActiveBrushAutoMask = true; BrushToolChanged?.Invoke(); } };
        brushAutoMaskCheck.Unchecked += (_, _) => { if (!refreshing) { ActiveBrushAutoMask = false; BrushToolChanged?.Invoke(); } };

        lumLowRow.Changed += (val, interactive) => UpdateLum(p => p with { Low = Math.Min(val, p.High) }, commit: !interactive);
        lumHighRow.Changed += (val, interactive) => UpdateLum(p => p with { High = Math.Max(val, p.Low) }, commit: !interactive);
        lumLowFeatherRow.Changed += (val, interactive) => UpdateLum(p => p with { LowFeather = val }, commit: !interactive);
        lumHighFeatherRow.Changed += (val, interactive) => UpdateLum(p => p with { HighFeather = val }, commit: !interactive);

        colorHueRow.Changed += (val, interactive) => UpdateColor(p => p with { SrcHue = Math.Clamp(val, 0.0, 359.9) }, commit: !interactive);
        colorSatRow.Changed += (val, interactive) => UpdateColor(p => p with { SrcSaturation = val }, commit: !interactive);
        colorLumRow.Changed += (val, interactive) => UpdateColor(p => p with { SrcLuminance = val }, commit: !interactive);
        colorRangeRow.Changed += (val, interactive) => UpdateColor(p => p with { Range = val }, commit: !interactive);
        colorHueRangeRow.Changed += (val, interactive) => UpdateColor(p => p with { HueRange = val }, commit: !interactive);
        colorSatRangeRow.Changed += (val, interactive) => UpdateColor(p => p with { SatRange = val }, commit: !interactive);
        colorLumRangeRow.Changed += (val, interactive) => UpdateColor(p => p with { LumRange = val }, commit: !interactive);

        lowSatThresholdRow.Changed += (val, interactive) => UpdateLowSat(p => p with { Threshold = val }, commit: !interactive);
        lowSatFeatherRow.Changed += (val, interactive) => UpdateLowSat(p => p with { Feather = val }, commit: !interactive);
        lowSatStrengthRow.Changed += (val, interactive) => UpdateLowSat(p => p with { Strength = val }, commit: !interactive);

        lumEyedropperButton.Click += (_, _) =>
            RangeEyedropperRequested?.Invoke(lumEyedropperButton.IsChecked == true ? CanvasProbeMode.MaskLuminanceRange : null);
        colorEyedropperButton.Click += (_, _) =>
            RangeEyedropperRequested?.Invoke(colorEyedropperButton.IsChecked == true ? CanvasProbeMode.MaskColorRange : null);

        expRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { ExposureEv = val }, commit: !interactive);
        contrastRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Contrast = val }, commit: !interactive);
        highlightsRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Highlights = val }, commit: !interactive);
        shadowsRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Shadows = val }, commit: !interactive);
        blackPointRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { BlackPoint = val }, commit: !interactive);
        whitePointRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { WhitePoint = val }, commit: !interactive);
        tempRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Temperature = val }, commit: !interactive);
        tintRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Tint = val }, commit: !interactive);
        satRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Saturation = val }, commit: !interactive);
        hueShiftRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { HueShift = val }, commit: !interactive);
        textureRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Texture = val }, commit: !interactive);
        clarityRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Clarity = val }, commit: !interactive);
        dehazeRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Dehaze = val }, commit: !interactive);
        sharpenRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Sharpening = val }, commit: !interactive);
        denoiseRow.Changed += (val, interactive) => UpdateAdjustments(a => a with { Denoise = val }, commit: !interactive);

        curveCanvas.PrepareEditing = () => curveCoordinateBar.Commit();
        curveCanvas.CanResetChannel = () => CurrentLayer is { } l && !l.Adjustments.ToneCurve.IsIdentity;
        curveCanvas.OnResetChannel = ResetCurrentMaskLayerCurve;
        curveCanvas.SelectedPointChanged += idx =>
        {
            maskCurveSelectedPoint = idx;
            if (CurrentLayer is { } l)
                RefreshMaskCurveCoordinateBar(l);
        };
        curveCanvas.HoverXChanged += hx =>
        {
            maskCurveHoverX = hx;
            curveCoordinateBar.RefreshHoverOnly(hx, curveCanvas.SampledPoints);
        };
        curveCanvas.Changed += (nextCurveSettings, interactive) =>
            ApplyMaskLayerCurveShape(nextCurveSettings.Master, interactive);
        curveCoordinateBar.ShapeChanged += ApplyMaskLayerCurveShape;
    }

    private void ApplyMaskLayerCurveShape(ToneCurveShape incoming, bool interactive)
    {
        var normalized = !interactive &&
                         (incoming.Mode == ToneCurveMode.Legacy ||
                          (incoming.Points.Count == 2 && incoming.IsIdentity))
            ? new ToneCurveShape()
            : incoming;
        if (!interactive && normalized.IsIdentity)
            maskCurveSelectedPoint = null;
        UpdateAdjustments(a => a with { ToneCurve = normalized }, commit: !interactive);
    }

    private void ResetCurrentMaskLayerCurve()
    {
        curveCanvas.CancelGesture();
        if (isHdr || !curveCoordinateBar.Commit() || CurrentLayer is not { } layer || layer.Adjustments.ToneCurve.IsIdentity)
            return;
        maskCurveSelectedPoint = null;
        UpdateAdjustments(a => a with { ToneCurve = new ToneCurveShape() }, commit: true);
    }

    private void BuildDetailSections()
    {
        layerDetailHost.Children.Add(amountRow);
        layerDetailHost.Children.Add(componentsLabel);
        layerDetailHost.Children.Add(addCompGrid);
        layerDetailHost.Children.Add(componentList);
        layerDetailHost.Children.Add(componentDetailHost);

        linearSection.Children.Add(linearFeatherRow);

        radialSection.Children.Add(radialRxRow);
        radialSection.Children.Add(radialRyRow);
        radialSection.Children.Add(radialRotRow);
        radialSection.Children.Add(radialFeatherRow);
        radialSection.Children.Add(radialMidpointRow);

        brushSection.Children.Add(brushRadiusRow);
        brushSection.Children.Add(brushFeatherRow);
        brushSection.Children.Add(brushFlowRow);
        brushSection.Children.Add(brushDensityRow);
        var brushFlags = new WrapPanel { Margin = new Thickness(0, 2, 0, 2) };
        brushFlags.Children.Add(brushEraseCheck);
        brushFlags.Children.Add(brushAutoMaskCheck);
        brushSection.Children.Add(brushFlags);
        brushSection.Children.Add(brushStrokeList);

        lumSection.Children.Add(lumEyedropperButton);
        lumSection.Children.Add(lumLowRow);
        lumSection.Children.Add(lumHighRow);
        lumSection.Children.Add(lumLowFeatherRow);
        lumSection.Children.Add(lumHighFeatherRow);

        colorSection.Children.Add(colorEyedropperButton);
        colorSection.Children.Add(colorHueRow);
        colorSection.Children.Add(colorSatRow);
        colorSection.Children.Add(colorLumRow);
        colorSection.Children.Add(colorRangeRow);
        colorSection.Children.Add(colorHueRangeRow);
        colorSection.Children.Add(colorSatRangeRow);
        colorSection.Children.Add(colorLumRangeRow);

        lowSatSection.Children.Add(lowSatThresholdRow);
        lowSatSection.Children.Add(lowSatFeatherRow);
        lowSatSection.Children.Add(lowSatStrengthRow);

        componentDetailHost.Children.Add(compOpacityRow);
        componentDetailHost.Children.Add(linearSection);
        componentDetailHost.Children.Add(radialSection);
        componentDetailHost.Children.Add(BuildImageMaskSection());
        componentDetailHost.Children.Add(brushSection);
        componentDetailHost.Children.Add(lumSection);
        componentDetailHost.Children.Add(colorSection);
        componentDetailHost.Children.Add(lowSatSection);

        layerDetailHost.Children.Add(adjustmentsLabel);
        layerDetailHost.Children.Add(BuildLayerOffNotice());
        layerDetailHost.Children.Add(expRow);
        layerDetailHost.Children.Add(contrastRow);
        layerDetailHost.Children.Add(highlightsRow);
        layerDetailHost.Children.Add(shadowsRow);
        layerDetailHost.Children.Add(blackPointRow);
        layerDetailHost.Children.Add(whitePointRow);
        layerDetailHost.Children.Add(tempRow);
        layerDetailHost.Children.Add(tintRow);
        layerDetailHost.Children.Add(satRow);
        layerDetailHost.Children.Add(hueShiftRow);
        layerDetailHost.Children.Add(textureRow);
        layerDetailHost.Children.Add(clarityRow);
        layerDetailHost.Children.Add(dehazeRow);
        layerDetailHost.Children.Add(sharpenRow);
        layerDetailHost.Children.Add(denoiseRow);
        layerDetailHost.Children.Add(curveTitleLabel);
        layerDetailHost.Children.Add(curveCanvas);
        layerDetailHost.Children.Add(curveCoordinateBar);
    }

    private void ApplyLocalization()
    {
        hdrBannerText.Text = Loc.Text("HDR 模式暂不支持局部蒙版与污点修复");
        titleLabel.Text = Loc.Text("局部蒙版");
        showOverlayCheck.Content = Loc.Text("显示蒙版叠加");
        showOverlayCheck.ToolTip = Loc.Text("显示或隐藏洋红色的蒙版区域，不影响调整效果 (O)");
        resetAllButton.Content = Loc.Text("重置全部");
        createLabel.Text = Loc.Text("新建蒙版");
        emptyLabel.Text = Loc.Text("暂无蒙版图层");
        componentsLabel.Text = Loc.Text("组件");
        adjustmentsLabel.Text = Loc.Text("局部调整");
        brushEraseCheck.Content = Loc.Text("擦除");
        brushAutoMaskCheck.Content = Loc.Text("自动蒙版");
        lumEyedropperButton.Content = Loc.Text("吸管取样");
        colorEyedropperButton.Content = Loc.Text("吸管取样");
        LocalizeImageMask();
        LocalizeSubject();
        LocalizeLayerActions();

        if (!refreshing) Refresh(stack, sourceIdentity, isHdr);
    }

    private static string KindLabelKey(LocalMaskComponentKind kind) => kind switch
    {
        LocalMaskComponentKind.LinearGradient => "线性渐变",
        LocalMaskComponentKind.RadialGradient => "径向渐变",
        LocalMaskComponentKind.Brush => "画笔",
        LocalMaskComponentKind.LuminanceRange => "亮度范围",
        LocalMaskComponentKind.ColorRange => "颜色范围",
        LocalMaskComponentKind.LowSatProtect => "低饱和保护",
        LocalMaskComponentKind.Raster => "图像蒙版",
        _ => "蒙版"
    };

    private static string OpLabelKey(LocalMaskOp op) => op switch
    {
        LocalMaskOp.Add => "添加",
        LocalMaskOp.Subtract => "减去",
        LocalMaskOp.Intersect => "交集",
        _ => "添加"
    };

    private void RebuildCreateButtons()
    {
        createGrid.Children.Clear();
        addCompGrid.Children.Clear();
        foreach (var kind in Enum.GetValues<LocalMaskComponentKind>())
        {
            if (kind == LocalMaskComponentKind.Raster) continue; // 图像蒙版由识别得到，不能凭空新建。
            var createBtn = new Button
            {
                Content = Loc.Text(KindLabelKey(kind)),
                Margin = default,
                Padding = new Thickness(4, 3, 4, 3),
                IsEnabled = !isHdr && stack.Layers.Count < LocalMaskLimits.MaxLayers
            };
            AutomationProperties.SetAutomationId(createBtn, "mask.create." + LocalMaskValidation.WireKind(kind));
            var k = kind;
            createBtn.Click += (_, _) => CreateLayerWithComponent(k);
            createGrid.Children.Add(createBtn);

            var addBtn = new Button
            {
                Content = Loc.Text(KindLabelKey(kind)),
                Margin = default,
                Padding = new Thickness(4, 3, 4, 3),
                IsEnabled = !isHdr && CurrentLayer != null && CurrentLayer.Components.Count < LocalMaskLimits.MaxComponentsPerLayer
            };
            AutomationProperties.SetAutomationId(addBtn, "mask.addComponent." + LocalMaskValidation.WireKind(kind));
            addBtn.Click += (_, _) => AddComponentToCurrentLayer(k);
            addCompGrid.Children.Add(addBtn);
        }
    }

    private void RebuildLayerList()
    {
        RefreshIsolationBanner();
        layerList.Children.Clear();
        emptyLabel.Visibility = stack.Layers.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        for (var i = 0; i < stack.Layers.Count; i++)
        {
            var index = i;
            var layer = stack.Layers[i];
            var selected = index == selectedLayerIndex;
            var row = new Border
            {
                Padding = new Thickness(6, 4, 6, 4),
                Margin = new Thickness(0, 0, 0, 3),
                CornerRadius = new CornerRadius(4),
                BorderThickness = new Thickness(1)
            };
            row.SetResourceReference(Border.BackgroundProperty, selected ? "SelectedBackground" : "CardSurface");
            row.SetResourceReference(Border.BorderBrushProperty, selected ? "FocusAccent" : "OutlineSubtle");

            var panel = new DockPanel();
            // 五个按钮放在名称右边会把名称挤没，英文界面连图层开关也看不到。
            var actions = new WrapPanel { Margin = new Thickness(0, 4, 0, 0) };
            DockPanel.SetDock(actions, Dock.Bottom);

            var upBtn = new Button { Content = Loc.Text("上移"), Padding = new Thickness(4, 1, 4, 1), Margin = new Thickness(2, 0, 0, 0), IsEnabled = !isHdr && index > 0 };
            upBtn.Click += (_, _) => MoveLayer(index, index - 1);
            var downBtn = new Button { Content = Loc.Text("下移"), Padding = new Thickness(4, 1, 4, 1), Margin = new Thickness(2, 0, 0, 0), IsEnabled = !isHdr && index + 1 < stack.Layers.Count };
            downBtn.Click += (_, _) => MoveLayer(index, index + 1);
            var invBtn = new ToggleButton { Content = Loc.Text("反转"), IsChecked = layer.Inverted, Padding = new Thickness(4, 1, 4, 1), Margin = new Thickness(2, 0, 0, 0), IsEnabled = !isHdr };
            invBtn.Click += (_, _) => UpdateLayerAt(index, l => l.With(inverted: invBtn.IsChecked == true), commit: true);
            var renBtn = new Button { Content = Loc.Text("重命名"), Padding = new Thickness(4, 1, 4, 1), Margin = new Thickness(2, 0, 0, 0), IsEnabled = !isHdr };
            renBtn.Click += (_, _) => BeginRename(index, layer.Name);
            var delBtn = new Button { Content = Loc.Text("删除"), Padding = new Thickness(4, 1, 4, 1), Margin = new Thickness(2, 0, 0, 0), IsEnabled = !isHdr };
            delBtn.Click += (_, _) => DeleteLayer(index);

            actions.Children.Add(invBtn);
            actions.Children.Add(upBtn);
            actions.Children.Add(downBtn);
            actions.Children.Add(renBtn);
            actions.Children.Add(delBtn);
            actions.Children.Add(CreateMoreLayerActionsButton(layer, index));
            panel.Children.Add(actions);

            var visCheck = new CheckBox
            {
                IsChecked = layer.Enabled,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(0, 0, 6, 0),
                ToolTip = Loc.Text(layer.Enabled ? "停用此图层的调整" : "启用此图层的调整"),
                IsEnabled = !isHdr
            };
            AutomationProperties.SetName(visCheck, (string)visCheck.ToolTip);
            visCheck.Checked += (_, _) => { if (!refreshing) UpdateLayerAt(index, l => l.With(enabled: true), commit: true); };
            visCheck.Unchecked += (_, _) => { if (!refreshing) UpdateLayerAt(index, l => l.With(enabled: false), commit: true); };
            DockPanel.SetDock(visCheck, Dock.Left);
            panel.Children.Add(visCheck);

            if (editingLayerNameIndex == index)
            {
                var box = new TextBox
                {
                    Text = editingLayerDraft ?? DisplayLayerName(layer, index),
                    VerticalAlignment = VerticalAlignment.Center,
                    MinWidth = 80
                };
                AutomationProperties.SetName(box, Loc.Text("图层名称"));
                box.KeyDown += (_, e) =>
                {
                    if (e.Key == Key.Enter) { CommitRename(index, box.Text); e.Handled = true; }
                    else if (e.Key == Key.Escape) { editingLayerNameIndex = null; Refresh(stack, sourceIdentity, isHdr); e.Handled = true; }
                };
                box.LostKeyboardFocus += (_, _) => { if (editingLayerNameIndex == index) CommitRename(index, box.Text); };
                panel.Children.Add(box);
                Dispatcher.BeginInvoke(() => { box.Focus(); box.SelectAll(); });
            }
            else
            {
                var layerModified = IsLayerModified(layer);
                if (IsLayerIsolated(layer))
                {
                    var badge = CreateIsolatedBadge(index);
                    DockPanel.SetDock(badge, Dock.Right);
                    panel.Children.Add(badge);
                }
                var nameText = new TextBlock
                {
                    Text = DisplayLayerName(layer, index) + (layerModified ? " •" : ""),
                    VerticalAlignment = VerticalAlignment.Center,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                    FontWeight = selected || layerModified ? FontWeights.SemiBold : FontWeights.Normal
                };
                AutomationProperties.SetItemStatus(row, Loc.Text(layerModified ? "已调整" : "未调整"));
                panel.Children.Add(nameText);
            }

            row.Child = panel;
            ApplyLayerRowIsolationAndMenu(row, layer, index, selected);
            row.MouseLeftButtonDown += (_, e) =>
            {
                if (e.ClickCount == 2) BeginRename(index, layer.Name);
                else SelectLayerAndComponent(index, 0);
            };
            layerList.Children.Add(row);
        }
    }
}
