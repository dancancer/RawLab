using System;
using System.IO;
using System.Linq;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class WaveBIaAndDegradedLookWpfTests
{
    private static void PumpUntil(Func<bool> condition, TimeSpan timeout)
    {
        var deadline = DateTime.UtcNow + timeout;
        while (!condition() && DateTime.UtcNow < deadline)
        {
            var frame = new DispatcherFrame();
            Dispatcher.CurrentDispatcher.BeginInvoke(
                DispatcherPriority.Background,
                new Action(() => frame.Continue = false));
            Dispatcher.PushFrame(frame);
            Thread.Sleep(15);
        }
        Assert.True(condition(), "Timed out waiting for WPF dispatcher condition.");
    }

    private static string WriteTestPng(string directory, string name = "wave-b-photo.png")
    {
        Directory.CreateDirectory(directory);
        var path = Path.Combine(directory, name);
        const int w = 16, h = 16, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var i = 0; i < pixels.Length; i += 4)
        {
            pixels[i] = 96;
            pixels[i + 1] = 128;
            pixels[i + 2] = 164;
            pixels[i + 3] = 255;
        }
        var bmp = BitmapSource.Create(w, h, 96, 96, PixelFormats.Pbgra32, null, pixels, stride);
        bmp.Freeze();
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        enc.Save(fs);
        return path;
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void WaveB_CollapsedSummariesFineDisclosuresOpticsCoExpansionAndMissingSdrLutFallbackWork() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-waveb-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            try
            {
                var photo = WriteTestPng(Path.Combine(root, "photos"));
                var missingLutPath = Path.Combine(root, "looks", "missing-external.cube");
                var winDir = Path.Combine(root, "win-state");

                window = TestWindowState.CreateIsolatedWindow(winDir, width: 1200, height: 800);
                window.GpuMode.SelectedIndex = 1;
                window.Show();

                // Seed photo with missing external LUT + non-default secondary PointColor, SharpenV2, Grain, Halation & Bloom
                var store = new EditStore(window.Paths.EditsDirectory);
                var identity = OriginalIdentity.Read(photo);
                var seeded = new Adjustments
                {
                    ExposureMode = 2,
                    Effects = new PhotoEffectsSettings(
                        GrainAmount: 35,
                        GrainSize: 18,
                        GrainRoughness: 65,
                        GrainToneCurve: GrainToneCurve.NegativeAsymmetric,
                        GrainFormatPreset: GrainFormatPreset.Film135),
                    FilmOptics = new FilmOpticsSettings(HalationAmount: 40, BloomAmount: 25),
                    SharpenV2 = new SharpenV2Settings(LuminanceV2: true, Radius: 1.6, Detail: 35, Masking: 20),
                    PointColor = new PointColorSettings(
                    [
                        new PointColorSwatch(SrcHue: 30, SrcSaturation: 0.5, SrcLuminance: 0.6, HueShift: 12, Variance: 15)
                    ])
                };
                seeded.Set(Parameter.Exposure, 0.70);
                seeded.Set(Parameter.Highlights, ParameterSpec.All[(int)Parameter.Highlights].ToCanonical(18));
                seeded.Set(Parameter.Sharpening, ParameterSpec.All[(int)Parameter.Sharpening].ToCanonical(45));
                store.SaveState(identity, new SavedEdit(identity, seeded.Capture(), missingLutPath));

                // 1. Open photo with missing SDR LUT -> delivers Neutral-fallback preview without blanking/failing
                window.OpenFile(photo);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(30));

                Assert.NotNull(window.CurrentResult);
                Assert.False(window.RenderFailed);
                Assert.Equal(missingLutPath, window.CurrentLut);
                Assert.Equal(Visibility.Visible, window.LookDegradedBanner.Visibility);
                Assert.Equal(Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"), window.Status.Text);
                Assert.False(window.ExportJpeg.IsEnabled);
                Assert.False(window.BatchExportMenu.IsEnabled);
                window.MainMenu.RaiseEvent(new RoutedEventArgs(MenuItem.SubmenuOpenedEvent));
                window.CopyAdjustmentMenu.Parent.As<MenuItem>()?.RaiseEvent(new RoutedEventArgs(MenuItem.SubmenuOpenedEvent));
                Assert.False(window.CopyAdjustmentMenu.IsEnabled);

                if (window.PhotoPreviewCacheDirectory is { } cacheDir && Directory.Exists(cacheDir))
                {
                    Assert.Empty(Directory.GetFiles(cacheDir, "*", SearchOption.AllDirectories));
                }

                // 2. Single-parameter items render inline without collapsible headers, while multi-parameter tools show collapsed summaries
                void EnsureGroupOpen(EditorAdjustmentGroup g)
                {
                    if (window.ExpandedGroup != g)
                        window.SelectGroupForTests(g);
                    window.UpdateLayout();
                }

                EnsureGroupOpen(EditorAdjustmentGroup.Light);
                Assert.False(window.WorkspaceTools[EditorAdjustmentTool.Exposure].Button.IsVisible);
                Assert.False(window.WorkspaceTools[EditorAdjustmentTool.Highlights].Button.IsVisible);
                Assert.True(window.GetParameterRowForTests(EditorAdjustmentTool.Exposure).IsVisible);
                Assert.True(window.GetParameterRowForTests(EditorAdjustmentTool.Highlights).IsVisible);

                EnsureGroupOpen(EditorAdjustmentGroup.Color);
                Assert.False(window.WorkspaceTools[EditorAdjustmentTool.Saturation].Button.IsVisible);
                Assert.False(window.WorkspaceTools[EditorAdjustmentTool.Vibrance].Button.IsVisible);
                Assert.True(window.GetParameterRowForTests(EditorAdjustmentTool.Saturation).IsVisible);
                Assert.True(window.GetParameterRowForTests(EditorAdjustmentTool.Vibrance).IsVisible);

                EnsureGroupOpen(EditorAdjustmentGroup.Effects);
                Assert.False(window.WorkspaceTools[EditorAdjustmentTool.Clarity].Button.IsVisible);
                Assert.True(window.GetParameterRowForTests(EditorAdjustmentTool.Clarity).IsVisible);
                window.SelectToolForTests(EditorAdjustmentTool.Grain);
                Assert.Equal("", window.GetToolSummaryText(EditorAdjustmentTool.Grain));
                Assert.Equal("+40", window.GetToolSummaryText(EditorAdjustmentTool.Halation));
                window.SelectToolForTests(EditorAdjustmentTool.Halation);
                Assert.Equal("+35", window.GetToolSummaryText(EditorAdjustmentTool.Grain));
                Assert.Equal("", window.GetToolSummaryText(EditorAdjustmentTool.Halation));

                // 3. Secondary "精细调整" progressive disclosures auto-expand when secondary params are non-default,
                //    and manually collapsing them stays collapsed when dragging/adjusting primary sliders.
                static void DragPrimarySlider(ParameterRow row, double normalizedPosition)
                {
                    row.Slider.RaiseEvent(new DragStartedEventArgs(0, 0));
                    row.Slider.Value = normalizedPosition;
                    row.Slider.RaiseEvent(new DragCompletedEventArgs(0, 0, canceled: false));
                }

                window.SelectToolForTests(EditorAdjustmentTool.PointColor);
                Assert.True(window.PointColorEditor.FineAdjustmentsExpander.IsExpanded);
                window.PointColorEditor.FineAdjustmentsExpander.IsExpanded = false;
                DragPrimarySlider(window.PointColorEditor.HueShiftRow, 0.65);
                Assert.False(window.PointColorEditor.FineAdjustmentsExpander.IsExpanded);

                window.SelectToolForTests(EditorAdjustmentTool.Sharpening);
                Assert.True(window.SharpenFineExpander.IsExpanded);
                window.SharpenFineExpander.IsExpanded = false;
                DragPrimarySlider(window.OrdinaryParameter, 0.30);
                Assert.False(window.SharpenFineExpander.IsExpanded);

                window.SelectToolForTests(EditorAdjustmentTool.Grain);
                Assert.True(window.PhotoEffectsEditor.GrainDetails.IsExpanded);
                window.PhotoEffectsEditor.GrainDetails.IsExpanded = false;
                DragPrimarySlider(window.PhotoEffectsEditor.Rows[PhotoEffectParameter.GrainAmount], 0.50);
                Assert.False(window.PhotoEffectsEditor.GrainDetails.IsExpanded);

                // 4. Top-bar InspectorExpansionModeButton opens 3-mode menu (Exclusive / GroupExclusive / MultiByType),
                //    and unified Local category button ("editor.group.local") groups LocalMaskToolButton + SpotHealToolButton
                Assert.Equal(InspectorExpansionMode.Exclusive, window.InspectorExpansionMode);
                window.InspectorExpansionModeButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                Assert.NotNull(window.InspectorExpansionModeButton.ContextMenu);
                var modeMenuItems = window.InspectorExpansionModeButton.ContextMenu!.Items.OfType<MenuItem>().ToArray();
                Assert.Equal(3, modeMenuItems.Length);
                window.InspectorExpansionModeButton.ContextMenu.IsOpen = false;

                // Mode B: GroupExclusive keeps single major category open while co-expanding multiple sub-tools
                modeMenuItems[1].RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
                Assert.Equal(InspectorExpansionMode.GroupExclusive, window.InspectorExpansionMode);
                window.SelectToolForTests(EditorAdjustmentTool.Halation);
                window.SelectToolForTests(EditorAdjustmentTool.Bloom);
                Assert.Contains(EditorAdjustmentTool.Grain, window.ExpandedToolsForTests);
                Assert.Contains(EditorAdjustmentTool.Halation, window.ExpandedToolsForTests);
                Assert.Contains(EditorAdjustmentTool.Bloom, window.ExpandedToolsForTests);
                window.SelectGroupForTests(EditorAdjustmentGroup.Color);
                Assert.DoesNotContain(EditorAdjustmentTool.Grain, window.ExpandedToolsForTests);

                // Unified Local category button reveals LocalMaskToolButton & SpotHealToolButton inside Tools
                var localGroupBtn = window.Groups.Children.OfType<Button>()
                    .Single(b => System.Windows.Automation.AutomationProperties.GetAutomationId(b) == "editor.group.local");
                localGroupBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                Assert.Equal(Visibility.Visible, window.LocalMaskToolButton.Visibility);
                Assert.Equal(Visibility.Visible, window.SpotHealToolButton.Visibility);
                localGroupBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                Assert.Equal(Visibility.Collapsed, window.LocalMaskToolButton.Visibility);

                // Mode C: MultiByType co-expands multiple major categories simultaneously
                modeMenuItems[2].RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
                Assert.Equal(InspectorExpansionMode.MultiByType, window.InspectorExpansionMode);
                window.SelectGroupForTests(EditorAdjustmentGroup.Effects);
                Assert.Contains(EditorAdjustmentTool.WhiteBalance, window.ExpandedToolsForTests);
                Assert.Contains(EditorAdjustmentTool.Clarity, window.ExpandedToolsForTests);

                // 5. Live adjustment while look is degraded renders via real UI commit and preserves missing look identity
                window.SetInspectorExpansionModeForTests(InspectorExpansionMode.Exclusive);
                EnsureGroupOpen(EditorAdjustmentGroup.Light);
                var exposureRow = window.GetParameterRowForTests(EditorAdjustmentTool.Exposure);
                Assert.True(exposureRow.IsVisible);
                exposureRow.Number.Text = "1.15";
                Assert.True(exposureRow.Commit());
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && Math.Abs(window.Settings[Parameter.Exposure] - 1.15) < 1e-6, TimeSpan.FromSeconds(30));
                Assert.Equal(missingLutPath, window.CurrentLut);
                Assert.Equal(Visibility.Visible, window.LookDegradedBanner.Visibility);
                Assert.False(window.ExportJpeg.IsEnabled);

                // 6. 1-click "改用中性外观" switches look to Neutral, clears banner, preserves edits, and unlocks Export
                window.SwitchToNeutralLookButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.CurrentLut == null, TimeSpan.FromSeconds(30));
                Assert.Null(window.CurrentLut);
                Assert.Equal(1.15, window.Settings[Parameter.Exposure], precision: 6);
                Assert.Equal(Visibility.Collapsed, window.LookDegradedBanner.Visibility);
                Assert.True(window.ExportJpeg.IsEnabled);

                // 7. Lightroom zoom floor, Tab dual-panel collapse, K/M/Shift+M/Q tool shortcuts, and canvas right-click menu
                var vp = new Viewport();
                vp.SetSourceSize(4000, 3000);
                _ = vp.Project(new Size(800, 600), new Size(4000, 3000), new DpiScale(1, 1), 0);
                Assert.False(vp.IsZoomed);
                vp.MagnifyClampedToFit(0.5);
                Assert.False(vp.IsZoomed);
                Assert.Equal(1.0, vp.Zoom, precision: 6);
                vp.ActualAt(new Point(400, 300), new Rect(0, 0, 800, 600));
                Assert.True(vp.ActualPixels && vp.IsZoomed);
                vp.MagnifyClampedToFit(0.1);
                Assert.False(vp.ActualPixels);
                Assert.False(vp.IsZoomed);
                Assert.Equal(1.0, vp.Zoom, precision: 6);

                var wideLayout = new WorkspaceLayout();
                Assert.Equal(LibraryPresentation.Docked, wideLayout.LibraryAt(1320));
                Assert.True(wideLayout.ShowsInspector(true));
                wideLayout.ToggleBothPanels(1320, hasPhoto: true);
                Assert.Equal(LibraryPresentation.Hidden, wideLayout.LibraryAt(1320));
                Assert.False(wideLayout.ShowsInspector(true));
                wideLayout.ToggleBothPanels(1320, hasPhoto: true);
                Assert.Equal(LibraryPresentation.Docked, wideLayout.LibraryAt(1320));
                Assert.True(wideLayout.ShowsInspector(true));

                Assert.Equal(Visibility.Visible, window.AdjustmentPanel.Visibility);
                window.ToggleBothSidebars();
                Assert.Equal(Visibility.Collapsed, window.LibraryPanel.Visibility);
                Assert.Equal(Visibility.Collapsed, window.AdjustmentPanel.Visibility);
                window.ToggleBothSidebars();
                Assert.Equal(Visibility.Visible, window.AdjustmentPanel.Visibility);

                window.ActivateLocalMaskShortcut(LocalMaskComponentKind.Brush);
                Assert.Equal(EditorToolMode.LocalMasks, window.ToolMode);
                Assert.Equal(LocalMaskComponentKind.Brush, window.MaskEditor.SelectedComponentKind);
                window.ActivateLocalMaskShortcut(LocalMaskComponentKind.LinearGradient);
                Assert.Equal(LocalMaskComponentKind.LinearGradient, window.MaskEditor.SelectedComponentKind);
                window.ActivateLocalMaskShortcut(LocalMaskComponentKind.RadialGradient);
                Assert.Equal(LocalMaskComponentKind.RadialGradient, window.MaskEditor.SelectedComponentKind);
                window.ActivateLocalMaskShortcut(LocalMaskComponentKind.RadialGradient);
                Assert.NotEqual(EditorToolMode.LocalMasks, window.ToolMode);

                window.ToggleSpotHealShortcut();
                Assert.Equal(EditorToolMode.SpotHeal, window.ToolMode);
                window.ToggleSpotHealShortcut();
                Assert.NotEqual(EditorToolMode.SpotHeal, window.ToolMode);

                var canvasMenu = window.BuildCanvasContextMenu(window.ResultCanvas);
                var headers = canvasMenu.Items.OfType<MenuItem>().Select(m => m.Header?.ToString()).ToArray();
                Assert.Contains(Loc.Text("适合窗口"), headers);
                Assert.Contains(Loc.Text("实际像素 · 100%"), headers);
                Assert.Contains(Loc.Text("撤销"), headers);
                Assert.Contains(Loc.Text("自动调整曝光"), headers);
                Assert.Contains(Loc.Text("重置全部调整…"), headers);
                Assert.Contains(Loc.Text("裁切"), headers);
                Assert.Contains(Loc.Text("导出"), headers);
            }
            finally
            {
                if (window != null)
                {
                    window.UpdateQuitApproved = true;
                    window.Close();
                }
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void MissingLook_BlocksPresetSaveAndCaptureWhileLocalCanvasModesSuppressZoomAndBeforeHold() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-preset-local-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            AdjustmentPresetLibraryDialog? libraryDialog = null;
            try
            {
                var photo = WriteTestPng(Path.Combine(root, "photos"), "degraded-preset.png");
                var missingLutPath = Path.Combine(root, "looks", "deleted-look.cube");
                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1200, height: 800);
                window.GpuMode.SelectedIndex = 1;
                window.Show();

                var store = new EditStore(window.Paths.EditsDirectory);
                var identity = OriginalIdentity.Read(photo);
                var seeded = new Adjustments { ExposureMode = 2 };
                seeded.Set(Parameter.Exposure, 0.55);
                store.SaveState(identity, new SavedEdit(identity, seeded.Capture(), missingLutPath));

                window.OpenFile(photo);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(30));

                // H8-Windows: Missing look disables preset save/create UI and guards CapturePresetAdjustments / PreviewAdjustmentPayload.
                Assert.False(window.CanCaptureCurrentLook);
                Assert.False(window.CanCapturePresetPhoto);

                var captureAllErr = Assert.Throws<AdjustmentTransferException>(() =>
                    window.CapturePresetAdjustments(AdjustmentScope.All));
                Assert.Equal(AdjustmentFailure.MissingLook, captureAllErr.Failure);

                var captureCustomErr = Assert.Throws<AdjustmentTransferException>(() =>
                    window.CapturePresetAdjustments(AdjustmentScope.Custom(new System.Collections.Generic.HashSet<AdjustmentField> { AdjustmentField.Exposure })));
                Assert.Equal(AdjustmentFailure.MissingLook, captureCustomErr.Failure);

                var previewErr = Assert.Throws<AdjustmentTransferException>(() =>
                    window.PreviewAdjustmentPayload(AdjustmentScope.Custom(new System.Collections.Generic.HashSet<AdjustmentField> { AdjustmentField.Exposure })));
                Assert.Equal(AdjustmentFailure.MissingLook, previewErr.Failure);

                window.ShowQuickPresets();
                var quickRoot = Assert.IsType<StackPanel>(window.QuickPresetSurface.Content);
                var quickActions = Assert.IsAssignableFrom<Panel>(quickRoot.Children[0]);
                var quickCreateBtn = quickActions.Children.OfType<Button>()
                    .Single(b => System.Windows.Automation.AutomationProperties.GetAutomationId(b) == "preset.quick.create");
                Assert.False(quickCreateBtn.IsEnabled);

                window.ShowPresetSaveEditor();
                Assert.Empty(window.PresetStoreInstance.List());
                Assert.Equal(Loc.Text("外观不可用，当前以中性外观预览其余调整（导出已锁定）。"), window.Status.Text);

                libraryDialog = new AdjustmentPresetLibraryDialog(
                    window,
                    window.PresetStoreInstance,
                    canUsePhoto: true,
                    window.AdjustmentSummaryLookName,
                    canSavePhoto: window.CanCaptureCurrentLook);
                Assert.False(libraryDialog.CreateButtonForTests.IsEnabled);
                libraryDialog.Close();
                libraryDialog = null;

                // Switching to Neutral look re-enables quick-preset create button and allows CapturePresetAdjustments.
                window.SwitchToNeutralLookButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && window.CurrentLut == null, TimeSpan.FromSeconds(30));
                Assert.True(window.SaveEditsForTests());
                Assert.True(window.CanCaptureCurrentLook);
                Assert.True(window.CanCapturePresetPhoto);
                Assert.True(quickCreateBtn.IsEnabled);
                var captured = window.CapturePresetAdjustments(AdjustmentScope.Custom(new System.Collections.Generic.HashSet<AdjustmentField> { AdjustmentField.Exposure }));
                Assert.Contains(AdjustmentField.Exposure, captured.Fields);
                window.CloseQuickPresets();

                // H5 + Polish 5(1): PhotoCanvas cursor restoration and LocalMasks / SpotHeal suppressing zoom click & Before hold timer.
                var canvas = window.ResultCanvas;
                WpfTestHost.ArrangeLayout(window, new Size(1200, 800));
                canvas.Viewport!.Fit();
                Assert.False(canvas.Viewport.IsZoomed);

                // Eyedropper / InspectionPinMode off restores Fit Arrow cursor (not hardcoded Hand).
                canvas.InspectionPinMode = true;
                Assert.Equal(System.Windows.Input.Cursors.Cross, canvas.Cursor);
                canvas.InspectionPinMode = false;
                Assert.Equal(System.Windows.Input.Cursors.Arrow, canvas.Cursor);

                canvas.WbProbeEnabled = true;
                Assert.Equal(System.Windows.Input.Cursors.Cross, canvas.Cursor);
                canvas.WbProbeEnabled = false;
                Assert.Equal(System.Windows.Input.Cursors.Arrow, canvas.Cursor);

                // Activate RadialGradient local mask and click inside ImageBounds outside the 14-DIP handles.
                window.ActivateLocalMaskShortcut(LocalMaskComponentKind.RadialGradient);
                Assert.Equal(EditorToolMode.LocalMasks, window.ToolMode);
                Assert.Equal(System.Windows.Input.Cursors.Cross, canvas.Cursor);

                // Toggling InspectionPinMode on and off while in LocalMasks preserves Cross cursor.
                canvas.InspectionPinMode = true;
                canvas.InspectionPinMode = false;
                Assert.Equal(System.Windows.Input.Cursors.Cross, canvas.Cursor);

                var bounds = canvas.ImageBounds;
                Assert.False(bounds.IsEmpty);
                var outsideHandleClick = new Point(bounds.Left + 6, bounds.Top + 6);

                var downArgs = new System.Windows.Input.MouseButtonEventArgs(
                    System.Windows.Input.Mouse.PrimaryDevice,
                    Environment.TickCount,
                    System.Windows.Input.MouseButton.Left)
                {
                    RoutedEvent = UIElement.MouseLeftButtonDownEvent,
                    Source = canvas
                };
                // Position MouseLeftButtonDown via SetLocalOverlayState test on standalone PhotoCanvas for exact coordinate control:
                var standaloneVp = new Viewport();
                standaloneVp.SetSourceSize(400, 300);
                var standaloneCanvas = new PhotoCanvas { Viewport = standaloneVp, Width = 400, Height = 300 };
                var testBmp = BitmapSource.Create(400, 300, 96, 96, PixelFormats.Pbgra32, null, new byte[400 * 300 * 4], 400 * 4);
                testBmp.Freeze();
                standaloneCanvas.SetImage(testBmp, null);
                standaloneCanvas.Measure(new Size(400, 300));
                standaloneCanvas.Arrange(new Rect(0, 0, 400, 300));

                var radialMask = new LocalMaskStackSettings(
                [
                    new LocalMaskLayer(
                        id: "layer1",
                        name: "Radial",
                        enabled: true,
                        components:
                        [
                            new LocalMaskComponent(
                                kind: LocalMaskComponentKind.RadialGradient,
                                id: "comp1",
                                radial: new LocalMaskRadialParams(
                                    Center: new LocalMaskPoint(0.5, 0.5),
                                    RadiusX: 0.15,
                                    RadiusY: 0.15,
                                    RotationDeg: 0,
                                    Feather: 50))
                        ],
                        adjustments: new LocalMaskAdjustments())
                ]);
                standaloneCanvas.SetLocalOverlayState(
                    LocalCanvasEditMode.LocalMasks,
                    overlayVisible: false,
                    masks: radialMask,
                    layerIndex: 0,
                    componentIndex: 0,
                    spotHeal: new SpotHealSettings(),
                    spotIndex: -1,
                    geometry: new GeometrySettings(),
                    brushRadius: 0.05,
                    brushFeather: 50,
                    brushFlow: 100,
                    brushDensity: 100,
                    brushErase: false,
                    brushAutoMask: false,
                    spotMode: SpotHealMode.Heal,
                    spotSourceMode: SpotHealSourceMode.Auto,
                    spotRadius: 0.02,
                    spotFeather: 50,
                    spotOpacity: 100);
                Assert.Equal(System.Windows.Input.Cursors.Cross, standaloneCanvas.Cursor);

                // Mouse origin (0,0) in 400x300 canvas with 400x300 image is inside ImageBounds (0,0,400,300) and far from radial center (200,150).
                standaloneCanvas.RaiseEvent(new System.Windows.Input.MouseButtonEventArgs(
                    System.Windows.Input.Mouse.PrimaryDevice, Environment.TickCount, System.Windows.Input.MouseButton.Left)
                { RoutedEvent = UIElement.MouseLeftButtonDownEvent });
                Assert.False(standaloneCanvas.HoldTimer.IsEnabled);
                standaloneCanvas.RaiseEvent(new System.Windows.Input.MouseButtonEventArgs(
                    System.Windows.Input.Mouse.PrimaryDevice, Environment.TickCount, System.Windows.Input.MouseButton.Left)
                { RoutedEvent = UIElement.MouseLeftButtonUpEvent });
                Assert.False(standaloneVp.ActualPixels);
                Assert.False(standaloneVp.IsZoomed);
                _ = downArgs;
                _ = outsideHandleClick;

                // Returning to LocalCanvasEditMode.None restores Fit Arrow cursor and re-enables click-to-zoom & HoldTimer arming.
                standaloneCanvas.SetLocalOverlayState(
                    LocalCanvasEditMode.None,
                    overlayVisible: false,
                    masks: radialMask,
                    layerIndex: -1,
                    componentIndex: -1,
                    spotHeal: new SpotHealSettings(),
                    spotIndex: -1,
                    geometry: new GeometrySettings(),
                    brushRadius: 0.05,
                    brushFeather: 50,
                    brushFlow: 100,
                    brushDensity: 100,
                    brushErase: false,
                    brushAutoMask: false,
                    spotMode: SpotHealMode.Heal,
                    spotSourceMode: SpotHealSourceMode.Auto,
                    spotRadius: 0.02,
                    spotFeather: 50,
                    spotOpacity: 100);
                Assert.Equal(System.Windows.Input.Cursors.Arrow, standaloneCanvas.Cursor);
                standaloneCanvas.RaiseEvent(new System.Windows.Input.MouseButtonEventArgs(
                    System.Windows.Input.Mouse.PrimaryDevice, Environment.TickCount, System.Windows.Input.MouseButton.Left)
                { RoutedEvent = UIElement.MouseLeftButtonDownEvent });
                Assert.True(standaloneCanvas.HoldTimer.IsEnabled);
                standaloneCanvas.CancelPointer();
            }
            finally
            {
                libraryDialog?.Close();
                if (window != null)
                {
                    window.UpdateQuitApproved = true;
                    window.Close();
                }
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });
}

internal static class WaveBTestExtensions
{
    internal static T? As<T>(this object? obj) where T : class => obj as T;
}
