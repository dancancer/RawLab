using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;

namespace RawLab.Windows;

public sealed partial class MaskPanel
{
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

            var enBtn = new CheckBox { IsChecked = comp.Enabled, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(2, 0, 2, 0), IsEnabled = !isHdr, ToolTip = Loc.Text(comp.Enabled ? "停用此组件" : "启用此组件") };
            AutomationProperties.SetName(enBtn, (string)enBtn.ToolTip);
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
        imageMaskSection.Visibility = comp?.Kind == LocalMaskComponentKind.Raster ? Visibility.Visible : Visibility.Collapsed;
        brushSection.Visibility = comp?.Kind is LocalMaskComponentKind.Brush or LocalMaskComponentKind.Raster ? Visibility.Visible : Visibility.Collapsed;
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
            case LocalMaskComponentKind.Raster:
                imageMaskFeatherRow.Refresh(Loc.Text("边缘羽化"), PercentRange, comp.Raster!.Feather, 0.0, "%", enabled: !isHdr, inputScope: scope);
                RefreshBrushTool(scope);
                break;
            case LocalMaskComponentKind.Brush:
            {
                RefreshBrushTool(scope);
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

    private void RefreshBrushTool(object scope)
    {
        brushRadiusRow.Refresh(Loc.Text("半径"), BrushRadiusRange, ActiveBrushRadius, 0.05, "", enabled: !isHdr, inputScope: scope);
        brushFeatherRow.Refresh(Loc.Text("羽化"), PercentRange, ActiveBrushFeather, 50.0, "%", enabled: !isHdr, inputScope: scope);
        brushFlowRow.Refresh(Loc.Text("流量"), PercentRange, ActiveBrushFlow, 100.0, "%", enabled: !isHdr, inputScope: scope);
        brushDensityRow.Refresh(Loc.Text("密度"), PercentRange, ActiveBrushDensity, 100.0, "%", enabled: !isHdr, inputScope: scope);
        brushEraseCheck.IsChecked = ActiveBrushErase;
        brushAutoMaskCheck.IsChecked = ActiveBrushAutoMask;
        brushStrokeList.Children.Clear();
        RefreshBrushNotes();
    }

    private void RefreshLocalAdjustments(LocalMaskLayer layer)
    {
        layerOffNotice.Visibility = layer.Enabled || IsLayerIsolated(layer) ? Visibility.Collapsed : Visibility.Visible;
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

        var curveScope = (sourceIdentity, layer.Id);
        if (!Equals(maskCurveScope, curveScope))
        {
            curveCanvas.CancelGesture();
            curveCoordinateBar.CancelInput();
            maskCurveScope = curveScope;
            maskCurveSelectedPoint = null;
            maskCurveHoverX = null;
        }
        var editingPts = a.ToneCurve.Mode == ToneCurveMode.Custom ? a.ToneCurve.Points : ToneCurveShape.Identity.Points;
        if (maskCurveSelectedPoint is { } sel && (sel < 0 || sel >= editingPts.Count))
            maskCurveSelectedPoint = null;

        var curveModified = !a.ToneCurve.IsIdentity;
        curveTitleLabel.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");
        curveTitleLabel.Text = Loc.Text("曲线") + (curveModified ? " •" : "");
        curveTitleLabel.FontWeight = FontWeights.Normal;
        curveCanvas.IsEnabled = !isHdr;
        curveCanvas.Visibility = Visibility.Visible;
        curveCanvas.Refresh(
            new ToneCurveSettings(a.ToneCurve.Mode, a.ToneCurve.Points),
            curveScope,
            maskCurveSelectedPoint,
            ToneCurveChannel.Rgb,
            nextShowSplitMarkers: false,
            nextAllowsPointEditing: true,
            nextAllowsParametricEditing: false);
        RefreshMaskCurveCoordinateBar(layer);
    }

    private void RefreshMaskCurveCoordinateBar(LocalMaskLayer layer)
    {
        curveCoordinateBar.IsEnabled = !isHdr;
        curveCoordinateBar.Refresh(
            layer.Adjustments.ToneCurve,
            maskCurveSelectedPoint,
            maskCurveHoverX,
            curveCanvas.SampledPoints,
            hdr: false,
            hasActiveLegacySCurve: false,
            sourceIdentity: sourceIdentity,
            inputScopePrefix: (sourceIdentity, layer.Id, "maskCurve"),
            assignGlobalAutomationIds: false);
    }

    private void CreateLayerWithComponent(LocalMaskComponentKind kind)
    {
        if (isHdr || stack.Layers.Count >= LocalMaskLimits.MaxLayers) return;
        ObjectSelectDismissRequested?.Invoke();
        SelectionChanging?.Invoke();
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
        ObjectSelectDismissRequested?.Invoke();
        SelectionChanging?.Invoke();
        var comp = LocalMaskComponent.CreateDefault(kind);
        var nextComps = CurrentLayer.Components.Concat([comp]).ToList();
        selectedComponentIndex = nextComps.Count - 1;
        UpdateLayerAt(selectedLayerIndex, l => l.With(components: nextComps), commit: true);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
    }

    private void MoveLayer(int from, int to)
    {
        if (isHdr || from < 0 || from >= stack.Layers.Count || to < 0 || to >= stack.Layers.Count || from == to) return;
        SelectionChanging?.Invoke();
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
        SelectionChanging?.Invoke();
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
        SelectionChanging?.Invoke();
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

    private void UpdateImageMaskFeather(double feather, bool commit)
    {
        if (CurrentComponent is { Raster: { } mask })
            UpdateComponentAt(selectedComponentIndex, c => c.With(raster: mask with { Feather = feather }), commit);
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
