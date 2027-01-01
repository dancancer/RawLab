using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media.Imaging;
using System.Windows.Threading;

namespace RawLab.Windows;

public partial class MainWindow
{
    internal Func<Task>? InlineHdrLookPrepared
    {
        get => previewController.InlineHdrLookPrepared;
        set => previewController.InlineHdrLookPrepared = value;
    }

    internal Task ImportInlineHDRLookForTestsAsync(string path) =>
        ApplyInlineHDRLookAsync(target => target.WithLook(HDRNative.ImportLook(path, documentController.Paths.HdrLooksDirectory)));

    private readonly DispatcherTimer hdrDisplayTimer = new() { Interval = TimeSpan.FromSeconds(1) };
    private FrameworkElement[]? hdrOverlayElements;

    private void InitializeHDRPresentation()
    {
        LayoutUpdated += (_, _) =>
        {
            if (previewController.HdrPresentationCoordinator.ShouldRunOnLayoutUpdated(
                    IsLoaded,
                    documentController.Settings.IsHDREditing,
                    previewController.Result?.HDR != null,
                    previewController.HdrSdrPreview,
                    ResultHDRSurface.Available,
                    NeutralHDRSurface.Available,
                    canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry,
                    previewController.Clipping))
                RefreshHDRPresentation();
        };
        hdrDisplayTimer.Tick += (_, _) =>
        {
            ResultHDRSurface.RefreshCapabilities();
            NeutralHDRSurface.RefreshCapabilities();
            var headroom = ResultHDRSurface.Headroom;
            if (headroom != previewController.HdrPresentationHeadroom)
            {
                previewController.HdrPresentationHeadroom = headroom;
                previewController.InvalidateHDRFalseColor();
                RefreshViewingFrames();
            }
            else
            {
                RefreshHDRPresentation();
            }
        };
        Closed += (_, _) =>
        {
            hdrDisplayTimer.Stop();
            previewController.Dispose();
        };
    }

    private BitmapSource? HDRPresentationBitmap(RenderedImage? frame) =>
        previewController.HDRPresentationBitmap(
            frame,
            documentController.Settings.IsHDREditing,
            action => Dispatcher.InvokeAsync(action),
            RefreshViewingFrames,
            Report);

    private void RefreshHDRPresentation()
    {
        if (!IsLoaded) return;
        var active = documentController.Settings.IsHDREditing && previewController.Result?.HDR != null;
        if (active && !hdrDisplayTimer.IsEnabled)
        {
            ResultHDRSurface.RefreshCapabilities();
            NeutralHDRSurface.RefreshCapabilities();
            hdrDisplayTimer.Start();
        }
        else if (!active)
        {
            hdrDisplayTimer.Stop();
        }
        var overlays = hdrOverlayElements ??=
        [
            NeutralLabel, FilmLabel, InfoOverlay, LibraryOverlay, BusyIndicator, HslTargetBanner,
            StoreRecoveryBanner, ExternalReloadBanner, LookDegradedBanner, CanvasErrorBanner, CanvasEmptyStatus, UpdateLockBanner, InspectionOverlayChip, FocusPointUnavailableChip, InspectionHud
        ];
        var resultPresented = false;
        void Present(HDRSurface surface, PhotoCanvas canvas, HDRFloatImage? image, HDRFloatImage? reference)
        {
            Grid.SetRow(surface, Grid.GetRow(canvas));
            Grid.SetColumn(surface, Grid.GetColumn(canvas));
            Grid.SetRowSpan(surface, Grid.GetRowSpan(canvas));
            Grid.SetColumnSpan(surface, Grid.GetColumnSpan(canvas));
            surface.Visibility = active && !previewController.HdrSdrPreview && surface.Available &&
                !canvas.GeometryEditing && !canvas.ShowClipping && !canvas.InspectionOverlayActive
                ? canvas.Visibility
                : Visibility.Collapsed;
            var presented = surface.ShowFrame(active ? image : null, reference, canvas, previewController.HdrSdrPreview, previewController.HdrFalseColor, overlays);
            if (ReferenceEquals(surface, ResultHDRSurface)) resultPresented = presented;
        }
        var isReference = previewController.IsReferenceViewActive;
        var referenceCurrent = ReferenceCurrent;
        var reference = isReference
            ? previewController.ReferenceFrame?.HDR?.HDR
            : (referenceCurrent ? previewController.NeutralResult?.HDR?.HDR : null);
        Present(ResultHDRSurface, ResultCanvas, previewController.Result?.HDR?.HDR, reference);
        Present(NeutralHDRSurface, NeutralCanvas, reference, null);
        var shown = !isReference && previewController.View.HoldingBefore && referenceCurrent ? previewController.NeutralResult?.HDR : previewController.Result?.HDR;
        Histogram.SetHdrStatistics(active ? shown?.Statistics.Bins : null, ResultHDRSurface.Headroom);
        if (active && shown != null)
        {
            HistogramTitle.Text = Loc.Text("HDR 亮度直方图");
            HistogramSource.Text = isReference
                ? Loc.Text("当前")
                : Loc.Text(previewController.HdrFalseColor ? "HDR 假色" : previewController.HdrSdrPreview ? "SDR 兼容预览" : resultPresented ? "自动 HDR" : "HDR 显示不可用，当前显示 SDR。");
            ClipStats.Text = Loc.Format("参考白以上 {0}", shown.Statistics.AboveWhite.ToString("P1", System.Globalization.CultureInfo.CurrentCulture));
        }
        else
        {
            HistogramTitle.Text = Loc.Text("RGB 直方图");
        }
        if (isReference)
        {
            var refHdr = previewController.ReferenceFrame?.HDR;
            ReferenceHistogram.SetHdrStatistics(active && refHdr != null ? refHdr.Statistics.Bins : null, NeutralHDRSurface.Headroom);
            if (active && refHdr != null)
            {
                ReferenceHistogramSource.Text = Loc.Text("参考");
                ReferenceClipStats.Text = Loc.Format("参考白以上 {0}", refHdr.Statistics.AboveWhite.ToString("P1", System.Globalization.CultureInfo.CurrentCulture));
            }
        }
        else
        {
            ReferenceHistogram.SetHdrStatistics(null, 1);
        }
        HistogramHeading.Text = HistogramTitle.Text;
        previewController.HdrPresentationCoordinator.RecordPresentation(
            IsLoaded,
            documentController.Settings.IsHDREditing,
            previewController.Result?.HDR != null,
            previewController.HdrSdrPreview,
            ResultHDRSurface.Available,
            NeutralHDRSurface.Available,
            canvasController.Transform.Active && canvasController.Transform.Tool == TransformTool.Geometry,
            previewController.Clipping,
            hdrDisplayTimer.IsEnabled);
    }

    private void RefreshHDRControls()
    {
        previewController.SyncingHdrControls = true;
        try
        {
            var hasFile = documentController.File != null;
            var hdrSource = previewController.HdrSource;
            var isHdr = documentController.Settings.IsHDREditing;
            HDREditMenu.IsEnabled = hasFile && hdrSource != null && !documentController.Exporting &&
                !canvasController.Transform.Active && !previewController.CameraHDRPreflight && !previewController.HdrModeSwitching;
            HDREditMenu.IsChecked = isHdr;
            HDRPreviewMenu.IsEnabled = HDRSdrPreviewMenu.IsEnabled = HDRFalseColorMenu.IsEnabled = isHdr;
            HDRRenditionMenu.IsEnabled = HDREditMenu.IsEnabled && isHdr;
            HDRLookMenu.IsEnabled = HDRRenditionMenu.IsEnabled;
            HDRCameraMenu.IsEnabled = HDRRenditionMenu.IsEnabled && hdrSource is { IsCameraRaw: true, IsProRAW: false };
            HDRPreviewMenu.IsChecked = !previewController.HdrSdrPreview;
            HDRSdrPreviewMenu.IsChecked = previewController.HdrSdrPreview;
            HDRFalseColorMenu.IsChecked = previewController.HdrFalseColor;

            HdrProcessingPanel.Visibility = hdrSource != null ? Visibility.Visible : Visibility.Collapsed;
            var isRawSource = documentController.File != null && PhotoInput.IsRaw(documentController.File);
            var isX3fSource = PhotoInput.IsX3f(documentController.File);
            var isCameraRawHDR = hdrSource is { IsCameraRaw: true, IsProRAW: false };
            ProcessingVersionPanel.Visibility = EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource, isX3fSource, documentController.Settings, isCameraRawHDR)
                ? Visibility.Visible
                : Visibility.Collapsed;
            SdrProcessingPanel.Visibility = isHdr ? Visibility.Collapsed : Visibility.Visible;
            ProcessingHdrEditCheck.IsEnabled = HDREditMenu.IsEnabled;
            ProcessingHdrEditCheck.IsChecked = isHdr;
            ProcessingHdrMonitoringPanel.Visibility = isHdr ? Visibility.Visible : Visibility.Collapsed;
            ProcessingHdrAutoRadio.IsEnabled = ProcessingHdrSdrRadio.IsEnabled = ProcessingHdrFalseColorCheck.IsEnabled = isHdr;
            ProcessingHdrAutoRadio.IsChecked = !previewController.HdrSdrPreview;
            ProcessingHdrSdrRadio.IsChecked = previewController.HdrSdrPreview;
            ProcessingHdrFalseColorCheck.IsChecked = previewController.HdrFalseColor;
            ProcessingHdrCameraButton.Visibility = isHdr && hdrSource is { IsCameraRaw: true, IsProRAW: false }
                ? Visibility.Visible
                : Visibility.Collapsed;
            ProcessingHdrCameraButton.IsEnabled = HDRCameraMenu.IsEnabled;
        }
        finally { previewController.SyncingHdrControls = false; }
    }

    private async void HDREditClicked(object sender, RoutedEventArgs e)
    {
        if (documentController.File == null || previewController.HdrSource == null || previewController.CameraHDRPreflight || previewController.HdrModeSwitching)
        {
            RefreshHDRControls();
            return;
        }
        var initialPath = documentController.File;
        var initialOpened = documentController.OpenRevision;
        var enabled = HDREditMenu.IsChecked;
        previewController.HdrModeSwitching = true;
        RefreshHDRControls();
        try
        {
            CancelParameterInputs();
            if (!ResolveTransformDraft() || !await FlushSaveEditsAsync()) { RefreshHDRControls(); return; }
            if (documentController.Closing || documentController.File != initialPath || documentController.OpenRevision != initialOpened ||
                previewController.HdrSource == null || previewController.CameraHDRPreflight)
            {
                RefreshHDRControls();
                return;
            }
            var before = documentController.Settings;
            var candidate = before.Clone();
            var cameraRaw = previewController.HdrSource.IsCameraRaw;
            try
            {
                candidate.SetHDRMode(enabled, previewController.HdrSource.IsHDR, cameraRaw: cameraRaw, proRAW: previewController.HdrSource.IsProRAW);
            }
            catch (Exception error) { RefreshControls(); Report(error); return; }

            if (enabled && cameraRaw)
            {
                var path = documentController.File;
                var opened = documentController.OpenRevision;
                var revision = documentController.EditRevision;
                var edge = previewController.PreviewLongEdge;
                var gpu = RequestedGpuMode;
                bool IsCurrent() => !documentController.Closing && !documentController.Exporting &&
                    !canvasController.Transform.Active && documentController.File == path &&
                    documentController.OpenRevision == opened && documentController.EditRevision == revision;
                previewController.CameraHDRPreflight = true;
                RefreshHDRControls();
                try
                {
                    await Task.Run(() =>
                    {
                        using var validator = CreateRenderEngine(gpuMode: gpu);
                        var preflight = candidate.Clone();
                        preflight.HDRCameraAIEnabled = false;
                        validator.Render(path, preflight, null, edge, statistics: false, clipping: false);
                    });
                    if (!IsCurrent()) return;
                }
                catch (Exception error)
                {
                    if (IsCurrent()) Report(error);
                    return;
                }
                finally
                {
                    previewController.CameraHDRPreflight = false;
                    if (!documentController.Closing) RefreshHDRControls();
                }
            }

            ResetAITask();
            ClearReferenceView(evictCache: true);
            documentController.Settings = candidate;
            if (candidate.IsHDREditing) ClearLookPreviews();
            MarkEdited();
            if (!await FlushSaveEditsAsync()) { documentController.Settings = before; RefreshControls(); return; }
            previewController.HdrModeSwitching = false;
            ReloadEditSnapshots();
            RefreshControls();
            Schedule();
        }
        finally
        {
            if (previewController.HdrModeSwitching)
            {
                previewController.HdrModeSwitching = false;
                if (!documentController.Closing) RefreshHDRControls();
            }
        }
    }

    private void HDRPreviewClicked(object sender, RoutedEventArgs e) { previewController.HdrSdrPreview = false; RefreshHDRControls(); RefreshViewingFrames(); }
    private void HDRSdrPreviewClicked(object sender, RoutedEventArgs e) { previewController.HdrSdrPreview = true; RefreshHDRControls(); RefreshViewingFrames(); }
    private void HDRFalseColorClicked(object sender, RoutedEventArgs e) { previewController.HdrFalseColor = HDRFalseColorMenu.IsChecked; RefreshHDRControls(); RefreshViewingFrames(); }

    private void ProcessingHdrEditClicked(object sender, RoutedEventArgs e)
    {
        if (previewController.SyncingHdrControls) return;
        HDREditMenu.IsChecked = ProcessingHdrEditCheck.IsChecked == true;
        HDREditClicked(sender, e);
    }
    private void ProcessingHdrAutoClicked(object sender, RoutedEventArgs e) { if (!previewController.SyncingHdrControls) HDRPreviewClicked(sender, e); }
    private void ProcessingHdrSdrClicked(object sender, RoutedEventArgs e) { if (!previewController.SyncingHdrControls) HDRSdrPreviewClicked(sender, e); }
    private void ProcessingHdrFalseColorClicked(object sender, RoutedEventArgs e)
    {
        if (previewController.SyncingHdrControls) return;
        HDRFalseColorMenu.IsChecked = ProcessingHdrFalseColorCheck.IsChecked == true;
        HDRFalseColorClicked(sender, e);
    }
    private void ProcessingHdrCameraClicked(object sender, RoutedEventArgs e)
    {
        if (previewController.SyncingHdrControls) return;
        ProcessingPopup.IsOpen = false;
        HDRCameraClicked(sender, e);
    }

    private void RefreshInlineHDRLook()
    {
        var hdr = documentController.Settings.HDR is { Mode: HDRMode.Hdr } active ? active : null;
        var look = hdr?.LookSettings;
        var hasLook = look?.Sha256 != null;
        HdrLookName.Text = look?.Name ?? "HDR LUT";
        var canEdit = documentController.File != null && !documentController.Exporting && !documentController.Closing &&
            !canvasController.Transform.Active && !previewController.HdrLookLoading && !workspaceController.AiJob.State.IsRunning && hdr != null;
        HdrLookImportButton.IsEnabled = canEdit;
        HdrLookSilverButton.IsEnabled = HdrLookSilverMasterButton.IsEnabled = canEdit;
        HdrLookClearButton.IsEnabled = canEdit && hasLook;
        var previousSyncing = documentController.Syncing;
        documentController.Syncing = true;
        try
        {
            HdrLookStrengthRow.Refresh(
                Loc.Text("外观强度"),
                new(0, 200, 1),
                (look?.Strength ?? 1) * 100,
                100,
                "%",
                enabled: canEdit && hasLook,
                inputScope: "hdr.look.strength");
        }
        finally { documentController.Syncing = previousSyncing; }
        HdrLookNotice.Text = previewController.HdrLookError ?? "";
        HdrLookNotice.Visibility = string.IsNullOrEmpty(previewController.HdrLookError) ? Visibility.Collapsed : Visibility.Visible;
        if (hdr != null)
        {
            var inspectorLookTitle = inspectorController.InspectorLookTitle(documentController.Settings, documentController.Lut);
            InspectorLook.Text = inspectorLookTitle;
            InspectorLook.ToolTip = inspectorLookTitle;
            InspectorLookButton.ToolTip = inspectorLookTitle;
        }
    }

    private Task ApplyInlineHDRLookAsync(Func<HDRSettings, HDRSettings> load) =>
        previewController.ApplyInlineHDRLookAsync(load, PreviewHost, () => documentController.Settings);

    private async void InlineHdrLookImportClicked(object sender, RoutedEventArgs e)
    {
        if (!documentController.Settings.IsHDREditing || previewController.HdrLookLoading ||
            workspaceController.AiJob.State.IsRunning || documentController.Settings.HDR is not { Mode: HDRMode.Hdr }) return;
        var picker = new Microsoft.Win32.OpenFileDialog { Title = "HDR LUT", Filter = "CUBE (*.cube)|*.cube", CheckFileExists = true };
        if (picker.ShowDialog(this) != true) return;
        await ApplyInlineHDRLookAsync(target => target.WithLook(HDRNative.ImportLook(picker.FileName, documentController.Paths.HdrLooksDirectory)));
    }

    private void InlineHdrLookClearClicked(object sender, RoutedEventArgs e)
    {
        if (!PrepareAdjustmentCommand() || previewController.HdrLookLoading || workspaceController.AiJob.State.IsRunning ||
            documentController.Settings.HDR is not { Mode: HDRMode.Hdr } hdr) return;
        previewController.HdrLookError = null;
        documentController.Settings.HDR = hdr.WithLook(new());
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private async void InlineHdrLookSilverClicked(object sender, RoutedEventArgs e) =>
        await ApplyInlineHDRLookAsync(target => PreviewRenderCoordinator.LoadBundledHDRLook(target, documentController.Paths.HdrLooksDirectory, false));

    private async void InlineHdrLookSilverMasterClicked(object sender, RoutedEventArgs e) =>
        await ApplyInlineHDRLookAsync(target => PreviewRenderCoordinator.LoadBundledHDRLook(target, documentController.Paths.HdrLooksDirectory, true));

    private void HDRLookClicked(object sender, RoutedEventArgs e)
    {
        if (!HDRLookMenu.IsEnabled || !PrepareAdjustmentCommand() || documentController.Settings.HDR is not { Mode: HDRMode.Hdr } hdr) return;
        var opened = documentController.OpenRevision;
        var revision = documentController.EditRevision;
        var draft = hdr;
        var dialog = new Window
        {
            Owner = this,
            Title = "HDR LUT",
            Width = 440,
            SizeToContent = SizeToContent.Height,
            ResizeMode = ResizeMode.NoResize,
            ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.CenterOwner
        };
        AutomationProperties.SetAutomationId(dialog, "hdr.look");
        var panel = new StackPanel { Margin = new Thickness(24) };
        var name = new TextBlock { TextWrapping = TextWrapping.Wrap };
        var error = new TextBlock { TextWrapping = TextWrapping.Wrap };
        var strength = new ParameterRow { SourceIdentity = opened, KeepInvalidInput = true };
        AutomationProperties.SetAutomationId(strength.Number, "hdr.look.strength.value");
        var pick = new Button { Content = Loc.Text("导入外观…"), Margin = new Thickness(0, 6, 6, 6) };
        var clear = new Button { Content = Loc.Text("中性"), Margin = new Thickness(0, 6, 6, 6) };
        var silver = new Button { Content = "HDR Silver", Margin = new Thickness(0, 6, 6, 6) };
        var master = new Button { Content = "HDR Silver Master", Margin = new Thickness(0, 6, 6, 6) };
        var apply = new Button { Content = Loc.Text("应用"), IsDefault = true, Margin = new Thickness(6, 6, 0, 0) };
        apply.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(pick, "hdr.look.import");
        AutomationProperties.SetAutomationId(clear, "hdr.look.clear");
        AutomationProperties.SetAutomationId(apply, "hdr.look.apply");
        AutomationProperties.SetAutomationId(silver, "hdr.look.silver");
        AutomationProperties.SetAutomationId(master, "hdr.look.silver-master");
        void RefreshDraft()
        {
            var look = draft.LookSettings;
            name.Text = look.Name ?? "HDR LUT";
            strength.Refresh(Loc.Text("外观强度"), new(0, 200, 1), look.Strength * 100, 100, "%", look.Sha256 != null);
            clear.IsEnabled = look.Sha256 != null;
        }
        async Task Load(Func<HDRSettings> load)
        {
            pick.IsEnabled = clear.IsEnabled = silver.IsEnabled = master.IsEnabled = apply.IsEnabled = strength.IsEnabled = false;
            try { draft = await Task.Run(load); error.Text = ""; }
            catch (Exception failure) when (failure is System.IO.IOException or UnauthorizedAccessException or System.Text.Json.JsonException or AdjustmentTransferException)
            {
                error.Text = Loc.Text("无法读取外观文件。");
            }
            finally { pick.IsEnabled = silver.IsEnabled = master.IsEnabled = apply.IsEnabled = strength.IsEnabled = true; RefreshDraft(); }
        }
        HDRSettings Bundled(HDRSettings target, bool applyMaster) =>
            PreviewRenderCoordinator.LoadBundledHDRLook(target, documentController.Paths.HdrLooksDirectory, applyMaster);
        strength.Changed += (value, _) => draft = draft.WithLook(draft.LookSettings with { Strength = value / 100 });
        pick.Click += async (_, _) =>
        {
            var picker = new Microsoft.Win32.OpenFileDialog { Title = "HDR LUT", Filter = "CUBE (*.cube)|*.cube", CheckFileExists = true };
            if (picker.ShowDialog(dialog) != true) return;
            var before = draft;
            await Load(() => before.WithLook(HDRNative.ImportLook(picker.FileName, documentController.Paths.HdrLooksDirectory)));
        };
        silver.Click += async (_, _) => { var before = draft; await Load(() => Bundled(before, false)); };
        master.Click += async (_, _) => { var before = draft; await Load(() => Bundled(before, true)); };
        clear.Click += (_, _) => { draft = draft.WithLook(new()); error.Text = ""; RefreshDraft(); };
        apply.Click += (_, _) => { if (draft.LookSettings.Sha256 == null || strength.Commit()) dialog.DialogResult = true; };
        var choices = new WrapPanel();
        foreach (var button in new[] { pick, clear, silver, master }) choices.Children.Add(button);
        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
        actions.Children.Add(new Button { Content = Loc.Text("取消"), IsCancel = true, Margin = new Thickness(0, 6, 0, 0) });
        actions.Children.Add(apply);
        panel.Children.Add(name);
        panel.Children.Add(choices);
        panel.Children.Add(strength);
        panel.Children.Add(error);
        panel.Children.Add(actions);
        dialog.Content = panel;
        RefreshDraft();
        if (dialog.ShowDialog() != true || opened != documentController.OpenRevision || revision != documentController.EditRevision ||
            documentController.Closing || draft == hdr) return;
        documentController.Settings.HDR = draft;
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private async void HDRCameraClicked(object sender, RoutedEventArgs e)
    {
        if (!HDRCameraMenu.IsEnabled || !PrepareAdjustmentCommand() || documentController.File is not { } path ||
            documentController.Settings.HDR is not { Mode: HDRMode.Hdr } hdr) return;
        var opened = documentController.OpenRevision;
        var revision = documentController.EditRevision;
        var draft = hdr.CameraSettings;
        var dialog = new Window
        {
            Owner = this,
            Title = "HDR RAW",
            Width = 480,
            SizeToContent = SizeToContent.Height,
            ResizeMode = ResizeMode.NoResize,
            ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.CenterOwner
        };
        AutomationProperties.SetAutomationId(dialog, "hdr.camera");
        var panel = new StackPanel { Margin = new Thickness(24) };
        var temperature = new ParameterRow { SourceIdentity = opened, KeepInvalidInput = true };
        var tint = new ParameterRow { SourceIdentity = opened, KeepInvalidInput = true };
        var custom = new ComboBox
        {
            ItemsSource = new[] { Loc.Text("相机白平衡（按目标照片）"), Loc.Text("自定义") },
            SelectedIndex = draft.CustomWhiteBalance ? 1 : 0
        };
        void RefreshWB()
        {
            temperature.Refresh(Loc.Text("色温"), new(2000, 50000, 50), draft.CustomWhiteBalance ? draft.Temperature : 6500, 6500, "K", draft.CustomWhiteBalance);
            tint.Refresh(Loc.Text("色调"), new(-150, 150, 1), draft.Tint, 0, "", draft.CustomWhiteBalance);
        }
        custom.SelectionChanged += (_, _) =>
        {
            var selected = custom.SelectedIndex == 1;
            draft = draft with { CustomWhiteBalance = selected, Temperature = selected ? 6500 : 0, Tint = 0 };
            RefreshWB();
        };
        temperature.Changed += (value, _) => draft = draft with { Temperature = value };
        tint.Changed += (value, _) => draft = draft with { Tint = value };
        var exposure = new ComboBox { ItemsSource = new[] { Loc.Text("场景"), Loc.Text("传感器基准") }, SelectedIndex = draft.SensorExposure ? 1 : 0 };
        exposure.SelectionChanged += (_, _) => draft = draft with { SensorExposure = exposure.SelectedIndex == 1 };
        var fbdd = new ComboBox { ItemsSource = new[] { Loc.Text("关"), "FBDD 1", "FBDD 2" }, SelectedIndex = draft.FbddLevel };
        fbdd.SelectionChanged += (_, _) => draft = draft with { FbddLevel = fbdd.SelectedIndex };
        var crop = new CheckBox { Content = Loc.Text("自动裁切"), IsChecked = draft.LensAutoCrop, IsEnabled = draft.LensActive, Margin = new Thickness(0, 6, 0, 0) };
        CheckBox LensToggle(string title, bool current, Action<bool> update)
        {
            var toggle = new CheckBox { Content = Loc.Text(title), IsChecked = current, Margin = new Thickness(0, 6, 0, 0) };
            toggle.Click += (_, _) => { update(toggle.IsChecked == true); crop.IsEnabled = draft.LensActive; };
            return toggle;
        }
        crop.Click += (_, _) => draft = draft with { LensAutoCrop = crop.IsChecked == true };
        void AddRow(string label, ComboBox combo, string id)
        {
            var title = Loc.Text(label);
            panel.Children.Add(new TextBlock { Text = title, Margin = new Thickness(0, 6, 0, 0) });
            AutomationProperties.SetName(combo, title);
            AutomationProperties.SetAutomationId(combo, "hdr.camera." + id);
            panel.Children.Add(combo);
        }
        AddRow("白平衡模式", custom, "wb");
        panel.Children.Add(temperature);
        panel.Children.Add(tint);
        AddRow("曝光基准", exposure, "exposure");
        if (previewController.HdrSource?.SupportsBayerDevelopment == true) AddRow("RAW 降噪", fbdd, "fbdd");
        var distortion = LensToggle("畸变校正", draft.LensDistortion, value => draft = draft with { LensDistortion = value });
        var tca = LensToggle("横向色差", draft.LensTca, value => draft = draft with { LensTca = value });
        var vignetting = LensToggle("暗角校正", draft.LensVignetting, value => draft = draft with { LensVignetting = value });
        panel.Children.Add(distortion);
        panel.Children.Add(tca);
        panel.Children.Add(vignetting);
        panel.Children.Add(crop);
        var profileName = new TextBlock { Margin = new Thickness(0, 10, 0, 4), TextWrapping = TextWrapping.Wrap };
        AutomationProperties.SetAutomationId(profileName, "hdr.camera.profile.name");
        var profileError = new TextBlock { Margin = new Thickness(0, 4, 0, 0), TextWrapping = TextWrapping.Wrap };
        var chooseProfile = new Button { Content = Loc.Text("导入相机配置…") };
        var clearProfile = new Button { Content = Loc.Text("清除相机配置"), Margin = new Thickness(6, 0, 0, 0) };
        AutomationProperties.SetAutomationId(chooseProfile, "hdr.camera.profile.import");
        AutomationProperties.SetAutomationId(clearProfile, "hdr.camera.profile.clear");
        void RefreshProfile()
        {
            profileName.Text = draft.CameraProfile?.Name ?? Loc.Text("HDR 相机配置");
            clearProfile.IsEnabled = draft.CameraProfile != null;
        }
        var profileActions = new WrapPanel();
        profileActions.Children.Add(chooseProfile);
        profileActions.Children.Add(clearProfile);
        panel.Children.Add(profileName);
        panel.Children.Add(profileActions);
        panel.Children.Add(profileError);
        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 12, 0, 0) };
        var reset = new Button { Content = Loc.Text("重置") };
        AutomationProperties.SetAutomationId(reset, "hdr.camera.reset");
        var apply = new Button { Content = Loc.Text("应用"), IsDefault = true };
        apply.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(apply, "hdr.camera.apply");
        chooseProfile.Click += async (_, _) =>
        {
            var picker = new Microsoft.Win32.OpenFileDialog
            {
                Title = Loc.Text("HDR 相机配置"),
                Filter = "DCP / RLOOK (*.dcp;*.rlook)|*.dcp;*.rlook",
                CheckFileExists = true
            };
            if (picker.ShowDialog(dialog) != true) return;
            chooseProfile.IsEnabled = clearProfile.IsEnabled = reset.IsEnabled = apply.IsEnabled = false;
            profileError.Text = "";
            try
            {
                var profile = await Task.Run(() => HDRNative.ImportCameraProfile(picker.FileName, documentController.Paths.HdrCameraProfilesDirectory));
                draft = draft with { CameraProfile = profile };
            }
            catch (Exception failure) { profileError.Text = failure.Message; }
            finally { chooseProfile.IsEnabled = reset.IsEnabled = apply.IsEnabled = true; RefreshProfile(); }
        };
        clearProfile.Click += (_, _) => { draft = draft with { CameraProfile = null }; profileError.Text = ""; RefreshProfile(); };
        reset.Click += (_, _) =>
        {
            draft = new();
            temperature.CancelInput();
            tint.CancelInput();
            custom.SelectedIndex = 0;
            exposure.SelectedIndex = 0;
            fbdd.SelectedIndex = 0;
            distortion.IsChecked = tca.IsChecked = vignetting.IsChecked = false;
            crop.IsChecked = true;
            crop.IsEnabled = false;
            profileError.Text = "";
            RefreshWB();
            RefreshProfile();
        };
        apply.Click += (_, _) =>
        {
            if (draft.CustomWhiteBalance && (!temperature.Commit() || !tint.Commit())) return;
            if (!draft.LensActive) draft = draft with { LensProfile = null };
            if (draft.IsValid) dialog.DialogResult = true;
        };
        actions.Children.Add(reset);
        actions.Children.Add(new Button { Content = Loc.Text("取消"), IsCancel = true });
        actions.Children.Add(apply);
        panel.Children.Add(actions);
        dialog.Content = panel;
        RefreshWB();
        RefreshProfile();
        if (dialog.ShowDialog() != true || opened != documentController.OpenRevision || revision != documentController.EditRevision ||
            documentController.Closing || draft == hdr.CameraSettings) return;
        var previous = documentController.Settings;
        var candidate = previous.Clone();
        candidate.HDR = hdr.WithCameraDevelopment(draft);
        if (!draft.AllowsAI) candidate.HDRCameraAIEnabled = false;
        var edge = previewController.PreviewLongEdge;
        var gpu = RequestedGpuMode;
        bool IsCurrent() => !documentController.Closing && !documentController.Exporting &&
            !canvasController.Transform.Active && documentController.File == path &&
            opened == documentController.OpenRevision && revision == documentController.EditRevision;
        previewController.CameraHDRPreflight = true;
        RefreshHDRControls();
        try
        {
            await Task.Run(() =>
            {
                using var validator = CreateRenderEngine(gpuMode: gpu);
                var preflight = candidate.Clone();
                preflight.HDRCameraAIEnabled = false;
                validator.Render(path, preflight, null, edge, statistics: false, clipping: false);
            });
            if (!IsCurrent()) return;
            documentController.Settings = candidate;
            MarkEdited();
            if (!await FlushSaveEditsAsync()) { documentController.Settings = previous; RefreshControls(); return; }
            RefreshControls();
            Schedule();
        }
        catch (Exception failure) { if (IsCurrent()) Report(failure); }
        finally { previewController.CameraHDRPreflight = false; if (!documentController.Closing) RefreshHDRControls(); }
    }

    private void HDRRenditionClicked(object sender, RoutedEventArgs e)
    {
        if (!HDRRenditionMenu.IsEnabled || !PrepareAdjustmentCommand() || !documentController.Settings.IsHDREditing)
            return;
        workspaceController.WorkspaceLayout.SetMode(WorkspaceMode.Editing);
        workspaceController.WorkspaceLayout.ShowInspector();
        RefreshWorkspace();
        SelectToolCore(EditorAdjustmentRules.DefaultTool(EditorAdjustmentGroup.HdrRendition), toggleInMulti: false);
    }
}
