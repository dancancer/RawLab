using System.Windows;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public partial class MainWindow
{
    private readonly SemaphoreSlim localMaskOverlayGate = new(1, 1);
    private bool showMaskOverlay = true;
    private long maskOverlayRequestEpoch;
    private CancellationTokenSource? maskOverlayCts;
    private (string Path, LocalMaskStackSettings Masks, GeometrySettings Geometry, int LayerIndex, int Edge, long EditRevision, string? Lut, BitmapSource Bitmap)? cachedMaskOverlay;

    internal static int ResolveMaskOverlayEdge(int previewLongEdge) =>
        previewLongEdge <= 0 ? 1600 : Math.Clamp(previewLongEdge, 256, 1600);

    private void InitializeLocalTools()
    {
        MaskEditor.SetOverlayChecked(showMaskOverlay);
        MaskEditor.BindSubject(SubjectMask);
        InitializeObjectSelect();

        MaskEditor.StackChanged += (nextStack, commit) => ApplyMaskStackEdit(nextStack, commit && !JoinsLocalDrag);
        MaskEditor.SelectionChanging += () => ResultCanvas.CancelLocalDrag();
        MaskEditor.ObjectSelectDismissRequested += CloseObjectSelect;
        MaskEditor.ShowOverlayChanged += show =>
        {
            showMaskOverlay = show;
            RefreshLocalTools();
        };
        MaskEditor.ResetAllRequested += () => RequestReset(new(EditorResetKind.LocalMasks));
        MaskEditor.DuplicateLayerRequested += (index, invert) => _ = DuplicateMaskLayer(index, invert);
        MaskEditor.ToggleIsolateLayerRequested += ToggleIsolateMaskLayer;
        MaskEditor.ExitIsolationRequested += () => ExitMaskLayerIsolation(reschedule: true);
        MaskEditor.SelectionChanged += (_, _) => RefreshLocalTools();
        MaskEditor.BrushToolChanged += RefreshLocalTools;
        MaskEditor.RangeEyedropperRequested += mode =>
        {
            if (mode is { } m && CanUseMaskRangeEyedropper)
            {
                ActivateCanvasProbe(m);
            }
            else
            {
                canvasController.CanvasProbes.Deactivate(CanvasProbeMode.MaskLuminanceRange);
                canvasController.CanvasProbes.Deactivate(CanvasProbeMode.MaskColorRange);
            }
            RefreshMaskEyedropperState();
        };

        SpotHealEditor.SettingsChanged += (nextHeal, commit) => ApplySpotHealEdit(nextHeal, commit && !JoinsLocalDrag);
        SpotHealEditor.SelectionChanging += () => ResultCanvas.CancelLocalDrag();
        SpotHealEditor.ResetAllRequested += () => RequestReset(new(EditorResetKind.SpotHeal));
        SpotHealEditor.SelectionChanged += _ => RefreshLocalTools();
        SpotHealEditor.ActiveToolChanged += RefreshLocalTools;

        ResultCanvas.MaskStackChangedFromCanvas += (nextStack, commit) => ApplyMaskStackEdit(nextStack, commit);
        ResultCanvas.SpotHealChangedFromCanvas += (nextHeal, selIndex, commit) =>
        {
            // 选中会按已写入的设置刷新画布，所以先写入；反过来画布总慢一步，松手时污点退回上一次移动的位置。
            ApplySpotHealEdit(nextHeal, commit);
            SpotHealEditor.SelectItem(selIndex);
        };
        ResultCanvas.SpotSelectionChangedFromCanvas += selIndex => SpotHealEditor.SelectItem(selIndex);
        ResultCanvas.LocalDragCancelled += CancelEditGesture;
        ResultCanvas.MaskRangeEyedropperClicked += SampleMaskRangeAt;
        ResultCanvas.MaskRangeEyedropperCancelled += CancelMaskRangeEyedropper;
        ResultCanvas.MaskRangeEyedropperRejected += CancelMaskRangeEyedropper;
    }

    // 拖动的预览已经在设置里，这时单独保存快捷键或面板的改动会把预览一起存下，再按 Esc 也撤不回；并入拖动，一起保存或撤回。
    private bool JoinsLocalDrag => ResultCanvas.LocalDragActive && documentController.EditGesture != null;

    private LocalCanvasEditMode LocalCanvasMode =>
        documentController.File == null || documentController.Settings.IsHDREditing || canvasController.Transform.Active
            ? LocalCanvasEditMode.None
            : inspectorController.ToolMode switch
            {
                EditorToolMode.LocalMasks => LocalCanvasEditMode.LocalMasks,
                EditorToolMode.SpotHeal => LocalCanvasEditMode.SpotHeal,
                _ => LocalCanvasEditMode.None
            };

    // 助手接管期间画布上不能改照片。“选取物体”看的是上面那个：接管不关掉已经打开的会话。
    private LocalCanvasEditMode EditableLocalCanvasMode => IsAgentTakeoverLocked ? LocalCanvasEditMode.None : LocalCanvasMode;

    private bool CanUseMaskRangeEyedropper =>
        documentController.File != null &&
        !documentController.Closing &&
        !documentController.Exporting &&
        !documentController.Settings.IsHDREditing &&
        !canvasController.Transform.Active &&
        !IsAgentTakeoverLocked &&
        previewController.Result != null;

    private void LocalMaskToolClicked(object sender, RoutedEventArgs e) =>
        SelectLocalToolMode(EditorToolMode.LocalMasks, keepCategoryOpen: true);

    private void SpotHealToolClicked(object sender, RoutedEventArgs e) =>
        SelectLocalToolMode(EditorToolMode.SpotHeal, keepCategoryOpen: true);

    internal void ToggleSpotHealShortcut()
    {
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null ||
            documentController.Settings.IsHDREditing || previewController.Result == null)
            return;
        if (workspaceController.WorkspaceLayout.Mode != WorkspaceMode.Editing)
            SwitchWorkspace(WorkspaceMode.Editing);
        if (!ShowsInspector)
        {
            workspaceController.WorkspaceLayout.ShowInspector();
            RefreshWorkspace();
        }
        if (inspectorController.ToolMode == EditorToolMode.SpotHeal)
        {
            CancelAllCanvasProbes();
            CancelParameterInputs();
            CancelEditGesture();
            ExitLocalToolMode(collapseExclusiveGroup: false);
            RefreshControls();
            return;
        }
        SelectLocalToolMode(EditorToolMode.SpotHeal, keepCategoryOpen: true);
    }

    internal void ActivateLocalMaskShortcut(LocalMaskComponentKind kind)
    {
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null ||
            documentController.Settings.IsHDREditing || previewController.Result == null)
            return;
        if (inspectorController.ToolMode == EditorToolMode.LocalMasks && MaskEditor.SelectedComponentKind == kind)
        {
            CancelAllCanvasProbes();
            CancelParameterInputs();
            CancelEditGesture();
            ExitLocalToolMode(collapseExclusiveGroup: false);
            RefreshControls();
            return;
        }
        if (workspaceController.WorkspaceLayout.Mode != WorkspaceMode.Editing)
            SwitchWorkspace(WorkspaceMode.Editing);
        if (!ShowsInspector)
        {
            workspaceController.WorkspaceLayout.ShowInspector();
            RefreshWorkspace();
        }
        if (inspectorController.ToolMode != EditorToolMode.LocalMasks)
            SelectLocalToolMode(EditorToolMode.LocalMasks, keepCategoryOpen: true);
        if (inspectorController.ToolMode == EditorToolMode.LocalMasks)
            MaskEditor.ActivateComponentKind(kind);
    }

    internal void SelectLocalCategory()
    {
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null ||
            documentController.Settings.IsHDREditing || !ResolveTransformDraft())
            return;

        if (inspectorController.IsLocalCategoryActive)
        {
            CancelAllCanvasProbes();
            CancelParameterInputs();
            CancelEditGesture();
            ExitLocalToolMode(collapseExclusiveGroup: true);
            RefreshControls();
            return;
        }

        var target = inspectorController.LastActiveLocalToolMode is EditorToolMode.LocalMasks or EditorToolMode.SpotHeal
            ? inspectorController.LastActiveLocalToolMode
            : EditorToolMode.LocalMasks;
        SelectLocalToolMode(target, keepCategoryOpen: true);
    }

    private void SelectLocalToolMode(EditorToolMode mode, bool keepCategoryOpen = false)
    {
        if (documentController.File == null || documentController.Exporting || inspectorController.PendingAllReset != null ||
            documentController.Settings.IsHDREditing || !ResolveTransformDraft())
            return;
        CancelAllCanvasProbes();
        CancelParameterInputs();
        CancelEditGesture();
        if (inspectorController.QuickPresetsVisible)
            CloseQuickPresets(restoreSuspended: false, refresh: false);
        if (inspectorController.ToolMode == mode)
        {
            if (keepCategoryOpen)
            {
                inspectorController.LocalGroupExpanded = true;
                inspectorController.ApplyToolSelection(EditorAdjustmentRules.NormalizeTool(inspectorController.CurrentTool, documentController.Settings.IsHDREditing));
            }
            else
            {
                ExitLocalToolMode(collapseExclusiveGroup: false);
            }
            RefreshControls();
            return;
        }
        if (InspectorExpansionRules.AllowsToolCoExpansion(inspectorController.ExpansionMode))
        {
            inspectorController.SuspendForModal();
            inspectorController.ExpandedGroup = null;
        }
        inspectorController.LocalGroupExpanded = true;
        inspectorController.LastActiveLocalToolMode = mode;
        inspectorController.ToolMode = mode;
        RefreshControls();
    }

    private void ExitLocalToolMode(bool collapseExclusiveGroup = false)
    {
        var hdrEditing = documentController.Settings.IsHDREditing;
        inspectorController.LocalGroupExpanded = false;
        if (InspectorExpansionRules.AllowsToolCoExpansion(inspectorController.ExpansionMode))
        {
            inspectorController.RestoreFromModalAndApply(hdrEditing);
            return;
        }
        inspectorController.ApplyToolSelection(EditorAdjustmentRules.NormalizeTool(inspectorController.CurrentTool, hdrEditing));
        if (collapseExclusiveGroup)
            inspectorController.ExpandedGroup = null;
    }

    private void ApplyMaskStackEdit(LocalMaskStackSettings nextStack, bool commit)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting ||
            canvasController.Transform.Active || documentController.Settings.IsHDREditing)
            return;

        if (!commit)
        {
            if (documentController.EditGesture == null) BeginEditGesture();
            documentController.Interacting = true;
        }
        else
        {
            documentController.EditGesture = null;
            documentController.Interacting = false;
        }

        var previous = documentController.Settings.LocalMasks;
        documentController.Settings.LocalMasks = nextStack;
        if (nextStack.Layers.Count < previous.Layers.Count ||
            nextStack.Layers.Sum(l => l.Components.Count) < previous.Layers.Sum(l => l.Components.Count))
            subjectMask?.ClearStackFullNotice();
        SyncMaskLayerIsolation(allowReschedule: false);
        InvalidateMaskOverlayCache();
        // 先换编辑版本再刷新：RefreshControls 请求的蒙版区域只认当时的版本，照片不重新渲染时也没有第二次请求。
        MarkEdited();
        RefreshControls();
        if (assistantSidebarVisible) RefreshAssistantPanel();
        if (!previewController.CoversMaskChange(PreviewHost)) Schedule();
    }

    private void ApplySpotHealEdit(SpotHealSettings nextHeal, bool commit)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting ||
            canvasController.Transform.Active || documentController.Settings.IsHDREditing)
            return;

        if (!commit)
        {
            if (documentController.EditGesture == null) BeginEditGesture();
            documentController.Interacting = true;
        }
        else
        {
            documentController.EditGesture = null;
            documentController.Interacting = false;
        }

        documentController.Settings.SpotHeal = nextHeal;
        RefreshControls();
        MarkEdited();
        Schedule();
    }

    private void RefreshLocalTools()
    {
        var file = documentController.File;
        var exporting = documentController.Exporting;
        var settings = documentController.Settings;
        var hdrEditing = settings.IsHDREditing;
        var toolMode = inspectorController.ToolMode;
        SyncMaskLayerIsolation(allowReschedule: true);
        SyncSubjectMask();
        MaskEditor.SetLayerActionState(ActiveIsolatedMaskLayerId, CanDuplicateMaskLayer, DuplicateMaskLayerDisabledReason);

        var locked = IsAgentTakeoverLocked;
        LocalMaskToolButton.IsEnabled = file != null && !exporting && !hdrEditing && !locked;
        LocalMaskToolButton.ToolTip = Loc.Text(hdrEditing ? "HDR 模式暂不支持局部蒙版与污点修复" : "局部蒙版");
        LocalMaskToolButton.Tag = toolMode == EditorToolMode.LocalMasks ? "selected" : null;
        LocalMaskToolRing.Selected = toolMode == EditorToolMode.LocalMasks;
        LocalMaskToolRing.Progress = settings.LocalMasks.IsDefault ? 0 : 1;
        LocalMaskToolRing.InvalidateVisual();

        SpotHealToolButton.IsEnabled = file != null && !exporting && !hdrEditing && !locked;
        MaskEditor.IsEnabled = !locked;
        SpotHealEditor.IsEnabled = !locked;
        SpotHealToolButton.ToolTip = Loc.Text(hdrEditing ? "HDR 模式暂不支持局部蒙版与污点修复" : "污点修复");
        SpotHealToolButton.Tag = toolMode == EditorToolMode.SpotHeal ? "selected" : null;
        SpotHealToolRing.Selected = toolMode == EditorToolMode.SpotHeal;
        SpotHealToolRing.Progress = settings.SpotHeal.IsDefault ? 0 : 1;
        SpotHealToolRing.InvalidateVisual();

        var highlightedMode = inspectorController.ExpansionMode != InspectorExpansionMode.Exclusive;
        InspectorExpansionModeButton.IsEnabled = !exporting && inspectorController.PendingAllReset == null;
        InspectorExpansionModeButton.Tag = highlightedMode ? "selected" : null;
        var modeStatus = Loc.Text(InspectorExpansionRules.TitleKey(inspectorController.ExpansionMode));
        InspectorExpansionModeButton.ToolTip = $"{Loc.Text("面板展开模式")} · {modeStatus}";
        System.Windows.Automation.AutomationProperties.SetItemStatus(InspectorExpansionModeButton, modeStatus);

        ResultCanvas.SetLocalOverlayState(
            EditableLocalCanvasMode,
            showMaskOverlay && !hdrEditing && toolMode == EditorToolMode.LocalMasks,
            settings.LocalMasks,
            MaskEditor.SelectedLayerIndex,
            MaskEditor.SelectedComponentIndex,
            settings.SpotHeal,
            SpotHealEditor.SelectedIndex,
            settings.Geometry,
            MaskEditor.ActiveBrushRadius,
            MaskEditor.ActiveBrushFeather,
            MaskEditor.ActiveBrushFlow,
            MaskEditor.ActiveBrushDensity,
            MaskEditor.ActiveBrushErase,
            MaskEditor.ActiveBrushAutoMask,
            SpotHealEditor.ActiveMode,
            SpotHealEditor.ActiveSourceMode,
            SpotHealEditor.ActiveRadius,
            SpotHealEditor.ActiveFeather,
            SpotHealEditor.ActiveOpacity);

        RefreshMaskEyedropperState();
        SyncMaskOverlayBitmap();
    }

    private void RefreshLocalSubEditors(EditorToolMode toolMode)
    {
        var file = documentController.File;
        var openRev = documentController.OpenRevision;
        var settings = documentController.Settings;
        var hdrEditing = settings.IsHDREditing;
        var exporting = documentController.Exporting;

        if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.LocalMasks))
        {
            MaskEditor.IsEnabled = file != null && !exporting && !IsAgentTakeoverLocked;
            MaskEditor.SetHistogramBins(Histogram.Bins);
            MaskEditor.SetOverlayChecked(showMaskOverlay);
            MaskEditor.SetLayerActionState(ActiveIsolatedMaskLayerId, CanDuplicateMaskLayer, DuplicateMaskLayerDisabledReason);
            MaskEditor.Refresh(settings.LocalMasks, (file, openRev, hdrEditing), hdrEditing);
        }

        if (InspectorModificationCache.ShouldRefreshSubEditor(toolMode == EditorToolMode.SpotHeal))
        {
            SpotHealEditor.IsEnabled = file != null && !exporting && !IsAgentTakeoverLocked;
            SpotHealEditor.Refresh(settings.SpotHeal, (file, openRev, hdrEditing), hdrEditing);
        }
    }

    private void RefreshMaskEyedropperState()
    {
        var activeMode = canvasController.CanvasProbes.ActiveMode;
        var canUse = CanUseMaskRangeEyedropper && inspectorController.ToolMode == EditorToolMode.LocalMasks;
        ResultCanvas.MaskRangeEyedropperEnabled = canUse && canvasController.CanvasProbes.IsMaskRange;
        MaskEditor.SetEyedropperState(canUse ? activeMode : CanvasProbeMode.None);
    }

    private void CancelMaskRangeEyedropper()
    {
        if (!canvasController.CanvasProbes.IsMaskRange && !ResultCanvas.MaskRangeEyedropperEnabled) return;
        canvasController.CanvasProbes.Deactivate(CanvasProbeMode.MaskLuminanceRange);
        canvasController.CanvasProbes.Deactivate(CanvasProbeMode.MaskColorRange);
        RefreshMaskEyedropperState();
    }

    private async void SampleMaskRangeAt(Point normPoint)
    {
        var probeMode = canvasController.CanvasProbes.ActiveMode;
        if (!CanUseMaskRangeEyedropper ||
            probeMode is not (CanvasProbeMode.MaskLuminanceRange or CanvasProbeMode.MaskColorRange) ||
            documentController.File is not { } file)
        {
            CancelMaskRangeEyedropper();
            return;
        }

        var settingsSnapshot = documentController.Settings.Clone();
        var lut = documentController.Lut;
        var openRev = (ulong)documentController.OpenRevision;
        var editRev = (ulong)documentController.EditRevision;
        var edge = Math.Max(256, ResultCanvas.PreviewLongEdge);
        var layerIdx = MaskEditor.SelectedLayerIndex;
        var compIdx = MaskEditor.SelectedComponentIndex;

        var gpuMode = RequestedGpuMode;
        var aiBackend = RequestedAIBackend;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        RenderEngine.Stage4RangeSample? sample = null;
        try
        {
            sample = await Task.Run(async () =>
            {
                await localMaskOverlayGate.WaitAsync().ConfigureAwait(false);
                try
                {
                    using var engine = CreateRenderEngine(gpuMode: gpuMode, aiBackend: aiBackend, aiDeviceID: aiDevice);
                    return engine.SampleStage4RangeProbe(
                        file,
                        settingsSnapshot,
                        lut,
                        edge,
                        new HslTargetRevision(openRev, editRev),
                        normPoint.X,
                        normPoint.Y);
                }
                finally
                {
                    localMaskOverlayGate.Release();
                }
            });
        }
        catch (Exception error)
        {
            if (!documentController.Closing) Report(error);
        }

        CancelMaskRangeEyedropper();
        if (documentController.Closing || documentController.File != file ||
            documentController.Settings.IsHDREditing || IsAgentTakeoverLocked ||
            sample is not { Availability: HslTargetAvailability.Available or HslTargetAvailability.NearGray } s)
            return;

        var layers = documentController.Settings.LocalMasks.Layers.ToList();
        if (layerIdx < 0 || layerIdx >= layers.Count) return;
        var layer = layers[layerIdx];
        if (compIdx < 0 || compIdx >= layer.Components.Count) return;
        var comp = layer.Components[compIdx];
        var comps = layer.Components.ToList();

        if (probeMode == CanvasProbeMode.MaskLuminanceRange && comp.Kind == LocalMaskComponentKind.LuminanceRange)
        {
            var low = Math.Clamp(s.Rec709Luminance - 0.15, 0.0, 1.0);
            var high = Math.Clamp(s.Rec709Luminance + 0.15, low, 1.0);
            comps[compIdx] = comp.With(luminanceRange: (comp.LuminanceRange ?? new()) with { Low = low, High = high });
        }
        else if (probeMode == CanvasProbeMode.MaskColorRange && comp.Kind == LocalMaskComponentKind.ColorRange)
        {
            var hue = double.IsFinite(s.HueDeg) ? Math.Clamp(s.HueDeg, 0.0, 359.999) : 0.0;
            comps[compIdx] = comp.With(colorRange: (comp.ColorRange ?? new()) with
            {
                SrcHue = hue,
                SrcSaturation = Math.Clamp(s.Saturation, 0.0, 1.0),
                SrcLuminance = Math.Clamp(s.Brightness, 0.0, 1.0)
            });
        }
        else
        {
            return;
        }

        layers[layerIdx] = layer.With(components: comps);
        ApplyMaskStackEdit(new LocalMaskStackSettings(layers), commit: true);
    }

    private void InvalidateMaskOverlayCache()
    {
        Interlocked.Increment(ref maskOverlayRequestEpoch);
        maskOverlayCts?.Cancel();
        maskOverlayCts?.Dispose();
        maskOverlayCts = null;
        cachedMaskOverlay = null;
        ResultCanvas.ClearMaskOverlayBitmap();
    }

    private void SyncMaskOverlayBitmap()
    {
        var file = documentController.File;
        var settings = documentController.Settings;
        var hdrEditing = settings.IsHDREditing;
        var toolMode = inspectorController.ToolMode;

        if (!showMaskOverlay || file == null || hdrEditing ||
            toolMode != EditorToolMode.LocalMasks ||
            settings.LocalMasks.IsDefault ||
            canvasController.Transform.Active)
        {
            ResultCanvas.ClearMaskOverlayBitmap();
            return;
        }

        var layerIndex = MaskEditor.SelectedLayerIndex;
        var edge = ResolveMaskOverlayEdge(ResultCanvas.PreviewLongEdge);
        var editRevision = documentController.EditRevision;
        var lut = documentController.Lut;
        if (cachedMaskOverlay is { } cached &&
            string.Equals(cached.Path, file, StringComparison.OrdinalIgnoreCase) &&
            cached.Masks.Equals(settings.LocalMasks) &&
            cached.Geometry == settings.Geometry &&
            cached.LayerIndex == layerIndex &&
            cached.Edge == edge &&
            cached.EditRevision == editRevision &&
            string.Equals(cached.Lut, lut, StringComparison.OrdinalIgnoreCase))
        {
            ResultCanvas.SetMaskOverlayBitmap(cached.Bitmap);
            return;
        }

        ScheduleMaskOverlayRender(file, settings.Clone(), lut, layerIndex, edge, editRevision);
    }

    private async void ScheduleMaskOverlayRender(
        string file,
        Adjustments settingsSnapshot,
        string? lut,
        int layerIndex,
        int edge,
        long editRevision)
    {
        var epoch = Interlocked.Increment(ref maskOverlayRequestEpoch);
        maskOverlayCts?.Cancel();
        maskOverlayCts?.Dispose();
        var cts = new CancellationTokenSource();
        maskOverlayCts = cts;
        var token = cts.Token;

        var layerId = layerIndex >= 0 && layerIndex < settingsSnapshot.LocalMasks.Layers.Count
            ? settingsSnapshot.LocalMasks.Layers[layerIndex].Id
            : null;

        var gpuMode = RequestedGpuMode;
        var aiBackend = RequestedAIBackend;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        try
        {
            var bitmap = await Task.Run(async () =>
            {
                await localMaskOverlayGate.WaitAsync(token).ConfigureAwait(false);
                try
                {
                    token.ThrowIfCancellationRequested();
                    using var engine = CreateRenderEngine(gpuMode: gpuMode, aiBackend: aiBackend, aiDeviceID: aiDevice);
                    return engine.RenderMaskOverlay(
                        file,
                        settingsSnapshot,
                        lut,
                        edge,
                        interactive: false,
                        layerIndex: layerIndex,
                        layerId: layerId,
                        opacity: 0.55f,
                        applyGeometry: true);
                }
                finally
                {
                    localMaskOverlayGate.Release();
                }
            }, token);

            if (token.IsCancellationRequested || documentController.Closing ||
                epoch != Interlocked.Read(ref maskOverlayRequestEpoch) ||
                !string.Equals(documentController.File, file, StringComparison.OrdinalIgnoreCase) ||
                documentController.Settings.IsHDREditing ||
                documentController.EditRevision != editRevision ||
                !string.Equals(documentController.Lut, lut, StringComparison.OrdinalIgnoreCase) ||
                !documentController.Settings.LocalMasks.Equals(settingsSnapshot.LocalMasks))
            {
                return;
            }

            if (bitmap != null)
            {
                cachedMaskOverlay = (file, settingsSnapshot.LocalMasks.Copy(), settingsSnapshot.Geometry, layerIndex, edge, editRevision, lut, bitmap);
                ResultCanvas.SetMaskOverlayBitmap(bitmap);
            }
            else
            {
                ResultCanvas.ClearMaskOverlayBitmap();
            }
        }
        catch (OperationCanceledException)
        {
        }
        catch (Exception)
        {
            if (!documentController.Closing && epoch == Interlocked.Read(ref maskOverlayRequestEpoch))
                ResultCanvas.ClearMaskOverlayBitmap();
        }
    }

    private void ToggleMaskOverlayShortcut()
    {
        if (documentController.File == null || documentController.Settings.IsHDREditing) return;
        showMaskOverlay = !showMaskOverlay;
        MaskEditor.SetOverlayChecked(showMaskOverlay);
        RefreshLocalTools();
    }

    private void StepLocalRadiusShortcut(bool increase)
    {
        if (documentController.File == null || documentController.Settings.IsHDREditing || documentController.Exporting) return;
        if (inspectorController.ToolMode == EditorToolMode.LocalMasks)
            MaskEditor.StepBrushRadius(increase);
        else if (inspectorController.ToolMode == EditorToolMode.SpotHeal)
            SpotHealEditor.StepRadius(increase);
    }

    private void StepLocalFeatherShortcut(bool increase)
    {
        if (documentController.File == null || documentController.Settings.IsHDREditing || documentController.Exporting) return;
        if (inspectorController.ToolMode == EditorToolMode.LocalMasks)
            MaskEditor.StepBrushFeather(increase);
        else if (inspectorController.ToolMode == EditorToolMode.SpotHeal)
            SpotHealEditor.StepFeather(increase);
    }
}
