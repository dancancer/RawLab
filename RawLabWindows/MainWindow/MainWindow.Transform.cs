using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;

namespace RawLab.Windows;

public partial class MainWindow
{
    private CanvasInteractionController.Host? canvasHost;
    private CanvasInteractionController.Host CanvasHost => canvasHost ??= new(
        GetFile: () => documentController.File,
        GetLut: () => documentController.Lut,
        GetSettings: () => documentController.Settings,
        GetOpenRevision: () => documentController.OpenRevision,
        GetEditRevision: () => documentController.EditRevision,
        GetCurrentViewSource: () => CurrentViewSource,
        IsClosing: () => documentController.Closing,
        IsExporting: () => documentController.Exporting,
        IsReady: () => documentController.Ready,
        IsSyncing: () => documentController.Syncing,
        IsRenderFailed: () => documentController.RenderFailed,
        IsLookAvailable: () => LookAvailable,
        IsPreviewResizeEnabled: () => previewResize.IsEnabled,
        IsSchedulerBusy: () => previewController.Scheduler.Busy,
        GetResult: () => previewController.Result,
        IsComparing: () => previewController.Compare,
        IsShowingInspector: () => ShowsInspector,
        GetToolMode: () => inspectorController.ToolMode,
        GetExpandedGroup: () => inspectorController.ExpandedGroup,
        HasEditGesture: () => documentController.EditGesture != null,
        IsDraggingOrInteracting: () => documentController.Interacting,
        SetInteracting: value => documentController.Interacting = value,
        ClearEditGesture: () => documentController.EditGesture = null,
        BeginEditGesture: BeginEditGesture,
        CancelEditGesture: CancelEditGesture,
        MarkEdited: MarkEdited,
        RefreshControls: RefreshControls,
        RefreshViewingFrames: RefreshViewingFrames,
        RefreshHDRPresentation: RefreshHDRPresentation,
        UpdateBusy: UpdateBusy,
        Schedule: () => Schedule(),
        Pump: Pump,
        ClearTransferNoticesOnUserEdit: ClearTransferNoticesOnUserEdit,
        SubmitWork: work => previewController.Scheduler.Submit(work),
        SaveEdits: SaveEdits,
        StopEditSaveTimer: () => editSaveTimer.Stop(),
        CaptureCurrentEdit: CaptureCurrentEdit,
        CommitCurrentEdit: CommitCurrentEdit,
        CompleteTransformCommit: saved => documentController.Persistence.CompleteTransformCommit(saved),
        SetSaveNotice: SetSaveNotice,
        SetStatus: SetStatus,
        GetSaveNoticeTooltip: () => SaveState.ToolTip as string,
        CancelViewingInput: CancelViewingInput,
        ClearSharpenMaskPreview: () => { ClearSharpenMaskPreview(); ClearCaptureSharpeningMaskPreview(); },
        EndHoldingBefore: EndHoldingBefore,
        RefreshInspection: RefreshInspection,
        ResetHslPointer: () => ResultCanvas.ResetHslPointer(),
        SetResultCanvasHslTargetEnabled: enabled => ResultCanvas.HslTargetEnabled = enabled,
        GetResultCanvasHslTargetEnabled: () => ResultCanvas.HslTargetEnabled,
        GetResultCanvasPointColorProbeEnabled: () => ResultCanvas.PointColorProbeEnabled,
        GetResultCanvasWbProbeEnabled: () => ResultCanvas.WbProbeEnabled,
        SetViewEnabled: enabled => previewController.View.SetEnabled(enabled),
        FitViewport: () => viewport.Fit(),
        RefreshComparisonLayout: RefreshComparisonLayout,
        EndTransformUi: () =>
        {
            documentController.ExactReady = false;
            inspectorController.EndTransformToolState(documentController.Settings.IsHDREditing);
            ResultCanvas.GeometryEditing = false;
            ResultCanvas.SetCropDraft(null, null, false);
            GeometryEditor.Begin(documentController.Settings.Geometry);
        },
        HandleExternalEditsFileChange: HandleExternalEditsFileChange);

    private GeometrySettings PreviewGeometry => canvasController.PreviewGeometry(documentController.Settings);
    private LensSettings PreviewLens => canvasController.PreviewLens(documentController.Settings);

    private bool CanApplyTransform => canvasController.CanApplyTransform(
        previewController.Scheduler.Busy,
        previewResize.IsEnabled,
        previewController.Result,
        documentController.RenderFailed,
        LookAvailable || (!documentController.Settings.IsHDREditing && previewController.LookDegraded),
        documentController.Exporting,
        GeometryEditor.HasInvalidInput);

    private void BeginTransform(TransformTool tool)
    {
        CancelAutoAdjust();
        ExitMaskLayerIsolation(reschedule: false);
        if (!canvasController.BeginTransform(tool, CanvasHost, ResolveTransformDraft, activeTool =>
            {
                NeutralCanvas.Visibility = Visibility.Collapsed;
                NeutralColumn.Width = new(0);
                ResultCanvas.ComparisonEnabled = false;
                CancelAllCanvasProbes();
                inspectorController.SuspendForModal();
                inspectorController.ToolMode = EditorToolModeRules.ModeFor(activeTool);
                inspectorController.ExpandedGroup = EditorAdjustmentGroup.Geometry;
                workspaceController.SuspendedTransform = null;
                if (inspectorController.ToolMode == EditorToolMode.Geometry)
                {
                    GeometryEditor.Begin(canvasController.Transform.Geometry);
                    ResultCanvas.GeometryEditing = true;
                }
            })) return;
        ResultCanvas.Focus();
    }

    private void UpdateGeometryDraft(GeometrySettings value, bool dragging) =>
        canvasController.UpdateGeometryDraft(value, dragging, CanvasHost, RefreshCropDraft, (w, h) => GeometryEditor.SetCanvasSize(w, h));

    private void UpdateLensDraft(LensSettings value) =>
        canvasController.UpdateLensDraft(value, CanvasHost);

    private void RefreshCropDraft() => ResultCanvas.SetCropDraft(
        canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry && canvasController.TransformPreviewReady
            ? canvasController.Transform.Geometry
            : null,
        GeometryEditor.AspectRatio,
        GeometryEditor.ShowCorrectionGrid);

    private bool ApplyTransformDraft() =>
        canvasController.ApplyTransformDraft(CanvasHost, GeometryEditor.CommitInputs, () => GeometryEditor.HasInvalidInput);

    private void CancelTransformDraft() =>
        canvasController.CancelTransformDraft(CanvasHost, () => HasUnsavedManualDraft);

    private void EndTransform() =>
        canvasController.EndTransform(CanvasHost);

    private bool ResolveTransformDraft()
    {
        var transform = canvasController.Transform;
        if (!transform.Active) return true;
        if (transform.Tool == TransformTool.Geometry) GeometryEditor.CommitInputs();
        var invalid = transform.Tool == TransformTool.Geometry && GeometryEditor.HasInvalidInput;
        if (!transform.Dirty && !invalid) { CancelTransformDraft(); return true; }
        var focus = Keyboard.FocusedElement;
        var dialog = new Window
        {
            Title = Loc.Text("保留这次几何或镜头修改？"),
            Owner = this,
            Width = 520,
            SizeToContent = SizeToContent.Height,
            ResizeMode = ResizeMode.NoResize,
            ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.CenterOwner
        };
        KeyboardNavigation.SetTabNavigation(dialog, KeyboardNavigationMode.Cycle);
        var panel = new StackPanel { Margin = new Thickness(24) };
        var message = new TextBlock { Text = Loc.Text("这些修改尚未应用。应用并离开，放弃修改，或继续编辑。"), TextWrapping = TextWrapping.Wrap };
        panel.Children.Add(message);
        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 16, 0, 0) };
        var choice = 0;
        var stay = new Button { Content = Loc.Text("继续编辑"), IsCancel = true };
        stay.Click += (_, _) => dialog.Close();
        var discard = new Button { Content = Loc.Text("放弃修改") };
        discard.Click += (_, _) => { choice = 1; dialog.Close(); };
        var apply = new Button { Content = Loc.Text("应用并离开") };
        apply.SetBinding(IsEnabledProperty, new Binding(nameof(Button.IsEnabled)) { Source = ApplyDraftButton, Mode = BindingMode.OneWay });
        apply.Click += (_, _) =>
        {
            if (!ApplyTransformDraft())
            {
                message.Text = Loc.Text("调整未保存 · 重试");
                message.ToolTip = SaveState.ToolTip;
                message.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
                return;
            }
            choice = 2;
            dialog.Close();
        };
        actions.Children.Add(stay);
        actions.Children.Add(discard);
        actions.Children.Add(apply);
        panel.Children.Add(actions);
        dialog.Content = panel;
        dialog.ShowDialog();
        if (focus is UIElement control && control.IsVisible) control.Focus();
        if (choice == 1) { CancelTransformDraft(); return true; }
        return choice == 2;
    }

    private void ApplyDraftClicked(object sender, RoutedEventArgs e) => ApplyTransformDraft();
    private void CancelDraftClicked(object sender, RoutedEventArgs e) => CancelTransformDraft();
}
