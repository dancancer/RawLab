using System.ComponentModel;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;

namespace RawLab.Windows;

public partial class MainWindow
{
    internal DesktopUpdateController desktopUpdates => workspaceController.DesktopUpdates;
    private readonly DispatcherTimer updateGateTimer = new() { Interval = TimeSpan.FromSeconds(1) };

    internal bool UpdateDataHealthy => workspaceController.UpdateDataHealthy(
        inspectorController.PresetStore,
        documentController.EditStore,
        inspectorController.LookLibrary,
        documentController.UpdateJournalLoadFailed);

    private bool UpdateInstallationActive => workspaceController.UpdateInstallationActive;

    private void InitializeSoftwareUpdates()
    {
        var reference = new WeakReference<MainWindow>(this);
        desktopUpdates.Gate.Register(
            this,
            () => reference.TryGetTarget(out var window) ? window.UpdateStatus() : new(),
            () => !reference.TryGetTarget(out var window) || window.PrepareUpdateData());
        desktopUpdates.PropertyChanged += UpdateChanged;
        desktopUpdates.RestartRequested += RestartForUpdate;
        updateGateTimer.Tick += async (_, _) => await desktopUpdates.RefreshGateAsync();
        Loaded += (_, _) => updateGateTimer.Start();
        Activated += (_, _) => workspaceController.PreservingUpdateNavigation = false;
        MainMenu.PreviewGotKeyboardFocus += (_, e) => { if (IsUpdateMenuNavigation(e.NewFocus as DependencyObject)) PreserveUpdateNavigation(); };
        MainMenu.AddHandler(MenuItem.SubmenuClosedEvent, new RoutedEventHandler((_, _) => Dispatcher.BeginInvoke(() =>
        {
            if (IsActive && !OwnedWindows.OfType<SettingsWindow>().Any(w => w.IsVisible) && workspaceController.SoftwareUpdateWindow?.IsVisible != true)
                workspaceController.PreservingUpdateNavigation = false;
        }, DispatcherPriority.Background)));
        Closed += (_, _) =>
        {
            updateGateTimer.Stop();
            desktopUpdates.Gate.Unregister(this);
            desktopUpdates.PropertyChanged -= UpdateChanged;
            desktopUpdates.RestartRequested -= RestartForUpdate;
        };
        UpdateChanged(null, new(null));
    }

    private UpdateSessionStatus UpdateStatus() => new(
        Draft: canvasController.Transform.Active || ParameterRows(AdjustmentPanel).Any(row => row.HasPendingInput) ||
               documentController.Interacting || documentController.EditGesture != null,
        Unsaved: documentController.EditDirty,
        SaveFailed: documentController.EditStore == null || RetrySave.Visibility == Visibility.Visible,
        TasksRunning: documentController.ForegroundBusy || documentController.AutoAdjusting || inspectorController.TransferPreparing ||
                      previewController.Scheduler.Busy || previewController.EmbeddedScheduler.Busy ||
                      workspaceController.AiJob.State.IsRunning || documentController.BatchWindow?.UpdateTasksRunning == true,
        JournalFailed: documentController.UpdateJournalLoadFailed || documentController.BatchWindow?.UpdateJournalFailed == true);

    private bool PrepareUpdateData()
    {
        if (!SaveEdits() || documentController.UpdateJournalLoadFailed) return false;
        if (documentController.BatchWindow != null) return documentController.BatchWindow.PrepareForUpdate();
        if (documentController.PreviousBatch == null) return true;
        try { documentController.BatchJournal.Save(documentController.PreviousBatch); return true; }
        catch { documentController.UpdateJournalLoadFailed = true; return false; }
    }

    private void UpdateChanged(object? sender, PropertyChangedEventArgs args)
    {
        var notice = UpdatePresentation.MainWindowNotice(desktopUpdates.Preferences, desktopUpdates.UnavailableReason);
        UpdateNotice.Content = notice.ReleaseVersion != null ? Loc.Format("RawLab {0} 已发布", notice.ReleaseVersion)
            : notice.HasFailure ? Loc.Text("更新失败") : "";
        UpdateNotice.Visibility = notice.Visible ? Visibility.Visible : Visibility.Collapsed;
        if (!documentController.Closing) IsEnabled = true;
        EditorShell.IsEnabled = !UpdateInstallationActive;
        UpdateLockBanner.Visibility = UpdateInstallationActive ? Visibility.Visible : Visibility.Collapsed;
        RefreshHDRPresentation();
        if (documentController.BatchWindow != null) documentController.BatchWindow.IsEnabled = !UpdateInstallationActive;
        if (workspaceController.CollectionWindow != null) workspaceController.CollectionWindow.IsEnabled = !UpdateInstallationActive;
    }

    private void RestartForUpdate() => Close();

    private void PreserveUpdateNavigation()
    {
        workspaceController.PreservingUpdateNavigation = true;
        foreach (var row in ParameterRows(AdjustmentPanel)) row.PreserveInputForUpdateNavigation();
    }

    private bool IsUpdateMenuNavigation(DependencyObject? source)
    {
        while (source != null)
        {
            if (ReferenceEquals(source, ToolsMenu)) return true;
            source = source is Visual or System.Windows.Media.Media3D.Visual3D ? VisualTreeHelper.GetParent(source) : LogicalTreeHelper.GetParent(source);
        }
        return false;
    }

    private void SoftwareUpdatesClicked(object sender, RoutedEventArgs e) => ShowSoftwareUpdates(false);
    private void UpdateNavigationPressed(object sender, MouseButtonEventArgs e) => PreserveUpdateNavigation();

    private void ShowSoftwareUpdates(bool settings)
    {
        PreserveUpdateNavigation();
        if (workspaceController.SoftwareUpdateWindow == null)
        {
            var window = new SoftwareUpdateWindow(desktopUpdates, settings) { Owner = this };
            workspaceController.SoftwareUpdateWindow = window;
            window.Closed += (_, _) => workspaceController.SoftwareUpdateWindow = null;
            window.Show();
        }
        else
        {
            workspaceController.SoftwareUpdateWindow.Activate();
        }
    }

    private async Task PrepareUpdateQuitAsync()
    {
        if (workspaceController.UpdateQuitPending || unsavedDeparturePromptActive) return;
        workspaceController.UpdateQuitPending = true;
        try
        {
            // 先等在途保存落盘；保存失败时不在这里卡住，交由关闭确认框让用户决定
            _ = await FlushSaveEditsAsync();
            if (await desktopUpdates.PrepareForQuitAsync())
            {
                workspaceController.UpdateQuitApproved = true;
                Close();
            }
        }
        finally { workspaceController.UpdateQuitPending = false; }
    }
}
