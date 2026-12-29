using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;

namespace RawLab.Windows;

public partial class MainWindow
{
    private void ExitClicked(object sender, RoutedEventArgs e) => Close();
    private void MainExportClicked(object sender, RoutedEventArgs e) => ExportMenuClicked(ExportButton, e);

    private async void OpenExportedClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.LastExportedPath is not { } path) return;
        try
        {
            var item = await Task.Run(() =>
            {
                System.Runtime.InteropServices.Marshal.ThrowExceptionForHR(SHParseDisplayName(path, IntPtr.Zero, out var parsed, 0, out _));
                return parsed;
            });
            try { System.Runtime.InteropServices.Marshal.ThrowExceptionForHR(SHOpenFolderAndSelectItems(item, 0, IntPtr.Zero, 0)); }
            finally { System.Runtime.InteropServices.Marshal.FreeCoTaskMem(item); }
            await EnsureExplorerSelection(path);
        }
        catch (Exception error) { Report(error); }
    }

    internal bool CanOpenSettings =>
        !UpdateInstallationActive &&
        !documentController.Closing &&
        workspaceController.SoftwareUpdateWindow?.IsVisible != true &&
        !OwnedWindows.OfType<Window>().Any(w => w.IsVisible && w is not AboutWindow);

    private bool IsSettingsAiBusy =>
        workspaceController.AiJob.State.IsRunning ||
        !workspaceController.AiJob.Completion.IsCompleted ||
        (workspaceController.PhotoPreviewsInstance?.IsPreparingAI == true) ||
        documentController.Exporting ||
        documentController.AutoExposing;

    internal SettingsWindow CreateSettingsWindow() => new(
        GpuMode.SelectedIndex,
        workspaceController.AiPreference,
        RenderEngine.GetAIDevices(true),
        IsSettingsAiBusy,
        owner => ExportAIDiagnostics(owner, null),
        workspaceController.AiDiagnostics.Latest() != null,
        () => ShowSoftwareUpdates(true),
        documentController.Paths.LanguagePreferencePath,
        documentController.DiagnosticSession,
        inspectorController.ExpansionMode,
        aiPackageManager: workspaceController.AiModelManager,
        editedPreviewsDirectory: workspaceController.PhotoPreviewCacheDirectory ?? documentController.Paths.EditedPhotoPreviewCacheDirectory,
        onClearEditedPreviews: NotifyEditedPreviewCacheCleared,
        usageAnalytics: documentController.UsageAnalytics,
        appPaths: documentController.Paths,
        canRemoveAiModel: () => CanRemoveDownloadedAIModel,
        beforeRemoveAiModel: () =>
        {
            if (!previewController.Scheduler.Busy && !documentController.Exporting && previewController.Engine != null)
                previewController.DisposeEngine();
        },
        isAiBusyGetter: () => IsSettingsAiBusy,
        currentPhotoMargins: previewController.View.PhotoMargin,
        agentSettings: agentSettingsStore,
        currentCaptureSharpeningDefaults: documentController.CaptureSharpeningDefaults)
    { Owner = this, SubjectModels = SubjectModelSettings, ObjectModels = ObjectModelSettings };

    private void NotifyEditedPreviewCacheCleared() =>
        workspaceController.PhotoPreviewsInstance?.RefreshAll();

    internal void OpenSettings()
    {
        if (!CanOpenSettings) return;
        CancelViewingInput();
        PreserveUpdateNavigation();
        var focus = Keyboard.FocusedElement;
        var dialog = CreateSettingsWindow();
        if (dialog.ShowDialog() == true)
        {
            ApplySettingsDialog(dialog);
        }
        if (workspaceController.SoftwareUpdateWindow?.IsVisible != true && focus is UIElement control && control.IsVisible) control.Focus();
    }

    internal void ApplySettingsDialog(SettingsWindow dialog)
    {
        try
        {
            if (workspaceController.AiPreference != dialog.AIPreference)
            {
                workspaceController.AiPreferenceStore.Save(dialog.AIPreference);
                workspaceController.AiPreference = dialog.AIPreference;
                ResetAITask();
                LeaveObjectSelect();
                documentController.ExactReady = false;
                RefreshControls();
                Schedule();
            }
            if (inspectorController.ExpansionMode != dialog.ExpansionMode)
                SetInspectorExpansionMode(dialog.ExpansionMode);
            if (previewController.View.PhotoMargin != dialog.PhotoMargins)
                SetPhotoMargin(dialog.PhotoMargins);
            if (documentController.CaptureSharpeningDefaults != dialog.CaptureSharpeningDefaults)
            {
                documentController.CaptureSharpeningDefaults = dialog.CaptureSharpeningDefaults;
                previewController.InvalidateWarmSessionsAndPrefetch();
            }
            if (GpuMode.SelectedIndex != dialog.Backend) GpuMode.SelectedIndex = dialog.Backend;
            RefreshAgentUiState();
        }
        catch (Exception error) { Report(error); }
    }

    private void SettingsClicked(object sender, RoutedEventArgs e) => OpenSettings();

    private void ResetCurrentToolClicked(object sender, RoutedEventArgs e) =>
        RequestReset(new(EditorResetKind.Tool, Tool: inspectorController.CurrentTool));

    private void BuildResetMenu()
    {
        var edit = (MenuItem)MainMenu.Items[1];
        if (!inspectorController.ResetMenuInitialized)
        {
            edit.SubmenuOpened += (_, _) => PopulateEditResetMenu(edit.Items);
            inspectorController.ResetMenuInitialized = true;
        }
        PopulateEditResetMenu(edit.Items);
    }

    private void PopulateEditResetMenu(ItemCollection items)
    {
        foreach (var item in items.OfType<MenuItem>().Where(item => item.Tag is EditorResetScope).ToArray()) items.Remove(item);
        PopulateResetMenu(items, false);
    }

    private void PopulateResetMenu(ItemCollection items, bool clear = true)
    {
        if (clear) items.Clear();
        void Add(string title, EditorResetScope scope)
        {
            var prepared = PrepareReset(scope);
            var item = new MenuItem
            {
                Header = title,
                Tag = scope,
                IsEnabled = documentController.File != null && !documentController.Exporting &&
                    inspectorController.PendingAllReset == null &&
                    (scope.Kind == EditorResetKind.All && canvasController.Transform.Active
                        ? (WorkspaceEdit() is { } edit && EditorAdjustmentRules.IsModified(scope, edit, baselineCaptureSharpening: documentController.OpenBaselineCaptureSharpening, baselineWaveletDenoise: documentController.OpenBaselineWaveletDenoise)) || GeometryEditor.HasInvalidInput
                        : prepared is { Status: EditorResetStatus.Ready or EditorResetStatus.Blocked } || HasPendingAIReset(scope))
            };
            item.Click += (_, _) => RequestReset(scope);
            items.Add(item);
        }
        if (inspectorController.CurrentTool == EditorAdjustmentTool.ColorGrading)
        {
            Add(Loc.Text("重置当前分区"), GradingEditor.GlobalSelected ? new(EditorResetKind.GradingGlobal) : new(EditorResetKind.GradingZone, Zone: GradingEditor.SelectedZone));
            Add(Loc.Text("重置颜色分级"), new(EditorResetKind.AllGrading));
        }
        else if (inspectorController.CurrentTool == EditorAdjustmentTool.Hsl)
        {
            Add(Loc.Format("重置当前颜色（{0}）", HslEditor.SelectedChannelName), new(EditorResetKind.HslChannel, Channel: HslEditor.SelectedChannel));
            Add(Loc.Text("重置全部 HSL…"), new(EditorResetKind.AllHsl));
        }
        else
        {
            Add(Loc.Format("重置{0}", Loc.Text(EditorAdjustmentRules.Title(inspectorController.CurrentTool))), new(EditorResetKind.Tool, Tool: inspectorController.CurrentTool));
        }
        var group = EditorAdjustmentRules.GroupFor(inspectorController.CurrentTool);
        Add(Loc.Format("重置{0}组…", Loc.Text(EditorAdjustmentRules.Title(group))), new(EditorResetKind.Group, group));
        Add(Loc.Text("重置全部调整…"), new(EditorResetKind.All));
    }

    private void ResetMenuClicked(object sender, RoutedEventArgs e)
    {
        var menu = new ContextMenu { PlacementTarget = ResetAllButton, Placement = PlacementMode.Top };
        PopulateResetMenu(menu.Items);
        ResetAllButton.ContextMenu = menu;
        menu.IsOpen = true;
    }

    private void RequestReset(EditorResetScope scope)
    {
        if (IsAgentTakeoverLocked) return;
        if (documentController.File == null || documentController.Exporting || documentController.Closing ||
            inspectorController.PendingAllReset != null) return;
        if (scope.Kind == EditorResetKind.All && canvasController.Transform.Active)
        {
            if (!canvasController.Transform.Dirty && !GeometryEditor.HasInvalidInput && WorkspaceEdit() is { } unchanged &&
                EditorAdjustmentRules.PrepareReset(scope, unchanged, baselineCaptureSharpening: documentController.OpenBaselineCaptureSharpening, baselineWaveletDenoise: documentController.OpenBaselineWaveletDenoise).Status == EditorResetStatus.NoChange) return;
            inspectorController.PendingAllReset = new(documentController.File, documentController.OpenRevision,
                inspectorController.CurrentTool, inspectorController.ExpandedGroup);
            inspectorController.ResolvingAllReset = true;
            try
            {
                if (!ResolveTransformDraft()) { ClearPendingAllReset(); RefreshControls(); return; }
                ExecuteReset(scope);
            }
            finally { inspectorController.ResolvingAllReset = false; }
            RefreshControls();
            QueuePendingReset();
            return;
        }
        ExecuteReset(scope);
    }

    private void ClearPendingAllReset() => inspectorController.ClearPendingAllReset();

    private void QueuePendingReset()
    {
        if (inspectorController.PendingAllReset == null || inspectorController.ResolvingAllReset ||
            inspectorController.ResetContinuationQueued || !documentController.ExactReady ||
            previewController.Scheduler.Busy || previewResize.IsEnabled) return;
        inspectorController.ResetContinuationQueued = true;
        Dispatcher.BeginInvoke(new Action(() =>
        {
            inspectorController.ResetContinuationQueued = false;
            if (inspectorController.PendingAllReset is not { } intent) return;
            if (documentController.File != intent.File || documentController.OpenRevision != intent.OpenRevision ||
                documentController.Closing) { ClearPendingAllReset(); return; }
            if (inspectorController.ResolvingAllReset || !documentController.ExactReady ||
                previewController.Scheduler.Busy || previewResize.IsEnabled) return;
            ClearPendingAllReset();
            SelectTool(intent.Tool);
            inspectorController.ExpandedGroup = intent.Group;
            RefreshControls();
        }));
    }

    private void ExecuteReset(EditorResetScope scope)
    {
        var prepared = PrepareReset(scope);
        if (prepared == null) return;
        if (prepared.Status == EditorResetStatus.NoChange)
        {
            if (HasPendingAIReset(scope)) { ResetAITask(); RefreshControls(); Schedule(); }
            if (canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry &&
                GeometryEditor.HasInvalidInput &&
                ((scope.Kind == EditorResetKind.Group && scope.Group == EditorAdjustmentGroup.Geometry) ||
                 (scope.Kind == EditorResetKind.Tool && scope.Tool == EditorAdjustmentTool.Geometry)))
                GeometryEditor.Begin(canvasController.Transform.Geometry);
            return;
        }
        if (prepared.Status != EditorResetStatus.Ready)
        {
            var key = prepared.Status == EditorResetStatus.Invalid ? "当前照片或调整记录无效，无法安全重置。" : prepared.Reason switch
            {
                "Unknown master recipe." => "当前配方不可用，无法安全重置外观。",
                "Recipe white balance needs real as-shot calibration." => "缺少拍摄时白平衡数据，无法保留配方效果。",
                "Geometry reset requires an active draft." or "Geometry reset requires a matching active draft." or
                "Resolve the active draft before preparing this reset." => "预览尚未就绪，请稍后重试。",
                _ => "现有参数范围无法保留配方的全部效果。你可以取消，或另行确认重置全部调整。"
            };
            MessageBox.Show(this, Loc.Text(key), Loc.Text("无法重置调整"), MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }
        var revision = documentController.EditRevision;
        if (prepared.RequiresConfirmation && !ConfirmReset(scope, prepared)) return;
        if (!CommitReset(prepared, revision)) SetStatus(() => Loc.Text("照片或调整已变化，请重新确认重置。"), true);
    }

    private bool ConfirmReset(EditorResetScope scope, EditorResetTransaction prepared)
    {
        var grading = scope.Kind == EditorResetKind.AllGrading || (scope.Kind == EditorResetKind.Tool && scope.Tool == EditorAdjustmentTool.ColorGrading);
        var hsl = scope.Kind == EditorResetKind.AllHsl || (scope.Kind == EditorResetKind.Tool && scope.Tool == EditorAdjustmentTool.Hsl);
        var groupName = Loc.Text(EditorAdjustmentRules.Title(scope.Group));
        var title = scope.Kind == EditorResetKind.All ? Loc.Text("重置全部调整？") : grading ? Loc.Text("重置颜色分级") : hsl ? Loc.Text("重置全部 HSL？") :
            scope.Kind == EditorResetKind.Group ? Loc.Format("重置{0}组？", groupName) : Loc.Format("重置{0}？", Loc.Text(EditorAdjustmentRules.Title(scope.Tool)));
        var message = scope.Kind == EditorResetKind.All ? Loc.Text("恢复当前照片的全部调整，不改写原始照片。") : grading ? Loc.Text("恢复阴影、中间调、高光、全局、融合和平衡的默认值？") : hsl ?
            Loc.Text("八个色域的色相、饱和度和明度都会恢复为 0。其他调整保持不变。") :
            scope.Kind == EditorResetKind.Group ? Loc.Format("此操作只恢复{0}组内的调整，其他分组保持不变。", groupName) : "";
        if (scope.Kind == EditorResetKind.All) message = System.IO.Path.GetFileName(documentController.File) + "\n\n" + message;
        if (prepared.MaterializedFields.Count > 0) message += "\n\n" + Loc.Format("将以下项目转为独立调整，以保留其他分组的当前效果：{0}", string.Join("、", prepared.MaterializedFields.Select(Loc.Text)));
        var dialog = new Window
        {
            Title = title,
            Owner = this,
            Width = 520,
            MaxHeight = Math.Max(240, ActualHeight - 80),
            SizeToContent = SizeToContent.Height,
            ResizeMode = ResizeMode.NoResize,
            ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.CenterOwner
        };
        AutomationProperties.SetAutomationId(dialog, "editor.reset.confirmation");
        KeyboardNavigation.SetTabNavigation(dialog, KeyboardNavigationMode.Cycle);
        var grid = new Grid { Margin = new Thickness(24) };
        grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.Children.Add(new ScrollViewer { VerticalScrollBarVisibility = ScrollBarVisibility.Auto, Content = new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap } });
        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 16, 0, 0) };
        var cancel = new Button { Content = Loc.Text("取消"), IsCancel = true };
        cancel.Click += (_, _) => dialog.DialogResult = false;
        var reset = new Button { Content = Loc.Text("重置"), IsDefault = true };
        reset.Click += (_, _) => dialog.DialogResult = true;
        actions.Children.Add(cancel);
        actions.Children.Add(reset);
        Grid.SetRow(actions, 1);
        grid.Children.Add(actions);
        dialog.Content = grid;
        var focus = Keyboard.FocusedElement;
        var confirmed = dialog.ShowDialog() == true;
        if (focus is UIElement control && control.IsVisible) control.Focus();
        return confirmed;
    }
}
