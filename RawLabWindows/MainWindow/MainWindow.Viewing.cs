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
    [DllImport("user32.dll")] private static extern short GetAsyncKeyState(int key);

    // 窗口外松键不会清掉 WPF 的 repeat 缓存；激活和焦点恢复时以真实键状态同步。
    private void SyncBeforeKeyState() => previewController.BeforeKeyDown = (GetAsyncKeyState(0xdc) & 0x8000) != 0;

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
            documentController.Interacting);

    private bool ViewInputBlocked =>
        Keyboard.FocusedElement is TextBoxBase or ComboBox ||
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
        ResultCanvas.CancelPointer();
        NeutralCanvas.CancelPointer();
    }

    private static Key ViewingKey(KeyEventArgs e) => e.Key == Key.ImeProcessed ? e.ImeProcessedKey : e.Key;

    private void ViewKeyReleased(object sender, KeyEventArgs e)
    {
        if (ViewingKey(e) == Key.Oem5)
        {
            previewController.BeforeKeyDown = false;
            EndHoldingBefore();
            e.Handled = true;
        }
    }

    private void PhotoMarginClicked(object sender, RoutedEventArgs e) => SetPhotoMargin(!previewController.View.PhotoMargin);

    private void SetPhotoMargin(bool enabled)
    {
        CancelViewingInput();
        previewController.View.PhotoMargin = enabled;
        NeutralCanvas.PhotoMargin = ResultCanvas.PhotoMargin = enabled;
        MenuPhotoMargin.IsChecked = ZoomPhotoMargin.IsChecked = enabled;
        RefreshPhotoLabels();
    }

    private void RefreshViewingFrames()
    {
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

        var shown = displays.ShownForHistogram;
        Histogram.Bins = shown?.Histogram is { Length: 768 } bins ? bins : null;
        Histogram.InvalidateVisual();
        HistogramSource.Text = Loc.Text(previewController.View.HoldingBefore ? "调整前" : "调整后");
        ClipStats.Text = shown?.Histogram.Length == 768
            ? Loc.Format("暗部 {0:P1}   高光 {1:P1} · 显示图统计", shown.Shadows, shown.Highlights)
            : Loc.Text("统计不可用");
        RefreshPhotoLabels();
        RefreshInspection();
        RefreshHDRPresentation();
        RefreshClippingMask();
        if (displays.NeedSharpenMaskRefresh) RefreshSharpenMaskPreview();
    }

    private void SetSharpenMaskPreview(bool active)
    {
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

        // 滑块或视口可以在计算期间发布新图，后续只为当前帧生成遮罩。
        if (!ReferenceEquals(previewController.Result?.Image, source)) RefreshClippingMask();
    }

    private void RefreshPhotoLabels()
    {
        if (PhotoLabels == null || !IsLoaded) return;
        var compare = previewController.Compare;
        var swipe = previewController.Swipe;
        var visible = ReferenceCurrent && documentController.File != null && (compare || previewController.View.HoldingBefore);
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
