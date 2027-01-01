using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Input;

namespace RawLab.Windows;

public partial class MainWindow
{
    private void InitializeWorkspace()
    {
        workspaceController.LoadWorkspaceWidths();

        InitializeWorkspaceBrowser();
        EditorShell.SizeChanged += (_, e) =>
        {
            workspaceController.WorkspaceLayout.WindowResized(e.PreviousSize.Width, e.NewSize.Width);
            RefreshWorkspace();
        };
        LibrarySplitter.DragCompleted += (_, e) => { if (!e.Canceled) SaveWorkspaceWidth(libraryPane: true); };
        AdjustmentSplitter.DragCompleted += (_, e) => { if (!e.Canceled) SaveWorkspaceWidth(libraryPane: false); };
        LibrarySplitter.KeyUp += (_, e) => { if (e.Key is Key.Left or Key.Right) SaveWorkspaceWidth(libraryPane: true); };
        AdjustmentSplitter.KeyUp += (_, e) => { if (e.Key is Key.Left or Key.Right) SaveWorkspaceWidth(libraryPane: false); };
        WorkspaceBody.SizeChanged += (_, _) => RefreshHistogramWorkspace();
        DockHeader.SizeChanged += (_, _) => RefreshHistogramWorkspace();
        HistogramPopup.Closed += (_, _) => RefreshStateToolTips();
        Loaded += (_, _) => RefreshWorkspace();
        RefreshWorkspace();
    }

    private void SaveWorkspaceWidth(bool libraryPane) =>
        workspaceController.SaveWorkspaceWidth(
            WorkspaceWidth,
            libraryPane,
            libraryPane ? LibraryColumn.Width.Value : InspectorColumn.Width.Value);

    private double WorkspaceWidth => EditorShell.ActualWidth > 0 ? EditorShell.ActualWidth : Width;
    private bool ShowsPhotoWorkspace => workspaceController.ShowsPhotoWorkspace;
    private bool ShowsInspector => workspaceController.ShowsInspector(documentController.File);

    private void RefreshWorkspace()
    {
        var width = WorkspaceWidth;
        var workspaceLayout = workspaceController.WorkspaceLayout;
        var presentation = workspaceLayout.LibraryAt(width);
        var docked = presentation == LibraryPresentation.Docked;
        var drawer = presentation == LibraryPresentation.Drawer;
        var showInspector = ShowsInspector;
        if (drawer && LibraryDrawer.Child == null)
        {
            LibraryDock.Child = null;
            LibraryDrawer.Child = LibraryPanel;
        }
        else if (!drawer && LibraryDock.Child == null)
        {
            LibraryDrawer.Child = null;
            LibraryDock.Child = LibraryPanel;
        }
        LibraryPanel.Visibility = docked || drawer ? Visibility.Visible : Visibility.Collapsed;
        LibraryOverlay.Visibility = drawer ? Visibility.Visible : Visibility.Collapsed;
        LibrarySplitter.Visibility = docked ? Visibility.Visible : Visibility.Collapsed;
        LibraryColumn.MinWidth = docked ? WorkspaceLayout.MinimumLibraryWidth : 0;
        LibraryColumn.Width = new(docked ? workspaceLayout.LibraryWidth : 0);
        LibrarySplitterColumn.Width = new(docked ? 5 : 0);

        AdjustmentPanel.Visibility = showInspector ? Visibility.Visible : Visibility.Collapsed;
        var canResizeInspector = showInspector && !WorkspaceLayout.Compact(width);
        AdjustmentSplitter.Visibility = canResizeInspector ? Visibility.Visible : Visibility.Collapsed;
        InspectorColumn.MinWidth = showInspector ? WorkspaceLayout.MinimumInspectorWidth : 0;
        InspectorColumn.Width = new(showInspector ? workspaceLayout.InspectorWidthAt(width) : 0);
        InspectorSplitterColumn.Width = new(canResizeInspector ? 5 : 0);

        PhotoArea.Visibility = ShowsPhotoWorkspace ? Visibility.Visible : Visibility.Collapsed;
        SelectionWorkspace.Visibility = ShowsPhotoWorkspace ? Visibility.Collapsed : Visibility.Visible;
        EditingWorkspaceButton.Tag = workspaceLayout.Mode == WorkspaceMode.Editing ? "selected" : null;
        SelectionWorkspaceButton.Tag = workspaceLayout.Mode == WorkspaceMode.Selection ? "selected" : null;
        PreviewWorkspaceButton.Tag = workspaceLayout.Mode == WorkspaceMode.Preview ? "selected" : null;
        RefreshWorkspaceAvailability();
        RefreshToolbarOverflow();
        RefreshHistogramWorkspace();
        RefreshWorkspaceBrowserLayout();
        RefreshInspection();
        RefreshHDRPresentation();
        if (documentController.Ready && !documentController.Syncing && !documentController.Closing)
        {
            SyncMaskLayerIsolation(allowReschedule: true);
            SyncLookPreviews();
        }
    }

    private void RefreshToolbarOverflow()
    {
        var compact = WorkspaceLayout.Compact(WorkspaceWidth);
        ClippingButton.Visibility = compact ? Visibility.Collapsed : Visibility.Visible;
        InfoButton.Visibility = compact ? Visibility.Collapsed : Visibility.Visible;
        ToolbarOverflowButton.Visibility = compact ? Visibility.Visible : Visibility.Collapsed;
        var photoReady = documentController.File != null && !documentController.Exporting && ShowsPhotoWorkspace;
        ToolbarOverflowButton.IsEnabled = photoReady;
        OverflowClippingMenu.IsEnabled = OverflowInfoMenu.IsEnabled = photoReady;
        OverflowClippingMenu.IsChecked = previewController.Clipping;
        OverflowInfoMenu.IsChecked = documentController.PhotoInfoMode != PhotoInfoMode.Hidden;
        ToolbarOverflowButton.Tag = compact && (previewController.Clipping || documentController.PhotoInfoMode != PhotoInfoMode.Hidden) ? "selected" : null;
    }

    private void RefreshWorkspaceAvailability()
    {
        var locked = IsAgentTakeoverLocked;
        var canSwitch = !documentController.Closing && !documentController.Exporting &&
            !UpdateInstallationActive && inspectorController.PendingAllReset == null;
        EditingWorkspaceButton.IsEnabled = canSwitch;
        SelectionWorkspaceButton.IsEnabled = canSwitch && !locked;
        PreviewWorkspaceButton.IsEnabled = canSwitch && previewController.Result != null;
        SnapshotsButton.IsEnabled = canSwitch && !locked && documentController.File != null && ShowsPhotoWorkspace;
        LibraryToggleButton.IsEnabled = canSwitch && workspaceController.WorkspaceLayout.Mode != WorkspaceMode.Preview;
        AdjustToggleButton.IsEnabled = canSwitch && workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Editing && documentController.File != null;
        LibraryPanel.IsEnabled = !documentController.Exporting && !locked;
        SidebarGallery.IsEnabled = !documentController.Exporting && !locked;
        LibraryToggleButton.Tag = LibraryPanel.Visibility == Visibility.Visible ? "selected" : null;
        AdjustToggleButton.Tag = ShowsInspector ? "selected" : null;
        RefreshSelectionCount();
        foreach (var button in new[] { EditingWorkspaceButton, SelectionWorkspaceButton, PreviewWorkspaceButton })
            AutomationProperties.SetItemStatus(button, Equals(button.Tag, "selected") ? Loc.Text("已选") : "");
        AutomationProperties.SetItemStatus(LibraryToggleButton, LibraryPanel.Visibility == Visibility.Visible ? Loc.Text("已展开") : Loc.Text("已收起"));
        AutomationProperties.SetItemStatus(AdjustToggleButton, ShowsInspector ? Loc.Text("已展开") : Loc.Text("已收起"));
    }

    private void WorkspaceModeClicked(object sender, RoutedEventArgs e)
    {
        var mode = ReferenceEquals(sender, SelectionWorkspaceButton) ? WorkspaceMode.Selection :
            ReferenceEquals(sender, PreviewWorkspaceButton) ? WorkspaceMode.Preview : WorkspaceMode.Editing;
        SwitchWorkspace(mode);
    }

    private void SwitchWorkspace(WorkspaceMode mode)
    {
        if (mode == workspaceController.WorkspaceLayout.Mode || documentController.Closing || documentController.Exporting ||
            UpdateInstallationActive || inspectorController.PendingAllReset != null ||
            (IsAgentTakeoverLocked && mode == WorkspaceMode.Selection) ||
            (mode == WorkspaceMode.Preview && previewController.Result == null)) return;
        if (workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Editing && !SuspendInspectorTool()) return;
        if (mode != WorkspaceMode.Editing) { CancelAutoAdjust(); ExitMaskLayerIsolation(reschedule: true); CancelAllCanvasProbes(includeInspectionPin: true); }
        CancelViewingInput();
        HistogramPopup.IsOpen = ProcessingPopup.IsOpen = false;
        workspaceController.WorkspaceLayout.SetMode(mode);
        RefreshWorkspace();
        RestoreInspectorTool();
        RefreshControls();
    }

    private bool SuspendInspectorTool()
    {
        var suspended = canvasController.Transform.Active
            ? (inspectorController.CurrentTool, GeometryEditor.ShowPerspective)
            : ((EditorAdjustmentTool, bool)?)null;
        CancelParameterInputs();
        if (!ResolveTransformDraft()) return false;
        CloseQuickPresets();
        workspaceController.SuspendedTransform ??= suspended;
        return true;
    }

    private void RestoreInspectorTool()
    {
        if (!ShowsInspector || workspaceController.SuspendedTransform is not { } suspended) return;
        workspaceController.SuspendedTransform = null;
        SelectTool(suspended.Tool);
        if (inspectorController.ToolMode == EditorToolMode.Geometry) GeometryEditor.ShowPerspective = suspended.Perspective;
    }

    private void LibraryToggle(object sender, RoutedEventArgs e)
    {
        if (documentController.Exporting || documentController.Closing || UpdateInstallationActive) return;
        workspaceController.WorkspaceLayout.ToggleLibrary(WorkspaceWidth);
        RefreshWorkspace();
    }

    private void DismissLibraryDrawer(object sender, RoutedEventArgs e)
    {
        if (workspaceController.WorkspaceLayout.LibraryAt(WorkspaceWidth) != LibraryPresentation.Drawer) return;
        workspaceController.WorkspaceLayout.DismissTransient();
        RefreshWorkspace();
        LibraryToggleButton.Focus();
    }

    private bool DismissWorkspaceTransient()
    {
        var wasDrawer = workspaceController.WorkspaceLayout.LibraryAt(WorkspaceWidth) == LibraryPresentation.Drawer;
        if (!workspaceController.WorkspaceLayout.DismissTransient()) return false;
        RefreshWorkspace();
        RestoreInspectorTool();
        RefreshControls();
        if (wasDrawer) LibraryToggleButton.Focus();
        else if (workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Selection) SelectionWorkspaceButton.Focus();
        else EditingWorkspaceButton.Focus();
        return true;
    }

    private void DockToggle(object sender, RoutedEventArgs e)
    {
        if (documentController.File == null || inspectorController.PendingAllReset != null ||
            documentController.Closing || documentController.Exporting || UpdateInstallationActive ||
            workspaceController.WorkspaceLayout.Mode != WorkspaceMode.Editing) return;
        if (ShowsInspector)
        {
            if (!SuspendInspectorTool()) return;
            CancelAllCanvasProbes(includeInspectionPin: true);
        }
        workspaceController.WorkspaceLayout.ToggleInspector();
        ProcessingPopup.IsOpen = false;
        RefreshWorkspace();
        RestoreInspectorTool();
        RefreshControls();
    }

    internal void ToggleBothSidebars()
    {
        if (inspectorController.PendingAllReset != null || documentController.Closing ||
            documentController.Exporting || UpdateInstallationActive ||
            workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Preview)
            return;
        if (workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Selection)
        {
            workspaceController.WorkspaceLayout.ToggleLibrary(WorkspaceWidth);
            RefreshWorkspace();
            return;
        }
        if (ShowsInspector)
        {
            if (!SuspendInspectorTool()) return;
            CancelAllCanvasProbes(includeInspectionPin: true);
        }
        workspaceController.WorkspaceLayout.ToggleBothPanels(WorkspaceWidth, documentController.File != null);
        ProcessingPopup.IsOpen = false;
        RefreshWorkspace();
        RestoreInspectorTool();
        RefreshControls();
    }

    private bool ShowsInlineHistogram
    {
        get
        {
            var minimumHeight = TextElement.GetFontSize(AdjustmentPanel) >= 20 ? 700 : 640;
            return ShowsInspector && (WorkspaceBody.ActualHeight == 0 || WorkspaceBody.ActualHeight >= minimumHeight);
        }
    }

    private void RefreshHistogramWorkspace()
    {
        var inline = ShowsInlineHistogram;
        var available = previewController.Result != null && ShowsPhotoWorkspace;
        if (inline && HistogramPopupContent.Child != null)
        {
            HistogramPopup.IsOpen = false;
            HistogramPopupContent.Child = null;
            HistogramHost.Children.Add(HistogramPanel);
        }
        else if (!inline && HistogramPanel.Parent == HistogramHost)
        {
            HistogramHost.Children.Remove(HistogramPanel);
            HistogramPopupContent.Child = HistogramPanel;
        }
        if (!available) HistogramPopup.IsOpen = false;
        HistogramSurface.Visibility = available && inline ? Visibility.Visible : Visibility.Collapsed;
        ScopesSurface.Visibility = available && ShowsInspector ? Visibility.Visible : Visibility.Collapsed;
        HistogramButton.Visibility = available && !inline ? Visibility.Visible : Visibility.Collapsed;
        HistogramPanel.Visibility = !inline || workspaceController.HistogramExpanded ? Visibility.Visible : Visibility.Collapsed;
        HistogramTitle.Visibility = inline ? Visibility.Collapsed : Visibility.Visible;
        HistogramHeading.Text = HistogramTitle.Text;
        RefreshStateToolTips();
    }

    private void RefreshStateToolTips()
    {
        HistogramInlineButton.ToolTip = Loc.Text(workspaceController.HistogramExpanded ? "收起直方图" : "展开直方图");
        HistogramButton.ToolTip = HistogramButton.Visibility == Visibility.Visible
            ? Loc.Text(HistogramPopup.IsOpen ? "收起直方图" : "展开直方图") : null;
        AdjustToggleButton.ToolTip = Loc.Text(ShowsInspector ? "收起调整栏" : "展开调整栏");
    }

    private void HistogramClicked(object sender, RoutedEventArgs e)
    {
        if (previewController.Result == null || !ShowsPhotoWorkspace) return;
        if (ShowsInlineHistogram) workspaceController.HistogramExpanded = sender is MenuItem || !workspaceController.HistogramExpanded;
        else HistogramPopup.IsOpen = !HistogramPopup.IsOpen;
        RefreshHistogramWorkspace();
    }
}
