using System.ComponentModel;
using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using Microsoft.Win32;

namespace RawLab.Windows;

public partial class MainWindow
{
    private string exportStagingDirectory = "";
    private CancellationTokenSource? exportEstimateCts;
    private readonly Dictionary<string, JpegSizeEstimate> exportEstimateCache = new(StringComparer.Ordinal);
    private string? exportSdrEstimateSummary;
    private string? exportHdrEstimateSummary;

    private void CompareClicked(object sender, RoutedEventArgs e)
    {
        if (previewController.Compare) SetComparisonMode(false, false);
        else SetComparisonMode(true, previewController.View.PreferredMode == ComparisonMode.Wipe);
    }

    private void ExportMenuClicked(object sender, RoutedEventArgs e)
    {
        RefreshExportJpegQualityMenu();
        ScheduleSingleExportMenuEstimate();
        ZoomClicked(sender, e);
    }
    private void CompareOffClicked(object sender, RoutedEventArgs e) => SetComparisonMode(false, false);
    private void CompareSideClicked(object sender, RoutedEventArgs e) => SetComparisonMode(true, false);
    private void CompareSwipeClicked(object sender, RoutedEventArgs e) => SetComparisonMode(true, true);

    internal void SetComparisonMode(bool enabled, bool sliding)
    {
        if (canvasController.Transform.Active || documentController.File == null || documentController.Exporting)
        {
            RefreshComparisonSelection();
            return;
        }
        CancelViewingInput();
        if (enabled) previewController.View.Select(sliding ? ComparisonMode.Wipe : ComparisonMode.SideBySide);
        else
        {
            previewController.ClearReferenceView(evictCache: true);
            previewController.View.SetEnabled(false);
        }
        RefreshComparisonLayout();
        RefreshControls();
        RefreshViewingFrames();
        RefreshHistogramWorkspace();
        if (previewController.View.NeedsReference && !ReferenceCurrent) Schedule();
    }

    private void RefreshComparisonSelection()
    {
        var compare = previewController.Compare;
        var swipe = previewController.Swipe;
        var view = previewController.View;
        var isReference = previewController.IsReferenceViewActive;
        var canCompare = documentController.File != null && !canvasController.Transform.Active && !documentController.Exporting;
        CompareOff.IsChecked = MenuCompareOff.IsChecked = !compare;
        CompareSide.IsChecked = MenuCompareSide.IsChecked = compare && !swipe;
        CompareSwipe.IsChecked = MenuCompareSwipe.IsChecked = swipe;
        CompareBeforeAfter.IsChecked = MenuCompareBeforeAfter.IsChecked = compare && !isReference;
        CompareBeforeAfter.IsEnabled = MenuCompareBeforeAfter.IsEnabled = canCompare;
        CompareFolderPhoto.IsEnabled = MenuCompareFolderPhoto.IsEnabled = canCompare;
        CompareExternal.IsEnabled = MenuCompareExternal.IsEnabled = canCompare;
        CompareSnapshot.IsEnabled = MenuCompareSnapshot.IsEnabled = canCompare;
        ExitReferenceMenu.Visibility = MenuExitReference.Visibility = isReference ? Visibility.Visible : Visibility.Collapsed;
        ExitReferenceMenu.IsEnabled = MenuExitReference.IsEnabled = isReference && canCompare;
        CompareButton.Tag = compare ? "selected" : null;
        AutomationProperties.SetItemStatus(CompareButton, Loc.Text(!compare ? "关闭对比" : swipe ? "分割线" : "并排"));
        CompareButton.ToolTip = Loc.Text(compare ? "关闭对比" : "开启对比");
        AutomationProperties.SetName(CompareButton, (string)CompareButton.ToolTip);
        BeforeViewMenu.IsChecked = view.HoldingBefore;
        BeforeViewMenu.Header = Loc.Text(view.HoldingBefore ? "返回调整后" : "查看调整前");
        BeforeViewMenu.IsEnabled = canCompare && !compare;
        CompareModeButton.IsEnabled = CompareButton.IsEnabled;
        CompareOff.IsEnabled = CompareSide.IsEnabled = CompareSwipe.IsEnabled =
            MenuCompareOff.IsEnabled = MenuCompareSide.IsEnabled = MenuCompareSwipe.IsEnabled = canCompare;
    }

    private void RefreshComparisonLayout()
    {
        var placement = WorkspaceLayout.ComparisonLayout(
            documentController.File != null,
            previewController.Compare,
            previewController.Swipe,
            PhotoArea.ActualWidth,
            PhotoArea.ActualHeight);
        var isReference = previewController.IsReferenceViewActive;
        NeutralCanvas.UseOwnImageAspectRatio = isReference && previewController.ReferenceSource?.Kind != ReferenceSourceKindType.Snapshot;
        NeutralCanvas.Visibility = placement.ShowsNeutralCanvas ? Visibility.Visible : Visibility.Collapsed;
        NeutralColumn.Width = placement.ShowsNeutralCanvas && !placement.StackedVertically ? new(1, GridUnitType.Star) : new(0);
        NeutralRow.Height = placement.StackedVertically ? new(1, GridUnitType.Star) : new(0);
        Grid.SetRow(NeutralCanvas, placement.NeutralRow);
        Grid.SetRow(ResultCanvas, placement.ResultRow);
        Grid.SetColumn(NeutralCanvas, placement.NeutralColumn);
        ResultCanvas.ComparisonEnabled = placement.ShowWipeOverlay && (isReference ? previewController.ReferenceFrame != null : ReferenceCurrent);
        RefreshPhotoLabels();
    }

    private void RefreshCopyLabels()
    {
        ExportJpeg.Header = Loc.Text("JPEG…");
        ExportPng.Header = Loc.Text("PNG · 16-bit…");
        ExportTiff.Header = Loc.Text("导出 16 位 TIFF…");
        RefreshExportSharpeningMenu();
        RefreshExportTiffCompressionMenu();
        RefreshExportColorSpaceMenu();
        RefreshExportJpegQualityMenu();
        RefreshExportPrivacyMenu();
        RefreshStateToolTips();
    }

    private void ClippingClicked(object sender, RoutedEventArgs e)
    {
        previewController.Clipping = !previewController.Clipping;
        NeutralCanvas.ShowClipping = ResultCanvas.ShowClipping = previewController.Clipping;
        RefreshClippingMask();
        RefreshHDRPresentation();
        RefreshControls();
    }

    // 工具栏下拉菜单贴着按钮下沿弹出；默认的 MousePoint 在键盘打开时会跑到鼠标所在的任意位置
    private void ZoomClicked(object sender, RoutedEventArgs e)
    {
        if (sender is Button button && button.ContextMenu is { } menu)
        {
            menu.PlacementTarget = button;
            menu.Placement = PlacementMode.Bottom;
            menu.IsOpen = true;
        }
    }

    private void FitClicked(object sender, RoutedEventArgs e) { CancelViewingInput(); if (!canvasController.Transform.Active) viewport.Fit(); }
    private void ActualClicked(object sender, RoutedEventArgs e) { CancelViewingInput(); if (!canvasController.Transform.Active) viewport.Actual(); }
    private void ZoomInClicked(object sender, RoutedEventArgs e) { CancelViewingInput(); if (!canvasController.Transform.Active) viewport.MagnifyClampedToFit(1.25); }
    private void ZoomOutClicked(object sender, RoutedEventArgs e) { CancelViewingInput(); if (!canvasController.Transform.Active) viewport.MagnifyClampedToFit(.8); }

    internal static bool AnyFocusAncestor(DependencyObject? focused, Func<DependencyObject, bool> predicate)
    {
        if (focused == null) return false;
        var queue = new Queue<DependencyObject>();
        var visited = new HashSet<DependencyObject>(ReferenceEqualityComparer.Instance);
        queue.Enqueue(focused);
        visited.Add(focused);
        while (queue.Count > 0 && visited.Count <= 256)
        {
            var current = queue.Dequeue();
            if (predicate(current)) return true;
            if (current is MainWindow) continue;

            void Enqueue(DependencyObject? parent)
            {
                if (parent != null && visited.Add(parent))
                    queue.Enqueue(parent);
            }

            if (current is Visual or System.Windows.Media.Media3D.Visual3D)
                Enqueue(VisualTreeHelper.GetParent(current));
            Enqueue(LogicalTreeHelper.GetParent(current));
            if (current is FrameworkElement fe)
                Enqueue(fe.TemplatedParent);
            else if (current is FrameworkContentElement fce)
                Enqueue(fce.TemplatedParent);
        }
        return false;
    }

    internal static bool IsInteractivePopupOrTextFocus(DependencyObject? focused) =>
        AnyFocusAncestor(focused, static node =>
            node is TextBoxBase or PasswordBox or ComboBoxItem or MenuItem or MenuBase ||
            node is ComboBox { IsDropDownOpen: true } ||
            node is Popup { IsOpen: true } ||
            string.Equals(node.GetType().Name, "PopupRoot", StringComparison.Ordinal));

    internal static bool IsInteractiveSpaceConsumer(DependencyObject? focused) =>
        IsInteractivePopupOrTextFocus(focused) ||
        AnyFocusAncestor(focused, static node =>
            node is ButtonBase or ComboBox or Selector or ListBoxItem or TreeView or TreeViewItem or
                    RangeBase or Thumb or Expander or TabItem or System.Windows.Documents.Hyperlink or
                    ColorGradingWheelControl or ToneCurveCanvas);

    internal static bool ConsumesHorizontalArrowKey(DependencyObject? focused) =>
        IsInteractivePopupOrTextFocus(focused) ||
        AnyFocusAncestor(focused, static node =>
            node is TreeView or TreeViewItem or Selector or ListBoxItem or Expander or TabItem or
                    Slider or ScrollBar or ComboBox or ComboBoxItem or
                    MenuBase or MenuItem or TextBoxBase or PasswordBox or GridSplitter or
                    ColorGradingWheelControl or ToneCurveCanvas or HslPanel);

    private bool IsCanvasOrWindowTabTarget(DependencyObject? target) =>
        target == null || ReferenceEquals(target, this) || target is PhotoCanvas;

    internal bool CanToggleSidebarsOnTab(DependencyObject? focused, DependencyObject? source) =>
        !IsInteractivePopupOrTextFocus(focused) &&
        !IsInteractivePopupOrTextFocus(source) &&
        IsCanvasOrWindowTabTarget(focused) &&
        IsCanvasOrWindowTabTarget(source);

    private bool CanUseSpaceForCanvas(DependencyObject? focused, DependencyObject? source)
    {
        if (IsInteractivePopupOrTextFocus(focused) || IsInteractivePopupOrTextFocus(source))
            return false;
        if (ResultCanvas.IsMouseCaptured || NeutralCanvas.IsMouseCaptured ||
            (Mouse.LeftButton == MouseButtonState.Pressed && (ResultCanvas.IsMouseOver || NeutralCanvas.IsMouseOver)))
            return true;
        return !IsInteractiveSpaceConsumer(focused) && !IsInteractiveSpaceConsumer(source);
    }

    internal ModifierKeys? ModifierKeysOverrideForTests { get; set; }
    private ModifierKeys CurrentKeyboardModifiers => ModifierKeysOverrideForTests ?? Keyboard.Modifiers;

    private void KeyPressed(object sender, KeyEventArgs e)
    {
        if (UpdateInstallationActive) return;
        var focused = Keyboard.FocusedElement as DependencyObject;
        var source = e.OriginalSource as DependencyObject;
        var inNestedDropdownOrMenuOrText =
            AnyFocusAncestor(focused, static n => n is TextBoxBase or PasswordBox or ComboBoxItem or MenuItem or MenuBase || n is ComboBox { IsDropDownOpen: true }) ||
            AnyFocusAncestor(source, static n => n is TextBoxBase or PasswordBox or ComboBoxItem or MenuItem or MenuBase || n is ComboBox { IsDropDownOpen: true });
        if (e.Key == Key.Escape && (ProcessingPopup.IsOpen || HistogramPopup.IsOpen) && !inNestedDropdownOrMenuOrText)
        {
            ProcessingPopup.IsOpen = HistogramPopup.IsOpen = false;
            e.Handled = true;
            return;
        }
        if (e.Key == Key.OemComma && CurrentKeyboardModifiers == ModifierKeys.Control && !inNestedDropdownOrMenuOrText)
        {
            if (CanOpenSettings)
            {
                OpenSettings();
                e.Handled = true;
            }
            return;
        }
        if (IsInteractivePopupOrTextFocus(focused) || IsInteractivePopupOrTextFocus(source)) return;
        var viewingKey = ViewingKey(e);
        var startsBeforeKey = viewingKey == Key.Oem5 && !previewController.BeforeKeyDown;
        if (viewingKey == Key.Oem5 && !AnyFocusAncestor(focused, static n => n is ComboBox) && !AnyFocusAncestor(source, static n => n is ComboBox))
            previewController.BeforeKeyDown = true;
        if (e.Key == Key.Escape)
        {
            if (HandleLocalEscape()) { e.Handled = true; return; }
            if (ProcessingPopup.IsOpen || HistogramPopup.IsOpen) { ProcessingPopup.IsOpen = HistogramPopup.IsOpen = false; e.Handled = true; return; }
            if (workspaceController.WorkspaceLayout.LibraryAt(WorkspaceWidth) == LibraryPresentation.Drawer && DismissWorkspaceTransient()) { e.Handled = true; return; }
            if (inspectorController.QuickPresetsVisible) { CloseQuickPresets(); e.Handled = true; return; }
            if (TryHandleCanvasProbeEscape()) { e.Handled = true; return; }
            if (documentController.EditGesture != null) { CancelParameterInputs(); CancelEditGesture(); e.Handled = true; return; }
            if (canvasController.Transform.Active) { _ = ResolveTransformDraft(); e.Handled = true; return; }
            if (canvasController.Inspection.HandleEscape()) { RefreshInspection(); RefreshViewingFrames(); e.Handled = true; return; }
            if (DismissWorkspaceTransient()) { e.Handled = true; return; }
            if (previewController.Compare) { SetComparisonMode(false, false); e.Handled = true; return; }
        }
        var mods = CurrentKeyboardModifiers;
        if (!IsAgentTakeoverLocked)
        {
            if (e.Key == Key.Z && mods == ModifierKeys.Control) { RunPhotoHistory(true); e.Handled = true; return; }
            if ((e.Key == Key.Y && mods == ModifierKeys.Control) ||
                (e.Key == Key.Z && mods == (ModifierKeys.Control | ModifierKeys.Shift)))
            { RunPhotoHistory(false); e.Handled = true; return; }
            if (e.Key == Key.C && mods == (ModifierKeys.Control | ModifierKeys.Shift)) { CopyAdjustmentsClicked(sender, e); e.Handled = true; return; }
            if (e.Key == Key.V && mods == (ModifierKeys.Control | ModifierKeys.Shift)) { PasteAdjustmentsClicked(sender, e); e.Handled = true; return; }
            if (e.Key == Key.R && mods == (ModifierKeys.Control | ModifierKeys.Shift)) { RequestReset(new(EditorResetKind.All)); e.Handled = true; return; }
            if (e.Key == Key.U && mods == ModifierKeys.Control) { if (CanAutoAdjust) AutoAdjustClicked(sender, e); e.Handled = true; return; }
            if (e.Key == Key.O && mods == ModifierKeys.Control) { OpenClicked(sender, e); e.Handled = true; return; }
        }
        if (ShowsPhotoWorkspace && !ViewInputBlocked)
        {
            if ((e.Key is Key.D0 or Key.NumPad0) && mods == ModifierKeys.Control) { FitClicked(sender, e); e.Handled = true; return; }
            if ((e.Key is Key.D1 or Key.NumPad1) && mods == ModifierKeys.Control) { ActualClicked(sender, e); e.Handled = true; return; }
            if ((e.Key is Key.Add or Key.OemPlus) && (mods == ModifierKeys.Control || mods == (ModifierKeys.Control | ModifierKeys.Shift))) { ZoomInClicked(sender, e); e.Handled = true; return; }
            if ((e.Key is Key.Subtract or Key.OemMinus) && mods == ModifierKeys.Control) { ZoomOutClicked(sender, e); e.Handled = true; return; }
        }

        if (ViewInputBlocked || ProcessingPopup.IsOpen || HistogramPopup.IsOpen ||
            AnyFocusAncestor(focused, static n => n is ComboBox) ||
            AnyFocusAncestor(source, static n => n is ComboBox)) return;
        if (mods is not ModifierKeys.None and not ModifierKeys.Shift) return;
        var shift = mods == ModifierKeys.Shift;

        if (viewingKey == Key.Tab)
        {
            if (!shift && !e.IsRepeat && workspaceController.WorkspaceLayout.Mode != WorkspaceMode.Preview &&
                CanToggleSidebarsOnTab(focused, source))
            {
                ToggleBothSidebars();
                e.Handled = true;
            }
            return;
        }
        if (viewingKey == Key.G && !shift)
        {
            if (!e.IsRepeat) SwitchWorkspace(WorkspaceMode.Selection);
            e.Handled = true;
            return;
        }
        if (viewingKey == Key.D && !shift)
        {
            if (!e.IsRepeat) SwitchWorkspace(WorkspaceMode.Editing);
            e.Handled = true;
            return;
        }
        if (viewingKey == Key.F && !shift)
        {
            if (!e.IsRepeat)
            {
                if (workspaceController.WorkspaceLayout.Mode == WorkspaceMode.Preview)
                    SwitchWorkspace(WorkspaceMode.Editing);
                else if (previewController.Result != null)
                    SwitchWorkspace(WorkspaceMode.Preview);
            }
            e.Handled = true;
            return;
        }

        if (!ShowsPhotoWorkspace) return;

        if (viewingKey == Key.Space && !shift)
        {
            if (previewController.Result != null && !canvasController.Transform.Active &&
                (spaceKeyDown || CanUseSpaceForCanvas(focused, source) || !e.IsRepeat && ObjectSelectTakesSpace))
            {
                BeginSpacePanState();
                e.Handled = true;
            }
            return;
        }
        if (!shift && !IsAgentTakeoverLocked && (viewingKey is Key.Left or Key.Right) &&
            !canvasController.Transform.Active && !ResultCanvas.ComparisonEnabled &&
            !ResultCanvas.HslTargetEnabled && !ResultCanvas.WbProbeEnabled &&
            !ResultCanvas.PointColorProbeEnabled && !ResultCanvas.MaskRangeEyedropperEnabled &&
            !ConsumesHorizontalArrowKey(focused) && !ConsumesHorizontalArrowKey(source))
        {
            if (StepAdjacentPhoto(viewingKey == Key.Left ? -1 : 1))
                e.Handled = true;
            return;
        }
        if (viewingKey == Key.Oem5 && !shift) { if (startsBeforeKey) BeginHoldingBefore(); e.Handled = true; return; }
        if (!IsAgentTakeoverLocked)
        {
            if (viewingKey == Key.O && !shift) { ToggleMaskOverlayShortcut(); e.Handled = true; return; }
            if (viewingKey == Key.OemOpenBrackets && !shift) { StepLocalRadiusShortcut(false); e.Handled = true; return; }
            if (viewingKey == Key.OemCloseBrackets && !shift) { StepLocalRadiusShortcut(true); e.Handled = true; return; }
            if (viewingKey == Key.OemOpenBrackets && shift) { StepLocalFeatherShortcut(false); e.Handled = true; return; }
            if (viewingKey == Key.OemCloseBrackets && shift) { StepLocalFeatherShortcut(true); e.Handled = true; return; }
        }

        if (e.IsRepeat) return;

        if (viewingKey == Key.Z && !shift) { ToggleZoomAtHoverOrCenter(); e.Handled = true; }
        else if (viewingKey == Key.D1 && !shift) { ActualClicked(sender, e); e.Handled = true; }
        else if ((viewingKey is Key.Add or Key.OemPlus) && !shift) { ZoomInClicked(sender, e); e.Handled = true; }
        else if ((viewingKey is Key.Subtract or Key.OemMinus) && !shift) { ZoomOutClicked(sender, e); e.Handled = true; }
        else if (viewingKey == Key.I && !shift) { InfoClicked(sender, e); e.Handled = true; }
        else if (viewingKey == Key.G && shift) { ToggleGray50Clicked(sender, e); e.Handled = true; }
        else if (viewingKey == Key.J && !shift)
        {
            if (previewController.Result != null && !canvasController.Transform.Active)
                ClippingClicked(sender, e);
            e.Handled = true;
        }
        else if (viewingKey == Key.Y)
        {
            if (documentController.File != null && previewController.Result != null && !canvasController.Transform.Active)
            {
                var targetSwipe = shift;
                if (previewController.Compare && previewController.Swipe == targetSwipe)
                    SetComparisonMode(false, false);
                else
                    SetComparisonMode(true, targetSwipe);
            }
            e.Handled = true;
        }
        else if (!IsAgentTakeoverLocked)
        {
            if (viewingKey == Key.R && !shift) { ToggleCropShortcut(); e.Handled = true; }
            else if (viewingKey == Key.W && !shift) { ToggleWbProbeShortcut(); e.Handled = true; }
            else if (viewingKey == Key.Q && !shift) { ToggleSpotHealShortcut(); e.Handled = true; }
            else if (viewingKey == Key.K && !shift) { ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush); e.Handled = true; }
            else if (viewingKey == Key.M) { ActivateLocalMaskShortcut(shift ? LocalMaskComponentKind.RadialGradient : LocalMaskComponentKind.LinearGradient); e.Handled = true; }
        }
    }

    internal bool StepAdjacentPhoto(int delta)
    {
        if (documentController.File is not { } current || documentController.Exporting ||
            documentController.Closing || UpdateInstallationActive || canvasController.Transform.Active || IsAgentTakeoverLocked)
            return false;
        IReadOnlyList<string> ordered = workspaceController.FolderPhotoOrder;
        var index = -1;
        for (var i = 0; i < ordered.Count; i++)
        {
            if (StringComparer.OrdinalIgnoreCase.Equals(ordered[i], current))
            {
                index = i;
                break;
            }
        }
        if (index < 0 && Path.GetDirectoryName(current) is { Length: > 0 } dir && Directory.Exists(dir))
        {
            try
            {
                ordered = new DirectoryInfo(dir).EnumerateFiles()
                    .Where(child => (child.Attributes & (FileAttributes.Hidden | FileAttributes.ReparsePoint)) == 0)
                    .Where(child => LibraryEntry.IsDirectoryImageCandidate(child.FullName))
                    .OrderBy(child => child.Name, StringComparer.OrdinalIgnoreCase)
                    .Select(child => child.FullName)
                    .ToArray();
                for (var i = 0; i < ordered.Count; i++)
                {
                    if (StringComparer.OrdinalIgnoreCase.Equals(ordered[i], current))
                    {
                        index = i;
                        break;
                    }
                }
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { return false; }
        }
        var nextIndex = index + delta;
        if (index < 0 || nextIndex < 0 || nextIndex >= ordered.Count) return false;
        CancelParameterInputs();
        CancelViewingInput();
        if (!SaveEditsOrConfirmSwitchPhoto()) return false;
        var nextPath = ordered[nextIndex];
        var thumb = workspaceController.BrowsedFolder?.Photos.FirstOrDefault(p => StringComparer.OrdinalIgnoreCase.Equals(p.Path, nextPath))?.Thumbnail;
        previewController.UpdateBrowsingFolderOrder(ordered);
        OpenFile(nextPath, thumb);
        return true;
    }

    internal void ToggleCropShortcut()
    {
        if (documentController.File == null || previewController.Result == null ||
            documentController.Exporting || documentController.Closing || inspectorController.PendingAllReset != null)
            return;
        if (canvasController.Transform.Active)
        {
            if (canvasController.Transform.Tool == TransformTool.Geometry && !GeometryEditor.ShowPerspective)
            {
                _ = ResolveTransformDraft();
                RefreshControls();
                return;
            }
        }
        if (workspaceController.WorkspaceLayout.Mode != WorkspaceMode.Editing)
            SwitchWorkspace(WorkspaceMode.Editing);
        if (!ShowsInspector)
        {
            workspaceController.WorkspaceLayout.ShowInspector();
            RefreshWorkspace();
        }
        GeometryCategoryClicked(this, new RoutedEventArgs());
    }

    internal void ToggleWbProbeShortcut()
    {
        if (documentController.File == null || previewController.Result == null ||
            documentController.Exporting || documentController.Closing || inspectorController.PendingAllReset != null)
            return;
        if (canvasController.CanvasProbes.IsWhiteBalance)
        {
            SetWbProbeMode(false);
            return;
        }
        if (workspaceController.WorkspaceLayout.Mode != WorkspaceMode.Editing)
            SwitchWorkspace(WorkspaceMode.Editing);
        if (!ShowsInspector)
        {
            workspaceController.WorkspaceLayout.ShowInspector();
            RefreshWorkspace();
        }
        SelectTool(EditorAdjustmentTool.WhiteBalance);
        if (CanUseWbProbe)
            SetWbProbeMode(true);
    }

    private void ExportJpegClicked(object sender, RoutedEventArgs e) => Export(ExportFormat.Jpeg);
    private void ExportHdrJpegClicked(object sender, RoutedEventArgs e) => Export(ExportFormat.HdrJpeg);
    private void ExportSdrJpegClicked(object sender, RoutedEventArgs e) => Export(ExportFormat.SdrJpeg);
    private void ExportPngClicked(object sender, RoutedEventArgs e) => Export(ExportFormat.Png);
    private void ExportTiffClicked(object sender, RoutedEventArgs e) => Export(ExportFormat.Tiff);
    private void ExportDngClicked(object sender, RoutedEventArgs e) => Export(ExportFormat.RenderedDng);

    private void ExportOriginalSizeClicked(object sender, RoutedEventArgs e)
    {
        documentController.ExportLongEdge = null;
        RefreshExportSizeMenu();
    }

    private void ExportSizeClicked(object sender, RoutedEventArgs e)
    {
        if (sender is MenuItem { Tag: string text } && int.TryParse(text, out var edge))
        {
            documentController.ExportLongEdge = ExportSize.IsValid(edge) ? edge : null;
            RefreshExportSizeMenu();
        }
    }

    private void ExportCustomSizeClicked(object sender, RoutedEventArgs e)
    {
        var value = LongEdgeDialog.Show(this, documentController.ExportLongEdge);
        if (value is not null)
        {
            documentController.ExportLongEdge = value;
            RefreshExportSizeMenu();
        }
    }

    private void RefreshExportSizeMenu()
    {
        if (ExportOriginalSize == null) return;
        var exportLongEdge = documentController.ExportLongEdge;
        ExportOriginalSize.IsChecked = exportLongEdge == null;
        ExportSize2048.IsChecked = exportLongEdge == 2048;
        ExportSize3000.IsChecked = exportLongEdge == 3000;
        ExportSize4096.IsChecked = exportLongEdge == 4096;
        ExportCustomSize.IsChecked = exportLongEdge.HasValue && exportLongEdge != 2048 && exportLongEdge != 3000 && exportLongEdge != 4096;
        ExportCustomSize.Header = ExportCustomSize.IsChecked == true ? Loc.Format("自定义 {0} px", exportLongEdge) : Loc.Text("自定义…");
    }

    private void ExportSharpeningClicked(object sender, RoutedEventArgs e)
    {
        if (sender is MenuItem { Tag: string text } && int.TryParse(text, out var level) && Enum.IsDefined((OutputSharpening)level))
        {
            documentController.ExportOutputSharpening = (OutputSharpening)level;
            RefreshExportSharpeningMenu();
        }
    }

    private void RefreshExportSharpeningMenu()
    {
        if (ExportSharpeningOff == null) return;
        var exportOutputSharpening = documentController.ExportOutputSharpening;
        ExportSharpeningOff.IsChecked = exportOutputSharpening == OutputSharpening.Off;
        ExportSharpeningLow.IsChecked = exportOutputSharpening == OutputSharpening.Low;
        ExportSharpeningStandard.IsChecked = exportOutputSharpening == OutputSharpening.Standard;
        ExportSharpeningHigh.IsChecked = exportOutputSharpening == OutputSharpening.High;
    }

    private void ExportTiffCompressionClicked(object sender, RoutedEventArgs e)
    {
        if (sender is MenuItem { Tag: string text } && int.TryParse(text, out var value) && Enum.IsDefined((TiffCompression)value))
        {
            documentController.ExportTiffCompression = (TiffCompression)value;
            RefreshExportTiffCompressionMenu();
        }
    }

    private void RefreshExportTiffCompressionMenu()
    {
        if (ExportTiffCompressionDeflate == null) return;
        var compression = documentController.ExportTiffCompression;
        ExportTiffCompressionDeflate.IsChecked = compression == TiffCompression.Deflate;
        ExportTiffCompressionLzw.IsChecked = compression == TiffCompression.Lzw;
    }

    private void ExportColorSpaceClicked(object sender, RoutedEventArgs e)
    {
        if (sender is MenuItem { Tag: string text } && int.TryParse(text, out var value) && Enum.IsDefined((ExportColorSpace)value))
        {
            documentController.ExportColorSpace = (ExportColorSpace)value;
            RefreshExportColorSpaceMenu();
        }
    }

    private void RefreshExportColorSpaceMenu()
    {
        if (ExportColorSpaceSrgb == null) return;
        var colorSpace = documentController.ExportColorSpace;
        ExportColorSpaceSrgb.IsChecked = colorSpace == ExportColorSpace.Srgb;
        ExportColorSpaceDisplayP3.IsChecked = colorSpace == ExportColorSpace.DisplayP3;
        ExportColorSpaceAdobeRgb.IsChecked = colorSpace == ExportColorSpace.AdobeRgb;
        ExportColorSpaceProPhotoRgb.IsChecked = colorSpace == ExportColorSpace.ProPhotoRgb;
    }

    private void ExportIncludeLocationClicked(object sender, RoutedEventArgs e)
    {
        documentController.ExportIncludeLocation = !documentController.ExportIncludeLocation;
        RefreshExportPrivacyMenu();
    }

    private void ExportIncludeSerialNumbersClicked(object sender, RoutedEventArgs e)
    {
        documentController.ExportIncludeSerialNumbers = !documentController.ExportIncludeSerialNumbers;
        RefreshExportPrivacyMenu();
    }

    private void ExportJpegQualityClicked(object sender, RoutedEventArgs e)
    {
        var chosen = JpegQualityDialog.Show(
            this,
            documentController.ExportJpegQualityValue,
            (quality, token) => EstimateCurrentSinglePhotoJpegAsync(quality, documentController.Settings.IsHDREditing, token));
        if (chosen is { } next)
        {
            documentController.ExportJpegQualityValue = next;
            exportSdrEstimateSummary = null;
            exportHdrEstimateSummary = null;
            RefreshExportJpegQualityMenu();
            ScheduleSingleExportMenuEstimate();
        }
    }

    internal void ClearSingleExportSizeEstimateCache()
    {
        exportEstimateCts?.Cancel();
        exportEstimateCts?.Dispose();
        exportEstimateCts = null;
        exportEstimateCache.Clear();
        exportSdrEstimateSummary = null;
        exportHdrEstimateSummary = null;
        RefreshExportJpegQualityMenu();
    }

    private Task<JpegSizeEstimate?> EstimateCurrentSinglePhotoJpegAsync(int quality, bool isHdr, CancellationToken token)
    {
        var file = documentController.File;
        var result = previewController.Result;
        if (string.IsNullOrEmpty(file) || result == null || result.NativeWidth <= 0 || result.NativeHeight <= 0)
            return Task.FromResult<JpegSizeEstimate?>(null);
        var longEdge = documentController.ExportLongEdge;
        var estimateFormat = isHdr ? ExportFormat.HdrJpeg : ExportFormat.Jpeg;
        var estimateInput = estimateFormat.ResolveJpegSizeEstimateInput(
            documentController.Settings.IsHDREditing,
            documentController.ExportColorSpace);
        var cacheKey = $"{file}|{result.NativeWidth}x{result.NativeHeight}|{longEdge ?? 0}|{quality}|{estimateInput.ColorSpace}|{estimateInput.IsHdr}|{documentController.EditRevision}";
        if (exportEstimateCache.TryGetValue(cacheKey, out var cached))
            return Task.FromResult<JpegSizeEstimate?>(cached);
        var previewImage = result.Image;
        var nw = result.NativeWidth;
        var nh = result.NativeHeight;
        return Task.Run(() =>
        {
            if (token.IsCancellationRequested) return null;
            var est = RenderEngine.EstimateJpegFileSize(previewImage, nw, nh, longEdge, quality, estimateInput.ColorSpace, estimateInput.IsHdr);
            if (est != null && !token.IsCancellationRequested)
                Dispatcher.BeginInvoke(new Action(() => exportEstimateCache[cacheKey] = est));
            return est;
        }, token);
    }

    private void ScheduleSingleExportMenuEstimate()
    {
        exportEstimateCts?.Cancel();
        exportEstimateCts?.Dispose();
        exportEstimateCts = null;
        var result = previewController.Result;
        if (documentController.File == null || result == null || result.NativeWidth <= 0 || result.NativeHeight <= 0)
            return;
        var cts = new CancellationTokenSource();
        exportEstimateCts = cts;
        var quality = documentController.ExportJpegQualityValue;
        var isHdrEditing = documentController.Settings.IsHDREditing;
        _ = Task.Run(async () =>
        {
            try
            {
                await Task.Delay(80, cts.Token);
                var sdrTask = EstimateCurrentSinglePhotoJpegAsync(quality, isHdr: false, cts.Token);
                var hdrTask = isHdrEditing
                    ? EstimateCurrentSinglePhotoJpegAsync(quality, isHdr: true, cts.Token)
                    : Task.FromResult<JpegSizeEstimate?>(null);
                await Task.WhenAll(sdrTask, hdrTask);
                if (cts.Token.IsCancellationRequested) return;
                var sdrEst = await sdrTask;
                var hdrEst = await hdrTask;
                await Dispatcher.InvokeAsync(() =>
                {
                    if (cts.Token.IsCancellationRequested) return;
                    exportSdrEstimateSummary = sdrEst != null ? ExportJpegQuality.FormatApproximateBytes(sdrEst.EstimatedBytes) : null;
                    exportHdrEstimateSummary = hdrEst != null ? ExportJpegQuality.FormatApproximateBytes(hdrEst.EstimatedBytes) : null;
                    RefreshExportJpegQualityMenu();
                });
            }
            catch (OperationCanceledException) { }
            catch { }
        }, cts.Token);
    }

    internal static (string QualityMenuHeader, string JpegTooltip, string SdrJpegTooltip, string HdrJpegTooltip) FormatSingleExportMenuLabels(
        int quality,
        bool isHdrEditing,
        string? sdrEstimateSummary,
        string? hdrEstimateSummary)
    {
        var primarySummary = isHdrEditing ? (hdrEstimateSummary ?? sdrEstimateSummary) : sdrEstimateSummary;
        var estimateSuffix = string.IsNullOrEmpty(primarySummary) ? "" : $" · {primarySummary}";
        var qualityHeader = Loc.Format("JPEG 质量 ({0})…", quality) + estimateSuffix;
        static string FormatTooltip(int q, string? summary) => string.IsNullOrEmpty(summary)
            ? Loc.Format("JPEG：质量 {0}，保留可读取拍摄信息。", q)
            : Loc.Format("JPEG：质量 {0}（{1}），保留可读取拍摄信息。", q, summary);
        var sdrTooltip = FormatTooltip(quality, sdrEstimateSummary);
        var hdrTooltip = FormatTooltip(quality, isHdrEditing ? hdrEstimateSummary : null);
        return (qualityHeader, sdrTooltip, sdrTooltip, hdrTooltip);
    }

    private void RefreshExportJpegQualityMenu()
    {
        var labels = FormatSingleExportMenuLabels(
            documentController.ExportJpegQualityValue,
            documentController.Settings.IsHDREditing,
            exportSdrEstimateSummary,
            exportHdrEstimateSummary);
        if (ExportJpegQualityItem != null) ExportJpegQualityItem.Header = labels.QualityMenuHeader;
        if (ExportJpeg != null) ExportJpeg.ToolTip = labels.JpegTooltip;
        if (ExportHdrJpeg != null) ExportHdrJpeg.ToolTip = labels.HdrJpegTooltip;
        if (ExportSdrJpeg != null) ExportSdrJpeg.ToolTip = labels.SdrJpegTooltip;
    }

    private void RefreshExportPrivacyMenu()
    {
        if (ExportIncludeLocationItem == null || ExportIncludeSerialNumbersItem == null) return;
        ExportIncludeLocationItem.IsChecked = documentController.ExportIncludeLocation;
        ExportIncludeSerialNumbersItem.IsChecked = documentController.ExportIncludeSerialNumbers;
    }

    private async void Export(ExportFormat format)
    {
        if (AIBlocksOutput || !documentController.ExactReady || previewController.Scheduler.Busy ||
            previewResize.IsEnabled || documentController.Exporting || documentController.File == null) return;
        if (documentController.Settings.IsHDREditing && format == ExportFormat.Tiff)
        {
            SetStatus(() => Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。"), true);
            return;
        }
        var suffix = format.Suffix();
        var dialog = new SaveFileDialog
        {
            Title = Loc.Text("导出"),
            Filter = format switch
            {
                ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg => format.Title() + "|*.jpg;*.jpeg",
                ExportFormat.Png => format.Title() + "|*.png",
                ExportFormat.Tiff => format.Title() + "|*.tif;*.tiff",
                ExportFormat.RenderedDng => Loc.Text("DNG · 渲染型") + "|*.dng",
                _ => throw new ArgumentOutOfRangeException(nameof(format))
            },
            DefaultExt = "." + suffix,
            AddExtension = true,
            OverwritePrompt = true,
            FileName = Path.GetFileNameWithoutExtension(documentController.File) + "-" + LookTitle
        };
        dialog.FileOk += (_, args) =>
        {
            if (!format.AcceptsPath(dialog.FileName))
            {
                args.Cancel = true;
                MessageBox.Show(this, Loc.Format("请选择 {0} 文件扩展名。", format.Title()), Loc.Text("导出"),
                    MessageBoxButton.OK, MessageBoxImage.Warning);
            }
        };
        if (dialog.ShowDialog(this) != true) return;
        await ExportPhoto(format, dialog.FileName);
    }

    internal async Task ExportPhoto(ExportFormat format, string destination)
    {
        if (AIBlocksOutput || !documentController.ExactReady || previewController.Scheduler.Busy ||
            previewResize.IsEnabled || documentController.Exporting || documentController.File == null ||
            documentController.Closing) return;
        CancelAutoAdjust();
        if (Path.GetFullPath(destination).Equals(Path.GetFullPath(documentController.File), StringComparison.OrdinalIgnoreCase))
        {
            SetStatus(() => Loc.Text("不能覆盖原始文件。"), true);
            return;
        }
        var input = documentController.File;
        var adjustment = documentController.Settings.Clone();
        var film = documentController.Lut;
        var gpuMode = RequestedGpuMode;
        var aiDevice = workspaceController.AiPreference.DeviceID;
        var lastBackend = 0;
        var temp = TempCleanup.CreateExportStagingPath(destination, format.Suffix());
        var stagingDirectory = exportStagingDirectory;
        var size = documentController.ExportLongEdge;
        var sharpening = format == ExportFormat.RenderedDng ? OutputSharpening.Off : documentController.ExportOutputSharpening;
        var tiffCompression = format.SupportsTiffCompression() ? documentController.ExportTiffCompression : TiffCompression.Deflate;
        var colorSpace = !documentController.Settings.IsHDREditing && format.SupportsExportColorSpace()
            ? documentController.ExportColorSpace
            : ExportColorSpace.Srgb;
        var includeLocation = format != ExportFormat.RenderedDng && documentController.ExportIncludeLocation;
        var includeSerialNumbers = format != ExportFormat.RenderedDng && documentController.ExportIncludeSerialNumbers;
        var jpegQuality = format.SupportsJpegQuality() ? documentController.ExportJpegQualityValue : ExportJpegQuality.Default;
        documentController.ForegroundBusy = true;
        RefreshControls();
        SetStatus(() => Loc.Text("正在导出…"));
        ExportStagingLease? staging = null;
        try
        {
            using var sourceLock = WindowsFileIdentity.OpenReadLock(input);
            if (WindowsFileIdentity.IsSameFile(sourceLock, destination))
            {
                SetStatus(() => Loc.Text("不能覆盖原始文件。"), true);
                return;
            }
            await Task.Run(() =>
            {
                TempCleanup.SweepExpiredExportStagingInDirectory(Path.GetDirectoryName(temp)!, DateTime.UtcNow, TempCleanup.DefaultRetention, stagingDirectory);
                staging = TempCleanup.BeginExportStaging(temp, stagingDirectory);
                var activeEngine = EnsureRenderEngine(gpuMode, aiDevice);
                activeEngine.Render(input, adjustment, film, 0, false, temp, longEdge: size, formatOverride: format, outputSharpening: sharpening, tiffCompression: tiffCompression, exportColorSpace: colorSpace, includeLocation: includeLocation, includeSerialNumbers: includeSerialNumbers, jpegQuality: jpegQuality);
                lastBackend = activeEngine.LastBackend;
            });
            if (WindowsFileIdentity.IsSameFile(sourceLock, destination))
            {
                SetStatus(() => Loc.Text("不能覆盖原始文件。"), true);
                return;
            }
            File.Move(temp, destination, true);
            documentController.UsageAnalytics.Record(new ExportCompletedEvent());
            documentController.DiagnosticSession.RecordBreadcrumb(
                "export",
                "exportCompleted",
                "Single photo export completed",
                new()
                {
                    ["format"] = format.Suffix(),
                    ["backend"] = lastBackend.ToString(),
                });
            documentController.LastExportedPath = destination;
            ExportRevealButton.Visibility = Visibility.Visible;
            SetStatus(() => Loc.Format("已导出（{0}）：{1}", (lastBackend == 3 ? "Direct3D 11" : "CPU"), destination));
        }
        catch (Exception ex) { if (!HandleAIFailure(ex)) Report(ex); }
        finally
        {
            staging?.Dispose();
            TempCleanup.TryDeleteExportStagingFile(temp);
            documentController.ForegroundBusy = false;
            RefreshControls();
            if (documentController.Closing) FinishClose();
            else ResumePreview();
        }
    }

    private static bool IsBuiltInLook(string path) => InspectorToolController.IsBuiltInLook(path);

    private void WindowClosing(object? sender, CancelEventArgs e)
    {
        if (unsavedDeparturePromptActive) { e.Cancel = true; return; }
        if (!workspaceController.UpdateQuitApproved)
        {
            e.Cancel = true;
            Dispatcher.BeginInvoke(new Action(() => _ = PrepareUpdateQuitAsync()));
            return;
        }
        workspaceController.UpdateQuitApproved = false;
        CancelParameterInputs(); CancelViewingInput();
        ClearSharpenMaskPreview(); ClearCaptureSharpeningMaskPreview();
        if (!ResolveTransformDraft() || !SaveEditsOrConfirmClose()) { e.Cancel = true; return; }
        if (Application.Current is App app) app.SetSystemPhotoAdmission(false);
        CancelAutoAdjust(); ExitMaskLayerIsolation(reschedule: false);
        CancelPendingCloudOpen(); documentController.Closing = true;
        documentController.Dispose();
        photoFolderRefresh.Stop();
        workspaceController.Dispose();
        StopAIWork();
        previewResize.Stop();
        if (documentController.BatchWindow is { } batch)
        {
            batch.PreserveOnUpdateExit = UpdateInstallationActive;
            batch.Close();
            if (batch.IsVisible && !batch.Busy) { e.Cancel = true; RecoverFailedClose(batch); return; }
        }
        ClearReferenceView(evictCache: true);
        RefreshViewingFrames();
        thumbnailRefresh.Stop();
        foreach (var entry in workspaceController.ActiveThumbnails) entry.ReleaseThumbnail();
        foreach (var entry in workspaceController.VisibleThumbnails) entry.ReleaseThumbnail();
        workspaceController.ActiveThumbnails.Clear();
        workspaceController.VisibleThumbnails.Clear();
        LibraryEntry.SharedThumbnailCache.Clear();
        ClearLookPreviews();
        if (previewController.Scheduler.Busy || documentController.Exporting || !AIWorkStopped)
        {
            e.Cancel = true;
            documentController.Closing = true;
            IsEnabled = false;
            SetStatus(() => Loc.Text("正在完成当前任务后关闭…"));
            return;
        }
        e.Cancel = true;
        Dispatcher.BeginInvoke(new Action(FinishClose));
    }

    private async void FinishClose()
    {
        if (documentController.CloseFinished || documentController.AnalyticsDisposed ||
            previewController.Scheduler.Active != null || documentController.Exporting ||
            !AIWorkStopped) return;
        documentController.AnalyticsDisposed = true;
        IsEnabled = false;
        // 离线时 SDK 关闭可能一直等网络：最多等 ShutdownLimit，之后照常退出
        await documentController.UsageAnalytics.CloseAsync(UsageAnalytics.ShutdownLimit);
        if (workspaceController.PhotoPreviewsInstance is { } previews)
        {
            previews.Store.Changed -= PhotoEditChanged;
            previews.Ready -= PhotoPreviewReady;
            previews.AIPreparationChanged -= PhotoPreviewAIPreparationChanged;
            await previews.DisposeAsync();
            workspaceController.PhotoPreviewsInstance = null;
        }
        documentController.CloseFinished = true; ShutdownPhotoIdentityForClose(); DisposeLookPreviews();
        previewController.Dispose();
        Closing -= WindowClosing;
        Close();
    }
}
