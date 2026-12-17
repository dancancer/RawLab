using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;
using RawLab.Windows.Agent;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class AgentScreenshotTests
{
    private static string FindRepoRoot()
    {
        var dir = AppContext.BaseDirectory;
        while (!string.IsNullOrEmpty(dir))
        {
            if (File.Exists(Path.Combine(dir, "lutools", "tests", "fixtures", "bayer-demosaic.dng")))
                return dir;
            dir = Path.GetDirectoryName(dir);
        }
        throw new DirectoryNotFoundException("Could not locate repo root.");
    }

    private static BitmapSource RenderVisualToBitmap(FrameworkElement element, int width = 0, int height = 0)
    {
        PumpUi();
        FrameworkElement target = element is Window win && win.Content is FrameworkElement content
            ? content
            : element;
        var w = width > 0 ? width : (int)Math.Ceiling(Math.Max(1, target.ActualWidth > 0 ? target.ActualWidth : element.ActualWidth));
        var h = height > 0 ? height : (int)Math.Ceiling(Math.Max(1, target.ActualHeight > 0 ? target.ActualHeight : element.ActualHeight));
        if (double.IsNaN(w) || w <= 0) w = 1000;
        if (double.IsNaN(h) || h <= 0) h = 700;
        element.UpdateLayout();
        target.UpdateLayout();
        PumpUi();

        var dv = new DrawingVisual();
        using (var dc = dv.RenderOpen())
        {
            var bg = target.TryFindResource("WindowSurface") as Brush
                ?? new SolidColorBrush(Color.FromRgb(0x18, 0x1A, 0x1E));
            dc.DrawRectangle(bg, null, new Rect(0, 0, w, h));
            dc.DrawRectangle(new VisualBrush(target), null, new Rect(0, 0, w, h));
        }

        var rtb = new RenderTargetBitmap(w, h, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(dv);
        rtb.Freeze();
        return rtb;
    }

    private static void SaveAndVerifyPng(BitmapSource bmp, string outputPath)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(outputPath)!);
        var enc = new PngBitmapEncoder();
        enc.Frames.Add(BitmapFrame.Create(bmp));
        using (var fs = File.Create(outputPath))
            enc.Save(fs);

        Assert.True(File.Exists(outputPath));
        Assert.True(new FileInfo(outputPath).Length > 4096, $"Rendered PNG too small: {outputPath}");

        // Ensure the image is not blank/uniform
        var stride = bmp.PixelWidth * 4;
        var pixels = new byte[stride * bmp.PixelHeight];
        bmp.CopyPixels(pixels, stride, 0);
        var distinctColors = new HashSet<uint>();
        for (var i = 0; i < pixels.Length; i += 16)
        {
            uint px = (uint)(pixels[i] | (pixels[i + 1] << 8) | (pixels[i + 2] << 16) | (pixels[i + 3] << 24));
            distinctColors.Add(px);
            if (distinctColors.Count >= 12) break;
        }
        Assert.True(distinctColors.Count >= 12, $"Rendered PNG appears visually flat/blank: {outputPath}");
    }

    private static void PumpUi(int rounds = 4)
    {
        for (var i = 0; i < rounds; i++)
        {
            var frame = new DispatcherFrame();
            Dispatcher.CurrentDispatcher.BeginInvoke(DispatcherPriority.ApplicationIdle, new Action(() => frame.Continue = false));
            Dispatcher.PushFrame(frame);
            Thread.Sleep(25);
        }
    }

    private static void AwaitWithPump(System.Threading.Tasks.Task task, TimeSpan timeout)
    {
        PumpUntil(() => task.IsCompleted, timeout);
        task.GetAwaiter().GetResult();
    }

    private static T AwaitWithPump<T>(System.Threading.Tasks.Task<T> task, TimeSpan timeout)
    {
        PumpUntil(() => task.IsCompleted, timeout);
        return task.GetAwaiter().GetResult();
    }

    private static void PumpUntil(Func<bool> condition, TimeSpan timeout)
    {
        var deadline = DateTime.UtcNow + timeout;
        while (!condition() && DateTime.UtcNow < deadline)
        {
            PumpUi(1);
        }
        Assert.True(condition(), "Timed out waiting for WPF screenshot state.");
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void CaptureAllFiveRealWpfScreenshots()
    {
        var envOut = Environment.GetEnvironmentVariable("RAWLAB_AGENT_SCREENSHOT_DIR");
        var outDir = string.IsNullOrWhiteSpace(envOut)
            ? Path.Combine(Path.GetTempPath(), "rawlab-ui-review-" + Guid.NewGuid().ToString("N"))
            : envOut;
        Directory.CreateDirectory(outDir);

        var repoRoot = FindRepoRoot();
        var dngFixture = Path.Combine(repoRoot, "lutools", "tests", "fixtures", "bayer-demosaic.dng");

        WpfTestHost.Run(() =>
        {
            var prevLang = Loc.Preference;
            var root = Path.Combine(Path.GetTempPath(), "rawlab-shots-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            try
            {
                Loc.SetPreference("zh-Hans", null);

                // 1. First-takeover confirmation modal
                var confirmWin = new AgentTakeoverConfirmationWindow(new PendingTakeoverConfirmation(
                    "mcp-session-01",
                    AgentSessionSourceKind.Mcp,
                    "Claude Desktop · Portrait highlight & skin balance",
                    "win-main-01"));
                confirmWin.Show();
                PumpUi();
                SaveAndVerifyPng(RenderVisualToBitmap(confirmWin), Path.Combine(outDir, "01-first-takeover-modal.png"));
                confirmWin.Close();

                // 2 & 3. MainWindow with real DNG loaded: Takeover banner + locked controls & #784 Darkroom Assistant sidebar
                var photoCopy = Path.Combine(root, "portrait-sample.dng");
                File.Copy(dngFixture, photoCopy);

                var mainWin = TestWindowState.CreateIsolatedWindow(Path.Combine(root, "win-state"), width: 1440, height: 900);
                mainWin.GpuMode.SelectedIndex = 1;
                mainWin.Show();
                mainWin.OpenFile(photoCopy);
                PumpUntil(() => mainWin.HasPreviewResultForTests, TimeSpan.FromSeconds(25));
                PumpUi(6);

                // 2) Active Takeover Banner + Locked Controls
                mainWin.AgentController.AutoTakeoverDecisionForTesting = true;
                AwaitWithPump(mainWin.AgentController.RequestTakeoverApprovalIfNeededAsync(
                    "mcp-session-live",
                    AgentSessionSourceKind.Mcp,
                    "Claude Desktop · Darkroom Tune"), TimeSpan.FromSeconds(10));
                mainWin.AgentController.RecordStep("mcp-session-live", "Recover specular highlights (-32%)", "apply_edits", ["light.highlights", "light.exposure"]);
                mainWin.AgentController.RecordStep("mcp-session-live", "Lift shadow detail (+18%)", "apply_edits", ["light.shadows", "color.vibrance"]);
                PumpUntil(() => mainWin.IsAgentTakeoverLocked && mainWin.AgentTakeoverBanner.Visibility == Visibility.Visible,
                    TimeSpan.FromSeconds(5));
                PumpUi(4);
                SaveAndVerifyPng(RenderVisualToBitmap(mainWin), Path.Combine(outDir, "02-takeover-banner-locked.png"));
                mainWin.AgentController.StopActiveTakeover();
                PumpUntil(() => !mainWin.IsAgentTakeoverLocked, TimeSpan.FromSeconds(5));

                // 3) #784 Darkroom Assistant Sidebar (steps, zero-write preview proposal, pinned anchor, undo/apply controls)
                mainWin.AgentSettingsStore.ZeroWritePreviewDefault = true;
                mainWin.PinInspectionAnchorForTests(0.45, 0.42);
                mainWin.SetAssistantSidebarVisible(true);
                mainWin.DarkroomAssistantHost.GoalText = "通透自然，压暗过曝高光并保留暗部层次";
                var vlm = new MockScriptedVlmClient(
                [
                    new AgentVlmPlannerResponse(
                        "Step 1: Lift underexposed shadows and open midtones (+0.45 EV, Shadows +22).",
                        new Dictionary<string, object?> { ["light.exposure"] = 0.45, ["light.shadows"] = 22.0 },
                        "diff",
                        Done: false),
                    new AgentVlmPlannerResponse(
                        "Step 2: Pull back specular highlight clipping (-28) and add subtle vibrance (+8).",
                        new Dictionary<string, object?> { ["light.highlights"] = -28.0, ["color.vibrance"] = 8.0 },
                        "diff",
                        Done: true)
                ]);
                var runResult = AwaitWithPump(
                    mainWin.RunDarkroomAssistantAsync("通透自然，压暗过曝高光并保留暗部层次", zeroWritePreview: true, vlmOverride: vlm),
                    TimeSpan.FromSeconds(30));
                Assert.True(runResult != null, $"Assistant run returned null: {mainWin.LastAssistantErrorForTests}");
                Assert.True(runResult!.Succeeded, $"Assistant run failed: {runResult.FailureReason}");
                PumpUi(6);
                SaveAndVerifyPng(RenderVisualToBitmap(mainWin), Path.Combine(outDir, "03-darkroom-assistant-sidebar.png"));
                mainWin.Close();

                // 4. SettingsWindow Category 5 (External IPC default ON + BYOK DPAPI / Cloud Consent)
                var settingsStore = new DarkroomAgentSettingsStore(Path.Combine(root, "settings-agent"), new InMemoryAgentSecretStore());
                settingsStore.VlmConfig = settingsStore.VlmConfig with
                {
                    ProviderKind = AgentVlmProviderKind.OpenAICompatible,
                    EndpointUrl = "https://api.openai.com/v1/chat/completions",
                    ModelName = "gpt-4o",
                    OfflineOnly = false,
                    CloudUploadConsentGranted = true
                };
                settingsStore.SetApiKey("sk-demo-masked-key-12345");

                var settingsWin = new SettingsWindow(
                    0,
                    new AIGpuPreference(),
                    new AIDeviceInventory(),
                    false,
                    null,
                    false,
                    appPaths: new AppPaths(Path.Combine(root, "settings-paths")),
                    agentSettings: settingsStore);
                settingsWin.SelectCategoryForTests(4);
                settingsWin.Show();
                PumpUi();
                SaveAndVerifyPng(RenderVisualToBitmap(settingsWin), Path.Combine(outDir, "04-settings-smart-assistant.png"));
                settingsWin.Close();

                // 5. EN vs ZH-Hans localization legibility comparison (side-by-side rendered PNG)
                Loc.SetPreference("en", null);
                var enModal = new AgentTakeoverConfirmationWindow(new PendingTakeoverConfirmation(
                    "en-check", AgentSessionSourceKind.Mcp, "MCP Client · Exposure & WB", "win-en"));
                enModal.Show();
                PumpUi();
                var enBmp = RenderVisualToBitmap(enModal);
                enModal.Close();

                Loc.SetPreference("zh-Hans", null);
                var zhModal = new AgentTakeoverConfirmationWindow(new PendingTakeoverConfirmation(
                    "zh-check", AgentSessionSourceKind.Mcp, "MCP 客户端 · 曝光与白平衡校准", "win-zh"));
                zhModal.Show();
                PumpUi();
                var zhBmp = RenderVisualToBitmap(zhModal);
                zhModal.Close();

                var composite = ComposeSideBySide(enBmp, zhBmp);
                SaveAndVerifyPng(composite, Path.Combine(outDir, "05-en-vs-zh-localization.png"));
            }
            finally
            {
                Loc.SetPreference(prevLang, null);
                try { Directory.Delete(root, true); } catch { }
            }
        });
    }

    private static BitmapSource ComposeSideBySide(BitmapSource left, BitmapSource right)
    {
        var gap = 24;
        var pad = 20;
        var totalW = pad * 2 + left.PixelWidth + gap + right.PixelWidth;
        var totalH = pad * 2 + Math.Max(left.PixelHeight, right.PixelHeight);

        var dv = new DrawingVisual();
        using (var dc = dv.RenderOpen())
        {
            dc.DrawRectangle(new SolidColorBrush(Color.FromRgb(18, 20, 24)), null, new Rect(0, 0, totalW, totalH));
            dc.DrawImage(left, new Rect(pad, pad, left.PixelWidth, left.PixelHeight));
            dc.DrawImage(right, new Rect(pad + left.PixelWidth + gap, pad, right.PixelWidth, right.PixelHeight));
        }

        var rtb = new RenderTargetBitmap(totalW, totalH, 96, 96, PixelFormats.Pbgra32);
        rtb.Render(dv);
        rtb.Freeze();
        return rtb;
    }
}
