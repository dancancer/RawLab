using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Xunit;

namespace RawLab.Windows.Tests;

public sealed partial class ObjectSelectWpfTests
{
    /// <summary>核心带着说明的结果：用原生返回结构，走 MainWindow 交给会话的真实日志回调并在后台线程解包。</summary>
    private static ObjectSelection? UnpackFromCore(MainWindow window, SubjectMaskOutcome outcome, string message)
    {
        const BindingFlags any = BindingFlags.Instance | BindingFlags.Static | BindingFlags.NonPublic | BindingFlags.Public;
        var fake = window.ObjectMaskCoreFactoryForTests;
        window.ObjectMaskCoreFactoryForTests = null;
        var session = typeof(MainWindow).GetMethod("CreateObjectMaskCore", any)!.Invoke(window, null)!;
        window.ObjectMaskCoreFactoryForTests = fake;
        var log = (Action<string>?)typeof(ObjectMaskSession).GetFields(any).Single(f => f.FieldType == typeof(Action<string>)).GetValue(session);
        var raster = ImageMaskBrushTests.Raster;
        var pixels = Marshal.AllocCoTaskMem(raster.Width * raster.Height);
        var data = Marshal.StringToCoTaskMemUTF8(raster.Data);
        var source = Marshal.StringToCoTaskMemUTF8("sam2.1-small/object/1;edge=sam");
        var msg = Marshal.StringToCoTaskMemUTF8(message);
        try
        {
            var result = new ObjectMaskNative.Result
            {
                Outcome = (int)outcome,
                Edge = 1,
                Width = (uint)raster.Width,
                Height = (uint)raster.Height,
                RectX1 = 1,
                RectY1 = 1,
                Data = data,
                Source = source,
                Pixels = pixels,
                Message = msg
            };
            return Task.Run(() => ObjectMaskNative.Unpack(0, ref result, log)).GetAwaiter().GetResult();
        }
        finally
        {
            Marshal.FreeCoTaskMem(pixels);
            Marshal.FreeCoTaskMem(data);
            Marshal.FreeCoTaskMem(source);
            Marshal.FreeCoTaskMem(msg);
        }
    }

    private static string[] AiErrorReports(MainWindow window) =>
        Directory.Exists(window.Paths.AiDiagnosticsDirectory)
            ? Directory.GetFiles(window.Paths.AiDiagnosticsDirectory, "ai-error-*.json")
            : [];

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void MessageFromTheCoreKeepsTheResultAndOnlyRecordsFailures() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        window.SetObjectMaskModelForTests(ObjectMaskModel.Create(Path.Combine(window.Paths.ObjectMaskModelDirectory, "test")));

        // Ok 带回退说明、NoSubject、Cancelled 在后台线程走真实回调时，绝不能抛跨线程异常，也不写错误报告。
        var selection = UnpackFromCore(window, SubjectMaskOutcome.Ok, "birefnet-1024: Misses too much of the selection");
        Assert.NotNull(selection);
        Assert.True(selection!.HasFineEdge);
        Assert.Null(UnpackFromCore(window, SubjectMaskOutcome.NoSubject, "No object found"));
        Assert.Equal(ObjectMaskFailure.Cancelled,
            Assert.Throws<ObjectMaskFailureException>(() => UnpackFromCore(window, SubjectMaskOutcome.Cancelled, "Cancelled")).Failure);
        Editor.Pump(150);
        Assert.Empty(AiErrorReports(window));

        // 同样带提示的正常选区按「完成」后恰好写入 1 个图层且仍为 0 份错误报告。
        editor.OpenObjectTool();
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        WpfTestHost.Click(editor.FindButton("mask.object.done"));
        WpfTestHost.PumpUntil(() => !window.ObjectSelectStateForTests.IsOpen && editor.Layers.Count == 1);
        Editor.Pump(150);
        Assert.Empty(AiErrorReports(window));

        // 真正失败（内存不足）保持原错误码，并经界面线程记入恰好 1 份错误报告。
        var failure = Assert.Throws<ObjectMaskFailureException>(() =>
            UnpackFromCore(window, SubjectMaskOutcome.OutOfMemory, "Not enough memory"));
        Assert.Equal(ObjectMaskFailure.OutOfMemory, failure.Failure);
        WpfTestHost.PumpUntil(() => AiErrorReports(window).Length == 1);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ObjectAreaIsNotDrawnOnTheWindowThread() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();
        window.ObjectMaskOverlayOverrideForTests = null;
        editor.ClickAt(0.5, 0.5);
        WpfTestHost.PumpUntil(() => window.ResultCanvas.ObjectSelectOverlayBitmapForTests != null);
        Assert.Equal(1, window.ObjectOverlayEngineCreationCountForTests);
        // 出图的锁空着时也不能留在界面线程上：X3F 普通模式要在这里完整解码十几秒。
        Assert.NotEqual(window.Dispatcher.Thread.ManagedThreadId, window.ObjectOverlayThreadForTests);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void ClosingWaitsForActiveOverlayRenderAndDisposesEngine() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        using var started = new ManualResetEventSlim(false);
        using var release = new ManualResetEventSlim(false);
        window.ObjectMaskOverlayOverrideForTests = null;
        window.RenderObjectOverlayBitmapForTests = () =>
        {
            started.Set();
            release.Wait(TimeSpan.FromSeconds(5));
            return editor.OverlayBitmap;
        };

        editor.OpenObjectTool();
        editor.ClickAt(0.5, 0.5);
        WpfTestHost.PumpUntil(() => started.IsSet);

        window.UpdateQuitApproved = true;
        window.Close();
        Editor.Pump(200);
        Assert.False(window.CloseFinished);

        release.Set();
        WpfTestHost.PumpUntil(() => window.CloseFinished);
        Assert.False(window.HasObjectOverlayEngineForTests);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void PinModeAndObjectToolExcludeEachOther() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();
        WpfTestHost.Click(window.InspectionPinModeButton);
        Assert.True(window.InspectionState.PinModeEnabled);
        Assert.False(window.ObjectSelectStateForTests.IsOpen);

        editor.OpenObjectTool();
        Assert.True(window.ObjectSelectStateForTests.IsOpen);
        Assert.False(window.InspectionState.PinModeEnabled);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void AgentTakeoverKeepsTheOpenObjectTool() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);

        window.AgentController.AutoTakeoverDecisionForTesting = true;
        Assert.True(window.AgentController.RequestTakeoverApprovalIfNeededAsync("s", Agent.AgentSessionSourceKind.Mcp, "test").IsCompletedSuccessfully);
        window.ApplyAgentMutation("s", new Dictionary<string, object?> { ["light.exposure"] = 0.2 }, "diff", "ui", true, Agent.AgentSessionSourceKind.Mcp, "test");
        editor.Settle();
        Assert.True(window.IsAgentTakeoverLocked);
        Assert.True(window.ObjectSelectStateForTests.IsOpen);
        Assert.NotNull(window.ObjectSelectStateForTests.Selection);

        window.AgentController.ReleaseTakeover("s");
        window.ResultCanvas.Focus();
        editor.Press(Key.Enter);
        WpfTestHost.PumpUntil(() => !window.ObjectSelectStateForTests.IsOpen && editor.Layers.Count == 1);
        Assert.Equal(0.2, window.Settings[Parameter.Exposure], 4);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void GridViewKeysLeaveTheHiddenObjectTool() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        editor.OpenObjectTool();
        editor.DragBox(0.15, 0.2, 0.55, 0.7);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection is { HasFineEdge: true });
        WpfTestHost.Click(window.SelectionWorkspaceButton);

        foreach (var key in new[] { Key.Enter, Key.Escape })
        {
            window.RaiseEvent(new KeyEventArgs(Keyboard.PrimaryDevice, PresentationSource.FromVisual(window)!, Environment.TickCount, key)
            { RoutedEvent = Keyboard.PreviewKeyDownEvent });
            Editor.Pump(200);
            Assert.True(window.ObjectSelectStateForTests.IsOpen, key.ToString());
            Assert.NotNull(window.ObjectSelectStateForTests.Prompt.Box);
            Assert.Empty(editor.Layers);
            if (window.ResultCanvas.IsVisible) WpfTestHost.Click(window.SelectionWorkspaceButton);
        }

        // 在网格视图按 Ctrl+Z 也不得退回隐藏工具里的框。
        editor.Press(Key.Z, ModifierKeys.Control);
        Editor.Pump(100);
        Assert.True(window.ObjectSelectStateForTests.IsOpen);
        Assert.NotNull(window.ObjectSelectStateForTests.Prompt.Box);
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void SwitchingAiGpuInSettingsClosesKeptSessionAndOpenTool() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var inventory = AIDeviceInventory.Parse("""
            {
              "version": 1,
              "recommended_id": "gpu-a",
              "devices": [
                { "id": "gpu-a", "name": "GPU A", "available": true, "integrated": false, "dedicated_memory_bytes": 17179869184 },
                { "id": "gpu-b", "name": "GPU B", "available": true, "integrated": false, "dedicated_memory_bytes": 25769803776 }
              ]
            }
            """);

        SettingsWindow CreateDialog(AIGpuPreference current, string targetDeviceId)
        {
            var dialog = new SettingsWindow(
                window.GpuMode.SelectedIndex,
                current,
                inventory,
                false,
                null,
                false,
                languagePreferencePath: window.Paths.LanguagePreferencePath,
                usageAnalytics: TestWindowState.CreateDisabledAnalytics(window.Paths),
                appPaths: window.Paths);
            dialog.SelectedCategoryIndex = 1;
            dialog.Show();
            var aiGpuCombo = WpfTestHost.Descendants<ComboBox>(dialog)
                .Single(c => c.SelectedValuePath == "DeviceID");
            aiGpuCombo.SelectedValue = targetDeviceId;
            Assert.Equal(targetDeviceId, dialog.AIPreference.DeviceID);
            return dialog;
        }

        // 1. 留存空闲会话时在设置里切换 AI 显卡：关掉留存会话，下次打开重新建会话。
        editor.OpenObjectTool();
        editor.DragBox(0.2, 0.2, 0.6, 0.6);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        WpfTestHost.Click(editor.FindButton("mask.object.done"));
        WpfTestHost.PumpUntil(() => !window.ObjectSelectStateForTests.IsOpen && editor.Layers.Count == 1);
        WpfTestHost.PumpUntil(() => editor.Core.Calls.LastOrDefault() == "idle");
        Assert.Equal(1, editor.Core.Calls.Count(c => c == "open"));

        var dialog1 = CreateDialog(new AIGpuPreference("gpu-a", "GPU A"), "gpu-b");
        try { window.ApplySettingsDialog(dialog1); }
        finally { dialog1.Close(); }
        WpfTestHost.PumpUntil(() => editor.Core.Calls.LastOrDefault() == "close");

        // 下次打开必须重新打开会话。
        editor.OpenObjectTool();
        WpfTestHost.PumpUntil(() => editor.Core.Calls.Count(c => c == "open") == 2);

        // 2. 工具正开着时在设置里切回另一张 AI 显卡：工具像点取消一样关掉，不写入新图层，并关掉会话。
        editor.DragBox(0.15, 0.2, 0.55, 0.7);
        WpfTestHost.PumpUntil(() => window.ObjectSelectStateForTests.Selection != null);
        var dialog2 = CreateDialog(new AIGpuPreference("gpu-b", "GPU B"), "gpu-a");
        try { window.ApplySettingsDialog(dialog2); }
        finally { dialog2.Close(); }

        Assert.False(window.ObjectSelectStateForTests.IsOpen);
        Assert.Single(editor.Layers);
        WpfTestHost.PumpUntil(() => editor.Core.Calls.LastOrDefault() == "close");
    });

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void NormalX3fOverlayUsesLegacyWithoutLensOrAiDenoiseAndKeepsPhotoSettings() => WpfTestHost.Run(() =>
    {
        using var editor = new Editor();
        var window = editor.Window;
        var x3fPath = editor.Photo("sample.x3f");
        File.WriteAllBytes(x3fPath, [0x46, 0x4F, 0x56, 0x62]);
        window.CurrentFile = x3fPath;
        Assert.Equal(x3fPath, window.CurrentFile);

        window.Settings.X3fMode = X3fMode.Normal;
        window.Settings.Lens = new LensSettings(Distortion: true, Tca: true, Vignetting: true);
        window.Settings.AIDenoiseEnabled = true;
        window.ObjectMaskOverlayOverrideForTests = null;
        window.RenderObjectOverlayBitmapForTests = () => editor.OverlayBitmap;

        editor.OpenObjectTool();
        editor.ClickAt(0.5, 0.5);
        WpfTestHost.PumpUntil(() => window.ResultCanvas.ObjectSelectOverlayBitmapForTests != null &&
            window.LastObjectOverlaySettingsForTests != null);

        var shown = window.LastObjectOverlaySettingsForTests!;
        Assert.Equal(X3fMode.Legacy, shown.X3fMode);
        Assert.False(shown.Lens.Enabled);
        Assert.False(shown.AIDenoiseEnabled);
        // 照片自身设置不得被改写。
        Assert.Equal(X3fMode.Normal, window.Settings.X3fMode);
        Assert.True(window.Settings.Lens.Distortion);
        Assert.True(window.Settings.Lens.Tca);
        Assert.True(window.Settings.Lens.Vignetting);
        Assert.True(window.Settings.AIDenoiseEnabled);

        // Legacy 模式 X3F 保留镜头校正，仅关闭 AI 降噪。
        window.CancelObjectSelectForTests();
        window.Settings.X3fMode = X3fMode.Legacy;
        window.Settings.Lens = new LensSettings(Distortion: true);
        window.Settings.AIDenoiseEnabled = true;
        editor.OpenObjectTool();
        editor.ClickAt(0.5, 0.5);
        WpfTestHost.PumpUntil(() => window.ResultCanvas.ObjectSelectOverlayBitmapForTests != null &&
            window.LastObjectOverlaySettingsForTests?.Lens.Distortion == true);

        Assert.Equal(X3fMode.Legacy, window.LastObjectOverlaySettingsForTests!.X3fMode);
        Assert.True(window.LastObjectOverlaySettingsForTests.Lens.Distortion);
        Assert.False(window.LastObjectOverlaySettingsForTests.AIDenoiseEnabled);
        Assert.True(window.Settings.AIDenoiseEnabled);
    });
}
