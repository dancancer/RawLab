using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;

namespace RawLab.Windows;

public sealed class MaskPanel : StackPanel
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
    private readonly UniformGrid createGrid = new() { Columns = 3, Margin = new Thickness(0, 0, 0, 8) };
    private readonly StackPanel layerList = new() { Margin = new Thickness(0, 0, 0, 8) };
    private readonly TextBlock emptyLabel = new() { Opacity = 0.7, FontSize = 12, Margin = new Thickness(0, 4, 0, 8) };

    private readonly StackPanel layerDetailHost = new();
    private readonly ParameterRow amountRow = new();

    private readonly TextBlock componentsLabel = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 8, 0, 4) };
    private readonly UniformGrid addCompGrid = new() { Columns = 3, Margin = new Thickness(0, 0, 0, 6) };
    private readonly StackPanel componentList = new() { Margin = new Thickness(0, 0, 0, 6) };
    private readonly StackPanel componentDetailHost = new();
    private readonly ParameterRow compOpacityRow = new();

    // Linear controls
    private readonly StackPanel linearSection = new();
    private readonly ParameterRow linearFeatherRow = new();

    // Radial controls
    private readonly StackPanel radialSection = new();
    private readonly ParameterRow radialRxRow = new();
    private readonly ParameterRow radialRyRow = new();
    private readonly ParameterRow radialRotRow = new();
    private readonly ParameterRow radialFeatherRow = new();
    private readonly ParameterRow radialMidpointRow = new();

    // Brush controls
    private readonly StackPanel brushSection = new();
    private readonly ParameterRow brushRadiusRow = new();
    private readonly ParameterRow brushFeatherRow = new();
    private readonly ParameterRow brushFlowRow = new();
    private readonly ParameterRow brushDensityRow = new();
    private readonly CheckBox brushEraseCheck = new() { Margin = new Thickness(0, 4, 10, 4) };
    private readonly CheckBox brushAutoMaskCheck = new() { Margin = new Thickness(0, 4, 0, 4) };
    private readonly StackPanel brushStrokeList = new() { Margin = new Thickness(0, 4, 0, 0) };

    // Luminance range controls
    private readonly StackPanel lumSection = new();
    private readonly ToggleButton lumEyedropperButton = new() { Padding = new Thickness(8, 3, 8, 3), Margin = new Thickness(0, 2, 0, 6), HorizontalAlignment = HorizontalAlignment.Left };
    private readonly ParameterRow lumLowRow = new();
    private readonly ParameterRow lumHighRow = new();
    private readonly ParameterRow lumLowFeatherRow = new();
    private readonly ParameterRow lumHighFeatherRow = new();

    // Color range controls
    private readonly StackPanel colorSection = new();
    private readonly ToggleButton colorEyedropperButton = new() { Padding = new Thickness(8, 3, 8, 3), Margin = new Thickness(0, 2, 0, 6), HorizontalAlignment = HorizontalAlignment.Left };
    private readonly ParameterRow colorHueRow = new();
    private readonly ParameterRow colorSatRow = new();
    private readonly ParameterRow colorLumRow = new();
    private readonly ParameterRow colorRangeRow = new();
    private readonly ParameterRow colorHueRangeRow = new();
    private readonly ParameterRow colorSatRangeRow = new();
    private readonly ParameterRow colorLumRangeRow = new();

    // Low-sat protect controls
    private readonly StackPanel lowSatSection = new();
    private readonly ParameterRow lowSatThresholdRow = new();
    private readonly ParameterRow lowSatFeatherRow = new();
    private readonly ParameterRow lowSatStrengthRow = new();

    // 16 local adjustments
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
    private readonly Button curveModeButton = new() { Padding = new Thickness(8, 3, 8, 3), Margin = new Thickness(0, 4, 8, 4) };
    private readonly Button curveResetButton = new() { Padding = new Thickness(8, 3, 8, 3), Margin = new Thickness(0, 4, 0, 4) };
    private readonly ToneCurveCanvas curveCanvas = new() { Margin = new Thickness(0, 2, 0, 8) };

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
        Children.Add(emptyLabel);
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

        curveModeButton.Click += (_, _) =>
        {
            var layer = CurrentLayer;
            if (layer == null) return;
            var nextShape = layer.Adjustments.ToneCurve.Mode == ToneCurveMode.Legacy
                ? ToneCurveShape.Identity
                : new ToneCurveShape();
            UpdateAdjustments(a => a with { ToneCurve = nextShape }, commit: true);
        };
        curveResetButton.Click += (_, _) =>
        {
            var layer = CurrentLayer;
            if (layer == null) return;
            var nextShape = layer.Adjustments.ToneCurve.Mode == ToneCurveMode.Custom
                ? ToneCurveShape.Identity
                : new ToneCurveShape();
            UpdateAdjustments(a => a with { ToneCurve = nextShape }, commit: true);
        };
        curveCanvas.Changed += (nextCurveSettings, interactive) =>
        {
            UpdateAdjustments(a => a with { ToneCurve = new ToneCurveShape(nextCurveSettings.Mode, nextCurveSettings.Points) }, commit: !interactive);
        };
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
        componentDetailHost.Children.Add(brushSection);
        componentDetailHost.Children.Add(lumSection);
        componentDetailHost.Children.Add(colorSection);
        componentDetailHost.Children.Add(lowSatSection);

        layerDetailHost.Children.Add(adjustmentsLabel);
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

        var curveBar = new WrapPanel { Margin = new Thickness(0, 4, 0, 2) };
        curveBar.Children.Add(curveModeButton);
        curveBar.Children.Add(curveResetButton);
        layerDetailHost.Children.Add(curveBar);
        layerDetailHost.Children.Add(curveCanvas);
    }

    private void ApplyLocalization()
    {
        hdrBannerText.Text = Loc.Text("HDR 模式暂不支持局部蒙版与污点修复");
        titleLabel.Text = Loc.Text("局部蒙版");
        showOverlayCheck.Content = Loc.Text("显示蒙版叠加");
        showOverlayCheck.ToolTip = Loc.Text("切换叠加显示 (O)");
        resetAllButton.Content = Loc.Text("重置全部");
        createLabel.Text = Loc.Text("新建蒙版");
        emptyLabel.Text = Loc.Text("暂无蒙版图层");
        componentsLabel.Text = Loc.Text("组件");
        adjustmentsLabel.Text = Loc.Text("局部调整");
        brushEraseCheck.Content = Loc.Text("擦除");
        brushAutoMaskCheck.Content = Loc.Text("自动蒙版");
        lumEyedropperButton.Content = Loc.Text("吸管取样");
        colorEyedropperButton.Content = Loc.Text("吸管取样");
        curveResetButton.Content = Loc.Text("重置");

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
            var createBtn = new Button
            {
                Content = Loc.Text(KindLabelKey(kind)),
                Margin = new Thickness(0, 2, 4, 2),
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
                Margin = new Thickness(0, 2, 4, 2),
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
            var actions = new StackPanel { Orientation = Orientation.Horizontal };
            DockPanel.SetDock(actions, Dock.Right);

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
            panel.Children.Add(actions);

            var visCheck = new CheckBox
            {
                IsChecked = layer.Enabled,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(0, 0, 6, 0),
                ToolTip = Loc.Text("显示/隐藏"),
                IsEnabled = !isHdr
            };
            visCheck.Checked += (_, _) => { if (!refreshing) UpdateLayerAt(index, l => l.With(enabled: true), commit: true); };
            visCheck.Unchecked += (_, _) => { if (!refreshing) UpdateLayerAt(index, l => l.With(enabled: false), commit: true); };
            DockPanel.SetDock(visCheck, Dock.Left);
            panel.Children.Add(visCheck);

            if (editingLayerNameIndex == index)
            {
                var box = new TextBox
                {
                    Text = editingLayerDraft ?? (string.IsNullOrEmpty(layer.Name) ? Loc.Format("图层 {0}", index + 1) : layer.Name),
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
                var baseName = string.IsNullOrEmpty(layer.Name) ? Loc.Format("图层 {0}", index + 1) : layer.Name;
                var nameText = new TextBlock
                {
                    Text = baseName + (layerModified ? " •" : ""),
                    VerticalAlignment = VerticalAlignment.Center,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                    FontWeight = selected || layerModified ? FontWeights.SemiBold : FontWeights.Normal
                };
                AutomationProperties.SetItemStatus(row, Loc.Text(layerModified ? "已调整" : "未调整"));
                panel.Children.Add(nameText);
            }

            row.Child = panel;
            row.MouseLeftButtonDown += (_, e) =>
            {
                if (e.ClickCount == 2) BeginRename(index, layer.Name);
                else SelectLayerAndComponent(index, 0);
            };
            layerList.Children.Add(row);
        }
    }

    private LocalMaskLayer? CurrentLayer =>
        selectedLayerIndex >= 0 && selectedLayerIndex < stack.Layers.Count ? stack.Layers[selectedLayerIndex] : null;

    private LocalMaskComponent? CurrentComponent =>
        CurrentLayer is { } layer && selectedComponentIndex >= 0 && selectedComponentIndex < layer.Components.Count
            ? layer.Components[selectedComponentIndex]
            : null;

    private void RefreshSelectedLayer()
    {
        var layer = CurrentLayer;
        layerDetailHost.Visibility = layer != null ? Visibility.Visible : Visibility.Collapsed;
        if (layer == null) return;

        amountRow.Refresh(Loc.Text("数量"), PercentRange, layer.Amount, 100.0, "%", enabled: !isHdr, inputScope: (sourceIdentity, layer.Id, "amount"));

        componentList.Children.Clear();
        for (var i = 0; i < layer.Components.Count; i++)
        {
            var cIdx = i;
            var comp = layer.Components[i];
            var selected = cIdx == selectedComponentIndex;
            var card = new Border
            {
                Padding = new Thickness(5, 3, 5, 3),
                Margin = new Thickness(0, 0, 0, 3),
                CornerRadius = new CornerRadius(4),
                BorderThickness = new Thickness(1)
            };
            card.SetResourceReference(Border.BackgroundProperty, selected ? "SelectedBackground" : "CardSurface");
            card.SetResourceReference(Border.BorderBrushProperty, selected ? "FocusAccent" : "OutlineSubtle");

            var dock = new DockPanel();
            var right = new StackPanel { Orientation = Orientation.Horizontal };
            DockPanel.SetDock(right, Dock.Right);

            var opCombo = new ComboBox { Margin = new Thickness(4, 0, 2, 0), Padding = new Thickness(4, 1, 4, 1), IsEnabled = !isHdr };
            foreach (var op in Enum.GetValues<LocalMaskOp>()) opCombo.Items.Add(Loc.Text(OpLabelKey(op)));
            opCombo.SelectedIndex = (int)comp.Op;
            opCombo.SelectionChanged += (_, _) =>
            {
                if (!refreshing && opCombo.SelectedIndex >= 0)
                    UpdateComponentAt(cIdx, c => c.With(op: (LocalMaskOp)opCombo.SelectedIndex), commit: true);
            };

            var enBtn = new CheckBox { IsChecked = comp.Enabled, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(2, 0, 2, 0), IsEnabled = !isHdr };
            enBtn.Checked += (_, _) => { if (!refreshing) UpdateComponentAt(cIdx, c => c.With(enabled: true), commit: true); };
            enBtn.Unchecked += (_, _) => { if (!refreshing) UpdateComponentAt(cIdx, c => c.With(enabled: false), commit: true); };

            var invBtn = new ToggleButton { Content = Loc.Text("反转"), IsChecked = comp.Inverted, Padding = new Thickness(4, 1, 4, 1), Margin = new Thickness(2, 0, 2, 0), IsEnabled = !isHdr };
            invBtn.Click += (_, _) => UpdateComponentAt(cIdx, c => c.With(inverted: invBtn.IsChecked == true), commit: true);

            var delBtn = new Button { Content = Loc.Text("删除"), Padding = new Thickness(4, 1, 4, 1), Margin = new Thickness(2, 0, 0, 0), IsEnabled = !isHdr };
            delBtn.Click += (_, _) => DeleteComponent(cIdx);

            right.Children.Add(opCombo);
            right.Children.Add(invBtn);
            right.Children.Add(delBtn);
            dock.Children.Add(right);

            DockPanel.SetDock(enBtn, Dock.Left);
            dock.Children.Add(enBtn);
            var compModified = IsComponentModified(comp);
            var compTitle = new TextBlock
            {
                Text = Loc.Text(KindLabelKey(comp.Kind)) + (compModified ? " •" : ""),
                VerticalAlignment = VerticalAlignment.Center,
                FontWeight = selected || compModified ? FontWeights.SemiBold : FontWeights.Normal
            };
            AutomationProperties.SetItemStatus(card, Loc.Text(compModified ? "已调整" : "未调整"));
            dock.Children.Add(compTitle);
            card.Child = dock;
            card.MouseLeftButtonDown += (_, _) => SelectLayerAndComponent(selectedLayerIndex, cIdx);
            componentList.Children.Add(card);
        }

        RefreshSelectedComponent();
        RefreshLocalAdjustments(layer);
    }

    private static bool IsComponentModified(LocalMaskComponent comp) =>
        !comp.Enabled ||
        comp.Inverted ||
        Math.Abs(comp.Opacity - 100.0) > 1e-6 ||
        comp.Op != LocalMaskOp.Add;

    private static bool IsLayerModified(LocalMaskLayer layer) =>
        !layer.Enabled ||
        layer.Inverted ||
        Math.Abs(layer.Amount - 100.0) > 1e-6 ||
        !layer.Adjustments.IsDefault ||
        layer.Components.Any(IsComponentModified);

    private void RefreshSelectedComponent()
    {
        var comp = CurrentComponent;
        componentDetailHost.Visibility = comp != null ? Visibility.Visible : Visibility.Collapsed;
        linearSection.Visibility = comp?.Kind == LocalMaskComponentKind.LinearGradient ? Visibility.Visible : Visibility.Collapsed;
        radialSection.Visibility = comp?.Kind == LocalMaskComponentKind.RadialGradient ? Visibility.Visible : Visibility.Collapsed;
        brushSection.Visibility = comp?.Kind == LocalMaskComponentKind.Brush ? Visibility.Visible : Visibility.Collapsed;
        lumSection.Visibility = comp?.Kind == LocalMaskComponentKind.LuminanceRange ? Visibility.Visible : Visibility.Collapsed;
        colorSection.Visibility = comp?.Kind == LocalMaskComponentKind.ColorRange ? Visibility.Visible : Visibility.Collapsed;
        lowSatSection.Visibility = comp?.Kind == LocalMaskComponentKind.LowSatProtect ? Visibility.Visible : Visibility.Collapsed;
        if (comp == null) return;

        var scope = (sourceIdentity, CurrentLayer?.Id, comp.Id);
        compOpacityRow.Refresh(Loc.Text("不透明度"), PercentRange, comp.Opacity, 100.0, "%", enabled: !isHdr, inputScope: scope);
        switch (comp.Kind)
        {
            case LocalMaskComponentKind.LinearGradient:
            {
                var p = comp.Linear!;
                linearFeatherRow.Refresh(Loc.Text("羽化"), PercentRange, p.Feather, 50.0, "%", enabled: !isHdr, inputScope: scope);
                break;
            }
            case LocalMaskComponentKind.RadialGradient:
            {
                var p = comp.Radial!;
                radialRxRow.Refresh(Loc.Text("径向 X 半径"), RadialRadiusRange, p.RadiusX, 0.25, "", enabled: !isHdr, inputScope: scope);
                radialRyRow.Refresh(Loc.Text("径向 Y 半径"), RadialRadiusRange, p.RadiusY, 0.25, "", enabled: !isHdr, inputScope: scope);
                radialRotRow.Refresh(Loc.Text("旋转"), HueShiftRange, p.RotationDeg, 0.0, "°", enabled: !isHdr, inputScope: scope);
                radialFeatherRow.Refresh(Loc.Text("羽化"), PercentRange, p.Feather, 50.0, "%", enabled: !isHdr, inputScope: scope);
                radialMidpointRow.Refresh(Loc.Text("中点"), PercentRange, p.Midpoint, 50.0, "%", enabled: !isHdr, inputScope: scope);
                break;
            }
            case LocalMaskComponentKind.Brush:
            {
                brushRadiusRow.Refresh(Loc.Text("半径"), BrushRadiusRange, ActiveBrushRadius, 0.05, "", enabled: !isHdr, inputScope: scope);
                brushFeatherRow.Refresh(Loc.Text("羽化"), PercentRange, ActiveBrushFeather, 50.0, "%", enabled: !isHdr, inputScope: scope);
                brushFlowRow.Refresh(Loc.Text("流量"), PercentRange, ActiveBrushFlow, 100.0, "%", enabled: !isHdr, inputScope: scope);
                brushDensityRow.Refresh(Loc.Text("密度"), PercentRange, ActiveBrushDensity, 100.0, "%", enabled: !isHdr, inputScope: scope);
                brushEraseCheck.IsChecked = ActiveBrushErase;
                brushAutoMaskCheck.IsChecked = ActiveBrushAutoMask;
                brushStrokeList.Children.Clear();
                var strokes = comp.Brush!.Strokes;
                for (var i = 0; i < strokes.Count; i++)
                {
                    var sIdx = i;
                    var dock = new DockPanel { Margin = new Thickness(0, 1, 0, 1) };
                    var del = new Button { Content = Loc.Text("删除"), Padding = new Thickness(4, 1, 4, 1), IsEnabled = !isHdr };
                    del.Click += (_, _) => DeleteBrushStroke(sIdx);
                    DockPanel.SetDock(del, Dock.Right);
                    dock.Children.Add(del);
                    dock.Children.Add(new TextBlock
                    {
                        Text = Loc.Format("笔画 {0}", sIdx + 1) + (strokes[i].Erase ? " (" + Loc.Text("擦除") + ")" : ""),
                        VerticalAlignment = VerticalAlignment.Center,
                        FontSize = 11
                    });
                    brushStrokeList.Children.Add(dock);
                }
                break;
            }
            case LocalMaskComponentKind.LuminanceRange:
            {
                var p = comp.LuminanceRange!;
                lumLowRow.Refresh(Loc.Text("低端阈值"), UnitRange, p.Low, 0.0, "", enabled: !isHdr, inputScope: scope);
                lumHighRow.Refresh(Loc.Text("高端阈值"), UnitRange, p.High, 1.0, "", enabled: !isHdr, inputScope: scope);
                lumLowFeatherRow.Refresh(Loc.Text("低端羽化"), UnitRange, p.LowFeather, 0.1, "", enabled: !isHdr, inputScope: scope);
                lumHighFeatherRow.Refresh(Loc.Text("高端羽化"), UnitRange, p.HighFeather, 0.1, "", enabled: !isHdr, inputScope: scope);
                break;
            }
            case LocalMaskComponentKind.ColorRange:
            {
                var p = comp.ColorRange!;
                colorHueRow.Refresh(Loc.Text("色相"), ColorHueRange, p.SrcHue, 0.0, "°", enabled: !isHdr, inputScope: scope);
                colorSatRow.Refresh(Loc.Text("饱和度"), UnitRange, p.SrcSaturation, 0.5, "", enabled: !isHdr, inputScope: scope);
                colorLumRow.Refresh(Loc.Text("明度"), UnitRange, p.SrcLuminance, 0.5, "", enabled: !isHdr, inputScope: scope);
                colorRangeRow.Refresh(Loc.Text("范围"), PercentRange, p.Range, 50.0, "%", enabled: !isHdr, inputScope: scope);
                colorHueRangeRow.Refresh(Loc.Text("色相范围"), PercentRange, p.HueRange, 50.0, "%", enabled: !isHdr, inputScope: scope);
                colorSatRangeRow.Refresh(Loc.Text("饱和度范围"), PercentRange, p.SatRange, 50.0, "%", enabled: !isHdr, inputScope: scope);
                colorLumRangeRow.Refresh(Loc.Text("明度范围"), PercentRange, p.LumRange, 50.0, "%", enabled: !isHdr, inputScope: scope);
                break;
            }
            case LocalMaskComponentKind.LowSatProtect:
            {
                var p = comp.LowSatProtect!;
                lowSatThresholdRow.Refresh(Loc.Text("阈值"), UnitRange, p.Threshold, 0.12, "", enabled: !isHdr, inputScope: scope);
                lowSatFeatherRow.Refresh(Loc.Text("羽化"), UnitRange, p.Feather, 0.1, "", enabled: !isHdr, inputScope: scope);
                lowSatStrengthRow.Refresh(Loc.Text("强度"), PercentRange, p.Strength, 50.0, "%", enabled: !isHdr, inputScope: scope);
                break;
            }
        }
    }

    private void RefreshLocalAdjustments(LocalMaskLayer layer)
    {
        var a = layer.Adjustments;
        var scope = (sourceIdentity, layer.Id, "adj");
        expRow.Refresh(Loc.Text("曝光"), ExposureRange, a.ExposureEv, 0.0, "EV", enabled: !isHdr, inputScope: scope);
        contrastRow.Refresh(Loc.Text("对比度"), SignedBipolarUnitRange, a.Contrast, 0.0, "", enabled: !isHdr, inputScope: scope);
        highlightsRow.Refresh(Loc.Text("高光"), SignedBipolarUnitRange, a.Highlights, 0.0, "", enabled: !isHdr, inputScope: scope);
        shadowsRow.Refresh(Loc.Text("阴影"), SignedBipolarUnitRange, a.Shadows, 0.0, "", enabled: !isHdr, inputScope: scope);
        blackPointRow.Refresh(Loc.Text("黑场"), SignedBipolarUnitRange, a.BlackPoint, 0.0, "", enabled: !isHdr, inputScope: scope);
        whitePointRow.Refresh(Loc.Text("白场"), SignedBipolarUnitRange, a.WhitePoint, 0.0, "", enabled: !isHdr, inputScope: scope);
        tempRow.Refresh(Loc.Text("色温"), TempTintRange, a.Temperature, 0.0, "", enabled: !isHdr, inputScope: scope);
        tintRow.Refresh(Loc.Text("色调"), TempTintRange, a.Tint, 0.0, "", enabled: !isHdr, inputScope: scope);
        satRow.Refresh(Loc.Text("饱和度"), SignedBipolarUnitRange, a.Saturation, 0.0, "", enabled: !isHdr, inputScope: scope);
        hueShiftRow.Refresh(Loc.Text("色相偏移"), HueShiftRange, a.HueShift, 0.0, "°", enabled: !isHdr, inputScope: scope);
        textureRow.Refresh(Loc.Text("纹理"), SignedBipolarUnitRange, a.Texture, 0.0, "", enabled: !isHdr, inputScope: scope);
        clarityRow.Refresh(Loc.Text("清晰度"), SignedBipolarUnitRange, a.Clarity, 0.0, "", enabled: !isHdr, inputScope: scope);
        dehazeRow.Refresh(Loc.Text("去朦胧"), SignedBipolarUnitRange, a.Dehaze, 0.0, "", enabled: !isHdr, inputScope: scope);
        sharpenRow.Refresh(Loc.Text("锐化"), SignedBipolarUnitRange, a.Sharpening, 0.0, "", enabled: !isHdr, inputScope: scope);
        denoiseRow.Refresh(Loc.Text("降噪"), UnitRange, a.Denoise, 0.0, "", enabled: !isHdr, inputScope: scope);

        var isCustom = a.ToneCurve.Mode == ToneCurveMode.Custom;
        curveModeButton.Content = Loc.Text(isCustom ? "传统曲线" : "点曲线");
        curveModeButton.ToolTip = Loc.Text("切换曲线模式");
        curveResetButton.IsEnabled = !isHdr && !a.ToneCurve.IsDefault;
        curveCanvas.IsEnabled = !isHdr;
        curveCanvas.Visibility = isCustom ? Visibility.Visible : Visibility.Collapsed;
        curveCanvas.Refresh(new ToneCurveSettings(a.ToneCurve.Mode, a.ToneCurve.Points), (sourceIdentity, layer.Id), 0);
    }

    private void CreateLayerWithComponent(LocalMaskComponentKind kind)
    {
        if (isHdr || stack.Layers.Count >= LocalMaskLimits.MaxLayers) return;
        var layers = stack.Layers.ToList();
        var comp = LocalMaskComponent.CreateDefault(kind);
        var layer = new LocalMaskLayer(
            id: Guid.NewGuid().ToString("N")[..12],
            name: Loc.Format("图层 {0}", layers.Count + 1),
            components: [comp]);
        layers.Add(layer);
        selectedLayerIndex = layers.Count - 1;
        selectedComponentIndex = 0;
        CommitStack(new LocalMaskStackSettings(layers), commit: true);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    private void AddComponentToCurrentLayer(LocalMaskComponentKind kind)
    {
        if (isHdr || CurrentLayer == null || CurrentLayer.Components.Count >= LocalMaskLimits.MaxComponentsPerLayer) return;
        var comp = LocalMaskComponent.CreateDefault(kind);
        var nextComps = CurrentLayer.Components.Concat([comp]).ToList();
        selectedComponentIndex = nextComps.Count - 1;
        UpdateLayerAt(selectedLayerIndex, l => l.With(components: nextComps), commit: true);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    private void MoveLayer(int from, int to)
    {
        if (isHdr || from < 0 || from >= stack.Layers.Count || to < 0 || to >= stack.Layers.Count || from == to) return;
        var layers = stack.Layers.ToList();
        var moved = layers[from];
        layers.RemoveAt(from);
        layers.Insert(to, moved);
        selectedLayerIndex = to;
        CommitStack(new LocalMaskStackSettings(layers), commit: true);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    private void DeleteLayer(int index)
    {
        if (isHdr || index < 0 || index >= stack.Layers.Count) return;
        var layers = stack.Layers.ToList();
        layers.RemoveAt(index);
        selectedLayerIndex = layers.Count == 0 ? -1 : Math.Clamp(index, 0, layers.Count - 1);
        selectedComponentIndex = selectedLayerIndex >= 0 && layers[selectedLayerIndex].Components.Count > 0 ? 0 : -1;
        CommitStack(new LocalMaskStackSettings(layers), commit: true);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    private void DeleteComponent(int compIndex)
    {
        if (isHdr || CurrentLayer == null || compIndex < 0 || compIndex >= CurrentLayer.Components.Count) return;
        var comps = CurrentLayer.Components.ToList();
        comps.RemoveAt(compIndex);
        selectedComponentIndex = comps.Count == 0 ? -1 : Math.Clamp(compIndex, 0, comps.Count - 1);
        UpdateLayerAt(selectedLayerIndex, l => l.With(components: comps), commit: true);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    private void DeleteBrushStroke(int strokeIndex)
    {
        if (isHdr || CurrentComponent is not { Kind: LocalMaskComponentKind.Brush, Brush: { } brush }) return;
        if (strokeIndex < 0 || strokeIndex >= brush.Strokes.Count) return;
        var strokes = brush.Strokes.ToList();
        strokes.RemoveAt(strokeIndex);
        UpdateComponentAt(selectedComponentIndex, c => c.With(brush: new LocalMaskBrushParams(strokes)), commit: true);
    }

    private void BeginRename(int index, string currentName)
    {
        if (isHdr) return;
        editingLayerNameIndex = index;
        editingLayerDraft = currentName;
        Refresh(stack, sourceIdentity, isHdr);
    }

    private void CommitRename(int index, string rawName)
    {
        editingLayerNameIndex = null;
        editingLayerDraft = null;
        if (index < 0 || index >= stack.Layers.Count) return;
        var clean = LocalMaskValidation.TruncateUtf8Label(rawName.Trim(), LocalMaskLimits.MaxNameUtf8Bytes);
        UpdateLayerAt(index, l => l.With(name: clean), commit: true);
    }

    private void UpdateLayer(Func<LocalMaskLayer, LocalMaskLayer> update, bool commit)
    {
        if (selectedLayerIndex >= 0 && selectedLayerIndex < stack.Layers.Count)
            UpdateLayerAt(selectedLayerIndex, update, commit);
    }

    private void UpdateLayerAt(int index, Func<LocalMaskLayer, LocalMaskLayer> update, bool commit)
    {
        if (isHdr || index < 0 || index >= stack.Layers.Count) return;
        var layers = stack.Layers.ToList();
        var updated = update(layers[index]);
        updated.Validate();
        layers[index] = updated;
        CommitStack(new LocalMaskStackSettings(layers), commit);
    }

    private void UpdateComponentAt(int compIndex, Func<LocalMaskComponent, LocalMaskComponent> update, bool commit)
    {
        if (isHdr || CurrentLayer == null || compIndex < 0 || compIndex >= CurrentLayer.Components.Count) return;
        var comps = CurrentLayer.Components.ToList();
        var updated = update(comps[compIndex]);
        updated.Validate();
        comps[compIndex] = updated;
        UpdateLayerAt(selectedLayerIndex, l => l.With(components: comps), commit);
    }

    private void UpdateLinear(Func<LocalMaskLinearParams, LocalMaskLinearParams> update, bool commit)
    {
        if (CurrentComponent is { Kind: LocalMaskComponentKind.LinearGradient, Linear: { } p })
            UpdateComponentAt(selectedComponentIndex, c => c.With(linear: update(p)), commit);
    }

    private void UpdateRadial(Func<LocalMaskRadialParams, LocalMaskRadialParams> update, bool commit)
    {
        if (CurrentComponent is { Kind: LocalMaskComponentKind.RadialGradient, Radial: { } p })
            UpdateComponentAt(selectedComponentIndex, c => c.With(radial: update(p)), commit);
    }

    private void UpdateLum(Func<LocalMaskLuminanceRangeParams, LocalMaskLuminanceRangeParams> update, bool commit)
    {
        if (CurrentComponent is { Kind: LocalMaskComponentKind.LuminanceRange, LuminanceRange: { } p })
            UpdateComponentAt(selectedComponentIndex, c => c.With(luminanceRange: update(p)), commit);
    }

    private void UpdateColor(Func<LocalMaskColorRangeParams, LocalMaskColorRangeParams> update, bool commit)
    {
        if (CurrentComponent is { Kind: LocalMaskComponentKind.ColorRange, ColorRange: { } p })
            UpdateComponentAt(selectedComponentIndex, c => c.With(colorRange: update(p)), commit);
    }

    private void UpdateLowSat(Func<LocalMaskLowSatProtectParams, LocalMaskLowSatProtectParams> update, bool commit)
    {
        if (CurrentComponent is { Kind: LocalMaskComponentKind.LowSatProtect, LowSatProtect: { } p })
            UpdateComponentAt(selectedComponentIndex, c => c.With(lowSatProtect: update(p)), commit);
    }

    private void UpdateAdjustments(Func<LocalMaskAdjustments, LocalMaskAdjustments> update, bool commit)
    {
        UpdateLayer(l => l.With(adjustments: update(l.Adjustments)), commit);
    }

    private void CommitStack(LocalMaskStackSettings nextStack, bool commit)
    {
        stack = nextStack;
        if (!refreshing)
            StackChanged?.Invoke(nextStack, commit);
        Refresh(stack, sourceIdentity, isHdr);
    }
}
