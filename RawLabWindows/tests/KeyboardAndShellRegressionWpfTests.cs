using System;
using System.IO;
using System.Linq;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Interop;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class KeyboardAndShellRegressionWpfTests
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

    private static string WriteTestPng(string directory, string name)
    {
        Directory.CreateDirectory(directory);
        var path = Path.Combine(directory, name);
        const int w = 24, h = 16, stride = w * 4;
        var pixels = new byte[stride * h];
        for (var i = 0; i < pixels.Length; i += 4)
        {
            pixels[i] = 80;
            pixels[i + 1] = 120;
            pixels[i + 2] = 170;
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

    private static PresentationSource EnsureSource(Visual visual, ref HwndSource? fallback)
    {
        if (PresentationSource.FromVisual(visual) is { } existing)
            return existing;
        fallback ??= new HwndSource(new HwndSourceParameters("rawlab-key-test") { Width = 1, Height = 1 });
        return fallback;
    }

    private static KeyEventArgs SendPreviewKey(UIElement target, PresentationSource source, Key key, RoutedEvent routedEvent)
    {
        var args = new KeyEventArgs(Keyboard.PrimaryDevice, source, Environment.TickCount, key)
        {
            RoutedEvent = routedEvent
        };
        target.RaiseEvent(args);
        return args;
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void PreviewKeyDown_RespectsDropdownPopupInteractiveSpaceTabFocusTraversalTreeArrowsAndSettingsCancelViewing() =>
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-wpf-keys-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? window = null;
            HwndSource? fallbackSource = null;
            try
            {
                var photosDir = Path.Combine(root, "photos");
                var photoA = WriteTestPng(photosDir, "a.png");
                var photoB = WriteTestPng(photosDir, "b.png");

                window = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1360, height: 820);
                window.GpuMode.SelectedIndex = 1;
                window.Show();
                window.Activate();
                WpfTestHost.ArrangeLayout(window, new Size(1360, 820));

                window.LibraryInstance.Add(photosDir);
                var rootFolder = window.LibraryInstance.Roots.Single();
                var browseTask = window.BrowseFolderForTests(rootFolder, reload: true);
                PumpUntil(() => browseTask.IsCompleted, TimeSpan.FromSeconds(15));
                browseTask.GetAwaiter().GetResult();
                window.OpenFile(photoA);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy, TimeSpan.FromSeconds(30));

                var src = EnsureSource(window, ref fallbackSource);

                // 1. IsInteractivePopupOrTextFocus classification + expanded ComboBox / ComboBoxItem / MenuItem / open Popup blocking
                Assert.True(MainWindow.IsInteractivePopupOrTextFocus(new TextBox()));
                Assert.True(MainWindow.IsInteractivePopupOrTextFocus(new PasswordBox()));
                Assert.True(MainWindow.IsInteractivePopupOrTextFocus(new ComboBoxItem()));
                Assert.True(MainWindow.IsInteractivePopupOrTextFocus(new MenuItem()));
                Assert.True(MainWindow.IsInteractivePopupOrTextFocus(new ContextMenu()));

                var standaloneCombo = new ComboBox();
                var comboItemA = new ComboBoxItem { Content = "A" };
                standaloneCombo.Items.Add(comboItemA);
                Assert.False(MainWindow.IsInteractivePopupOrTextFocus(standaloneCombo));
                Assert.True(MainWindow.IsInteractivePopupOrTextFocus(comboItemA));

                Assert.False(MainWindow.IsInteractivePopupOrTextFocus(window));
                Assert.False(MainWindow.IsInteractivePopupOrTextFocus(window.ResultCanvas));
                Assert.False(MainWindow.IsInteractivePopupOrTextFocus(window.OpenPhoto));
                Assert.False(MainWindow.IsInteractivePopupOrTextFocus(window.SharpenLuminanceV2Check));

                window.ProcessingPopup.IsOpen = true;
                try
                {
                    Assert.True(MainWindow.IsInteractivePopupOrTextFocus(window.AsShotButton));
                    var popupG = SendPreviewKey(window.AsShotButton, src, Key.G, UIElement.PreviewKeyDownEvent);
                    Assert.False(popupG.Handled);
                    Assert.Equal(WorkspaceMode.Editing, window.WorkspaceLayoutInstance.Mode);

                    var popupSpace = SendPreviewKey(window.AsShotButton, src, Key.Space, UIElement.PreviewKeyDownEvent);
                    Assert.False(popupSpace.Handled);
                    Assert.False(window.ResultCanvas.SpacePanActive);

                    var popupTab = SendPreviewKey(window.AsShotButton, src, Key.Tab, UIElement.PreviewKeyDownEvent);
                    Assert.False(popupTab.Handled);
                    Assert.Equal(Visibility.Visible, window.AdjustmentPanel.Visibility);

                    var popupRight = SendPreviewKey(window.AsShotButton, src, Key.Right, UIElement.PreviewKeyDownEvent);
                    Assert.False(popupRight.Handled);
                    Assert.Equal(photoA, window.CurrentFile);
                }
                finally
                {
                    window.ProcessingPopup.IsOpen = false;
                }

                window.GpuMode.IsDropDownOpen = true;
                try
                {
                    Assert.True(MainWindow.IsInteractivePopupOrTextFocus(window.GpuMode));
                    var itemContainer = window.GpuMode.ItemContainerGenerator.ContainerFromIndex(0) as ComboBoxItem ??
                                        window.GpuMode.Items.OfType<ComboBoxItem>().First();
                    Assert.True(MainWindow.IsInteractivePopupOrTextFocus(itemContainer));
                    var comboG = SendPreviewKey(itemContainer, src, Key.G, UIElement.PreviewKeyDownEvent);
                    Assert.False(comboG.Handled);
                    Assert.Equal(WorkspaceMode.Editing, window.WorkspaceLayoutInstance.Mode);
                    var comboRight = SendPreviewKey(itemContainer, src, Key.Right, UIElement.PreviewKeyDownEvent);
                    Assert.False(comboRight.Handled);
                    Assert.Equal(photoA, window.CurrentFile);
                }
                finally
                {
                    window.GpuMode.IsDropDownOpen = false;
                }

                // 2. Space on CheckBox / Button / Slider does NOT enter space-pan or trigger tap-zoom; Space on PhotoCanvas DOES.
                window.SelectToolForTests(EditorAdjustmentTool.Sharpening);
                window.UpdateLayout();
                Assert.True(window.SharpenLuminanceV2Check.IsVisible);
                window.SharpenLuminanceV2Check.Focus();
                var cbSpaceDown = SendPreviewKey(window.SharpenLuminanceV2Check, src, Key.Space, UIElement.PreviewKeyDownEvent);
                Assert.False(cbSpaceDown.Handled);
                Assert.False(window.ResultCanvas.SpacePanActive);
                var cbSpaceUp = SendPreviewKey(window.SharpenLuminanceV2Check, src, Key.Space, UIElement.PreviewKeyUpEvent);
                Assert.False(cbSpaceUp.Handled);
                Assert.False(window.ResultCanvas.Viewport!.ActualPixels);

                window.OpenPhoto.Focus();
                var btnSpaceDown = SendPreviewKey(window.OpenPhoto, src, Key.Space, UIElement.PreviewKeyDownEvent);
                Assert.False(btnSpaceDown.Handled);
                Assert.False(window.ResultCanvas.SpacePanActive);

                window.ResultCanvas.Focus();
                var canvasSpaceDown = SendPreviewKey(window.ResultCanvas, src, Key.Space, UIElement.PreviewKeyDownEvent);
                Assert.True(canvasSpaceDown.Handled);
                Assert.True(window.ResultCanvas.SpacePanActive);
                var canvasSpaceUp = SendPreviewKey(window.ResultCanvas, src, Key.Space, UIElement.PreviewKeyUpEvent);
                Assert.True(canvasSpaceUp.Handled);
                Assert.False(window.ResultCanvas.SpacePanActive);
                Assert.True(window.ResultCanvas.Viewport.ActualPixels);
                window.FitClickedForTests(window, new RoutedEventArgs());
                Assert.False(window.ResultCanvas.Viewport.ActualPixels);

                // 3. PhotoCanvas IsTabStop == false (no WCAG 2.1.2 Tab trap), Tab on interactive controls preserves sidebars,
                //    plain Tab on PhotoCanvas toggles sidebars, and Shift+Tab on PhotoCanvas does not trap focus.
                Assert.True(window.ResultCanvas.Focusable);
                Assert.True(window.NeutralCanvas.Focusable);
                Assert.False(KeyboardNavigation.GetIsTabStop(window.ResultCanvas));
                Assert.False(KeyboardNavigation.GetIsTabStop(window.NeutralCanvas));

                window.OpenPhoto.Focus();
                for (var step = 0; step < 64; step++)
                {
                    if (Keyboard.FocusedElement is not UIElement currentFocus)
                        break;
                    Assert.False(ReferenceEquals(currentFocus, window.ResultCanvas), "Tab traversal must skip ResultCanvas.");
                    Assert.False(ReferenceEquals(currentFocus, window.NeutralCanvas), "Tab traversal must skip NeutralCanvas.");
                    if (!currentFocus.MoveFocus(new TraversalRequest(FocusNavigationDirection.Next)))
                        break;
                }
                Assert.False(ReferenceEquals(Keyboard.FocusedElement, window.ResultCanvas));
                Assert.False(ReferenceEquals(Keyboard.FocusedElement, window.NeutralCanvas));

                Assert.Equal(Visibility.Visible, window.AdjustmentPanel.Visibility);
                Assert.Equal(Visibility.Visible, window.LibraryPanel.Visibility);
                window.OpenPhoto.Focus();
                var btnTab = SendPreviewKey(window.OpenPhoto, src, Key.Tab, UIElement.PreviewKeyDownEvent);
                Assert.False(btnTab.Handled);
                Assert.Equal(Visibility.Visible, window.AdjustmentPanel.Visibility);
                Assert.Equal(Visibility.Visible, window.LibraryPanel.Visibility);

                window.ValueSlider.Focus();
                var sliderTab = SendPreviewKey(window.ValueSlider, src, Key.Tab, UIElement.PreviewKeyDownEvent);
                Assert.False(sliderTab.Handled);
                Assert.Equal(Visibility.Visible, window.AdjustmentPanel.Visibility);

                window.ResultCanvas.Focus();
                window.ModifierKeysOverrideForTests = ModifierKeys.Shift;
                try
                {
                    var canvasShiftTab = SendPreviewKey(window.ResultCanvas, src, Key.Tab, UIElement.PreviewKeyDownEvent);
                    Assert.False(canvasShiftTab.Handled);
                    Assert.Equal(Visibility.Visible, window.AdjustmentPanel.Visibility);
                    Assert.Equal(Visibility.Visible, window.LibraryPanel.Visibility);
                    Assert.True(window.ResultCanvas.MoveFocus(new TraversalRequest(FocusNavigationDirection.Previous)));
                    Assert.False(ReferenceEquals(Keyboard.FocusedElement, window.ResultCanvas));
                }
                finally
                {
                    window.ModifierKeysOverrideForTests = null;
                }

                window.ResultCanvas.Focus();
                var canvasTabCollapse = SendPreviewKey(window.ResultCanvas, src, Key.Tab, UIElement.PreviewKeyDownEvent);
                Assert.True(canvasTabCollapse.Handled);
                Assert.Equal(Visibility.Collapsed, window.AdjustmentPanel.Visibility);
                Assert.Equal(Visibility.Collapsed, window.LibraryPanel.Visibility);

                var canvasTabRestore = SendPreviewKey(window.ResultCanvas, src, Key.Tab, UIElement.PreviewKeyDownEvent);
                Assert.True(canvasTabRestore.Handled);
                Assert.Equal(Visibility.Visible, window.AdjustmentPanel.Visibility);
                Assert.Equal(Visibility.Visible, window.LibraryPanel.Visibility);

                // 4. Left / Right inside Files TreeView / SidebarGallery ListBox / ListBoxItem / Slider does NOT step photos; Left / Right on PhotoCanvas DOES step photos.
                Assert.True(MainWindow.ConsumesHorizontalArrowKey(window.SidebarGallery));
                Assert.True(MainWindow.ConsumesHorizontalArrowKey(new ListBoxItem()));
                Assert.True(MainWindow.ConsumesHorizontalArrowKey(new Expander()));
                Assert.True(MainWindow.ConsumesHorizontalArrowKey(new TabItem()));

                window.SidebarGallery.UpdateLayout();
                var galleryItem = window.SidebarGallery.ItemContainerGenerator.ContainerFromIndex(0) as ListBoxItem;
                var galleryTarget = (UIElement?)galleryItem ?? window.SidebarGallery;
                var galleryRight = SendPreviewKey(galleryTarget, src, Key.Right, UIElement.PreviewKeyDownEvent);
                Assert.False(galleryRight.Handled);
                Assert.Equal(photoA, window.CurrentFile);

                window.Files.UpdateLayout();
                var treeItem = window.Files.ItemContainerGenerator.ContainerFromIndex(0) as TreeViewItem;
                Assert.NotNull(treeItem);
                treeItem!.Focus();
                var treeRight = SendPreviewKey(treeItem, src, Key.Right, UIElement.PreviewKeyDownEvent);
                Assert.False(treeRight.Handled);
                Assert.Equal(photoA, window.CurrentFile);

                window.ValueSlider.Focus();
                var sliderRight = SendPreviewKey(window.ValueSlider, src, Key.Right, UIElement.PreviewKeyDownEvent);
                Assert.False(sliderRight.Handled);
                Assert.Equal(photoA, window.CurrentFile);

                window.ResultCanvas.Focus();
                var canvasRight = SendPreviewKey(window.ResultCanvas, src, Key.Right, UIElement.PreviewKeyDownEvent);
                Assert.True(canvasRight.Handled);
                PumpUntil(() => window.ExactReady && !window.SchedulerBusy && string.Equals(window.CurrentFile, photoB, StringComparison.OrdinalIgnoreCase), TimeSpan.FromSeconds(30));
                Assert.Equal(photoB, window.CurrentFile);

                // 5. OpenSettings() BOTH cancels active held-before / Space-pan state AND preserves uncommitted ParameterRow.Number drafts & UpdateStatus().Draft.
                window.SelectToolForTests(EditorAdjustmentTool.Exposure);
                window.UpdateLayout();
                var exposureRow = window.GetParameterRowForTests(EditorAdjustmentTool.Exposure);
                Assert.True(exposureRow.IsVisible);
                var baselineExposure = window.Settings[Parameter.Exposure];

                void RunModalSettingsCheck(string draftText, bool expectInvalid)
                {
                    exposureRow.Number.Focus();
                    exposureRow.Number.Text = draftText;
                    Assert.True(exposureRow.HasPendingInput);
                    Assert.Equal(expectInvalid, exposureRow.HasInvalidInput);

                    window!.BeginHoldingBeforeCoreForTests(true);
                    Assert.True(window.ViewState.HoldingBefore);
                    window.ResultCanvas.SetSpacePanActive(true);
                    Assert.True(window.ResultCanvas.SpacePanActive);

                    var sawSettingsDialog = false;
                    var holdingBeforeDuringModal = true;
                    var spacePanDuringModal = true;
                    var updateDraftDuringModal = false;
                    var pendingInputDuringModal = false;
                    var textDuringModal = "";
                    var committedExposureDuringModal = double.NaN;
                    var modalDeadline = DateTime.UtcNow + TimeSpan.FromSeconds(10);
                    var closeModalTimer = new DispatcherTimer(DispatcherPriority.Normal, window.Dispatcher)
                    {
                        Interval = TimeSpan.FromMilliseconds(20)
                    };
                    closeModalTimer.Tick += (_, _) =>
                    {
                        var settingsDialog = window!.OwnedWindows.OfType<SettingsWindow>().FirstOrDefault();
                        if (settingsDialog != null)
                        {
                            closeModalTimer.Stop();
                            sawSettingsDialog = true;
                            holdingBeforeDuringModal = window.ViewState.HoldingBefore;
                            spacePanDuringModal = window.ResultCanvas.SpacePanActive;
                            updateDraftDuringModal = window.UpdateStatusForTests().Draft;
                            pendingInputDuringModal = exposureRow.HasPendingInput;
                            textDuringModal = exposureRow.Number.Text;
                            committedExposureDuringModal = window.Settings[Parameter.Exposure];
                            settingsDialog.Close();
                        }
                        else if (DateTime.UtcNow >= modalDeadline)
                        {
                            closeModalTimer.Stop();
                            foreach (var owned in window.OwnedWindows.OfType<Window>().ToArray())
                                owned.Close();
                        }
                    };
                    closeModalTimer.Start();
                    try
                    {
                        window.OpenSettings();
                    }
                    finally
                    {
                        closeModalTimer.Stop();
                    }

                    Assert.True(sawSettingsDialog);
                    Assert.False(holdingBeforeDuringModal);
                    Assert.False(spacePanDuringModal);
                    Assert.True(updateDraftDuringModal);
                    Assert.True(pendingInputDuringModal);
                    Assert.Equal(draftText, textDuringModal);
                    Assert.Equal(baselineExposure, committedExposureDuringModal, 6);

                    Assert.True(exposureRow.HasPendingInput);
                    Assert.Equal(expectInvalid, exposureRow.HasInvalidInput);
                    Assert.Equal(draftText, exposureRow.Number.Text);
                    Assert.Equal(baselineExposure, window.Settings[Parameter.Exposure], 6);
                    exposureRow.CancelInput();
                    Assert.False(exposureRow.HasPendingInput);
                }

                RunModalSettingsCheck("1.25", expectInvalid: false);
                RunModalSettingsCheck("-", expectInvalid: true);
            }
            finally
            {
                fallbackSource?.Dispose();
                if (window != null)
                {
                    window.UpdateQuitApproved = true;
                    window.Close();
                }
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });
}
