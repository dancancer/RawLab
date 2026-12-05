using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;

namespace RawLab.Windows;

public partial class MainWindow
{
    private void AboutClicked(object sender, RoutedEventArgs e)
    {
        if (workspaceController.AboutWindow == null)
        {
            var window = new AboutWindow(workspaceController.DesktopUpdates.CurrentVersion, documentController.UsageAnalytics) { Owner = this };
            workspaceController.AboutWindow = window;
            window.Closed += (_, _) => workspaceController.AboutWindow = null;
            window.Show();
        }
        else
        {
            workspaceController.AboutWindow.Activate();
        }
    }

    private void BuildTools() =>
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
            ToolsScroller,
            inspectorController,
            FindResource,
            SelectTool,
            SelectGroup,
            PreserveQuickPresetInputs,
            () => { if (inspectorController.QuickPresetsVisible) CloseQuickPresets(); else ShowQuickPresets(); },
            () => RefreshQuickPresets(true));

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
    private void ProcessingSettingsClicked(object sender, RoutedEventArgs e) => ProcessingPopup.IsOpen = !ProcessingPopup.IsOpen;

    private void SelectGroup(EditorAdjustmentGroup group)
    {
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null ||
            !EditorAdjustmentRules.IsGroupVisible(group, documentController.Settings.IsHDREditing)) return;
        var wasQuick = inspectorController.QuickPresetsVisible;
        if (group == EditorAdjustmentGroup.Looks && documentController.Settings.IsHDREditing && !wasQuick) { ShowQuickPresets(); return; }
        if (wasQuick) CloseQuickPresets();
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

    private void SelectTool(EditorAdjustmentTool tool)
    {
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null) return;
        tool = EditorAdjustmentRules.NormalizeTool(tool, documentController.Settings.IsHDREditing);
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

    private void CancelParameterInputs()
    {
        CancelCanvasProbeInputs();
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
        CancelParameterInputs();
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
                CalibrationSurface, CurveSurface, WhiteBalanceSurface, PhotoEffectsSurface, DraftActions
            ]);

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
            var dragFastPath = documentController.Interacting;
            var rowSource = (file, openRevision);
            if (inspectorController.ParameterRowSourceIdentity != rowSource)
            {
                inspectorController.ParameterRowSourceIdentity = rowSource;
                previewController.HdrLookLoading = false;
                previewController.HdrLookError = null;
                foreach (var row in ParameterRows(AdjustmentPanel)) row.SourceIdentity = rowSource;
            }
            var raster = file != null && LibraryEntry.IsRaster(file);
            var hdrEditing = documentController.Settings.IsHDREditing;
            if (!dragFastPath)
            {
                if (!hdrEditing)
                {
                    if (inspectorController.ExpandedGroup == EditorAdjustmentGroup.HdrRendition)
                        inspectorController.ExpandedGroup = EditorAdjustmentGroup.Light;
                    if (inspectorController.SelectedHdrRenditionParameter != null)
                    {
                        inspectorController.SelectedHdrRenditionParameter = null;
                        inspectorController.SelectedParameter = Parameter.Exposure;
                    }
                }
                if (raster) documentController.Settings = RenderEngine.PrepareInputSettings(file!, documentController.Settings);
            }

            var settings = documentController.Settings;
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
            var canAdjust = file != null && !exporting &&
                toolMode is not (EditorToolMode.Film or EditorToolMode.PhotoEffects) &&
                (!hdrEditing || hdrParameter) &&
                (hdrRenditionSpec != null || extensionControl ||
                 (selectedParameter != Parameter.Strength || documentController.Lut != null) &&
                 (selectedParameter is not (Parameter.Temperature or Parameter.Tint) || settings.AsShot != null));
            ValueSlider.IsEnabled = ValueText.IsEnabled = canAdjust;

            var showSharpenV2 = currentTool is not (EditorAdjustmentTool.Strength or EditorAdjustmentTool.ToneCurve) &&
                toolMode == EditorToolMode.Parameter && selectedHdrRenditionParameter == null &&
                selectedToneParameter == null && selectedAtmosphereParameter == null &&
                selectedParameter == Parameter.Sharpening && !hdrEditing;
            if (!dragFastPath)
            {
                SharpenV2Panel.Visibility = showSharpenV2 ? Visibility.Visible : Visibility.Collapsed;
                if (!showSharpenV2) ClearSharpenMaskPreview(refresh: true);
            }
            if (showSharpenV2 && (!dragFastPath || SharpenV2Panel.Visibility == Visibility.Visible))
            {
                var v2 = settings.SharpenV2;
                SharpenLuminanceV2Check.IsChecked = v2.LuminanceV2;
                SharpenV2Panel.IsEnabled = file != null && !exporting;
                SharpenRadiusRow.Refresh(Loc.Text("锐化半径"), new NumericRange(
                    AdjustmentFieldSpec.Fields.DetailSharpeningRadius.WindowsModel.Min!.Value,
                    AdjustmentFieldSpec.Fields.DetailSharpeningRadius.WindowsModel.Max!.Value,
                    Grid: 0.01, Wheel: 0.1, FineWheel: 0.01, FixedDecimals: 2), v2.Radius, 1.0,
                    enabled: file != null && !exporting, inputScope: "sharpening.radius");
                SharpenDetailRow.Refresh(Loc.Text("锐化细节"), new NumericRange(
                    AdjustmentFieldSpec.Fields.DetailSharpeningDetail.WindowsModel.Min!.Value,
                    AdjustmentFieldSpec.Fields.DetailSharpeningDetail.WindowsModel.Max!.Value,
                    Grid: 1, Wheel: 1, FineWheel: 1, FixedDecimals: 0), v2.Detail, 25.0,
                    enabled: file != null && !exporting, inputScope: "sharpening.detail");
                SharpenMaskingRow.Refresh(Loc.Text("锐化蒙版"), new NumericRange(
                    AdjustmentFieldSpec.Fields.DetailSharpeningMasking.WindowsModel.Min!.Value,
                    AdjustmentFieldSpec.Fields.DetailSharpeningMasking.WindowsModel.Max!.Value,
                    Grid: 1, Wheel: 1, FineWheel: 1, FixedDecimals: 0), v2.Masking, 0.0,
                    enabled: file != null && !exporting, inputScope: "sharpening.masking");
            }
            if (!dragFastPath)
            {
                FilmPanel.Visibility = toolMode == EditorToolMode.Film ? Visibility.Visible : Visibility.Collapsed;
                MasterRecipePanel.Visibility = toolMode == EditorToolMode.MasterRecipe ? Visibility.Visible : Visibility.Collapsed;
                MasterRecipeCategory.Tag = toolMode == EditorToolMode.MasterRecipe ? "selected" : null;
                MasterRecipeCategoryRing.Selected = toolMode == EditorToolMode.MasterRecipe;
                MasterRecipeCategoryRing.Progress = settings.MasterRecipeID == null ? 0 : 1;
                MasterRecipeCategoryRing.InvalidateVisual();
                foreach (var pair in toolPaletteBuilder.RecipeButtons)
                {
                    var selected = pair.Key == (settings.MasterRecipeID ?? "");
                    pair.Value.Tag = selected ? "selected" : null;
                    AutomationProperties.SetItemStatus(pair.Value, selected ? Loc.Text("已应用") : "");
                }
                ParameterPanel.Visibility = currentTool is EditorAdjustmentTool.Strength or EditorAdjustmentTool.ToneCurve || toolMode != EditorToolMode.Parameter
                    ? Visibility.Collapsed : Visibility.Visible;
                var canUseLensPanel = file != null && !hdrEditing && !exporting && !PhotoInput.IsNormalX3f(file, settings);
                LensEditor.Visibility = toolMode == EditorToolMode.Lens ? Visibility.Visible : Visibility.Collapsed;
                LensSurface.Visibility = LensEditor.Visibility;
                LensEditor.IsEnabled = canUseLensPanel;
                LensCategory.IsEnabled = canUseLensPanel;
                LensCategory.Tag = toolMode == EditorToolMode.Lens ? "selected" : null;
                LensCategoryRing.Selected = toolMode == EditorToolMode.Lens;
                LensCategoryRing.Progress = (settings.Lens.Enabled || settings.Lens.HasDefringeSettings) ? 1 : 0;
                LensCategoryRing.InvalidateVisual();
                GeometrySurface.Visibility = toolMode == EditorToolMode.Geometry ? Visibility.Visible : Visibility.Collapsed;
                GeometryEditor.IsEnabled = file != null && !exporting;
                GeometryCategory.IsEnabled = PerspectiveCategory.IsEnabled = file != null && !exporting;
                GeometryCategory.Tag = toolMode == EditorToolMode.Geometry && !GeometryEditor.ShowPerspective ? "selected" : null;
                PerspectiveCategory.Tag = toolMode == EditorToolMode.Geometry && GeometryEditor.ShowPerspective ? "selected" : null;
                GradingSurface.Visibility = toolMode == EditorToolMode.ColorGrading ? Visibility.Visible : Visibility.Collapsed;
                CurveSurface.Visibility = currentTool == EditorAdjustmentTool.ToneCurve ? Visibility.Visible : Visibility.Collapsed;
                CurveEditor.IsEnabled = file != null && !exporting;
                GradingEditor.IsEnabled = file != null && !exporting;
                GradingCategory.IsEnabled = HslCategory.IsEnabled = file != null && !exporting;
                DenoiseCategory.IsEnabled = file != null && !exporting;
                GradingCategory.Tag = toolMode == EditorToolMode.ColorGrading ? "selected" : null;
                HslSurface.Visibility = toolMode == EditorToolMode.Hsl ? Visibility.Visible : Visibility.Collapsed;
                HslEditor.IsEnabled = file != null && !exporting;
                HslCategory.Tag = toolMode == EditorToolMode.Hsl ? "selected" : null;
                PointColorSurface.Visibility = toolMode == EditorToolMode.PointColor ? Visibility.Visible : Visibility.Collapsed;
                PointColorEditor.IsEnabled = file != null && !exporting && !hdrEditing;
                PointColorCategory.IsEnabled = file != null && !exporting && !hdrEditing;
                PointColorCategory.Tag = toolMode == EditorToolMode.PointColor ? "selected" : null;
                SelectiveColorSurface.Visibility = toolMode == EditorToolMode.SelectiveColor ? Visibility.Visible : Visibility.Collapsed;
                SelectiveColorEditor.IsEnabled = file != null && !exporting && !hdrEditing;
                SelectiveColorCategory.IsEnabled = file != null && !exporting && !hdrEditing;
                SelectiveColorCategory.Tag = toolMode == EditorToolMode.SelectiveColor ? "selected" : null;
                BwMixerSurface.Visibility = toolMode == EditorToolMode.BwMixer ? Visibility.Visible : Visibility.Collapsed;
                BwMixerEditor.IsEnabled = file != null && !exporting && !hdrEditing;
                BwMixerCategory.IsEnabled = file != null && !exporting && !hdrEditing;
                BwMixerCategory.Tag = toolMode == EditorToolMode.BwMixer ? "selected" : null;
                CalibrationSurface.Visibility = toolMode == EditorToolMode.CameraCalibration ? Visibility.Visible : Visibility.Collapsed;
                CalibrationEditor.IsEnabled = file != null && !exporting && !hdrEditing;
                CalibrationCategory.IsEnabled = file != null && !exporting && !hdrEditing;
                CalibrationCategory.Tag = toolMode == EditorToolMode.CameraCalibration ? "selected" : null;
                WhiteBalanceSurface.Visibility = toolMode == EditorToolMode.WhiteBalance ? Visibility.Visible : Visibility.Collapsed;
                WhiteBalanceEditor.IsEnabled = file != null && !exporting;
                WhiteBalanceCategory.IsEnabled = file != null && !exporting;
                WhiteBalanceCategory.Tag = toolMode == EditorToolMode.WhiteBalance ? "selected" : null;
                AutoExposureButton.Visibility = selectedHdrRenditionParameter == null && selectedToneParameter == null &&
                    selectedAtmosphereParameter == null && selectedParameter == Parameter.Exposure ? Visibility.Visible : Visibility.Collapsed;
                AutoExposureButton.IsEnabled = CanAutoExpose;
                DenoiseEditor.Visibility = toolMode == EditorToolMode.Denoise ? Visibility.Visible : Visibility.Collapsed;
                DenoiseSurface.Visibility = DenoiseEditor.Visibility;
                DenoiseEditor.IsEnabled = file != null && !exporting;
                PhotoEffectsSurface.Visibility = toolMode == EditorToolMode.PhotoEffects ? Visibility.Visible : Visibility.Collapsed;
                PhotoEffectsEditor.IsEnabled = file != null && !exporting;
                AnalogDarkroomEditor.Visibility = AnalogBridge.IsAvailable && !hdrEditing ? Visibility.Visible : Visibility.Collapsed;
                AnalogDarkroomEditor.IsEnabled = file != null && !exporting && !canvasController.Transform.Active;
                DenoiseCategory.Tag = toolMode == EditorToolMode.Denoise ? "selected" : null;
                FilmCategory.Tag = toolMode == EditorToolMode.Film ? "selected" : null;
                FilmCategory.IsEnabled = !hdrEditing && !exporting;
                FilmCategoryRing.Selected = toolMode == EditorToolMode.Film;
                FilmCategoryRing.InvalidateVisual();
                if (toolPaletteBuilder.ImportLookButton != null) toolPaletteBuilder.ImportLookButton.IsEnabled = !exporting;
                UnreadableLooksPanel.IsEnabled = !exporting && !canvasController.Transform.Active;
                if (toolPaletteBuilder.PresetLibraryButton != null) toolPaletteBuilder.PresetLibraryButton.IsEnabled = !exporting && !inspectorController.TransferPreparing;
                ExposureMode.SelectedIndex = settings.ExposureMode;
                ProcessingVersion.SelectedIndex = settings.Processing.Version - 1;
                ProcessingVersion.IsEnabled = file != null && !exporting && !canvasController.Transform.Active && inspectorController.PendingAllReset == null;
                RefreshProcessingMigrationControls();
                ExposureMode.IsEnabled = ResetAllButton.IsEnabled = file != null && !exporting;
                ExposureMode.IsEnabled = ExposureMode.IsEnabled && !raster && !hdrEditing && !canvasController.Transform.Active && !PhotoInput.IsNormalX3f(file, settings);
                X3fSettingsPanel.Visibility = PhotoInput.IsX3f(file) ? Visibility.Visible : Visibility.Collapsed;
                X3fRendering.SelectedIndex = (int)settings.X3fMode;
                X3fRendering.IsEnabled = file != null && !exporting && !canvasController.Transform.Active;
                X3fNormalOption.IsEnabled = RenderEngine.X3fAvailable;
                X3fDescription.Text = Loc.Text(settings.X3fMode == X3fMode.Normal ? "以文件保存的显影为基准，白平衡作相对调整。" : "保留旧版的特殊色彩。");
                AsShotButton.IsEnabled = file != null && !exporting && settings.AsShot != null && !canvasController.Transform.Active;
                DraftActions.Visibility = canvasController.Transform.Active ? Visibility.Visible : Visibility.Collapsed;
            }

            void UpdateCategoryRings()
            {
                if (toolMode == EditorToolMode.Geometry || !dragFastPath)
                {
                    var geom = canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry
                        ? canvasController.Transform.Geometry : settings.Geometry;
                    GeometryCategoryRing.Selected = toolMode == EditorToolMode.Geometry && !GeometryEditor.ShowPerspective;
                    GeometryCategoryRing.Progress = (geom with { PerspectiveHorizontal = 0, PerspectiveVertical = 0 }).IsIdentity ? 0 : 1;
                    GeometryCategoryRing.InvalidateVisual();
                    PerspectiveCategoryRing.Selected = toolMode == EditorToolMode.Geometry && GeometryEditor.ShowPerspective;
                    PerspectiveCategoryRing.Progress = geom.PerspectiveHorizontal != 0 || geom.PerspectiveVertical != 0 ? 1 : 0;
                    PerspectiveCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.ColorGrading || !dragFastPath)
                {
                    GradingCategoryRing.Selected = toolMode == EditorToolMode.ColorGrading;
                    GradingCategoryRing.Progress = settings.EditingGrading.IsDefault ? 0 : 1;
                    GradingCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.Hsl || !dragFastPath)
                {
                    HslCategoryRing.Selected = toolMode == EditorToolMode.Hsl;
                    HslCategoryRing.Progress = settings.EditingHsl.IsIdentity ? 0 : 1;
                    HslCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.PointColor || !dragFastPath)
                {
                    PointColorCategoryRing.Selected = toolMode == EditorToolMode.PointColor;
                    PointColorCategoryRing.Progress = settings.PointColor.IsDefault ? 0 : 1;
                    PointColorCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.SelectiveColor || !dragFastPath)
                {
                    SelectiveColorCategoryRing.Selected = toolMode == EditorToolMode.SelectiveColor;
                    SelectiveColorCategoryRing.Progress = settings.SelectiveColor.IsDefault ? 0 : 1;
                    SelectiveColorCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.BwMixer || !dragFastPath)
                {
                    BwMixerCategoryRing.Selected = toolMode == EditorToolMode.BwMixer;
                    BwMixerCategoryRing.Progress = settings.BwMixer.IsDefault ? 0 : 1;
                    BwMixerCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.CameraCalibration || !dragFastPath)
                {
                    CalibrationCategoryRing.Selected = toolMode == EditorToolMode.CameraCalibration;
                    CalibrationCategoryRing.Progress = settings.Calibration.IsDefault ? 0 : 1;
                    CalibrationCategoryRing.InvalidateVisual();
                }
                if (toolMode == EditorToolMode.WhiteBalance || !dragFastPath)
                {
                    WhiteBalanceCategoryRing.Selected = toolMode == EditorToolMode.WhiteBalance;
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
                    DenoiseCategoryRing.Selected = toolMode == EditorToolMode.Denoise;
                    DenoiseCategoryRing.Progress = hdrEditing ? settings.HDR!.DetailSettings.Denoise : settings.Denoise.Enabled ? 1 : 0;
                    DenoiseCategoryRing.InvalidateVisual();
                }
            }

            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.Lens))
                LensEditor.Refresh(PreviewLens, previewController.Result?.Lens, !raster);
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.Geometry))
                GeometryEditor.Refresh(canvasController.Transform.Active ? canvasController.Transform.Geometry : settings.Geometry);
            if (InspectorModificationCache.ShouldRefreshSubEditor(currentTool == EditorAdjustmentTool.ToneCurve))
            {
                CurveEditor.Refresh(settings.EditingCurve, ParameterSpec.All[(int)Parameter.ToneCurve].ToDisplay(settings[Parameter.ToneCurve]), (file, openRevision, hdrEditing), hdrEditing);
                RefreshCurveTarget();
            }
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.ColorGrading))
                GradingEditor.Refresh(settings.EditingGrading, (file, openRevision, hdrEditing));
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.Hsl))
            {
                HslEditor.Refresh(settings.EditingHsl);
                RefreshHslTarget();
            }
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.PointColor))
                RefreshPointColorPanel();
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.SelectiveColor))
                SelectiveColorEditor.Refresh(settings.SelectiveColor, (file, openRevision, hdrEditing));
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.BwMixer))
                BwMixerEditor.Refresh(settings.BwMixer, (file, openRevision, hdrEditing));
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.CameraCalibration))
                CalibrationEditor.Refresh(settings.Calibration, (file, openRevision, hdrEditing));
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.WhiteBalance))
                RefreshWbProbe();
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.Denoise))
            {
                DenoiseEditor.Refresh(settings.Denoise, hdrEditing ? settings.HDR!.DetailSettings.Denoise : null);
                RefreshAIControls();
            }
            if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.PhotoEffects))
                PhotoEffectsEditor.Refresh(settings.EditingEffects, inspectorController.SelectedEffect, settings.FilmOptics, hdrEditing);
            if (AnalogBridge.IsAvailable && !hdrEditing && InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.Film))
                AnalogDarkroomEditor.Refresh(settings.OpticalDiffusionJson, settings.FilmEmulsionJson, settings.Lens.FocalLength, settings.Lens.CropFactor);
            UpdateCategoryRings();

            if (!dragFastPath)
            {
                foreach (var (tool, controls) in toolPaletteBuilder.EffectToolButtons)
                {
                    var selected = toolMode == EditorToolMode.PhotoEffects && inspectorController.SelectedEffect == tool;
                    controls.Button.Tag = selected ? "selected" : null;
                    controls.Ring.Selected = selected;
                    controls.Ring.Progress = settings.IsEffectDefault(tool == PhotoEffectTool.Vignette) ? 0 : 1;
                    controls.Ring.InvalidateVisual();
                }
                foreach (var (id, controls) in toolPaletteBuilder.ToolButtons)
                    ToolPaletteBuilder.UpdateParameterToolRing(id, controls, file != null, exporting, hdrEditing, toolMode, selectedHdrRenditionParameter, selectedToneParameter, selectedAtmosphereParameter, selectedParameter, settings);
                foreach (var (id, controls) in toolPaletteBuilder.ToneToolButtons)
                    ToolPaletteBuilder.UpdateToneToolRing(id, controls, currentTool, file != null, exporting, hdrEditing, settings);
                foreach (var (id, controls) in toolPaletteBuilder.AtmosphereToolButtons)
                    ToolPaletteBuilder.UpdateAtmosphereToolRing(id, controls, currentTool, file != null, exporting, hdrEditing, settings);
                foreach (var (id, controls) in toolPaletteBuilder.HdrRenditionToolButtons)
                    ToolPaletteBuilder.UpdateHdrRenditionToolRing(id, controls, currentTool, file != null, exporting, hdrEditing, settings);
                foreach (var pair in toolPaletteBuilder.FilmButtons)
                {
                    var selected = pair.Key == (documentController.Lut ?? "");
                    pair.Value.Tag = selected ? "selected" : null;
                    AutomationProperties.SetItemStatus(pair.Value, selected ? Loc.Text("已应用") : "");
                }
                var lookTitle = LookTitle;
                ActiveFilm.Text = InspectorLook.Text = lookTitle;
                FilmLabelText.Text = Loc.Text("调整后");
                ActiveFilm.ToolTip = InspectorLook.ToolTip = lookTitle;
                NeutralLabel.Visibility = FilmLabel.Visibility = previewController.Compare && previewController.Result != null ? Visibility.Visible : Visibility.Collapsed;
                ClippingButton.Tag = previewController.Clipping ? "selected" : null;
                InfoButton.Tag = documentController.PhotoInfoMode == PhotoInfoMode.Hidden ? null : "selected";
            }
            else
            {
                if (toolMode == EditorToolMode.PhotoEffects && toolPaletteBuilder.EffectToolButtons.TryGetValue(inspectorController.SelectedEffect, out var effectControls))
                {
                    effectControls.Button.Tag = "selected";
                    effectControls.Ring.Selected = true;
                    effectControls.Ring.Progress = settings.IsEffectDefault(inspectorController.SelectedEffect == PhotoEffectTool.Vignette) ? 0 : 1;
                    effectControls.Ring.InvalidateVisual();
                }
                else if (selectedHdrRenditionParameter is { } hdrId && toolPaletteBuilder.HdrRenditionToolButtons.TryGetValue(hdrId, out var hdrControls))
                    ToolPaletteBuilder.UpdateHdrRenditionToolRing(hdrId, hdrControls, currentTool, file != null, exporting, hdrEditing, settings);
                else if (selectedAtmosphereParameter is { } atmoId && toolPaletteBuilder.AtmosphereToolButtons.TryGetValue(atmoId, out var atmoControls))
                    ToolPaletteBuilder.UpdateAtmosphereToolRing(atmoId, atmoControls, currentTool, file != null, exporting, hdrEditing, settings);
                else if (selectedToneParameter is { } toneId && toolPaletteBuilder.ToneToolButtons.TryGetValue(toneId, out var toneControls))
                    ToolPaletteBuilder.UpdateToneToolRing(toneId, toneControls, currentTool, file != null, exporting, hdrEditing, settings);
                else if (toolPaletteBuilder.ToolButtons.TryGetValue(selectedParameter, out var toolControls))
                    ToolPaletteBuilder.UpdateParameterToolRing(selectedParameter, toolControls, file != null, exporting, hdrEditing, toolMode, selectedHdrRenditionParameter, selectedToneParameter, selectedAtmosphereParameter, selectedParameter, settings);
            }
            ResetParameterButton.IsEnabled = ResetGroupButton.IsEnabled = canAdjust;
            ApplyDraftButton.IsEnabled = CanApplyTransform;
            if (!dragFastPath || LookStrengthRow.Visibility == Visibility.Visible)
            {
                var strength = ParameterSpec.All[(int)Parameter.Strength];
                LookStrengthRow.Refresh(
                    Loc.Text("外观强度"),
                    NumericRange.For(strength),
                    strength.ToDisplay(settings[Parameter.Strength]),
                    strength.ToDisplay(settings.Default(Parameter.Strength)),
                    strength.Unit,
                    enabled: file != null && documentController.Lut != null && !exporting && !canvasController.Transform.Active,
                    inputScope: Parameter.Strength);
            }
            if (!dragFastPath || HdrLookPanel.Visibility == Visibility.Visible)
                RefreshInlineHDRLook();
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
                ToolPaletteBuilder.RefreshUnavailableToolReasons(Tools, file, settings, exporting, LensCategory, WhiteBalanceCategory, GeometryCategory, FilmCategory, MasterRecipeCategory);
        }
        finally { documentController.Syncing = false; }
    }

    private void UpdateBusy()
    {
        var schedulerBusy = previewController.Scheduler.Busy;
        var exporting = documentController.Exporting;
        var file = documentController.File;
        var result = previewController.Result;
        var renderFailed = documentController.RenderFailed;

        workspaceController.PhotoPreviewsInstance?.SetPaused(schedulerBusy || exporting || workspaceController.AiJob.State.IsRunning);
        MenuCollection.IsEnabled = CollectionReturn.IsEnabled = !CollectionBusy;
        CollectionReturn.Visibility = workspaceController.Collection.CurrentID != null ? Visibility.Visible : Visibility.Collapsed;
        var exportReady = ShowsPhotoWorkspace && inspectorController.PendingAllReset == null && !AIBlocksOutput &&
            documentController.ExactReady && !schedulerBusy && !previewResize.IsEnabled && !exporting &&
            result != null && LookAvailable && !canvasController.Transform.Active;
        ExportJpeg.IsEnabled = ExportSdrJpeg.IsEnabled = ExportPng.IsEnabled = ExportDng.IsEnabled = BatchExportMenu.IsEnabled = exportReady;
        ExportHdrJpeg.IsEnabled = exportReady && documentController.Settings.IsHDREditing;
        ViewBatchMenu.IsEnabled = CurrentBatch != null;
        MenuViewBatch.IsEnabled = ViewBatchMenu.IsEnabled;
        AutoExposureButton.IsEnabled = MenuAutoExposure.IsEnabled = CanAutoExpose;
        MenuAsShot.IsEnabled = AsShotButton.IsEnabled;
        ExportButton.IsEnabled = ExportJpeg.IsEnabled || ExportHdrJpeg.IsEnabled || ExportSdrJpeg.IsEnabled || ExportPng.IsEnabled || ExportDng.IsEnabled || ViewBatchMenu.IsEnabled;
        MenuExport.IsEnabled = ExportJpeg.IsEnabled;
        MenuBatch.IsEnabled = BatchExportMenu.IsEnabled;
        ApplyDraftButton.IsEnabled = CanApplyTransform;
        QueuePendingReset();
        MenuImportLook.IsEnabled = !exporting;
        RefreshWorkspaceAvailability();
        RefreshHistogramWorkspace();
        ClippingButton.IsEnabled = InfoButton.IsEnabled = file != null && !exporting && ShowsPhotoWorkspace;
        ZoomButton.IsEnabled = file != null && !exporting && ShowsPhotoWorkspace && !canvasController.Transform.Active;
        CompareButton.IsEnabled = CompareModeButton.IsEnabled = file != null && !exporting && !canvasController.Transform.Active && ShowsPhotoWorkspace;
        AdjustmentPanel.IsEnabled = !exporting;
        GpuMode.IsEnabled = !exporting;
        var busy = (schedulerBusy && previewController.Scheduler.Revision != previewController.QuietViewportRevision) ||
            previewResize.IsEnabled || workspaceController.AiJob.State.IsRunning || documentController.ProcessingMigrationBusy;
        BusyIndicator.Visibility = busy ? Visibility.Visible : Visibility.Collapsed;
        BusyAnimation.Visibility = SystemParameters.ClientAreaAnimation ? Visibility.Visible : Visibility.Collapsed;
        BusyStill.Visibility = SystemParameters.ClientAreaAnimation ? Visibility.Collapsed : Visibility.Visible;
        AutomationProperties.SetItemStatus(BusyIndicator, Loc.Text(busy ? "正在显影…" : renderFailed ? "预览未更新" : "预览已更新"));
        RetryButton.Visibility = renderFailed && !schedulerBusy && !exporting ? Visibility.Visible : Visibility.Collapsed;
        var showStaleBanner = file != null && renderFailed && result != null && !schedulerBusy && !exporting && ShowsPhotoWorkspace;
        CanvasErrorBanner.Visibility = showStaleBanner ? Visibility.Visible : Visibility.Collapsed;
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
            renderFailed ? Status.Text :
            !documentController.ExactReady || schedulerBusy || previewResize.IsEnabled ? Loc.Text("请等待预览完成后导出。") : Loc.Text("导出");
        ToolTipService.SetShowOnDisabled(ExportButton, true);
        ToolTipService.SetShowOnDisabled(ExportJpeg, true);
        ToolTipService.SetShowOnDisabled(ExportHdrJpeg, true);
        ToolTipService.SetShowOnDisabled(ExportSdrJpeg, true);
        ToolTipService.SetShowOnDisabled(ExportPng, true);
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
