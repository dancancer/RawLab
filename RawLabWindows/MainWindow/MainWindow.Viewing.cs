using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

public partial class MainWindow
{
    private readonly HashSet<ContextMenu> viewingMenus = [];
    private bool spaceKeyDown;
    private bool spacePanDragged;
    [DllImport("user32.dll")] private static extern short GetAsyncKeyState(int key);

    // 窗口外松键不会清掉 WPF 的 repeat 缓存；激活和焦点恢复时以真实键状态同步。
    private void SyncBeforeKeyState() => previewController.BeforeKeyDown = (GetAsyncKeyState(0xdc) & 0x8000) != 0;

    internal bool? SpaceKeyHeldOverrideForTests { get; set; }

    private void SyncSpaceKeyState()
    {
        if (spaceKeyDown && !(SpaceKeyHeldOverrideForTests ?? (GetAsyncKeyState(0x20) & 0x8000) != 0))
            CancelSpacePanState();
    }

    private void NoteSpacePanDragged() => spacePanDragged = true;

    private void BeginSpacePanState()
    {
        if (spaceKeyDown) return;
        spaceKeyDown = true;
        spacePanDragged = false;
        EndHoldingBefore();
        ResultCanvas.SetSpacePanActive(true);
        NeutralCanvas.SetSpacePanActive(true);
    }

    private void CancelSpacePanState()
    {
        if (!spaceKeyDown && !ResultCanvas.SpacePanActive && !NeutralCanvas.SpacePanActive) return;
        spaceKeyDown = false;
        spacePanDragged = false;
        ResultCanvas.SetSpacePanActive(false);
        NeutralCanvas.SetSpacePanActive(false);
    }

    static MainWindow()
    {
        EventManager.RegisterClassHandler(typeof(ContextMenu), ContextMenu.OpenedEvent, new RoutedEventHandler(ViewContextMenuChanged), true);
        EventManager.RegisterClassHandler(typeof(ContextMenu), ContextMenu.ClosedEvent, new RoutedEventHandler(ViewContextMenuChanged), true);
    }

    private static void ViewContextMenuChanged(object sender, RoutedEventArgs e)
    {
        if (sender is not ContextMenu menu || menu.PlacementTarget == null || Window.GetWindow(menu.PlacementTarget) is not MainWindow window) return;
        if (e.RoutedEvent == ContextMenu.OpenedEvent)
        {
            window.viewingMenus.Add(menu);
            window.CancelViewingInput();
        }
        else
        {
            window.viewingMenus.Remove(menu);
        }
    }

    private OriginalIdentity? CurrentViewSource =>
        previewController.CurrentViewSource(documentController.File, documentController.OpenRevision);

    private OriginalIdentity CurrentOrReadViewSource() =>
        previewController.CurrentOrReadViewSource(documentController.File, documentController.OpenRevision);

    private void TrackOpenViewSource(string path, long revision, OriginalIdentity? identity) =>
        previewController.TrackOpenViewSource(
            path,
            revision,
            identity,
            action => Dispatcher.BeginInvoke(action),
            (p, r) => RefreshOpenViewSourceAsync(p, r));

    private void RefreshOpenViewSourceAsync(string path, long revision, bool scheduleOnRecovery = false)
    {
        if (documentController.Closing || documentController.OpenRevision != revision ||
            !ViewSourceState.PathsEqual(documentController.File, path)) return;
        if (previewController.ViewSourceState.BeginWatcherProbe(path, revision) is not { } probeSeq) return;
        _ = Task.Run(() => ViewSourceState.TryReadIdentity(path)).ContinueWith(task => Dispatcher.BeginInvoke(() =>
        {
            if (documentController.Closing || documentController.OpenRevision != revision ||
                !ViewSourceState.PathsEqual(documentController.File, path)) return;
            var probed = task.IsCompletedSuccessfully ? task.Result : null;
            var outcome = previewController.ViewSourceState.ApplyProbeResult(path, revision, probed, probeSeq);
            if (outcome is ViewSourceProbeOutcome.Replaced or ViewSourceProbeOutcome.BecameUnavailable)
            {
                previewController.NeutralResult = null;
                previewController.AcceptedReference = null;
                ClearReferenceView(evictCache: true);
                canvasController.ClearFocusPointCache();
                if (outcome == ViewSourceProbeOutcome.Replaced && canvasController.Inspection.FocusPointOverlayEnabled)
                    RequestFocusPointInspection();
                RefreshViewingFrames();
            }
            if ((scheduleOnRecovery || documentController.RenderFailed) &&
                outcome is ViewSourceProbeOutcome.Initialized or ViewSourceProbeOutcome.Replaced)
                Schedule();
        }), TaskScheduler.Default);
    }

    private void EnsureLookWatch(string? lookPath) =>
        previewController.EnsureLookWatch(
            lookPath,
            () => documentController.Closing,
            action => Dispatcher.BeginInvoke(action),
            () =>
            {
                var wasDegraded = previewController.LookDegraded;
                var nowAvailable = LookAvailable;
                RefreshControls();
                if (documentController.File != null && !documentController.Exporting && wasDegraded == nowAvailable)
                    Schedule();
            });

    private void DisposeSourceWatches() => previewController.DisposeSourceWatches();

    private bool ReferenceCurrent =>
        previewController.IsReferenceCurrent(
            documentController.File,
            documentController.OpenRevision,
            documentController.Settings,
            documentController.Interacting,
            documentController.OpenBaselineCaptureSharpening);

    private bool ViewInputBlocked =>
        IsInteractivePopupOrTextFocus(Keyboard.FocusedElement as DependencyObject) ||
        AnyFocusAncestor(Keyboard.FocusedElement as DependencyObject, static n => n is ComboBox) ||
        ProcessingPopup.IsOpen ||
        HistogramPopup.IsOpen ||
        OwnedWindows.Cast<Window>().Any(window => window.IsVisible) ||
        MainMenu.Items.OfType<MenuItem>().Any(item => item.IsSubmenuOpen) ||
        viewingMenus.Count > 0;

    private void PhotoAreaSizeChanged(object sender, SizeChangedEventArgs e)
    {
        CancelViewingInput();
        RefreshComparisonLayout();
        RefreshHistogramWorkspace();
    }

    private void CompareModeClicked(object sender, RoutedEventArgs e) => ZoomClicked(CompareButton, e);

    private void BeforeViewClicked(object sender, RoutedEventArgs e)
    {
        if (previewController.View.HoldingBefore) EndHoldingBefore();
        else BeginHoldingBeforeCore(true);
    }

    private void BeginHoldingBefore() => BeginHoldingBeforeCore(false);

    private void BeginHoldingBeforeCore(bool semanticAction)
    {
        if (canvasController.CanvasProbes.BlocksBeforeHold || documentController.File == null ||
            documentController.Exporting || documentController.Closing ||
            (!semanticAction && ViewInputBlocked) || !previewController.View.BeginHold(canvasController.Transform.Active))
            return;
        RefreshViewingFrames();
        RefreshComparisonSelection();
        if (!ReferenceCurrent) Schedule();
    }

    private void EndHoldingBefore()
    {
        if (!previewController.View.HoldingBefore) return;
        previewController.View.EndHold();
        RefreshViewingFrames();
        RefreshComparisonSelection();
    }

    private void CancelViewingInput()
    {
        EndHoldingBefore();
        CancelSpacePanState();
        ResultCanvas.CancelPointer();
        NeutralCanvas.CancelPointer();
    }

    private static Key ViewingKey(KeyEventArgs e) => e.Key == Key.ImeProcessed ? e.ImeProcessedKey : e.Key;

    private void ViewKeyReleased(object sender, KeyEventArgs e)
    {
        var key = ViewingKey(e);
        if (key == Key.Oem5 && (previewController.BeforeKeyDown || previewController.View.HoldingBefore))
        {
            previewController.BeforeKeyDown = false;
            EndHoldingBefore();
            e.Handled = true;
            return;
        }
        if (key == Key.Space && spaceKeyDown)
        {
            var didDrag = spacePanDragged;
            CancelSpacePanState();
            // 中键正按着移动照片时，空格也不算单独敲了一下。
            if (!didDrag && !ResultCanvas.MiddlePanActive && !NeutralCanvas.MiddlePanActive &&
                ShowsPhotoWorkspace && previewController.Result != null &&
                !canvasController.Transform.Active && !ViewInputBlocked)
            {
                ToggleZoomAtHoverOrCenter();
            }
            e.Handled = true;
        }
    }

    internal void ToggleZoomAtHoverOrCenter()
    {
        CancelViewingInput();
        if (canvasController.Transform.Active || previewController.Result == null) return;
        if (ResultCanvas.LastHoverCanvasPoint is { } hover && ResultCanvas.ImageBounds.Contains(hover))
            viewport.ToggleActualPixelsAt(hover, ResultCanvas.ImageBounds);
        else
            viewport.ToggleActualPixels();
    }

    private void ResultCanvasContextMenuOpening(object sender, ContextMenuEventArgs e)
    {
        if (!ShowsPhotoWorkspace || previewController.Result == null ||
            documentController.Exporting || documentController.Closing ||
            canvasController.Transform.Active || sender is not PhotoCanvas targetCanvas)
        {
            e.Handled = true;
            return;
        }
        var cursorPoint = new Point(e.CursorLeft, e.CursorTop);
        var hasCursor = e.CursorLeft >= 0 && e.CursorTop >= 0 && targetCanvas.ImageBounds.Contains(cursorPoint);
        targetCanvas.ContextMenu = BuildCanvasContextMenu(targetCanvas, hasCursor ? cursorPoint : null);
    }

    internal ContextMenu BuildCanvasContextMenu(PhotoCanvas targetCanvas, Point? clickPoint = null)
    {
        var menu = new ContextMenu { PlacementTarget = targetCanvas };
        var zoomed = viewport.IsZoomed;
        var is100 = viewport.ActualPixels && Math.Abs(viewport.Zoom - 1.0) < 0.001;
        var canCompare = documentController.File != null && !canvasController.Transform.Active && !documentController.Exporting;
        var compare = previewController.Compare;
        var swipe = previewController.Swipe;
        var fileReady = documentController.File != null && !documentController.Exporting && !documentController.Closing &&
            !workspaceController.AiJob.State.IsRunning;

        MenuItem MakeItem(string header, Action onClick, bool enabled = true, bool isChecked = false)
        {
            var item = new MenuItem
            {
                Header = header,
                IsEnabled = enabled,
                IsCheckable = isChecked,
                IsChecked = isChecked
            };
            item.Click += (_, _) => onClick();
            return item;
        }

        menu.Items.Add(MakeItem(Loc.Text("适合窗口"), () => { CancelViewingInput(); viewport.Fit(); }, isChecked: !zoomed));
        menu.Items.Add(MakeItem(Loc.Text("实际像素 · 100%"), () =>
        {
            CancelViewingInput();
            if (clickPoint is { } pt && targetCanvas.ImageBounds.Contains(pt))
                viewport.ActualAt(pt, targetCanvas.ImageBounds);
            else
                viewport.Actual();
        }, isChecked: is100));
        menu.Items.Add(MakeItem(Loc.Text("放大"), () =>
        {
            CancelViewingInput();
            if (clickPoint is { } pt && targetCanvas.ImageBounds.Contains(pt))
                viewport.MagnifyAtClampedToFit(1.25, pt, targetCanvas.ImageBounds);
            else
                viewport.MagnifyClampedToFit(1.25);
        }));
        menu.Items.Add(MakeItem(Loc.Text("缩小"), () => { CancelViewingInput(); viewport.MagnifyClampedToFit(0.8); }, enabled: zoomed));

        menu.Items.Add(new Separator());

        menu.Items.Add(MakeItem(Loc.Text("并排"), () =>
        {
            if (compare && !swipe) SetComparisonMode(false, false);
            else SetComparisonMode(true, false);
        }, enabled: canCompare, isChecked: compare && !swipe));
        menu.Items.Add(MakeItem(Loc.Text("分割线"), () =>
        {
            if (compare && swipe) SetComparisonMode(false, false);
            else SetComparisonMode(true, true);
        }, enabled: canCompare, isChecked: compare && swipe));
        menu.Items.Add(MakeItem(Loc.Text("显示裁切提示"), () => ClippingClicked(this, new RoutedEventArgs()), isChecked: previewController.Clipping));
        menu.Items.Add(MakeItem(Loc.Text("照片信息"), () => InfoClicked(this, new RoutedEventArgs()), enabled: documentController.File != null, isChecked: documentController.PhotoInfoMode != PhotoInfoMode.Hidden));

        menu.Items.Add(new Separator());

        var canUndo = fileReady && (objectSelectState.CanStepBack || documentController.AdjustmentSession?.PhotoHistoryID(documentController.File!, true) != null);
        var canRedo = fileReady && documentController.AdjustmentSession?.PhotoHistoryID(documentController.File!, false) != null;
        menu.Items.Add(MakeItem(Loc.Text("撤销"), () => RunPhotoHistory(true), enabled: canUndo));
        menu.Items.Add(MakeItem(Loc.Text("重做"), () => RunPhotoHistory(false), enabled: canRedo));
        menu.Items.Add(MakeItem(Loc.Text("自动调整"), () => AutoAdjustClicked(this, new RoutedEventArgs()), enabled: CanAutoAdjust));
        menu.Items.Add(MakeItem(Loc.Text("复制调整…"), () => CopyAdjustmentsClicked(this, new RoutedEventArgs()), enabled: fileReady && LookAvailable));
        menu.Items.Add(MakeItem(Loc.Text("粘贴调整…"), () => PasteAdjustmentsClicked(this, new RoutedEventArgs()), enabled: fileReady && documentController.AdjustmentSession?.Clipboard != null));

        var resetAllScope = new EditorResetScope(EditorResetKind.All);
        var canResetAll = fileReady && inspectorController.PendingAllReset == null &&
            (PrepareReset(resetAllScope) is { Status: EditorResetStatus.Ready or EditorResetStatus.Blocked } || HasPendingAIReset(resetAllScope));
        menu.Items.Add(MakeItem(Loc.Text("重置全部调整…"), () => RequestReset(resetAllScope), enabled: canResetAll));

        menu.Items.Add(new Separator());

        menu.Items.Add(MakeItem(Loc.Text("裁切"), ToggleCropShortcut));
        menu.Items.Add(MakeItem(Loc.Text("白平衡吸管"), ToggleWbProbeShortcut, isChecked: canvasController.CanvasProbes.IsWhiteBalance));
        var hdrEditing = documentController.Settings.IsHDREditing;
        menu.Items.Add(MakeItem(Loc.Text("局部蒙版"), () =>
        {
            if (inspectorController.ToolMode == EditorToolMode.LocalMasks)
            {
                ExitLocalToolMode(collapseExclusiveGroup: false);
                RefreshControls();
            }
            else
            {
                ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
            }
        }, enabled: !hdrEditing, isChecked: inspectorController.ToolMode == EditorToolMode.LocalMasks));
        menu.Items.Add(MakeItem(Loc.Text("污点修复"), ToggleSpotHealShortcut, enabled: !hdrEditing, isChecked: inspectorController.ToolMode == EditorToolMode.SpotHeal));

        menu.Items.Add(new Separator());

        var canExport = ExportButton.IsEnabled && (hdrEditing ? ExportHdrJpeg.IsEnabled : ExportJpeg.IsEnabled);
        menu.Items.Add(MakeItem(Loc.Text("导出"), () =>
        {
            if (hdrEditing) ExportHdrJpegClicked(this, new RoutedEventArgs());
            else ExportJpegClicked(this, new RoutedEventArgs());
        }, enabled: canExport));
        menu.Items.Add(MakeItem(Loc.Text("使用当前调整批量导出…"), () => BatchExportClicked(this, new RoutedEventArgs()), enabled: BatchExportMenu.IsEnabled));
        menu.Items.Add(MakeItem(Loc.Text("在资源管理器中打开"), () =>
        {
            if (documentController.File is { } currentFile)
            {
                workspaceController.ContextEntry = new LibraryEntry(currentFile, false);
                OpenInExplorerClicked(this, new RoutedEventArgs());
            }
        }, enabled: documentController.File != null));
        return menu;
    }

    internal void SetPhotoMargin(bool enabled, bool persist = true)
    {
        CancelViewingInput();
        previewController.View.PhotoMargin = enabled;
        NeutralCanvas.PhotoMargin = ResultCanvas.PhotoMargin = enabled;
        if (persist)
            workspaceController.InspectorPreferenceStore.SavePhotoMargins(enabled);
        RefreshPhotoLabels();
    }

    private void RefreshViewingFrames()
    {
        SyncCaptureSharpeningMaskTarget();
        var overlayActive = canvasController.Inspection.Overlay != InspectionOverlayMode.None &&
            !(canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry);
        var displays = previewController.ResolveViewingFrameDisplays(
            hasFile: documentController.File != null,
            isClosing: documentController.Closing,
            isRenderFailed: documentController.RenderFailed,
            isReferenceCurrent: ReferenceCurrent,
            isOverlayActive: overlayActive,
            isHdrEditing: documentController.Settings.IsHDREditing,
            sharpenRadius: documentController.Settings.SharpenV2.Radius,
            sharpenMasking: documentController.Settings.SharpenV2.Masking,
            getHdrPresentationBitmap: HDRPresentationBitmap,
            ensureInspectionOverlayBitmap: EnsureInspectionOverlayBitmap);

        NeutralCanvas.SetImage(displays.NeutralDisplay, displays.NeutralClipping);
        ResultCanvas.SetImage(displays.ResultDisplay, displays.ResultClipping);
        ResultCanvas.SetComparison(displays.ComparisonDisplay, displays.ComparisonClipping);
        ResultCanvas.ShowingBefore = displays.ShowingBefore;

        var isReference = previewController.IsReferenceViewActive;
        var shown = displays.ShownForHistogram;
        var activeBins = shown?.Histogram is { Length: 768 } bins ? bins : null;
        Histogram.Bins = activeBins;
        Histogram.InvalidateVisual();
        CurveEditor.SetHistogramBins(activeBins);
        MaskEditor.SetHistogramBins(activeBins);
        HistogramSource.Text = isReference
            ? Loc.Text("当前")
            : Loc.Text(previewController.View.HoldingBefore ? "调整前" : "调整后");
        ClipStats.Text = shown?.Histogram.Length == 768
            ? Loc.Format("暗部 {0:P1}   高光 {1:P1} · 显示图统计", shown.Shadows, shown.Highlights)
            : Loc.Text("统计不可用");

        if (isReference)
        {
            var refFrame = previewController.ReferenceFrame;
            ReferenceHistogramColumn.Width = new GridLength(1, GridUnitType.Star);
            ReferenceHistogramContainer.Visibility = Visibility.Visible;
            ReferenceHistogram.Bins = refFrame?.Histogram is { Length: 768 } refBins ? refBins : null;
            ReferenceHistogram.InvalidateVisual();
            ReferenceHistogramSource.Text = Loc.Text("参考");
            ReferenceClipStats.Text = refFrame?.Histogram.Length == 768
                ? Loc.Format("暗部 {0:P1}   高光 {1:P1} · 显示图统计", refFrame.Shadows, refFrame.Highlights)
                : Loc.Text("统计不可用");
            HistogramPopupContent.Width = 420;
        }
        else
        {
            ReferenceHistogramColumn.Width = new GridLength(0);
            ReferenceHistogramContainer.Visibility = Visibility.Collapsed;
            ReferenceHistogram.Bins = null;
            ReferenceHistogram.SetHdrStatistics(null, 1);
            ReferenceHistogram.SetLuminanceCursor(null);
            ReferenceHistogram.InvalidateVisual();
            HistogramPopupContent.Width = 280;
        }
        RefreshPhotoLabels();
        RefreshInspection();
        RefreshHDRPresentation();
        RefreshClippingMask();
        if (displays.NeedSharpenMaskRefresh) RefreshSharpenMaskPreview();
        if (displays.NeedCaptureSharpeningMaskRefresh) RefreshCaptureSharpeningMaskPreview();
    }

    private void SetSharpenMaskPreview(bool active)
    {
        if (active) ClearCaptureSharpeningMaskPreview(refresh: false);
        if (previewController.SharpenMaskPreviewActive == active) return;
        previewController.SharpenMaskPreviewActive = active;
        if (!active)
        {
            ++previewController.SharpenMaskRequestEpoch;
            previewController.SharpenMaskOverlay = null;
            RefreshViewingFrames();
            return;
        }
        RefreshSharpenMaskPreview();
    }

    private void ClearSharpenMaskPreview(bool refresh = false)
    {
        var wasActive = previewController.ClearSharpenMaskPreviewState();
        if (refresh && wasActive && !documentController.Closing) RefreshViewingFrames();
    }

    private async void RefreshSharpenMaskPreview()
    {
        if (documentController.Closing || !previewController.SharpenMaskPreviewActive || previewController.Result?.Image is not { } source) return;
        var (radius, masking) = (documentController.Settings.SharpenV2.Radius, documentController.Settings.SharpenV2.Masking);
        if (previewController.SharpenMaskOverlay is { } existing && ReferenceEquals(existing.Source, source) &&
            existing.Radius == radius && existing.Masking == masking)
        {
            RefreshViewingFrames();
            return;
        }
        var epoch = ++previewController.SharpenMaskRequestEpoch;
        ++previewController.SharpenMaskInFlight;
        try
        {
            (byte[] Bgra8, int Width, int Height, int Stride) input;
            if (previewController.CachedSharpenMaskInput is { } cached && ReferenceEquals(cached.Source, source))
            {
                input = (cached.Bgra8, cached.Width, cached.Height, cached.Stride);
            }
            else
            {
                input = await Task.Run(() => RenderEngine.ExtractBGRA8Preview(source));
                if (documentController.Closing || !previewController.SharpenMaskPreviewActive ||
                    epoch != previewController.SharpenMaskRequestEpoch ||
                    !ReferenceEquals(previewController.Result?.Image, source)) return;
                previewController.CachedSharpenMaskInput = (source, input.Bgra8, input.Width, input.Height, input.Stride);
            }
            var mask = await Task.Run(() => RenderEngine.RenderSharpenMaskPreview(
                input.Bgra8, input.Width, input.Height, input.Stride, radius, masking));
            if (mask != null && !documentController.Closing && previewController.SharpenMaskPreviewActive &&
                epoch == previewController.SharpenMaskRequestEpoch &&
                ReferenceEquals(previewController.Result?.Image, source))
            {
                previewController.SharpenMaskOverlay = (source, mask, radius, masking);
                RefreshViewingFrames();
            }
        }
        catch (Exception error)
        {
            if (!documentController.Closing && previewController.SharpenMaskPreviewActive &&
                epoch == previewController.SharpenMaskRequestEpoch &&
                ReferenceEquals(previewController.Result?.Image, source))
                Report(error);
        }
        finally
        {
            if (previewController.SharpenMaskInFlight > 0) --previewController.SharpenMaskInFlight;
        }
    }

    private async void RefreshClippingMask()
    {
        if (documentController.Closing || !previewController.Clipping || previewController.ClippingOverlay != null ||
            previewController.ClippingOverlayPending || previewController.Result?.Image is not { } source) return;
        previewController.ClippingOverlayPending = true;
        try
        {
            var mask = await Task.Run(() => RenderEngine.CreateClippingMask(source));
            if (!documentController.Closing && ReferenceEquals(previewController.Result?.Image, source))
            {
                previewController.ClippingOverlay = (source, mask);
                ResultCanvas.SetClippingMask(mask);
            }
        }
        catch (Exception error)
        {
            if (!documentController.Closing && previewController.Clipping && ReferenceEquals(previewController.Result?.Image, source))
                Report(error);
        }
        finally
        {
            previewController.ClippingOverlayPending = false;
        }

        if (!ReferenceEquals(previewController.Result?.Image, source)) RefreshClippingMask();
    }

    private void RefreshPhotoLabels()
    {
        if (PhotoLabels == null || !IsLoaded) return;
        var compare = previewController.Compare;
        var swipe = previewController.Swipe;
        var isReference = previewController.IsReferenceViewActive;
        var visible = documentController.File != null && (isReference
            ? compare && previewController.ReferenceFrame != null
            : ReferenceCurrent && (compare || previewController.View.HoldingBefore));
        NeutralLabelText.Text = isReference ? ReferenceDisplayTitle : Loc.Text("调整前");
        FilmLabelText.Text = isReference ? Loc.Text("当前编辑") : Loc.Text("调整后");
        NeutralLabel.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;
        FilmLabel.Visibility = visible && compare ? Visibility.Visible : Visibility.Collapsed;
        if (!visible) return;
        void Place(Border label, PhotoCanvas canvas, bool right)
        {
            var bounds = canvas.VisibleImageBounds;
            if (bounds.IsEmpty || bounds.Width < 24 || bounds.Height < 24) { label.Visibility = Visibility.Collapsed; return; }
            label.MaxWidth = Math.Max(1, bounds.Width - 16);
            label.MaxHeight = Math.Max(1, bounds.Height - 16);
            label.Measure(new Size(label.MaxWidth, label.MaxHeight));
            var point = canvas.TranslatePoint(bounds.TopLeft, PhotoLabels);
            Canvas.SetLeft(label, point.X + (right ? Math.Max(8, bounds.Width - label.DesiredSize.Width - 8) : 8));
            Canvas.SetTop(label, point.Y + Math.Max(8, bounds.Height - label.DesiredSize.Height - 8));
        }
        Place(NeutralLabel, compare && !swipe ? NeutralCanvas : ResultCanvas, false);
        Place(FilmLabel, ResultCanvas, swipe);
        if (swipe && NeutralLabel.Visibility == Visibility.Visible && FilmLabel.Visibility == Visibility.Visible &&
            NeutralLabel.DesiredSize.Width + FilmLabel.DesiredSize.Width + 24 > ResultCanvas.VisibleImageBounds.Width)
        {
            var visiblePhoto = ResultCanvas.VisibleImageBounds;
            var photo = new Rect(ResultCanvas.TranslatePoint(visiblePhoto.TopLeft, PhotoLabels), visiblePhoto.Size);
            var after = new Rect(new Point(Canvas.GetLeft(FilmLabel), Canvas.GetTop(FilmLabel)), FilmLabel.DesiredSize);
            var info = InfoOverlay.IsVisible ? new Rect(InfoOverlay.TranslatePoint(new Point(), PhotoLabels), InfoOverlay.RenderSize) : Rect.Empty;
            var image = ResultCanvas.ImageBounds;
            var center = ResultCanvas.TranslatePoint(new Point(image.X + image.Width * ResultCanvas.Divider, visiblePhoto.Y + visiblePhoto.Height / 2), PhotoLabels);
            var handle = new Rect(center.X - 16, center.Y - 16, 32, 32);
            foreach (var x in new[] { photo.Left + 8, photo.Right - NeutralLabel.DesiredSize.Width - 8 })
            {
                var candidate = new Rect(new Point(x, photo.Top + 8), NeutralLabel.DesiredSize);
                if (!photo.Contains(candidate) || candidate.IntersectsWith(after) || candidate.IntersectsWith(info) || candidate.IntersectsWith(handle)) continue;
                Canvas.SetLeft(NeutralLabel, candidate.Left);
                Canvas.SetTop(NeutralLabel, candidate.Top);
                break;
            }
        }
    }
}
