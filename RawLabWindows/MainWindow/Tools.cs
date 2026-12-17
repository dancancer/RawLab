using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;

namespace RawLab.Windows;

public partial class MainWindow
{
    private sealed record InspectorElementHome(FrameworkElement Element, Panel HomePanel, int HomeIndex);

    private readonly List<InspectorElementHome> inspectorElementHomes = [];
    private readonly Dictionary<FrameworkElement, InspectorElementHome> inspectorElementHomeMap = new(ReferenceEqualityComparer.Instance);
    private readonly Dictionary<EditorAdjustmentTool, Border> multiToolHosts = [];
    private readonly Dictionary<EditorAdjustmentTool, ParameterRow> inlineScalarRows = [];
    private readonly Dictionary<PhotoEffectTool, (Border Surface, PhotoEffectsPanel Editor)> secondaryPhotoEffectsSurfaces = [];
    private StackPanel? exposureInlineStack;
    private WrapPanel? autoExposureInlineWrap;
    private StackPanel? sharpeningInlineStack;
    private bool wasSharpenFineModified;
    private EditorAdjustmentTool? activeDraggingScalarTool;

    private static bool IsScalarParameterTool(EditorAdjustmentTool tool) =>
        EditorToolModeRules.ModeFor(tool) == EditorToolMode.Parameter &&
        tool is not (EditorAdjustmentTool.Strength or EditorAdjustmentTool.ToneCurve);

    private void CaptureInspectorElementHomes()
    {
        inspectorElementHomes.Clear();
        inspectorElementHomeMap.Clear();
        foreach (var element in new FrameworkElement[]
        {
            LookStrengthRow,
            HdrLookPanel,
            SharpenV2Panel,
            AutoExposureButton,
            FilmPanel,
            MasterRecipePanel,
            DenoiseSurface,
            HslSurface,
            GradingSurface,
            PointColorSurface,
            SelectiveColorSurface,
            BwMixerSurface,
            CalibrationSurface,
            CurveSurface,
            WhiteBalanceSurface,
            PhotoEffectsSurface
        })
        {
            if (element.Parent is Panel homePanel)
            {
                var home = new InspectorElementHome(element, homePanel, homePanel.Children.IndexOf(element));
                inspectorElementHomes.Add(home);
                inspectorElementHomeMap[element] = home;
            }
        }
        inspectorElementHomes.Sort(static (a, b) => a.HomeIndex.CompareTo(b.HomeIndex));
    }

    private (EditorAdjustmentTool Tool, FrameworkElement Surface)[] UniqueMultiSurfaceMap() =>
    [
        (EditorAdjustmentTool.Film, FilmPanel),
        (EditorAdjustmentTool.MasterRecipe, MasterRecipePanel),
        (EditorAdjustmentTool.Denoise, DenoiseSurface),
        (EditorAdjustmentTool.Hsl, HslSurface),
        (EditorAdjustmentTool.ColorGrading, GradingSurface),
        (EditorAdjustmentTool.PointColor, PointColorSurface),
        (EditorAdjustmentTool.SelectiveColor, SelectiveColorSurface),
        (EditorAdjustmentTool.BwMixer, BwMixerSurface),
        (EditorAdjustmentTool.CameraCalibration, CalibrationSurface),
        (EditorAdjustmentTool.ToneCurve, CurveSurface),
        (EditorAdjustmentTool.WhiteBalance, WhiteBalanceSurface),
        (EditorAdjustmentTool.Vignette, PhotoEffectsSurface)
    ];

    private void RestoreElementToHome(FrameworkElement element, bool collapse = false)
    {
        if (collapse) element.Visibility = Visibility.Collapsed;
        if (!inspectorElementHomeMap.TryGetValue(element, out var home)) return;
        if (ReferenceEquals(element.Parent, home.HomePanel)) return;
        ToolPaletteBuilder.DetachFromParent(element);
        var targetIndex = Math.Clamp(home.HomeIndex, 0, home.HomePanel.Children.Count);
        home.HomePanel.Children.Insert(targetIndex, element);
    }

    private void RestoreExclusiveInspectorLayout()
    {
        autoExposureInlineWrap?.Children.Clear();
        exposureInlineStack?.Children.Clear();
        sharpeningInlineStack?.Children.Clear();
        foreach (var host in multiToolHosts.Values)
        {
            host.Child = null;
            host.Visibility = Visibility.Collapsed;
        }
        foreach (var home in inspectorElementHomes)
            RestoreElementToHome(home.Element);
        foreach (var (surface, _) in secondaryPhotoEffectsSurfaces.Values)
        {
            ToolPaletteBuilder.DetachFromParent(surface);
            surface.Visibility = Visibility.Collapsed;
        }
        ToolBody.Visibility = Visibility.Visible;
    }

    private void RestoreUnusedMultiSurfaces()
    {
        var hdrEditing = documentController.Settings.IsHDREditing;
        if (!inspectorController.IsGroupExpanded(EditorAdjustmentGroup.Looks) || hdrEditing)
            RestoreElementToHome(LookStrengthRow, collapse: true);
        if (!inspectorController.IsGroupExpanded(EditorAdjustmentGroup.Looks) || !hdrEditing)
            RestoreElementToHome(HdrLookPanel, collapse: true);
        if (!inspectorController.IsGroupExpanded(EditorAdjustmentGroup.Light))
            RestoreElementToHome(AutoExposureButton, collapse: true);
        if (!inspectorController.IsToolExpanded(EditorAdjustmentTool.Sharpening) || hdrEditing)
            RestoreElementToHome(SharpenV2Panel, collapse: true);
        foreach (var (tool, surface) in UniqueMultiSurfaceMap())
        {
            if (!inspectorController.IsToolExpanded(tool))
                RestoreElementToHome(surface, collapse: true);
        }
        foreach (var (effectTool, pair) in secondaryPhotoEffectsSurfaces)
        {
            if (!inspectorController.IsToolExpanded(effectTool.ToAdjustmentTool()))
            {
                ToolPaletteBuilder.DetachFromParent(pair.Surface);
                pair.Surface.Visibility = Visibility.Collapsed;
            }
        }
        foreach (var (tool, host) in multiToolHosts)
        {
            var keepOpen = InspectorExpansionRules.IsInlineSingleParameter(tool)
                ? inspectorController.IsGroupExpanded(EditorAdjustmentRules.GroupFor(tool))
                : inspectorController.IsToolExpanded(tool);
            if (!keepOpen)
                host.Visibility = Visibility.Collapsed;
        }
    }

    private ParameterRow EnsureInlineScalarRow(EditorAdjustmentTool tool)
    {
        if (inlineScalarRows.TryGetValue(tool, out var existing))
            return existing;
        var row = new ParameterRow
        {
            SourceIdentity = (documentController.File, documentController.OpenRevision)
        };
        AutomationProperties.SetAutomationId(row, "inspector.inline." + tool);
        row.Changed += (value, dragging) => ApplyScalarToolValue(tool, value, dragging);
        row.InvalidInput += () => SetStatus(() => Loc.Text("请输入有效数字"), true);
        var resetMenu = new ContextMenu();
        var resetItem = new MenuItem();
        resetItem.Click += (_, _) => RequestReset(new(EditorResetKind.Tool, Tool: tool));
        resetMenu.Items.Add(resetItem);
        resetMenu.Opened += (_, _) =>
        {
            var title = Loc.Text(EditorAdjustmentRules.Title(tool));
            resetItem.Header = Loc.Format("重置{0}", title);
            resetItem.IsEnabled = documentController.File != null && !documentController.Exporting &&
                WorkspaceEdit() is { } saved && EditorAdjustmentRules.IsModified(new(EditorResetKind.Tool, Tool: tool), saved);
        };
        row.ContextMenu = resetMenu;
        inlineScalarRows[tool] = row;
        return row;
    }

    private (Border Surface, PhotoEffectsPanel Editor) EnsureSecondaryPhotoEffectsSurface(PhotoEffectTool effectTool)
    {
        if (secondaryPhotoEffectsSurfaces.TryGetValue(effectTool, out var existing))
            return existing;
        var adjTool = effectTool.ToAdjustmentTool();
        var editor = new PhotoEffectsPanel();
        editor.Changed += (value, dragging) => ApplyPhotoEffectsEdit(value, dragging, adjTool);
        editor.FilmOpticsChanged += (optics, dragging) => ApplyFilmOpticsEdit(optics, dragging, adjTool);
        editor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: adjTool));
        var rowSource = (documentController.File, documentController.OpenRevision);
        foreach (var row in ParameterRows(editor)) row.SourceIdentity = rowSource;
        var surface = new Border { Child = editor, Visibility = Visibility.Collapsed };
        var pair = (surface, editor);
        secondaryPhotoEffectsSurfaces[effectTool] = pair;
        return pair;
    }

    private Border ResolveMultiToolHost(EditorAdjustmentTool tool)
    {
        if (!multiToolHosts.TryGetValue(tool, out var host))
        {
            var inlineSingle = InspectorExpansionRules.IsInlineSingleParameter(tool);
            host = new Border
            {
                Margin = inlineSingle ? new Thickness(2, 2, 2, 4) : new Thickness(6, 2, 2, 6),
                Padding = inlineSingle ? new Thickness(4, 2, 4, 2) : new Thickness(6, 3, 2, 4),
                BorderThickness = inlineSingle ? new Thickness(0) : new Thickness(2, 0, 0, 0)
            };
            if (!inlineSingle)
                host.SetResourceReference(Border.BorderBrushProperty, "Outline");
            AutomationProperties.SetAutomationId(host, "editor.toolHost." + tool);
            multiToolHosts[tool] = host;
        }

        UIElement content;
        if (tool == EditorAdjustmentTool.Exposure)
        {
            exposureInlineStack ??= new StackPanel();
            autoExposureInlineWrap ??= new WrapPanel { HorizontalAlignment = HorizontalAlignment.Center, Margin = new Thickness(0, 2, 0, 0) };
            var row = EnsureInlineScalarRow(EditorAdjustmentTool.Exposure);
            AutoExposureButton.Visibility = Visibility.Visible;
            ToolPaletteBuilder.ReconcilePanelChildren(autoExposureInlineWrap, [AutoExposureButton]);
            ToolPaletteBuilder.ReconcilePanelChildren(exposureInlineStack, [row, autoExposureInlineWrap]);
            content = exposureInlineStack;
        }
        else if (tool == EditorAdjustmentTool.Sharpening)
        {
            sharpeningInlineStack ??= new StackPanel();
            var row = EnsureInlineScalarRow(EditorAdjustmentTool.Sharpening);
            if (!documentController.Settings.IsHDREditing)
            {
                SharpenV2Panel.Visibility = Visibility.Visible;
                ToolPaletteBuilder.ReconcilePanelChildren(sharpeningInlineStack, [row, SharpenV2Panel]);
            }
            else
            {
                RestoreElementToHome(SharpenV2Panel, collapse: true);
                ToolPaletteBuilder.ReconcilePanelChildren(sharpeningInlineStack, [row]);
            }
            content = sharpeningInlineStack;
        }
        else if (IsScalarParameterTool(tool))
        {
            content = EnsureInlineScalarRow(tool);
        }
        else if (tool is EditorAdjustmentTool.Grain or EditorAdjustmentTool.Halation or EditorAdjustmentTool.Bloom)
        {
            var (surface, _) = EnsureSecondaryPhotoEffectsSurface(PhotoEffectToolExtensions.ToPhotoEffectTool(tool));
            surface.Visibility = Visibility.Visible;
            content = surface;
        }
        else
        {
            var surface = tool switch
            {
                EditorAdjustmentTool.Film => (FrameworkElement)FilmPanel,
                EditorAdjustmentTool.MasterRecipe => MasterRecipePanel,
                EditorAdjustmentTool.Denoise => DenoiseSurface,
                EditorAdjustmentTool.Hsl => HslSurface,
                EditorAdjustmentTool.ColorGrading => GradingSurface,
                EditorAdjustmentTool.PointColor => PointColorSurface,
                EditorAdjustmentTool.SelectiveColor => SelectiveColorSurface,
                EditorAdjustmentTool.BwMixer => BwMixerSurface,
                EditorAdjustmentTool.CameraCalibration => CalibrationSurface,
                EditorAdjustmentTool.ToneCurve => CurveSurface,
                EditorAdjustmentTool.WhiteBalance => WhiteBalanceSurface,
                EditorAdjustmentTool.Vignette => PhotoEffectsSurface,
                _ => throw new ArgumentOutOfRangeException(nameof(tool))
            };
            surface.Visibility = Visibility.Visible;
            if (tool == EditorAdjustmentTool.Denoise) DenoiseEditor.Visibility = Visibility.Visible;
            content = surface;
        }

        if (!ReferenceEquals(host.Child, content))
        {
            if (content is FrameworkElement fe) ToolPaletteBuilder.DetachFromParent(fe);
            host.Child = content;
        }
        return host;
    }

    private void PromoteActiveToolForEdit(EditorAdjustmentTool tool)
    {
        if (!inspectorController.IsMultiExpandActive || inspectorController.CurrentTool == tool) return;
        inspectorController.ApplyToolSelection(tool);
        inspectorController.ExpandedGroup = EditorAdjustmentRules.GroupFor(tool);
    }

    private void ApplyScalarToolValue(EditorAdjustmentTool tool, double value, bool dragging)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
        activeDraggingScalarTool = dragging ? tool : null;
        PromoteActiveToolForEdit(tool);
        documentController.Interacting = dragging;
        if (EditorAdjustmentRules.HdrRenditionParameterFor(tool) is { } rendition)
            documentController.Settings.SetHDRRendition(rendition, value);
        else if (EditorAdjustmentRules.AtmosphereParameterFor(tool) is { } atmosphere)
            documentController.Settings.SetAtmosphere(atmosphere, value);
        else if (EditorAdjustmentRules.ToneParameterFor(tool) is { } tone)
            documentController.Settings.SetTone(tone, value);
        else
        {
            var parameter = EditorAdjustmentRules.ParameterFor(tool);
            if (parameter == Parameter.Sharpening && !documentController.Settings.IsHDREditing)
                documentController.Settings.ApplySharpenV2Edit(amount: ParameterSpec.All[(int)Parameter.Sharpening].ToCanonical(value));
            else
                documentController.Settings.Set(parameter, ParameterSpec.All[(int)parameter].ToCanonical(value));
        }
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private void RefreshScalarRow(
        ParameterRow row,
        EditorAdjustmentTool tool,
        Adjustments settings,
        string? file,
        bool exporting,
        bool hdrEditing)
    {
        var hdrRenditionParameter = EditorAdjustmentRules.HdrRenditionParameterFor(tool);
        var toneParameter = EditorAdjustmentRules.ToneParameterFor(tool);
        var atmosphereParameter = EditorAdjustmentRules.AtmosphereParameterFor(tool);
        var hdrRenditionSpec = hdrRenditionParameter is { } rp ? HDRRenditionSpec.For(rp) : null;
        var toneSpec = toneParameter is { } tp ? ToneControlSpec.For(tp) : null;
        var atmosphereSpec = atmosphereParameter is { } ap ? AtmosphereSpec.For(ap) : null;
        var extensionControl = toneSpec != null || atmosphereSpec != null;
        var parameter = hdrRenditionSpec == null && !extensionControl
            ? EditorAdjustmentRules.ParameterFor(tool)
            : Parameter.Exposure;
        var spec = ParameterSpec.All[(int)parameter];
        var hdrParameter = hdrRenditionSpec != null || atmosphereSpec is { Id: not AtmosphereParameter.Texture } ||
            (toneSpec != null ? HDRSettings.Supports(toneSpec.Id) : HDRSettings.Supports(parameter));
        var title = atmosphereSpec?.Title ?? toneSpec?.Title ?? spec.Title;
        var unit = extensionControl ? "%" : spec.Unit;
        var value = atmosphereSpec != null ? settings.EditingAtmosphereValue(atmosphereSpec.Id)
            : toneSpec != null ? settings.EditingToneValue(toneSpec.Id) : spec.ToDisplay(settings[parameter]);
        var inputRange = extensionControl ? new NumericRange(-100, 100) : NumericRange.For(spec);
        if (hdrEditing && !extensionControl && hdrRenditionSpec == null && parameter == Parameter.Exposure)
            inputRange = inputRange with { Min = -4, Max = 4 };
        if (hdrRenditionSpec != null)
        {
            title = hdrRenditionSpec.Title;
            unit = hdrRenditionSpec.Unit;
            value = settings.EditingHDRRenditionValue(hdrRenditionSpec.Id);
            inputRange = new NumericRange(hdrRenditionSpec.Min, hdrRenditionSpec.Max, hdrRenditionSpec.Grid);
        }
        var canAdjust = file != null && !exporting &&
            (!hdrEditing || hdrParameter) &&
            (hdrRenditionSpec != null || extensionControl ||
             (parameter != Parameter.Strength || documentController.Lut != null || settings.HasLook) &&
             (parameter is not (Parameter.Temperature or Parameter.Tint) || settings.AsShot != null));
        row.Refresh(
            Loc.Text(title),
            inputRange,
            value,
            hdrRenditionSpec != null ? 0 : extensionControl ? 0 : spec.ToDisplay(settings.Default(parameter)),
            unit,
            enabled: canAdjust,
            inputScope: (object?)hdrRenditionParameter ?? (object?)atmosphereParameter ?? (object?)toneParameter ?? parameter);
    }

    private void ApplyPhotoEffectsEdit(PhotoEffectsSettings value, bool dragging, EditorAdjustmentTool sourceTool)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
        PromoteActiveToolForEdit(sourceTool);
        documentController.Settings.EditingEffects = value;
        documentController.Interacting = dragging;
        RefreshControls();
        MarkEdited();
        Schedule();
    }

    private void ApplyFilmOpticsEdit(FilmOpticsSettings value, bool dragging, EditorAdjustmentTool sourceTool)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active ||
            documentController.Settings.IsHDREditing) return;
        PromoteActiveToolForEdit(sourceTool);
        documentController.Settings.FilmOptics = value;
        documentController.Interacting = dragging;
        RefreshControls();
        MarkEdited();
        Schedule();
    }

    internal static bool HasNonDefaultSharpenFineAdjustments(SharpenV2Settings v2) =>
        v2.Radius != 1.0 || v2.Detail != 25.0 || v2.Masking != 0.0;

    private void SharpenFineExpanderCollapsed(object sender, RoutedEventArgs e) =>
        ClearSharpenMaskPreview(refresh: true);

    private void InspectorExpansionModeClicked(object sender, RoutedEventArgs e)
    {
        var menu = new ContextMenu();
        foreach (var mode in new[]
        {
            InspectorExpansionMode.Exclusive,
            InspectorExpansionMode.GroupExclusive,
            InspectorExpansionMode.MultiByType
        })
        {
            var item = new MenuItem
            {
                Header = Loc.Text(InspectorExpansionRules.TitleKey(mode)),
                IsCheckable = true,
                IsChecked = inspectorController.ExpansionMode == mode
            };
            AutomationProperties.SetAutomationId(item, "inspector.expansionMode." + InspectorExpansionRules.Serialize(mode));
            var targetMode = mode;
            item.Click += (_, _) => SetInspectorExpansionMode(targetMode);
            menu.Items.Add(item);
        }
        InspectorExpansionModeButton.ContextMenu = menu;
        menu.PlacementTarget = InspectorExpansionModeButton;
        menu.Placement = System.Windows.Controls.Primitives.PlacementMode.Bottom;
        menu.IsOpen = true;
    }

    private void SwitchToNeutralLookClicked(object sender, RoutedEventArgs e) =>
        _ = SwitchToNeutralLook();

    internal bool SwitchToNeutralLook()
    {
        if (documentController.File == null || documentController.Exporting || documentController.Closing ||
            inspectorController.PendingAllReset != null || documentController.Settings.IsHDREditing)
            return false;
        if (canvasController.Transform.Active && !ResolveTransformDraft())
            return false;
        CancelParameterInputs();
        CancelEditGesture();
        if (documentController.Settings.MasterRecipeID != null)
        {
            try { documentController.Settings.ClearMasterRecipe(PhotoInput.IsRaw(documentController.File)); }
            catch
            {
                documentController.Settings = Adjustments.FromSnapshot(
                    documentController.Settings.Capture() with { MasterRecipeID = null, MasterRecipeSettingsVersion = 3 });
            }
        }
        documentController.Lut = null;
        previewController.ClearLookDegraded();
        documentController.UsageAnalytics.Record(new FilmSelectedEvent(FilmKind.None));
        MarkEdited();
        RefreshControls();
        Schedule();
        return true;
    }

    internal string GetToolSummaryText(EditorAdjustmentTool tool) =>
        toolPaletteBuilder.GetToolSummaryText(tool);

    private void SetInspectorExpansionMode(InspectorExpansionMode mode, bool persist = true)
    {
        if (persist)
            workspaceController.InspectorPreferenceStore.SaveMode(mode);
        if (inspectorController.ExpansionMode == mode)
            return;
        var hdrEditing = documentController.Settings.IsHDREditing;
        inspectorController.SetExpansionMode(mode, hdrEditing);
        SyncCanvasProbesWithExpandedTools();
        if (!inspectorController.IsToolExpanded(EditorAdjustmentTool.Sharpening))
            ClearSharpenMaskPreview(refresh: true);
        if (!inspectorController.IsMultiExpandActive)
        {
            RestoreExclusiveInspectorLayout();
            toolPaletteBuilder.RestoreExclusiveToolsOrder(Tools, PerspectiveCategory);
        }
        if (documentController.Ready)
            RefreshControls();
    }

    private void AboutClicked(object sender, RoutedEventArgs e)
    {
        if (workspaceController.AboutWindow == null)
        {
            var window = new AboutWindow(
                workspaceController.DesktopUpdates.CurrentVersion,
                documentController.UsageAnalytics,
                () => Dispatcher.BeginInvoke(OpenSettings))
            { Owner = this };
            workspaceController.AboutWindow = window;
            window.Closed += (_, _) => workspaceController.AboutWindow = null;
            window.Show();
        }
        else
        {
            workspaceController.AboutWindow.Activate();
        }
    }

    private void BuildTools()
    {
        RestoreExclusiveInspectorLayout();
        multiToolHosts.Clear();
        toolPaletteBuilder.BuildTools(
            Tools, Groups, ToolBody,
            FilmCategory, FilmCategoryRing,
            MasterRecipeCategory, MasterRecipeCategoryRing,
            HslCategory, HslCategoryRing,
            WhiteBalanceCategory, WhiteBalanceCategoryRing,
            DenoiseCategory, DenoiseCategoryRing,
            GradingCategory, GradingCategoryRing,
            PointColorCategory, PointColorCategoryRing,
            SelectiveColorCategory, SelectiveColorCategoryRing,
            BwMixerCategory, BwMixerCategoryRing,
            CalibrationCategory, CalibrationCategoryRing,
            GeometryCategory, GeometryCategoryRing,
            PerspectiveCategory,
            LensCategory, LensCategoryRing,
            LocalMaskToolButton,
            SpotHealToolButton,
            ToolsScroller,
            inspectorController,
            FindResource,
            SelectTool,
            SelectGroup,
            SelectLocalCategory,
            PreserveQuickPresetInputs,
            () => { if (inspectorController.QuickPresetsVisible) CloseQuickPresets(); else ShowQuickPresets(); },
            () => RefreshQuickPresets(true));
    }

    private void FilmCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.Film);
    private void DenoiseCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.Denoise);
    private void GradingCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.ColorGrading);
    private void HslCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.Hsl);
    private void PointColorCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.PointColor);
    private void SelectiveColorCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.SelectiveColor);
    private void BwMixerCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.BwMixer);
    private void CalibrationCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.CameraCalibration);
    private void WhiteBalanceCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.WhiteBalance);
    private void LensCategoryClicked(object sender, RoutedEventArgs e) => SelectTool(EditorAdjustmentTool.Lens);
    private void GeometryCategoryClicked(object sender, RoutedEventArgs e) { SelectTool(EditorAdjustmentTool.Geometry); if (inspectorController.ToolMode == EditorToolMode.Geometry) { GeometryEditor.ShowPerspective = false; RefreshControls(); } }
    private void PerspectiveCategoryClicked(object sender, RoutedEventArgs e) { SelectTool(EditorAdjustmentTool.Geometry); if (inspectorController.ToolMode == EditorToolMode.Geometry) { GeometryEditor.ShowPerspective = true; RefreshControls(); } }
    private void ProcessingSettingsClicked(object sender, RoutedEventArgs e)
    {
        ProcessingPopup.IsOpen = !ProcessingPopup.IsOpen;
        if (ProcessingPopup.IsOpen)
        {
            RefreshCameraInputProfileCatalogAsync(force: false);
        }
    }

    private void InspectorLookClicked(object sender, RoutedEventArgs e)
    {
        var hdrEditing = documentController.Settings.IsHDREditing;
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null) return;
        if (InspectorExpansionRules.AllowsToolCoExpansion(inspectorController.ExpansionMode))
        {
            if (inspectorController.QuickPresetsVisible || !inspectorController.IsGroupExpanded(EditorAdjustmentGroup.Looks) ||
                inspectorController.IsModalMode || canvasController.Transform.Active)
                SelectGroup(EditorAdjustmentGroup.Looks);
            ToolsScroller.ScrollToHome();
            return;
        }
        if (hdrEditing)
        {
            if (!inspectorController.QuickPresetsVisible)
                SelectGroup(EditorAdjustmentGroup.Looks);
            ToolsScroller.ScrollToHome();
            return;
        }
        if (inspectorController.ExpandedGroup != EditorAdjustmentGroup.Looks || inspectorController.QuickPresetsVisible ||
            inspectorController.IsLocalCategoryActive)
            SelectGroup(EditorAdjustmentGroup.Looks);
        else if (inspectorController.ToolMode != EditorToolMode.Film)
            SelectTool(EditorAdjustmentTool.Film);
        ToolsScroller.ScrollToHome();
    }

    private void SelectGroup(EditorAdjustmentGroup group)
    {
        var hdrEditing = documentController.Settings.IsHDREditing;
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null ||
            !EditorAdjustmentRules.IsGroupVisible(group, hdrEditing)) return;
        var wasQuick = inspectorController.QuickPresetsVisible;
        if (inspectorController.ExpansionMode == InspectorExpansionMode.Exclusive &&
            group == EditorAdjustmentGroup.Looks && hdrEditing && !wasQuick) { ShowQuickPresets(); return; }

        if (InspectorExpansionRules.AllowsToolCoExpansion(inspectorController.ExpansionMode))
        {
            var wasLocal = inspectorController.IsLocalCategoryActive;
            var wasTransform = canvasController.Transform.Active ||
                inspectorController.ToolMode is EditorToolMode.Geometry or EditorToolMode.Lens;
            if (!InspectorExpansionRules.IsCoExpandable(group))
            {
                if (wasLocal)
                    inspectorController.LocalGroupExpanded = false;
                if (wasTransform)
                {
                    CancelAllCanvasProbes();
                    CancelParameterInputs();
                    if (!ResolveTransformDraft()) return;
                    if (inspectorController.ToolMode is EditorToolMode.Geometry or EditorToolMode.Lens)
                        inspectorController.EndTransformToolState(hdrEditing);
                    RefreshControls();
                    return;
                }
                SelectToolCore(EditorAdjustmentRules.DefaultTool(group), toggleInMulti: false);
                return;
            }

            if (wasQuick)
            {
                inspectorController.LocalGroupExpanded = false;
                if (group == EditorAdjustmentGroup.Looks)
                {
                    CloseQuickPresets(restoreSuspended: true, refresh: true);
                    return;
                }
                CancelAllCanvasProbes();
                CancelParameterInputs();
                CloseQuickPresets(restoreSuspended: false, refresh: false);
                inspectorController.RestoreFromModalAndEnsureGroup(group, hdrEditing);
                workspaceController.SuspendedTransform = null;
                SyncCanvasProbesWithExpandedTools();
                RefreshControls();
                return;
            }

            if (wasLocal)
            {
                CancelAllCanvasProbes();
                CancelParameterInputs();
                CancelEditGesture();
                inspectorController.LocalGroupExpanded = false;
                inspectorController.RestoreFromModalAndEnsureGroup(group, hdrEditing);
                workspaceController.SuspendedTransform = null;
                SyncCanvasProbesWithExpandedTools();
                RefreshControls();
                return;
            }

            if (wasTransform)
            {
                CancelAllCanvasProbes();
                CancelParameterInputs();
                if (!ResolveTransformDraft()) return;
                if (inspectorController.ToolMode is EditorToolMode.Geometry or EditorToolMode.Lens)
                    inspectorController.EndTransformToolState(hdrEditing);
                inspectorController.EnsureGroupExpandedMulti(group, hdrEditing);
                workspaceController.SuspendedTransform = null;
                SyncCanvasProbesWithExpandedTools();
                RefreshControls();
                return;
            }

            CancelParameterInputs(cancelProbeInputs: false);
            inspectorController.ToggleGroupMulti(group, hdrEditing);
            workspaceController.SuspendedTransform = null;
            SyncCanvasProbesWithExpandedTools();
            RefreshControls();
            return;
        }

        var wasExclusiveLocal = inspectorController.IsLocalCategoryActive;
        if (wasQuick) CloseQuickPresets();
        if (wasExclusiveLocal)
        {
            CancelAllCanvasProbes();
            CancelParameterInputs();
            CancelEditGesture();
            inspectorController.LocalGroupExpanded = false;
            SelectTool(EditorAdjustmentRules.DefaultTool(group));
            return;
        }
        if ((inspectorController.ExpandedGroup == group && !wasQuick) || (wasQuick && group == EditorAdjustmentGroup.Looks))
        {
            CancelAllCanvasProbes();
            CancelParameterInputs();
            if (!ResolveTransformDraft()) return;
            inspectorController.ExpandedGroup = null;
            RefreshWorkspaceNavigation();
            return;
        }
        SelectTool(EditorAdjustmentRules.DefaultTool(group));
    }

    private void SelectTool(EditorAdjustmentTool tool) => SelectToolCore(tool, toggleInMulti: true);

    private void SelectToolCore(EditorAdjustmentTool tool, bool toggleInMulti)
    {
        var hdrEditing = documentController.Settings.IsHDREditing;
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null) return;
        tool = EditorAdjustmentRules.NormalizeTool(tool, hdrEditing);

        if (InspectorExpansionRules.AllowsToolCoExpansion(inspectorController.ExpansionMode))
        {
            if (tool is EditorAdjustmentTool.Geometry or EditorAdjustmentTool.Lens)
            {
                inspectorController.LocalGroupExpanded = false;
                var closedQuick = inspectorController.QuickPresetsVisible;
                if (closedQuick) CloseQuickPresets(restoreSuspended: false, refresh: false);
                CancelAllCanvasProbes();
                CancelParameterInputs();
                var targetTransform = tool == EditorAdjustmentTool.Geometry ? TransformTool.Geometry : TransformTool.Lens;
                var alreadyActive = canvasController.Transform.Active && canvasController.Transform.Tool == targetTransform;
                BeginTransform(targetTransform);
                if (!canvasController.Transform.Active || canvasController.Transform.Tool != targetTransform)
                {
                    if (closedQuick && !canvasController.Transform.Active)
                    {
                        inspectorController.RestoreFromModalAndApply(hdrEditing);
                        RefreshControls();
                    }
                    return;
                }
                if (!alreadyActive && inspectorController.ExpandedGroup == EditorAdjustmentGroup.Geometry) return;
                inspectorController.ExpandedGroup = EditorAdjustmentGroup.Geometry;
                workspaceController.SuspendedTransform = null;
                RefreshControls();
                return;
            }

            if (inspectorController.QuickPresetsVisible)
            {
                inspectorController.LocalGroupExpanded = false;
                CancelAllCanvasProbes();
                CancelParameterInputs();
                CloseQuickPresets(restoreSuspended: false, refresh: false);
                inspectorController.RestoreFromModalAndEnsureTool(tool, hdrEditing);
            }
            else if (inspectorController.IsLocalCategoryActive)
            {
                CancelAllCanvasProbes();
                CancelParameterInputs();
                CancelEditGesture();
                inspectorController.LocalGroupExpanded = false;
                inspectorController.RestoreFromModalAndEnsureTool(tool, hdrEditing);
            }
            else if (canvasController.Transform.Active ||
                     inspectorController.ToolMode is EditorToolMode.Geometry or EditorToolMode.Lens)
            {
                CancelAllCanvasProbes();
                CancelParameterInputs();
                if (!ResolveTransformDraft()) return;
                if (inspectorController.ToolMode is EditorToolMode.Geometry or EditorToolMode.Lens)
                    inspectorController.EndTransformToolState(hdrEditing);
                inspectorController.EnsureToolExpandedMulti(tool, hdrEditing);
            }
            else
            {
                CancelParameterInputs(cancelProbeInputs: false);
                if (toggleInMulti)
                    inspectorController.ToggleToolMulti(tool, hdrEditing);
                else
                    inspectorController.EnsureToolExpandedMulti(tool, hdrEditing);
            }

            SyncCanvasProbesWithExpandedTools();
            workspaceController.SuspendedTransform = null;
            RefreshControls();
            return;
        }

        inspectorController.LocalGroupExpanded = false;
        if (inspectorController.QuickPresetsVisible) CloseQuickPresets();
        DeactivateCanvasProbeForTool(tool);
        CancelParameterInputs();
        if (tool is EditorAdjustmentTool.Geometry or EditorAdjustmentTool.Lens)
        {
            var targetTransform = tool == EditorAdjustmentTool.Geometry ? TransformTool.Geometry : TransformTool.Lens;
            var alreadyActive = canvasController.Transform.Active && canvasController.Transform.Tool == targetTransform;
            BeginTransform(targetTransform);
            if (!canvasController.Transform.Active || canvasController.Transform.Tool != targetTransform) return;
            if (!alreadyActive && inspectorController.ExpandedGroup == EditorAdjustmentGroup.Geometry) return;
        }
        else
        {
            if (!ResolveTransformDraft()) return;
            inspectorController.ApplyToolSelection(tool);
        }
        inspectorController.ExpandedGroup = EditorAdjustmentRules.GroupFor(tool);
        workspaceController.SuspendedTransform = null;
        RefreshControls();
    }

    private static IEnumerable<ParameterRow> ParameterRows(DependencyObject root)
    {
        if (root is ParameterRow row) { yield return row; yield break; }
        foreach (var child in LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>())
            foreach (var nested in ParameterRows(child)) yield return nested;
    }

    private void CancelParameterInputs() => CancelParameterInputs(cancelProbeInputs: true);

    private void CancelParameterInputs(bool cancelProbeInputs)
    {
        if (cancelProbeInputs)
        {
            CancelCanvasProbeInputs();
        }
        else if (canvasController.CanvasProbes.IsHslTarget &&
                 (canvasController.HslTarget.Waiting || canvasController.HslTarget.Dragging || canvasController.HslHistoryActive))
        {
            CancelHslTarget();
        }
        else if (canvasController.CanvasProbes.IsCurveTarget &&
                 (canvasController.CurveTarget.Waiting || canvasController.CurveTarget.Dragging || canvasController.CurveHistoryActive))
        {
            CancelCurveTarget();
        }
        GradingEditor.CancelInputs();
        PointColorEditor.CancelInputs();
        SelectiveColorEditor.CancelInputs();
        BwMixerEditor.CancelInputs();
        CalibrationEditor.CancelInputs();
        CurveEditor.CancelInputs();
        var draftRows = canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry
            ? ParameterRows(GeometryEditor).ToHashSet()
            : [];
        foreach (var row in ParameterRows(AdjustmentPanel))
            if (!draftRows.Contains(row)) row.CancelInput();
        foreach (var (_, editor) in secondaryPhotoEffectsSurfaces.Values)
        {
            foreach (var row in ParameterRows(editor))
                row.CancelInput();
        }
    }

    private void ParameterNavigationPressed(object sender, MouseButtonEventArgs e)
    {
        if (ReferenceEquals(sender, Tools))
        {
            var header = FindParent<Button>(e.OriginalSource as DependencyObject);
            if (header?.Parent != Tools || header == toolPaletteBuilder.PresetLibraryButton) return;
        }
        if (ReferenceEquals(sender, MainMenu) && IsUpdateMenuNavigation(e.OriginalSource as DependencyObject))
        {
            PreserveUpdateNavigation();
            return;
        }
        var preserveCoExpandedProbe = inspectorController.IsMultiExpandActive &&
            (ReferenceEquals(sender, Groups) || ReferenceEquals(sender, Tools));
        CancelParameterInputs(cancelProbeInputs: !preserveCoExpandedProbe);
    }

    private SavedEdit? WorkspaceEdit() =>
        inspectorController.WorkspaceEdit(
            documentController.File,
            CurrentViewSource,
            documentController.Settings,
            CurrentLookIdentity(),
            canvasController.Transform.Active,
            canvasController.Transform.Geometry,
            canvasController.Transform.Lens);

    private void RefreshWorkspaceNavigation(bool dragFastPath = false) =>
        toolPaletteBuilder.RefreshWorkspaceNavigation(
            WorkspaceEdit(),
            dragFastPath,
            documentController.File != null,
            documentController.Exporting,
            documentController.Closing,
            documentController.Settings.IsHDREditing,
            workspaceController.AiJob.State.IsRunning,
            LensEditor.IsEnabled,
            inspectorController,
            Tools,
            ToolBody,
            ToolsScroller,
            FilmCategory,
            LensCategory,
            PerspectiveCategory,
            LookStrengthRow,
            QuickPresetContainer,
            HdrLookPanel,
            QuickPresetSurface,
            [
                ParameterPanel, FilmPanel, MasterRecipePanel, DenoiseSurface, LensSurface, GeometrySurface,
                HslSurface, GradingSurface, PointColorSurface, SelectiveColorSurface, BwMixerSurface,
                CalibrationSurface, CurveSurface, WhiteBalanceSurface, PhotoEffectsSurface, MaskSurface, SpotHealSurface, DraftActions
            ],
            ResolveMultiToolHost,
            RestoreExclusiveInspectorLayout,
            RestoreUnusedMultiSurfaces,
            documentController.Settings,
            documentController.Lut);

    private void BuildFilms() =>
        toolPaletteBuilder.BuildFilms(
            FilmStrip,
            UnreadableLooksPanel,
            LookEmpty,
            LookImport,
            LookEmptyAction,
            LookSearchClear,
            inspectorController,
            FindResource,
            documentController.File != null,
            documentController.Exporting,
            canvasController.Transform.Active,
            ResolveTransformDraft,
            () => documentController.File == null || PhotoInput.IsRaw(documentController.File),
            s => s.ClearMasterRecipe(documentController.File == null || PhotoInput.IsRaw(documentController.File)),
            film =>
            {
                if (documentController.Exporting || !ResolveTransformDraft() ||
                    (documentController.Settings.MasterRecipeID == null && documentController.Lut == film.Path)) return;
                try { documentController.Settings.ClearMasterRecipe(documentController.File == null || PhotoInput.IsRaw(documentController.File)); }
                catch (Exception error) { Report(error); return; }
                documentController.Lut = film.Path;
                documentController.UsageAnalytics.Record(new FilmSelectedEvent(
                    film.Path == null ? FilmKind.None : InspectorToolController.IsBuiltInLook(film.Path) ? FilmKind.BuiltIn : FilmKind.Custom));
                MarkEdited();
                RefreshControls();
                Schedule();
            },
            RenameImportedLook,
            RemoveUnreadableLook);

    private void RefreshControls()
    {
        RefreshHDRControls();
        if (!documentController.Ready) return;
        documentController.Syncing = true;
        try
        {
            var file = documentController.File;
            var openRevision = documentController.OpenRevision;
            var exporting = documentController.Exporting;
            var takeoverLocked = IsAgentTakeoverLocked;
            var effectiveBlocked = exporting || takeoverLocked;
            var dragFastPath = documentController.Interacting;
            var rowSource = (file, openRevision);
            var sharpenFineModified = !documentController.Settings.IsHDREditing &&
                HasNonDefaultSharpenFineAdjustments(documentController.Settings.SharpenV2);
            if (inspectorController.ParameterRowSourceIdentity != rowSource)
            {
                inspectorController.ParameterRowSourceIdentity = rowSource;
                previewController.HdrLookLoading = false;
                previewController.HdrLookError = null;
                foreach (var row in ParameterRows(AdjustmentPanel)) row.SourceIdentity = rowSource;
                foreach (var row in inlineScalarRows.Values) row.SourceIdentity = rowSource;
                foreach (var (_, editor) in secondaryPhotoEffectsSurfaces.Values)
                {
                    foreach (var row in ParameterRows(editor)) row.SourceIdentity = rowSource;
                }
                wasSharpenFineModified = sharpenFineModified;
                SharpenFineExpander.IsExpanded = sharpenFineModified;
            }
            else if (sharpenFineModified != wasSharpenFineModified)
            {
                wasSharpenFineModified = sharpenFineModified;
                if (sharpenFineModified && !SharpenFineExpander.IsExpanded)
                    SharpenFineExpander.IsExpanded = true;
            }
            var raster = file != null && LibraryEntry.IsRaster(file);
            var hdrEditing = documentController.Settings.IsHDREditing;
            if (!dragFastPath)
            {
                inspectorController.NormalizeExpansion(hdrEditing);
                if (!hdrEditing && inspectorController.SelectedHdrRenditionParameter != null)
                {
                    inspectorController.SelectedHdrRenditionParameter = null;
                    inspectorController.SelectedParameter = Parameter.Exposure;
                }
                SyncCanvasProbesWithExpandedTools();
                if (raster) documentController.Settings = RenderEngine.PrepareInputSettings(file!, documentController.Settings);
            }

            var settings = documentController.Settings;
            var multiActive = inspectorController.IsMultiExpandActive;
            bool ToolSelected(EditorAdjustmentTool tool, bool legacy) =>
                multiActive ? inspectorController.IsToolExpanded(tool) : legacy;
            var selectedParameter = inspectorController.SelectedParameter;
            var selectedHdrRenditionParameter = inspectorController.SelectedHdrRenditionParameter;
            var selectedToneParameter = inspectorController.SelectedToneParameter;
            var selectedAtmosphereParameter = inspectorController.SelectedAtmosphereParameter;
            var toolMode = inspectorController.ToolMode;
            var currentTool = inspectorController.CurrentTool;
            var spec = ParameterSpec.All[(int)selectedParameter];
            var hdrRenditionSpec = selectedHdrRenditionParameter is { } renditionParameter ? HDRRenditionSpec.For(renditionParameter) : null;
            var toneSpec = selectedToneParameter is { } toneParameter ? ToneControlSpec.For(toneParameter) : null;
            var atmosphereSpec = selectedAtmosphereParameter is { } atmosphereParameter ? AtmosphereSpec.For(atmosphereParameter) : null;
            var extensionControl = toneSpec != null || atmosphereSpec != null;
            var hdrParameter = hdrRenditionSpec != null || atmosphereSpec is { Id: not AtmosphereParameter.Texture } ||
                (toneSpec != null ? HDRSettings.Supports(toneSpec.Id) : HDRSettings.Supports(selectedParameter));
            var title = atmosphereSpec?.Title ?? toneSpec?.Title ?? spec.Title;
            var unit = extensionControl ? "%" : spec.Unit;
            var value = atmosphereSpec != null ? settings.EditingAtmosphereValue(atmosphereSpec.Id)
                : toneSpec != null ? settings.EditingToneValue(toneSpec.Id) : spec.ToDisplay(settings[selectedParameter]);
            var inputRange = extensionControl ? new NumericRange(-100, 100) : NumericRange.For(spec);
            if (hdrEditing && !extensionControl && hdrRenditionSpec == null && selectedParameter == Parameter.Exposure)
                inputRange = inputRange with { Min = -4, Max = 4 };
            if (hdrRenditionSpec != null)
            {
                title = hdrRenditionSpec.Title;
                unit = hdrRenditionSpec.Unit;
                value = settings.EditingHDRRenditionValue(hdrRenditionSpec.Id);
                inputRange = new NumericRange(hdrRenditionSpec.Min, hdrRenditionSpec.Max, hdrRenditionSpec.Grid);
            }
            if (!dragFastPath || ParameterPanel.Visibility == Visibility.Visible)
            {
                OrdinaryParameter.Refresh(
                    Loc.Text(title),
                    inputRange,
                    value,
                    hdrRenditionSpec != null ? 0 : extensionControl ? 0 : spec.ToDisplay(settings.Default(selectedParameter)),
                    unit,
                    inputScope: (object?)selectedHdrRenditionParameter ?? (object?)selectedAtmosphereParameter ?? (object?)selectedToneParameter ?? selectedParameter);
                AutomationProperties.SetName(ValueSlider, Loc.Text(title));
                AutomationProperties.SetName(ValueText, Loc.Format("{0}数值（{1}）", Loc.Text(title), unit));
            }
            var canAdjust = file != null && !effectiveBlocked &&
                toolMode is not (EditorToolMode.Film or EditorToolMode.PhotoEffects) &&
                (!hdrEditing || hdrParameter) &&
                (hdrRenditionSpec != null || extensionControl ||
                 (selectedParameter != Parameter.Strength || documentController.Lut != null || settings.HasLook) &&
                 (selectedParameter is not (Parameter.Temperature or Parameter.Tint) || settings.AsShot != null));
            ValueSlider.IsEnabled = ValueText.IsEnabled = canAdjust;
            if (!dragFastPath)
            {
                foreach (var candidateTool in Enum.GetValues<EditorAdjustmentTool>())
                {
                    if (InspectorExpansionRules.IsInlineSingleParameter(candidateTool) &&
                        inspectorController.IsGroupExpanded(EditorAdjustmentRules.GroupFor(candidateTool)))
                    {
                        RefreshScalarRow(EnsureInlineScalarRow(candidateTool), candidateTool, settings, file, effectiveBlocked, hdrEditing);
                    }
                    else if (multiActive && IsScalarParameterTool(candidateTool) && inspectorController.IsToolExpanded(candidateTool))
                    {
                        RefreshScalarRow(EnsureInlineScalarRow(candidateTool), candidateTool, settings, file, effectiveBlocked, hdrEditing);
                    }
                }
            }
            else
            {
                var dragTool = activeDraggingScalarTool ?? currentTool;
                if (IsScalarParameterTool(dragTool) && inlineScalarRows.TryGetValue(dragTool, out var activeInlineRow))
                {
                    RefreshScalarRow(activeInlineRow, dragTool, settings, file, effectiveBlocked, hdrEditing);
                }
            }

            var showSharpenV2 = (multiActive
                ? inspectorController.IsToolExpanded(EditorAdjustmentTool.Sharpening)
                : currentTool is not (EditorAdjustmentTool.Strength or EditorAdjustmentTool.ToneCurve) &&
                  toolMode == EditorToolMode.Parameter && selectedHdrRenditionParameter == null &&
                  selectedToneParameter == null && selectedAtmosphereParameter == null &&
                  selectedParameter == Parameter.Sharpening) && !hdrEditing;
            if (!dragFastPath)
            {
                SharpenV2Panel.Visibility = showSharpenV2 ? Visibility.Visible : Visibility.Collapsed;
                if (!showSharpenV2) ClearSharpenMaskPreview(refresh: true);
            }
            if (showSharpenV2 && (!dragFastPath || SharpenV2Panel.Visibility == Visibility.Visible))
            {
                var v2 = settings.SharpenV2;
                SharpenLuminanceV2Check.IsChecked = v2.LuminanceV2;
                SharpenV2Panel.IsEnabled = file != null && !effectiveBlocked;
                SharpenRadiusRow.Refresh(Loc.Text("锐化半径"), new NumericRange(
                    AdjustmentFieldSpec.Fields.DetailSharpeningRadius.WindowsModel.Min!.Value,
                    AdjustmentFieldSpec.Fields.DetailSharpeningRadius.WindowsModel.Max!.Value,
                    Grid: 0.01, Wheel: 0.1, FineWheel: 0.01, FixedDecimals: 2), v2.Radius, 1.0,
                    enabled: file != null && !effectiveBlocked, inputScope: "sharpening.radius");
                SharpenDetailRow.Refresh(Loc.Text("锐化细节"), new NumericRange(
                    AdjustmentFieldSpec.Fields.DetailSharpeningDetail.WindowsModel.Min!.Value,
                    AdjustmentFieldSpec.Fields.DetailSharpeningDetail.WindowsModel.Max!.Value,
                    Grid: 1, Wheel: 1, FineWheel: 1, FixedDecimals: 0), v2.Detail, 25.0,
                    enabled: file != null && !effectiveBlocked, inputScope: "sharpening.detail");
                SharpenMaskingRow.Refresh(Loc.Text("锐化蒙版"), new NumericRange(
                    AdjustmentFieldSpec.Fields.DetailSharpeningMasking.WindowsModel.Min!.Value,
                    AdjustmentFieldSpec.Fields.DetailSharpeningMasking.WindowsModel.Max!.Value,
                    Grid: 1, Wheel: 1, FineWheel: 1, FixedDecimals: 0), v2.Masking, 0.0,
                    enabled: file != null && !effectiveBlocked, inputScope: "sharpening.masking");
            }
            if (!dragFastPath)
            {
                var filmSelected = ToolSelected(EditorAdjustmentTool.Film, toolMode == EditorToolMode.Film);
                var recipeSelected = ToolSelected(EditorAdjustmentTool.MasterRecipe, toolMode == EditorToolMode.MasterRecipe);
                var gradingSelected = ToolSelected(EditorAdjustmentTool.ColorGrading, toolMode == EditorToolMode.ColorGrading);
                var curveSelected = ToolSelected(EditorAdjustmentTool.ToneCurve, currentTool == EditorAdjustmentTool.ToneCurve);
                var hslSelected = ToolSelected(EditorAdjustmentTool.Hsl, toolMode == EditorToolMode.Hsl);
                var pointColorSelected = ToolSelected(EditorAdjustmentTool.PointColor, toolMode == EditorToolMode.PointColor);
                var selectiveColorSelected = ToolSelected(EditorAdjustmentTool.SelectiveColor, toolMode == EditorToolMode.SelectiveColor);
                var bwMixerSelected = ToolSelected(EditorAdjustmentTool.BwMixer, toolMode == EditorToolMode.BwMixer);
                var calibrationSelected = ToolSelected(EditorAdjustmentTool.CameraCalibration, toolMode == EditorToolMode.CameraCalibration);
                var wbSelected = ToolSelected(EditorAdjustmentTool.WhiteBalance, toolMode == EditorToolMode.WhiteBalance);
                var denoiseSelected = ToolSelected(EditorAdjustmentTool.Denoise, toolMode == EditorToolMode.Denoise);
                var vignetteOrEffectsSelected = ToolSelected(EditorAdjustmentTool.Vignette, toolMode == EditorToolMode.PhotoEffects);
                var exposureSelected = ToolSelected(EditorAdjustmentTool.Exposure,
                    selectedHdrRenditionParameter == null && selectedToneParameter == null &&
                    selectedAtmosphereParameter == null && selectedParameter == Parameter.Exposure);

                FilmPanel.Visibility = filmSelected ? Visibility.Visible : Visibility.Collapsed;
                MasterRecipePanel.Visibility = recipeSelected ? Visibility.Visible : Visibility.Collapsed;
                MasterRecipeCategory.Tag = recipeSelected ? "selected" : null;
                MasterRecipeCategoryRing.Selected = recipeSelected;
                MasterRecipeCategoryRing.Progress = settings.MasterRecipeID == null ? 0 : 1;
                MasterRecipeCategoryRing.InvalidateVisual();
                foreach (var pair in toolPaletteBuilder.RecipeButtons)
                {
                    var selected = pair.Key == (settings.MasterRecipeID ?? "");
                    pair.Value.Tag = selected ? "selected" : null;
                    AutomationProperties.SetItemStatus(pair.Value, selected ? Loc.Text("已应用") : "");
                }
                ParameterPanel.Visibility = multiActive || inspectorController.IsLocalCategoryActive || InspectorExpansionRules.IsInlineSingleParameter(currentTool) || currentTool is EditorAdjustmentTool.Strength or EditorAdjustmentTool.ToneCurve || toolMode != EditorToolMode.Parameter
                    ? Visibility.Collapsed : Visibility.Visible;
                var canUseLensPanel = file != null && !hdrEditing && !effectiveBlocked && !PhotoInput.IsNormalX3f(file, settings);
                LensEditor.Visibility = !multiActive && toolMode == EditorToolMode.Lens ? Visibility.Visible : Visibility.Collapsed;
                LensSurface.Visibility = LensEditor.Visibility;
                LensEditor.IsEnabled = canUseLensPanel;
                LensCategory.IsEnabled = canUseLensPanel;
                LensCategory.Tag = !multiActive && toolMode == EditorToolMode.Lens ? "selected" : null;
                LensCategoryRing.Selected = !multiActive && toolMode == EditorToolMode.Lens;
                LensCategoryRing.Progress = (settings.Lens.Enabled || settings.Lens.HasDefringeSettings) ? 1 : 0;
                LensCategoryRing.InvalidateVisual();
                GeometrySurface.Visibility = !multiActive && toolMode == EditorToolMode.Geometry ? Visibility.Visible : Visibility.Collapsed;
                GeometryEditor.IsEnabled = file != null && !effectiveBlocked;
                GeometryCategory.IsEnabled = PerspectiveCategory.IsEnabled = file != null && !effectiveBlocked;
                GeometryCategory.Tag = !multiActive && toolMode == EditorToolMode.Geometry && !GeometryEditor.ShowPerspective ? "selected" : null;
                PerspectiveCategory.Tag = !multiActive && toolMode == EditorToolMode.Geometry && GeometryEditor.ShowPerspective ? "selected" : null;
                GradingSurface.Visibility = gradingSelected ? Visibility.Visible : Visibility.Collapsed;
                CurveSurface.Visibility = curveSelected ? Visibility.Visible : Visibility.Collapsed;
                CurveEditor.IsEnabled = file != null && !effectiveBlocked;
                GradingEditor.IsEnabled = file != null && !effectiveBlocked;
                GradingCategory.IsEnabled = HslCategory.IsEnabled = file != null && !effectiveBlocked;
                DenoiseCategory.IsEnabled = file != null && !effectiveBlocked;
                GradingCategory.Tag = gradingSelected ? "selected" : null;
                HslSurface.Visibility = hslSelected ? Visibility.Visible : Visibility.Collapsed;
                HslEditor.IsEnabled = file != null && !effectiveBlocked;
                HslCategory.Tag = hslSelected ? "selected" : null;
                PointColorSurface.Visibility = pointColorSelected ? Visibility.Visible : Visibility.Collapsed;
                PointColorEditor.IsEnabled = file != null && !effectiveBlocked && !hdrEditing;
                PointColorCategory.IsEnabled = file != null && !effectiveBlocked && !hdrEditing;
                PointColorCategory.Tag = pointColorSelected ? "selected" : null;
                SelectiveColorSurface.Visibility = selectiveColorSelected ? Visibility.Visible : Visibility.Collapsed;
                SelectiveColorEditor.IsEnabled = file != null && !effectiveBlocked && !hdrEditing;
                SelectiveColorCategory.IsEnabled = file != null && !effectiveBlocked && !hdrEditing;
                SelectiveColorCategory.Tag = selectiveColorSelected ? "selected" : null;
                BwMixerSurface.Visibility = bwMixerSelected ? Visibility.Visible : Visibility.Collapsed;
                BwMixerEditor.IsEnabled = file != null && !effectiveBlocked && !hdrEditing;
                BwMixerCategory.IsEnabled = file != null && !effectiveBlocked && !hdrEditing;
                BwMixerCategory.Tag = bwMixerSelected ? "selected" : null;
                CalibrationSurface.Visibility = calibrationSelected ? Visibility.Visible : Visibility.Collapsed;
                CalibrationEditor.IsEnabled = file != null && !effectiveBlocked && !hdrEditing;
                CalibrationCategory.IsEnabled = file != null && !effectiveBlocked && !hdrEditing;
                CalibrationCategory.Tag = calibrationSelected ? "selected" : null;
                WhiteBalanceSurface.Visibility = wbSelected ? Visibility.Visible : Visibility.Collapsed;
                WhiteBalanceEditor.IsEnabled = file != null && !effectiveBlocked;
                WhiteBalanceCategory.IsEnabled = file != null && !effectiveBlocked;
                WhiteBalanceCategory.Tag = wbSelected ? "selected" : null;
                AutoExposureButton.Visibility = inspectorController.IsGroupExpanded(EditorAdjustmentGroup.Light) && !inspectorController.IsLocalCategoryActive && !inspectorController.QuickPresetsVisible ? Visibility.Visible : Visibility.Collapsed;
                AutoExposureButton.IsEnabled = CanAutoExpose;
                DenoiseEditor.Visibility = denoiseSelected ? Visibility.Visible : Visibility.Collapsed;
                DenoiseSurface.Visibility = DenoiseEditor.Visibility;
                DenoiseEditor.IsEnabled = file != null && !effectiveBlocked;
                PhotoEffectsSurface.Visibility = vignetteOrEffectsSelected ? Visibility.Visible : Visibility.Collapsed;
                PhotoEffectsEditor.IsEnabled = file != null && !effectiveBlocked && (!hdrEditing || multiActive || inspectorController.SelectedEffect is PhotoEffectTool.Vignette or PhotoEffectTool.Grain);
                foreach (var (effectTool, pair) in secondaryPhotoEffectsSurfaces)
                {
                    pair.Editor.IsEnabled = file != null && !effectiveBlocked && (!hdrEditing || effectTool == PhotoEffectTool.Grain);
                    pair.Surface.Visibility = multiActive && inspectorController.IsToolExpanded(effectTool.ToAdjustmentTool())
                        ? Visibility.Visible
                        : Visibility.Collapsed;
                }
                AnalogDarkroomEditor.Visibility = AnalogBridge.IsAvailable && !hdrEditing ? Visibility.Visible : Visibility.Collapsed;
                AnalogDarkroomEditor.IsEnabled = file != null && !effectiveBlocked && !canvasController.Transform.Active;
                MaskSurface.Visibility = !multiActive && toolMode == EditorToolMode.LocalMasks ? Visibility.Visible : Visibility.Collapsed;
                SpotHealSurface.Visibility = !multiActive && toolMode == EditorToolMode.SpotHeal ? Visibility.Visible : Visibility.Collapsed;
                RefreshLocalTools();
                DenoiseCategory.Tag = denoiseSelected ? "selected" : null;
                FilmCategory.Tag = filmSelected ? "selected" : null;
                FilmCategory.IsEnabled = !hdrEditing && !exporting;
                FilmCategoryRing.Selected = filmSelected;
                FilmCategoryRing.InvalidateVisual();
                if (toolPaletteBuilder.ImportLookButton != null) toolPaletteBuilder.ImportLookButton.IsEnabled = !exporting;
                UnreadableLooksPanel.IsEnabled = !exporting && !canvasController.Transform.Active;
                if (toolPaletteBuilder.PresetLibraryButton != null) toolPaletteBuilder.PresetLibraryButton.IsEnabled = !exporting && !inspectorController.TransferPreparing;
                ExposureMode.SelectedIndex = settings.ExposureMode;
                ProcessingVersion.SelectedIndex = settings.Processing.Version - 1;
                ProcessingVersion.IsEnabled = file != null && !exporting && !canvasController.Transform.Active && inspectorController.PendingAllReset == null;
                var isRawSource = file != null && PhotoInput.IsRaw(file);
                var isX3fSource = PhotoInput.IsX3f(file);
                var isCameraRawHDR = previewController.HdrSource is { IsCameraRaw: true, IsProRAW: false };
                var sourceSupportsRawDetail = settings.IsHDREditing
                    ? (previewController.HdrSource is { IsCameraRaw: true, IsProRAW: false, SupportsRawDetail: true })
                    : (previewController.Result?.SupportsRawDetail ?? false);
                ProcessingVersionPanel.Visibility = EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource, isX3fSource, settings, isCameraRawHDR)
                    ? Visibility.Visible
                    : Visibility.Collapsed;
                var showRawDetail = EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource, isX3fSource, settings, sourceSupportsRawDetail, isCameraRawHDR);
                var rawDetailLocked = exporting || canvasController.Transform.Active || inspectorController.PendingAllReset != null;
                RawDetailPanel.Visibility = showRawDetail ? Visibility.Visible : Visibility.Collapsed;
                RawDetailCheck.IsChecked = settings.RawDetail;
                RawDetailCheck.IsEnabled = EditorAdjustmentRules.CanToggleRawDetail(isRawSource, isX3fSource, settings, rawDetailLocked, sourceSupportsRawDetail, isCameraRawHDR);
                RawDetailCaption.Text = Loc.Text(settings.ActiveAIDenoise ? "AI 降噪开启时不生效。" : "恢复镜头和传感器损失的细节，让焦内更清晰。");
                RefreshCameraInputProfileControls();
                InspectorLookButton.IsEnabled = file != null && !exporting && inspectorController.PendingAllReset == null;
                RefreshProcessingMigrationControls();
                ExposureMode.IsEnabled = ResetAllButton.IsEnabled = file != null && !exporting;
                ExposureMode.IsEnabled = ExposureMode.IsEnabled && !raster && !hdrEditing && !canvasController.Transform.Active && !PhotoInput.IsNormalX3f(file, settings);
                X3fSettingsPanel.Visibility = PhotoInput.IsX3f(file) ? Visibility.Visible : Visibility.Collapsed;
                X3fRendering.SelectedIndex = (int)settings.X3fMode;
                X3fRendering.IsEnabled = file != null && !exporting && !canvasController.Transform.Active;
                X3fNormalOption.IsEnabled = RenderEngine.X3fAvailable;
                X3fDescription.Text = Loc.Text(settings.X3fMode == X3fMode.Normal ? "以文件保存的显影为基准，白平衡作相对调整。" : "保留旧版的特殊色彩。");
                AsShotButton.IsEnabled = file != null && !exporting && settings.AsShot != null && !canvasController.Transform.Active && !IsAgentTakeoverLocked;
                DraftActions.Visibility = canvasController.Transform.Active ? Visibility.Visible : Visibility.Collapsed;
            }

            void UpdateCategoryRings()
            {
                if (toolMode == EditorToolMode.Geometry || !dragFastPath)
                {
                    var geom = canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry
                        ? canvasController.Transform.Geometry : settings.Geometry;
                    GeometryCategoryRing.Selected = !multiActive && toolMode == EditorToolMode.Geometry && !GeometryEditor.ShowPerspective;
                    GeometryCategoryRing.Progress = (geom with { PerspectiveHorizontal = 0, PerspectiveVertical = 0 }).IsIdentity ? 0 : 1;
                    GeometryCategoryRing.InvalidateVisual();
                    PerspectiveCategoryRing.Selected = !multiActive && toolMode == EditorToolMode.Geometry && GeometryEditor.ShowPerspective;
                    PerspectiveCategoryRing.Progress = geom.PerspectiveHorizontal != 0 || geom.PerspectiveVertical != 0 ? 1 : 0;
                    PerspectiveCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.ColorGrading || !dragFastPath)
                {
                    GradingCategoryRing.Selected = ToolSelected(EditorAdjustmentTool.ColorGrading, toolMode == EditorToolMode.ColorGrading);
                    GradingCategoryRing.Progress = settings.EditingGrading.IsDefault ? 0 : 1;
                    GradingCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.Hsl || !dragFastPath)
                {
                    HslCategoryRing.Selected = ToolSelected(EditorAdjustmentTool.Hsl, toolMode == EditorToolMode.Hsl);
                    HslCategoryRing.Progress = settings.EditingHsl.IsIdentity ? 0 : 1;
                    HslCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.PointColor || !dragFastPath)
                {
                    PointColorCategoryRing.Selected = ToolSelected(EditorAdjustmentTool.PointColor, toolMode == EditorToolMode.PointColor);
                    PointColorCategoryRing.Progress = settings.PointColor.IsDefault ? 0 : 1;
                    PointColorCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.SelectiveColor || !dragFastPath)
                {
                    SelectiveColorCategoryRing.Selected = ToolSelected(EditorAdjustmentTool.SelectiveColor, toolMode == EditorToolMode.SelectiveColor);
                    SelectiveColorCategoryRing.Progress = settings.SelectiveColor.IsDefault ? 0 : 1;
                    SelectiveColorCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.BwMixer || !dragFastPath)
                {
                    BwMixerCategoryRing.Selected = ToolSelected(EditorAdjustmentTool.BwMixer, toolMode == EditorToolMode.BwMixer);
                    BwMixerCategoryRing.Progress = settings.BwMixer.IsDefault ? 0 : 1;
                    BwMixerCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.CameraCalibration || !dragFastPath)
                {
                    CalibrationCategoryRing.Selected = ToolSelected(EditorAdjustmentTool.CameraCalibration, toolMode == EditorToolMode.CameraCalibration);
                    CalibrationCategoryRing.Progress = settings.Calibration.IsDefault ? 0 : 1;
                    CalibrationCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.WhiteBalance || !dragFastPath)
                {
                    WhiteBalanceCategoryRing.Selected = ToolSelected(EditorAdjustmentTool.WhiteBalance, toolMode == EditorToolMode.WhiteBalance);
                    var temperatureSpec = ParameterSpec.All[(int)Parameter.Temperature];
                    var temperatureOrigin = temperatureSpec.Position(settings.Default(Parameter.Temperature));
                    var temperatureOffset = temperatureSpec.Position(settings[Parameter.Temperature]) - temperatureOrigin;
                    var temperatureProgress = temperatureOffset == 0 ? 0 : temperatureOffset / (temperatureOffset < 0 ? temperatureOrigin : 1 - temperatureOrigin);
                    var tintSpec = ParameterSpec.All[(int)Parameter.Tint];
                    var tintOrigin = tintSpec.Position(settings.Default(Parameter.Tint));
                    var tintOffset = tintSpec.Position(settings[Parameter.Tint]) - tintOrigin;
                    var tintProgress = tintOffset == 0 ? 0 : tintOffset / (tintOffset < 0 ? tintOrigin : 1 - tintOrigin);
                    WhiteBalanceCategoryRing.Progress = Math.Abs(temperatureProgress) >= Math.Abs(tintProgress) ? temperatureProgress : tintProgress;
                    WhiteBalanceCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.Denoise || !dragFastPath)
                {
                    DenoiseCategoryRing.Selected = ToolSelected(EditorAdjustmentTool.Denoise, toolMode == EditorToolMode.Denoise);
                    DenoiseCategoryRing.Progress = hdrEditing ? settings.HDR!.DetailSettings.Denoise : settings.Denoise.Enabled ? 1 : 0;
                    DenoiseCategoryRing.InvalidateVisual();
                }
            }

            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.Lens))
                LensEditor.Refresh(PreviewLens, previewController.Result?.Lens, !raster);
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.Geometry))
                GeometryEditor.Refresh(canvasController.Transform.Active ? canvasController.Transform.Geometry : settings.Geometry);
            var curveExpanded = inspectorController.IsToolExpanded(EditorAdjustmentTool.ToneCurve);
            var hslExpanded = inspectorController.IsToolExpanded(EditorAdjustmentTool.Hsl);
            var pointColorExpanded = inspectorController.IsToolExpanded(EditorAdjustmentTool.PointColor);
            var wbExpanded = inspectorController.IsToolExpanded(EditorAdjustmentTool.WhiteBalance);
            if (InspectorModificationCache.ShouldRefreshSubEditor(curveExpanded))
            {
                CurveEditor.Refresh(settings.EditingCurve, ParameterSpec.All[(int)Parameter.ToneCurve].ToDisplay(settings[Parameter.ToneCurve]), (file, openRevision, hdrEditing), hdrEditing);
                RefreshCurveTarget();
            }
            SyncScopesWithToneCurveState(curveExpanded);
            if (InspectorModificationCache.ShouldRefreshSubEditor(inspectorController.IsToolExpanded(EditorAdjustmentTool.ColorGrading)))
                GradingEditor.Refresh(settings.EditingGrading, (file, openRevision, hdrEditing));
            if (InspectorModificationCache.ShouldRefreshSubEditor(hslExpanded))
            {
                HslEditor.Refresh(settings.EditingHsl);
                RefreshHslTarget();
            }
            else if (!curveExpanded && ResultCanvas.HslTargetEnabled)
            {
                RefreshHslTarget();
            }
            if (InspectorModificationCache.ShouldRefreshSubEditor(pointColorExpanded) || ResultCanvas.PointColorProbeEnabled)
                RefreshPointColorPanel();
            if (InspectorModificationCache.ShouldRefreshSubEditor(inspectorController.IsToolExpanded(EditorAdjustmentTool.SelectiveColor)))
                SelectiveColorEditor.Refresh(settings.SelectiveColor, (file, openRevision, hdrEditing));
            if (InspectorModificationCache.ShouldRefreshSubEditor(inspectorController.IsToolExpanded(EditorAdjustmentTool.BwMixer)))
                BwMixerEditor.Refresh(settings.BwMixer, (file, openRevision, hdrEditing));
            if (InspectorModificationCache.ShouldRefreshSubEditor(inspectorController.IsToolExpanded(EditorAdjustmentTool.CameraCalibration)))
                CalibrationEditor.Refresh(settings.Calibration, (file, openRevision, hdrEditing));
            if (InspectorModificationCache.ShouldRefreshSubEditor(wbExpanded) || ResultCanvas.WbProbeEnabled)
                RefreshWbProbe();
            if (InspectorModificationCache.ShouldRefreshSubEditor(inspectorController.IsToolExpanded(EditorAdjustmentTool.Denoise)))
            {
                DenoiseEditor.Refresh(settings.Denoise, hdrEditing ? settings.HDR!.DetailSettings.Denoise : null);
                RefreshAIControls();
            }
            if (multiActive)
            {
                if (InspectorModificationCache.ShouldRefreshSubEditor(inspectorController.IsToolExpanded(EditorAdjustmentTool.Vignette)))
                    PhotoEffectsEditor.Refresh(settings.EditingEffects, PhotoEffectTool.Vignette, settings.FilmOptics, hdrEditing, rowSource);
                foreach (var effectTool in new[] { PhotoEffectTool.Grain, PhotoEffectTool.Halation, PhotoEffectTool.Bloom })
                {
                    if (InspectorModificationCache.ShouldRefreshSubEditor(inspectorController.IsToolExpanded(effectTool.ToAdjustmentTool())))
                    {
                        var (_, editor) = EnsureSecondaryPhotoEffectsSurface(effectTool);
                        editor.IsEnabled = file != null && !exporting && (!hdrEditing || effectTool == PhotoEffectTool.Grain);
                        editor.Refresh(settings.EditingEffects, effectTool, settings.FilmOptics, hdrEditing, rowSource);
                    }
                }
            }
            else if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.PhotoEffects))
            {
                PhotoEffectsEditor.Refresh(settings.EditingEffects, inspectorController.SelectedEffect, settings.FilmOptics, hdrEditing, rowSource);
            }
            if (AnalogBridge.IsAvailable && !hdrEditing && InspectorModificationCache.ShouldRefreshSubEditor(inspectorController.IsToolExpanded(EditorAdjustmentTool.Film)))
                AnalogDarkroomEditor.Refresh(settings.OpticalDiffusionJson, settings.FilmEmulsionJson, settings.Lens.FocalLength, settings.Lens.CropFactor);
            RefreshLocalSubEditors(toolMode);
            UpdateCategoryRings();

            if (!dragFastPath)
            {
                foreach (var (tool, controls) in toolPaletteBuilder.EffectToolButtons)
                {
                    var adjTool = tool.ToAdjustmentTool();
                    controls.Button.IsEnabled = file != null && !exporting && (!hdrEditing || InspectorExpansionRules.IsToolAvailableInHdr(adjTool));
                    var selected = ToolSelected(adjTool, toolMode == EditorToolMode.PhotoEffects && inspectorController.SelectedEffect == tool);
                    controls.Button.Tag = selected ? "selected" : null;
                    controls.Ring.Selected = selected;
                    controls.Ring.Progress = settings.IsPhotoEffectToolDefault(tool) ? 0 : 1;
                    controls.Ring.InvalidateVisual();
                }
                foreach (var (id, controls) in toolPaletteBuilder.ToolButtons)
                    ToolPaletteBuilder.UpdateParameterToolRing(id, controls, file != null, exporting, hdrEditing, toolMode, selectedHdrRenditionParameter, selectedToneParameter, selectedAtmosphereParameter, selectedParameter, settings,
                        selectedOverride: multiActive ? inspectorController.IsToolExpanded(InspectorToolController.ToolFor(id)) : null);
                foreach (var (id, controls) in toolPaletteBuilder.ToneToolButtons)
                    ToolPaletteBuilder.UpdateToneToolRing(id, controls, currentTool, file != null, exporting, hdrEditing, settings,
                        selectedOverride: multiActive ? inspectorController.IsToolExpanded(EditorAdjustmentRules.ToolFor(id)) : null);
                foreach (var (id, controls) in toolPaletteBuilder.AtmosphereToolButtons)
                    ToolPaletteBuilder.UpdateAtmosphereToolRing(id, controls, currentTool, file != null, exporting, hdrEditing, settings,
                        selectedOverride: multiActive ? inspectorController.IsToolExpanded(EditorAdjustmentRules.ToolFor(id)) : null);
                foreach (var (id, controls) in toolPaletteBuilder.HdrRenditionToolButtons)
                    ToolPaletteBuilder.UpdateHdrRenditionToolRing(id, controls, currentTool, file != null, exporting, hdrEditing, settings,
                        selectedOverride: multiActive ? inspectorController.IsToolExpanded(EditorAdjustmentRules.ToolFor(id)) : null);
                foreach (var pair in toolPaletteBuilder.FilmButtons)
                {
                    var selected = settings.MasterRecipeID == null && pair.Key == (documentController.Lut ?? "");
                    pair.Value.Tag = selected ? "selected" : null;
                    AutomationProperties.SetItemStatus(pair.Value, selected ? Loc.Text("已应用") : "");
                }
                var lookTitle = LookTitle;
                var inspectorLookTitle = inspectorController.InspectorLookTitle(settings, documentController.Lut);
                ActiveFilm.Text = lookTitle;
                InspectorLook.Text = inspectorLookTitle;
                FilmLabelText.Text = Loc.Text("调整后");
                ActiveFilm.ToolTip = lookTitle;
                InspectorLook.ToolTip = InspectorLookButton.ToolTip = inspectorLookTitle;
                NeutralLabel.Visibility = FilmLabel.Visibility = previewController.Compare && previewController.Result != null ? Visibility.Visible : Visibility.Collapsed;
                ClippingButton.Tag = previewController.Clipping ? "selected" : null;
                InfoButton.Tag = documentController.PhotoInfoMode == PhotoInfoMode.Hidden ? null : "selected";
            }
            else
            {
                if (toolMode == EditorToolMode.PhotoEffects && toolPaletteBuilder.EffectToolButtons.TryGetValue(inspectorController.SelectedEffect, out var effectControls))
                {
                    var adjTool = inspectorController.SelectedEffect.ToAdjustmentTool();
                    var selected = ToolSelected(adjTool, true);
                    effectControls.Button.Tag = selected ? "selected" : null;
                    effectControls.Ring.Selected = selected;
                    effectControls.Ring.Progress = settings.IsPhotoEffectToolDefault(inspectorController.SelectedEffect) ? 0 : 1;
                    effectControls.Ring.InvalidateVisual();
                }
                else if (selectedHdrRenditionParameter is { } hdrId && toolPaletteBuilder.HdrRenditionToolButtons.TryGetValue(hdrId, out var hdrControls))
                    ToolPaletteBuilder.UpdateHdrRenditionToolRing(hdrId, hdrControls, currentTool, file != null, exporting, hdrEditing, settings,
                        selectedOverride: multiActive ? inspectorController.IsToolExpanded(EditorAdjustmentRules.ToolFor(hdrId)) : null);
                else if (selectedAtmosphereParameter is { } atmoId && toolPaletteBuilder.AtmosphereToolButtons.TryGetValue(atmoId, out var atmoControls))
                    ToolPaletteBuilder.UpdateAtmosphereToolRing(atmoId, atmoControls, currentTool, file != null, exporting, hdrEditing, settings,
                        selectedOverride: multiActive ? inspectorController.IsToolExpanded(EditorAdjustmentRules.ToolFor(atmoId)) : null);
                else if (selectedToneParameter is { } toneId && toolPaletteBuilder.ToneToolButtons.TryGetValue(toneId, out var toneControls))
                    ToolPaletteBuilder.UpdateToneToolRing(toneId, toneControls, currentTool, file != null, exporting, hdrEditing, settings,
                        selectedOverride: multiActive ? inspectorController.IsToolExpanded(EditorAdjustmentRules.ToolFor(toneId)) : null);
                else if (toolPaletteBuilder.ToolButtons.TryGetValue(selectedParameter, out var toolControls))
                    ToolPaletteBuilder.UpdateParameterToolRing(selectedParameter, toolControls, file != null, exporting, hdrEditing, toolMode, selectedHdrRenditionParameter, selectedToneParameter, selectedAtmosphereParameter, selectedParameter, settings,
                        selectedOverride: multiActive ? inspectorController.IsToolExpanded(InspectorToolController.ToolFor(selectedParameter)) : null);
            }
            ResetParameterButton.IsEnabled = ResetGroupButton.IsEnabled = canAdjust;
            ResetAllButton.IsEnabled = file != null && !effectiveBlocked;
            ProcessingSettingsButton.IsEnabled = file != null && !effectiveBlocked;
            InspectorLookButton.IsEnabled = file != null && !effectiveBlocked;
            Tools.IsEnabled = Groups.IsEnabled = FilmPanel.IsEnabled = MasterRecipePanel.IsEnabled = !effectiveBlocked;
            ApplyDraftButton.IsEnabled = CanApplyTransform && !takeoverLocked;
            if (!dragFastPath || LookStrengthRow.Visibility == Visibility.Visible)
            {
                var strength = ParameterSpec.All[(int)Parameter.Strength];
                LookStrengthRow.Refresh(
                    Loc.Text("外观强度"),
                    NumericRange.For(strength),
                    strength.ToDisplay(settings[Parameter.Strength]),
                    strength.ToDisplay(settings.Default(Parameter.Strength)),
                    strength.Unit,
                    enabled: file != null && (documentController.Lut != null || settings.HasLook) && !effectiveBlocked && !canvasController.Transform.Active,
                    inputScope: Parameter.Strength);
            }
            if (!dragFastPath || HdrLookPanel.Visibility == Visibility.Visible)
                RefreshInlineHDRLook();
            if (!dragFastPath)
                RefreshQuickPresetAvailability();
            if (!dragFastPath)
            {
                RefreshComparisonLayout();
                RefreshViewingFrames();
                RefreshComparisonSelection();
            }
            UpdateBusy();
            if (!dragFastPath) RefreshExportSizeMenu();
            RefreshWorkspaceNavigation(dragFastPath);
            if (!dragFastPath)
                ToolPaletteBuilder.RefreshUnavailableToolReasons(Tools, file, settings, exporting, LensCategory, WhiteBalanceCategory, GeometryCategory, FilmCategory, MasterRecipeCategory,
                    skipButtons: toolPaletteBuilder.GroupSectionHeaders.Values);
        }
        finally { documentController.Syncing = false; }
        SyncMasterRecipePreviews();
    }

    private void UpdateBusy()
    {
        var schedulerBusy = previewController.Scheduler.Busy;
        var exporting = documentController.Exporting;
        var file = documentController.File;
        var result = previewController.Result;
        var renderFailed = documentController.RenderFailed;

        workspaceController.PhotoPreviewsInstance?.SetPaused(schedulerBusy || exporting || workspaceController.AiJob.State.IsRunning);
        if (documentController.Ready && !documentController.Syncing && !documentController.Closing)
            SyncMasterRecipePreviews();
        MenuCollection.IsEnabled = CollectionReturn.IsEnabled = !CollectionBusy;
        CollectionReturn.Visibility = workspaceController.Collection.CurrentID != null ? Visibility.Visible : Visibility.Collapsed;
        var exportReady = ShowsPhotoWorkspace && inspectorController.PendingAllReset == null && !AIBlocksOutput &&
            documentController.ExactReady && !schedulerBusy && !previewResize.IsEnabled && !exporting &&
            !IsAgentTakeoverLocked && result != null && LookAvailable && !canvasController.Transform.Active;
        var hdrEditing = documentController.Settings.IsHDREditing;
        ExportJpeg.IsEnabled = ExportSdrJpeg.IsEnabled = ExportPng.IsEnabled = ExportDng.IsEnabled = BatchExportMenu.IsEnabled = exportReady;
        ExportTiff.IsEnabled = exportReady && !hdrEditing;
        ExportTiff.Visibility = hdrEditing ? Visibility.Collapsed : Visibility.Visible;
        ExportTiffCompressionMenu.IsEnabled = !hdrEditing;
        ExportTiffCompressionMenu.Visibility = hdrEditing ? Visibility.Collapsed : Visibility.Visible;
        ExportColorSpaceMenu.IsEnabled = !hdrEditing;
        ExportColorSpaceMenu.Visibility = hdrEditing ? Visibility.Collapsed : Visibility.Visible;
        ExportHdrJpeg.IsEnabled = exportReady && hdrEditing;
        ViewBatchMenu.IsEnabled = CurrentBatch != null;
        MenuViewBatch.IsEnabled = ViewBatchMenu.IsEnabled;
        AutoExposureButton.IsEnabled = MenuAutoExposure.IsEnabled = CanAutoExpose;
        MenuAsShot.IsEnabled = AsShotButton.IsEnabled;
        ExportButton.IsEnabled = ExportJpeg.IsEnabled || ExportHdrJpeg.IsEnabled || ExportSdrJpeg.IsEnabled || ExportPng.IsEnabled || ExportTiff.IsEnabled || ExportDng.IsEnabled || ViewBatchMenu.IsEnabled;
        MenuExport.IsEnabled = ExportJpeg.IsEnabled;
        MenuBatch.IsEnabled = BatchExportMenu.IsEnabled;
        ApplyDraftButton.IsEnabled = CanApplyTransform && !IsAgentTakeoverLocked;
        QueuePendingReset();
        MenuImportLook.IsEnabled = !exporting && !IsAgentTakeoverLocked;
        OpenPhoto.IsEnabled = !exporting && !IsAgentTakeoverLocked;
        RefreshWorkspaceAvailability();
        RefreshHistogramWorkspace();
        ClippingButton.IsEnabled = InfoButton.IsEnabled = file != null && !exporting && ShowsPhotoWorkspace;
        ZoomButton.IsEnabled = file != null && !exporting && ShowsPhotoWorkspace && !canvasController.Transform.Active;
        CompareButton.IsEnabled = CompareModeButton.IsEnabled = file != null && !exporting && !canvasController.Transform.Active && ShowsPhotoWorkspace;
        AdjustmentPanel.IsEnabled = !exporting;
        DiagnosticsScroller.IsEnabled = true;
        if (ScopesPanelHost != null) ScopesPanelHost.IsEnabled = true;
        GpuMode.IsEnabled = !exporting && !IsAgentTakeoverLocked;
        var busy = (schedulerBusy && previewController.Scheduler.Revision != previewController.QuietViewportRevision) ||
            previewResize.IsEnabled || workspaceController.AiJob.State.IsRunning || documentController.ProcessingMigrationBusy;
        BusyIndicator.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        BusyAnimation.Visibility = SystemParameters.ClientAreaAnimation ? Visibility.Visible : Visibility.Collapsed;
        BusyStill.Visibility = SystemParameters.ClientAreaAnimation ? Visibility.Collapsed : Visibility.Visible;
        AutomationProperties.SetItemStatus(BusyIndicator, Loc.Text(busy ? "正在显影…" : renderFailed ? "预览未更新" : "预览已更新"));
        RetryButton.Visibility = renderFailed && !schedulerBusy && !exporting ? Visibility.Visible : Visibility.Collapsed;
        var showStaleBanner = file != null && renderFailed && result != null && !schedulerBusy && !exporting && ShowsPhotoWorkspace;
        CanvasErrorBanner.Visibility = showStaleBanner ? Visibility.Visible : Visibility.Collapsed;
        var isLookDegraded = file != null && !documentController.Settings.IsHDREditing && (!LookAvailable || previewController.LookDegraded);
        LookDegradedBanner.Visibility = isLookDegraded && !exporting && ShowsPhotoWorkspace ? Visibility.Visible : Visibility.Collapsed;
        SwitchToNeutralLookButton.IsEnabled = !exporting && inspectorController.PendingAllReset == null && !IsAgentTakeoverLocked;
        if (QuickPresetSurface != null) QuickPresetSurface.IsEnabled = !exporting && !IsAgentTakeoverLocked;
        var showEmptyStatus = file != null && result == null && previewController.OpeningPreview == null && ShowsPhotoWorkspace;
        CanvasEmptyStatus.Visibility = showEmptyStatus ? Visibility.Visible : Visibility.Collapsed;
        if (showEmptyStatus)
        {
            if (renderFailed)
            {
                CanvasStatusTitle.Text = Loc.Text("预览未更新");
                CanvasStatusSubtitle.Text = Status.Text;
                CanvasStatusProgress.Visibility = Visibility.Collapsed;
                CanvasStatusRetry.Visibility = !schedulerBusy && !exporting ? Visibility.Visible : Visibility.Collapsed;
            }
            else
            {
                CanvasStatusTitle.Text = Loc.Text("正在显影…");
                CanvasStatusSubtitle.Text = Path.GetFileName(file);
                CanvasStatusProgress.Visibility = SystemParameters.ClientAreaAnimation ? Visibility.Visible : Visibility.Collapsed;
                CanvasStatusRetry.Visibility = Visibility.Collapsed;
            }
        }
        RefreshToolbarOverflow();
        ExportButton.ToolTip = file == null ? Loc.Text("载入照片后可用") : canvasController.Transform.Active ? Loc.Text("草稿未应用，无法导出或复制设置。") :
            !LookAvailable ? Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。") :
            renderFailed ? Status.Text :
            !documentController.ExactReady || schedulerBusy || previewResize.IsEnabled ? Loc.Text("请等待预览完成后导出。") : Loc.Text("导出");
        ToolTipService.SetShowOnDisabled(ExportButton, true);
        ToolTipService.SetShowOnDisabled(ExportJpeg, true);
        ToolTipService.SetShowOnDisabled(ExportHdrJpeg, true);
        ToolTipService.SetShowOnDisabled(ExportSdrJpeg, true);
        ToolTipService.SetShowOnDisabled(ExportPng, true);
        ToolTipService.SetShowOnDisabled(ExportTiff, true);
        ToolTipService.SetShowOnDisabled(ExportDng, true);
    }

    private void SetStatus(string text, bool error = false)
    {
        localizedStatus = null;
        Status.Text = text;
        Status.ToolTip = text;
        Status.SetResourceReference(TextBlock.ForegroundProperty, error ? "ErrorForeground" : "StatusForeground");
    }

    private void SetStatus(Func<string> text, bool error = false)
    {
        SetStatus(text(), error);
        localizedStatus = text;
    }

    internal static string? FormatFallbackToolTip(RenderedImage rendered, int gpuMode) =>
        PreviewRenderCoordinator.FormatFallbackToolTip(rendered, gpuMode);

    private void RefreshRenderLabels()
    {
        RefreshViewingFrames();
        var result = previewController.Result;
        var file = documentController.File;
        // 没有显影结果：正在打开时说明在显影；空闲或失败时只留平台与色彩空间，不沿用过时的进度
        if (result == null)
        {
            BackendLabel.Text = file != null && !documentController.RenderFailed ? Loc.Text("相机预览 · 正在显影") : "Windows · sRGB";
            BackendLabel.ToolTip = BackendLabel.Text;
            return;
        }
        BackendLabel.Text = result.HDR != null
            ? Loc.Text("HDR 显示不可用，当前显示 SDR。")
            : $"{(result.Backend == 3 ? "Direct3D 11 · GPU" : previewController.RenderedGpuMode == 0 ? "CPU" : Loc.Text("CPU · GPU 已回退"))} · sRGB";
        BackendLabel.ToolTip = FormatFallbackToolTip(result, previewController.RenderedGpuMode) ?? BackendLabel.Text;
        var raster = file != null && LibraryEntry.IsRaster(file);
        BaselineLabel.Text = result.HDR != null
            ? Loc.Text("SDR 兼容预览")
            : raster ? Loc.Text("显示图像") : Loc.Format("基础偏移 {0:+0.00;-0.00;0.00} EV", result.Baseline);
        AsShotButton.ToolTip = raster
            ? Loc.Text("不适用")
            : result.WhiteBalance == null
                ? Loc.Text("此 RAW 缺少有效校准，使用相机原始白平衡")
                : Loc.Format("拍摄时：{0} K / {1}",
                    result.WhiteBalance.Value.Temperature.ToString("0.##", System.Globalization.CultureInfo.GetCultureInfo(Loc.Language)),
                    result.WhiteBalance.Value.Tint.ToString("0.##", System.Globalization.CultureInfo.GetCultureInfo(Loc.Language)));
    }

    private void RetryClicked(object sender, RoutedEventArgs e)
    {
        previewController.LookAvailability.Invalidate();
        Schedule();
    }

    private void Report(Exception error)
    {
        documentController.DiagnosticSession.RecordError("editor", "report", error);
        SetStatus(error is DllNotFoundException or BadImageFormatException or EntryPointNotFoundException
            ? Loc.Text("无法加载显影组件。请通过 build.ps1 构建，并保留程序目录内的 DLL。")
            : error.Message, true);
    }
}
