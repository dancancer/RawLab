using System.ComponentModel;
using System.Diagnostics;
using System.Windows.Automation;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using Microsoft.Win32;

namespace RawLab.Windows;
public partial class MainWindow
{
    private string exportStagingDirectory = "";
    private void CompareClicked(object sender,RoutedEventArgs e)
    {if(compare)SetComparisonMode(false,false);else SetComparisonMode(true,view.PreferredMode==ComparisonMode.Wipe);}
    private void ExportMenuClicked(object sender,RoutedEventArgs e)=>ZoomClicked(sender,e);
    private void CompareOffClicked(object sender,RoutedEventArgs e)=>SetComparisonMode(false,false);
    private void CompareSideClicked(object sender,RoutedEventArgs e)=>SetComparisonMode(true,false);
    private void CompareSwipeClicked(object sender,RoutedEventArgs e)=>SetComparisonMode(true,true);
    internal void SetComparisonMode(bool enabled,bool sliding)
    {
        if(transform.Active || file==null || exporting){RefreshComparisonSelection();return;}
        CancelViewingInput();
        if(enabled)view.Select(sliding ? ComparisonMode.Wipe : ComparisonMode.SideBySide);else view.SetEnabled(false);
        RefreshComparisonLayout();RefreshControls();RefreshViewingFrames();
        if(view.NeedsReference && !ReferenceCurrent)Schedule();
    }
    private void RefreshComparisonSelection()
    {

        CompareOff.IsChecked=MenuCompareOff.IsChecked=!compare;
        CompareSide.IsChecked=MenuCompareSide.IsChecked=compare && !swipe;
        CompareSwipe.IsChecked=MenuCompareSwipe.IsChecked=swipe;
        CompareButton.Tag=compare ? "selected" : null;
        AutomationProperties.SetItemStatus(CompareButton,Loc.Text(!compare ? "关闭对比" : swipe ? "分割线" : "并排"));
        CompareButton.ToolTip=Loc.Text(compare ? "关闭对比" : "开启对比");AutomationProperties.SetName(CompareButton,(string)CompareButton.ToolTip);
        BeforeViewMenu.IsChecked=view.HoldingBefore;
        BeforeViewMenu.Header=Loc.Text(view.HoldingBefore ? "返回调整后" : "查看调整前");
        BeforeViewMenu.IsEnabled=file!=null && !transform.Active && !compare && !exporting;
        CompareModeButton.IsEnabled=CompareButton.IsEnabled;
        CompareOff.IsEnabled=CompareSide.IsEnabled=CompareSwipe.IsEnabled=MenuCompareOff.IsEnabled=MenuCompareSide.IsEnabled=MenuCompareSwipe.IsEnabled=file!=null && !transform.Active && !exporting;
    }
    private void RefreshComparisonLayout()
    {
        var placement=WorkspaceLayout.ComparisonLayout(file!=null,compare,swipe,PhotoArea.ActualWidth,PhotoArea.ActualHeight);
        NeutralCanvas.Visibility=placement.ShowsNeutralCanvas ? Visibility.Visible : Visibility.Collapsed;
        NeutralColumn.Width=placement.ShowsNeutralCanvas && !placement.StackedVertically ? new(1,GridUnitType.Star) : new(0);
        NeutralRow.Height=placement.StackedVertically ? new(1,GridUnitType.Star) : new(0);
        Grid.SetRow(NeutralCanvas,placement.NeutralRow);Grid.SetRow(ResultCanvas,placement.ResultRow);
        Grid.SetColumn(NeutralCanvas,placement.NeutralColumn);
        ResultCanvas.ComparisonEnabled=placement.ShowWipeOverlay && ReferenceCurrent;
        RefreshPhotoLabels();
    }
    private void RefreshCopyLabels()
    {
        ExportJpeg.Header=Loc.Text("JPEG…");
        ExportPng.Header=Loc.Text("PNG · 16-bit…");
        RefreshExportSharpeningMenu();
        RefreshStateToolTips();
    }
    private void ClippingClicked(object sender,RoutedEventArgs e)
    {
        clipping = !clipping;
        NeutralCanvas.ShowClipping = ResultCanvas.ShowClipping = clipping;
        RefreshClippingMask();
        RefreshHDRPresentation();
        RefreshControls();
    }
    // 工具栏下拉菜单贴着按钮下沿弹出；默认的 MousePoint 在键盘打开时会跑到鼠标所在的任意位置
    private void ZoomClicked(object sender,RoutedEventArgs e) { if(sender is Button button && button.ContextMenu is {} menu){menu.PlacementTarget=button;menu.Placement=PlacementMode.Bottom;menu.IsOpen=true;} }
    private void FitClicked(object sender,RoutedEventArgs e) {CancelViewingInput();if(!transform.Active)viewport.Fit();}
    private void ActualClicked(object sender,RoutedEventArgs e) {CancelViewingInput();if(!transform.Active)viewport.Actual();}
    private void ZoomInClicked(object sender,RoutedEventArgs e) {CancelViewingInput();if(!transform.Active)viewport.Magnify(1.25);}
    private void ZoomOutClicked(object sender,RoutedEventArgs e) {CancelViewingInput();if(!transform.Active)viewport.Magnify(.8);}
    private void KeyPressed(object sender,KeyEventArgs e)
    {
        // 编辑区已禁用；让横幅和菜单继续收到 Tab、Enter、空格等标准导航键。
        if(UpdateInstallationActive)return;
        var viewingKey=ViewingKey(e);
        var startsBeforeKey=viewingKey==Key.Oem5 && !beforeKeyDown;
        if(viewingKey==Key.Oem5)beforeKeyDown=true;
        if(e.OriginalSource is TextBoxBase or ComboBox || Keyboard.FocusedElement is TextBoxBase or ComboBox)return;
        if(e.Key==Key.Escape)
        {
            if(ProcessingPopup.IsOpen || HistogramPopup.IsOpen){ProcessingPopup.IsOpen=HistogramPopup.IsOpen=false;e.Handled=true;return;}
            if(workspaceLayout.LibraryAt(WorkspaceWidth)==LibraryPresentation.Drawer && DismissWorkspaceTransient()){e.Handled=true;return;}
            if(quickPresetsVisible){CloseQuickPresets();e.Handled=true;return;}
            if(TryHandleCanvasProbeEscape()){e.Handled=true;return;}
            if(editGesture!=null){CancelParameterInputs();CancelEditGesture();e.Handled=true;return;}
            if(transform.Active){_=ResolveTransformDraft();e.Handled=true;return;}
            if(inspection.HandleEscape()){RefreshInspection();RefreshViewingFrames();e.Handled=true;return;}
            if(DismissWorkspaceTransient()){e.Handled=true;return;}
        }
        if(e.Key==Key.Z && Keyboard.Modifiers==ModifierKeys.Control){RunPhotoHistory(true);e.Handled=true;return;}
        if(e.Key==Key.Y && Keyboard.Modifiers==ModifierKeys.Control || e.Key==Key.Z && Keyboard.Modifiers==(ModifierKeys.Control|ModifierKeys.Shift))
            {RunPhotoHistory(false);e.Handled=true;return;}
        if(e.Key==Key.C && Keyboard.Modifiers==(ModifierKeys.Control|ModifierKeys.Shift)){CopyAdjustmentsClicked(sender,e);e.Handled=true;return;}
        if(e.Key==Key.V && Keyboard.Modifiers==(ModifierKeys.Control|ModifierKeys.Shift)){PasteAdjustmentsClicked(sender,e);e.Handled=true;return;}
        if(!ShowsPhotoWorkspace && !(e.Key==Key.O && Keyboard.Modifiers==ModifierKeys.Control))return;
        if((viewingKey is Key.I or Key.Oem5 or Key.G) && (ViewInputBlocked || Keyboard.Modifiers!=ModifierKeys.None))return;
        if(viewingKey==Key.Oem5){if(startsBeforeKey)BeginHoldingBefore();e.Handled=true;return;}
        if(e.Key==Key.O && Keyboard.Modifiers==ModifierKeys.Control)OpenClicked(sender,e);
        else if(e.Key==Key.F)FitClicked(sender,e); else if(e.Key==Key.D1)ActualClicked(sender,e);
        else if(e.Key is Key.Add or Key.OemPlus)ZoomInClicked(sender,e); else if(e.Key is Key.Subtract or Key.OemMinus)ZoomOutClicked(sender,e);
        else if(viewingKey==Key.I)InfoClicked(sender,e);
        else if(viewingKey==Key.G){ToggleGray50Clicked(sender,e);e.Handled=true;}
    }
    private void ExportJpegClicked(object sender,RoutedEventArgs e)=>Export(ExportFormat.Jpeg);
    private void ExportHdrJpegClicked(object sender,RoutedEventArgs e)=>Export(ExportFormat.HdrJpeg);
    private void ExportSdrJpegClicked(object sender,RoutedEventArgs e)=>Export(ExportFormat.SdrJpeg);
    private void ExportPngClicked(object sender,RoutedEventArgs e)=>Export(ExportFormat.Png);
    private void ExportDngClicked(object sender,RoutedEventArgs e)=>Export(ExportFormat.RenderedDng);
    private void ExportOriginalSizeClicked(object sender,RoutedEventArgs e) { exportLongEdge=null; RefreshExportSizeMenu(); }
    private void ExportSizeClicked(object sender,RoutedEventArgs e)
    {
        if (sender is MenuItem { Tag: string text } && int.TryParse(text, out var edge))
        {
            exportLongEdge=ExportSize.IsValid(edge) ? edge : null;
            RefreshExportSizeMenu();
        }
    }
    private void ExportCustomSizeClicked(object sender,RoutedEventArgs e)
    {
        var value=LongEdgeDialog.Show(this,exportLongEdge);
        if (value is not null) { exportLongEdge=value; RefreshExportSizeMenu(); }
    }
    private void RefreshExportSizeMenu()
    {
        if (ExportOriginalSize == null) return;
        ExportOriginalSize.IsChecked=exportLongEdge == null;
        ExportSize2048.IsChecked=exportLongEdge == 2048;
        ExportSize3000.IsChecked=exportLongEdge == 3000;
        ExportSize4096.IsChecked=exportLongEdge == 4096;
        ExportCustomSize.IsChecked=exportLongEdge.HasValue && exportLongEdge != 2048 && exportLongEdge != 3000 && exportLongEdge != 4096;
        ExportCustomSize.Header=ExportCustomSize.IsChecked == true ? Loc.Format("自定义 {0} px", exportLongEdge) : Loc.Text("自定义…");
    }
    private void ExportSharpeningClicked(object sender, RoutedEventArgs e)
    {
        if (sender is MenuItem { Tag: string text } && int.TryParse(text, out var level) && Enum.IsDefined((OutputSharpening)level))
        {
            exportOutputSharpening = (OutputSharpening)level;
            RefreshExportSharpeningMenu();
        }
    }
    private void RefreshExportSharpeningMenu()
    {
        if (ExportSharpeningOff == null) return;
        ExportSharpeningOff.IsChecked = exportOutputSharpening == OutputSharpening.Off;
        ExportSharpeningLow.IsChecked = exportOutputSharpening == OutputSharpening.Low;
        ExportSharpeningStandard.IsChecked = exportOutputSharpening == OutputSharpening.Standard;
        ExportSharpeningHigh.IsChecked = exportOutputSharpening == OutputSharpening.High;
    }
    private async void Export(ExportFormat format)
    {
        if(AIBlocksOutput || !exactReady || scheduler.Busy || previewResize.IsEnabled || exporting || file==null)return;
        var suffix=format.Suffix();
        var dialog=new SaveFileDialog{Title=Loc.Text("导出"),Filter=format switch {
                ExportFormat.Jpeg or ExportFormat.HdrJpeg or ExportFormat.SdrJpeg => format.Title()+"|*.jpg;*.jpeg",
                ExportFormat.Png => format.Title()+"|*.png",
                ExportFormat.RenderedDng => Loc.Text("DNG · 渲染型")+"|*.dng",
                _ => throw new ArgumentOutOfRangeException(nameof(format))
            },DefaultExt="."+suffix,AddExtension=true,OverwritePrompt=true,
            FileName=Path.GetFileNameWithoutExtension(file)+"-"+LookTitle};
        dialog.FileOk += (_, args) => {
            if (!format.AcceptsPath(dialog.FileName))
            {
                args.Cancel = true;
                MessageBox.Show(this, Loc.Format("请选择 {0} 文件扩展名。", format.Title()), Loc.Text("导出"),
                    MessageBoxButton.OK, MessageBoxImage.Warning);
            }
        };
        if(dialog.ShowDialog(this)!=true)return;
        await ExportPhoto(format,dialog.FileName);
    }
    internal async Task ExportPhoto(ExportFormat format,string destination)
    {
        if(AIBlocksOutput || !exactReady || scheduler.Busy || previewResize.IsEnabled || exporting || file==null || closing)return;
        if(Path.GetFullPath(destination).Equals(Path.GetFullPath(file),StringComparison.OrdinalIgnoreCase)){SetStatus(() => Loc.Text("不能覆盖原始文件。"),true);return;}
        var input=file;var adjustment=settings.Clone();var film=lut;
        var gpuMode=RequestedGpuMode;var aiDevice=aiPreference.DeviceID;
        var lastBackend=0;
        // Render to a sibling temporary file, then replace only after encoding succeeds.
        var temp=TempCleanup.CreateExportStagingPath(destination,format.Suffix());
        var stagingDirectory=exportStagingDirectory;
        var size=exportLongEdge;
        var sharpening = format == ExportFormat.RenderedDng ? OutputSharpening.Off : exportOutputSharpening;
        foregroundBusy=true;RefreshControls();SetStatus(() => Loc.Text("正在导出…"));
        ExportStagingLease? staging=null;
        try
        {
            using var sourceLock = WindowsFileIdentity.OpenReadLock(input);
            if (WindowsFileIdentity.IsSameFile(sourceLock, destination))
            {
                SetStatus(() => Loc.Text("不能覆盖原始文件。"), true);
                return;
            }
            await Task.Run(()=> {
                TempCleanup.SweepExpiredExportStagingInDirectory(Path.GetDirectoryName(temp)!, DateTime.UtcNow, TempCleanup.DefaultRetention, stagingDirectory);
                staging = TempCleanup.BeginExportStaging(temp, stagingDirectory);
                var activeEngine = EnsureRenderEngine(gpuMode, aiDevice);
                activeEngine.Render(input,adjustment,film,0,false,temp,longEdge:size,formatOverride:format,outputSharpening:sharpening);
                lastBackend = activeEngine.LastBackend;
            });
            if (WindowsFileIdentity.IsSameFile(sourceLock, destination))
            {
                SetStatus(() => Loc.Text("不能覆盖原始文件。"), true);
                return;
            }
            File.Move(temp,destination,true);
            usageAnalytics.Record(new ExportCompletedEvent());
            diagnosticSession.RecordBreadcrumb(
                "export",
                "exportCompleted",
                "Single photo export completed",
                new()
                {
                    ["format"] = format.Suffix(),
                    ["backend"] = lastBackend.ToString(),
                });
            lastExportedPath=destination;ExportRevealButton.Visibility=Visibility.Visible;
            SetStatus(() => Loc.Format("已导出（{0}）：{1}", (lastBackend==3 ? "Direct3D 11" : "CPU"), destination));
        }
        catch(Native.AnalogLicenseRequiredException ex)
        {
            SetStatus(() => ex.Message, true);
            ShowAnalogLicenseDialog();
        }
        catch(Exception ex){if(!HandleAIFailure(ex))Report(ex);}
        finally {staging?.Dispose();TempCleanup.TryDeleteExportStagingFile(temp); foregroundBusy=false;RefreshControls();if(closing)FinishClose();else ResumePreview();}
    }
    private void ShowAnalogLicenseDialog()
    {
        if (!AnalogBridge.IsAvailable) return;
        var dialog = new AnalogLicenseDialog(this);
        dialog.ShowDialog();
        if (dialog.LicenseChanged)
        {
            AnalogDarkroomEditor.Refresh(settings.OpticalDiffusionJson, settings.FilmEmulsionJson, settings.Lens.FocalLength, settings.Lens.CropFactor);
            RefreshControls();
        }
    }
    private static bool IsBuiltInLook(string path) => StringComparer.OrdinalIgnoreCase.Equals(
        Path.GetFullPath(Path.GetDirectoryName(path) ?? ""), Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "LUTs")));
    private void WindowClosing(object? sender,CancelEventArgs e)
    {
        if(!updateQuitApproved){e.Cancel=true;Dispatcher.BeginInvoke(new Action(()=>_=PrepareUpdateQuitAsync()));return;}
        updateQuitApproved=false;
        CancelParameterInputs();CancelViewingInput();
        ClearSharpenMaskPreview();
        if(!ResolveTransformDraft() || !SaveEdits()){e.Cancel=true;return;}
        if(Application.Current is App app)app.SetSystemPhotoAdmission(false);
        Volatile.Write(ref closing, true);
        externalStoreWatcher?.Dispose(); externalStoreWatcher = null;
        photoFolderWatch?.Dispose();photoFolderWatch=null;photoFolderRefresh.Stop();
        CancelProcessingMigration();
        ResetAITask();
        aiModelManager.CancelDownload();
        previewResize.Stop();
        if(batchWindow is {} batch)
        {
            batch.PreserveOnUpdateExit=UpdateInstallationActive;
            batch.Close();
            if(batch.IsVisible && !batch.Busy){e.Cancel=true;RecoverFailedClose(batch);return;}
        }
        RefreshViewingFrames();
        thumbnailRefresh.Stop();foreach(var entry in visibleThumbnails)entry.ReleaseThumbnail();visibleThumbnails.Clear();
        if(scheduler.Busy || exporting || !aiJob.Completion.IsCompleted){e.Cancel=true;Volatile.Write(ref closing, true);IsEnabled=false;SetStatus(() => Loc.Text("正在完成当前任务后关闭…"));return;}
        e.Cancel = true;
        Dispatcher.BeginInvoke(new Action(FinishClose));
    }
    private async void FinishClose()
    {
        // 关闭时不再启动排队预览，只等待实际运行的 worker 释放引擎。
        if (closeFinished || analyticsDisposed || scheduler.Active!=null || exporting || !aiJob.Completion.IsCompleted) return;
        analyticsDisposed = true;
        IsEnabled = false;
        // 离线时 SDK 关闭可能一直等网络：最多等 ShutdownLimit，之后照常退出
        await usageAnalytics.CloseAsync(UsageAnalytics.ShutdownLimit);
        if(photoPreviews!=null) {
            photoPreviews.Store.Changed-=PhotoEditChanged;photoPreviews.Ready-=PhotoPreviewReady;photoPreviews.AIPreparationChanged-=PhotoPreviewAIPreparationChanged;
            await photoPreviews.DisposeAsync();photoPreviews=null;
        }
        closeFinished=true;engine?.Dispose();engine=null;Closing-=WindowClosing;Close();
    }
}
