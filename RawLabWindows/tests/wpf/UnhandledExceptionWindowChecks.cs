using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Windows.Threading;
using RawLab.Windows;

internal static class UnhandledExceptionWindowChecks
{
    internal static void Run(Action<bool, string> check)
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-unhandled-ui-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        var diagnostics = new AIDiagnosticStore(Path.Combine(root, "diagnostics"));
        var previousLanguage = Loc.Preference;
        var previousContext = SynchronizationContext.Current;
        int? observedExitCode = null;
        var app = new App(diagnostics);
        app.Exit += (_, e) => { observedExitCode = e.ApplicationExitCode; e.ApplicationExitCode = 0; };
        app.InitializeComponent();
        foreach (var pair in Loc.Strings) app.Resources[pair.Key] = pair.Value;
        SynchronizationContext.SetSynchronizationContext(new DispatcherSynchronizationContext(app.Dispatcher));
        MainWindow? window = null;
        DispatcherTimer? dialogDriver = null;

        try
        {
            check(app.ShutdownMode == ShutdownMode.OnExplicitShutdown,
                "App constructor sets OnExplicitShutdown before hooks or windows");
            var probe = new Window { Width = 120, Height = 80, ShowInTaskbar = false, WindowStyle = WindowStyle.None, Opacity = 0 };
            probe.Show();
            probe.Close();
            Pump(app.Dispatcher);
            check(observedExitCode == null,
                "Closing transient window before MainWindow does not prematurely shut down App with code 0");

            var paths = TestWindowState.CreateIsolatedPaths(root);
            window = new MainWindow(paths, TestWindowState.CreateDisabledAnalytics(paths), aiDiagnostics: diagnostics);
            window.UpdateNotice.Visibility = Visibility.Collapsed;
            app.MainWindow = window;
            window.Show();
            app.StartupCompleted = true;
            Pump(app.Dispatcher);

            var validParentDir = Path.Combine(root, "LibraryRoot");
            Directory.CreateDirectory(validParentDir);
            var validParent = new LibraryEntry(validParentDir, true);
            var loadParent = validParent.Load();
            PumpUntil(app.Dispatcher, () => loadParent.IsCompleted, "Timed out loading parent folder");
            loadParent.GetAwaiter().GetResult();

            var brokenChild = new LibraryEntry("   ", true);
            brokenChild.Parent = validParent;
            window.BrowsedFolder = brokenChild;

            var continueDialogHandled = false;
            var continueButtonPresent = false;
            dialogDriver = new DispatcherTimer(DispatcherPriority.Background, app.Dispatcher) { Interval = TimeSpan.FromMilliseconds(20) };
            dialogDriver.Tick += (_, _) =>
            {
                var dialog = app.Windows.OfType<Window>().FirstOrDefault(candidate =>
                    candidate.IsVisible && AutomationProperties.GetAutomationId(candidate) == "app.unhandledException");
                if (dialog == null) return;
                dialogDriver.Stop();
                var keep = Descendants(dialog).OfType<Button>().FirstOrDefault(button =>
                    AutomationProperties.GetAutomationId(button) == "app.unhandledException.continue");
                continueButtonPresent = keep != null;
                var target = keep ?? Descendants(dialog).OfType<Button>().Single(button =>
                    AutomationProperties.GetAutomationId(button) == "app.unhandledException.exit");
                target.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                continueDialogHandled = true;
            };
            dialogDriver.Start();

            window.RetryFolderButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            PumpUntil(app.Dispatcher, () => continueDialogHandled, "Timed out waiting for unhandled exception Continue dialog");

            check(continueButtonPresent && observedExitCode == null && window.IsVisible,
                "Interactive editor unhandled exception shows Continue and keeps MainWindow open");
            var dispatcherReport = diagnostics.Latest();
            check(dispatcherReport != null, "App.OnDispatcherUnhandledException writes a diagnostic file");
            using (var doc = JsonDocument.Parse(File.ReadAllText(dispatcherReport!)))
            {
                check(doc.RootElement.GetProperty("operation").GetString() == "unhandled.dispatcher" &&
                      doc.RootElement.GetProperty("error_type").GetString() == typeof(ArgumentException).FullName,
                    "App.OnDispatcherUnhandledException records async void fault as unhandled.dispatcher");
            }
            check(!window.ReadingFolder &&
                  window.SidebarGalleryNotice.Text != Loc.Text("正在读取目录…"),
                "BrowseFolder finally resets readingFolder and clears the loading notice after unhandled exception");

            window.UpFolderButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            PumpUntil(app.Dispatcher, () =>
                ReferenceEquals(window.BrowsedFolder, validParent) &&
                !window.ReadingFolder,
                "Timed out navigating to parent folder after recovery");
            check(window.FolderBreadcrumb.Text == "LibraryRoot",
                "Folder browser remains operable after unhandled BrowseFolder exception");

            var embeddedFallbackLogged = false;
            using var traceListener = new FallbackTraceListener(line => {
                if (line.Contains("Embedded preview fallback")) embeddedFallbackLogged = true;
            });
            Trace.Listeners.Add(traceListener);
            try
            {
                window.ReadEmbeddedPreviewHook = _ => throw new FormatException("Simulated corrupted EXIF/preview stream");
                var dummyPhoto = Path.Combine(root, "bad-embedded.png");
                File.WriteAllBytes(dummyPhoto, [1, 2, 3]);
                window.OpenFile(dummyPhoto);
                PumpUntil(app.Dispatcher, () => embeddedFallbackLogged, "Timed out waiting for embedded preview fallback");
                check(observedExitCode == null, "PumpEmbedded FormatException does not crash the application");
                check(window.OpeningPreview == null,
                    "Embedded preview degrades to no preview state upon FormatException");

                var embeddedOverflowFallback = RenderEngine.ReadEmbeddedPreviewCore(
                    () => throw new OverflowException("Simulated integer overflow in embedded buffer size"),
                    dummyPhoto);
                check(embeddedOverflowFallback.Image == null && embeddedOverflowFallback.Width == 0 && embeddedOverflowFallback.Height == 0,
                    "RenderEngine.ReadEmbeddedPreviewCore degrades OverflowException without propagating to caller");

                var validResultBitmap = BitmapSource.Create(16, 16, 96, 96, PixelFormats.Pbgra32, null, new byte[16 * 16 * 4], 16 * 4);
                validResultBitmap.Freeze();
                var dummyBins = new uint[768];
                var okFrame = new PreviewFrame(
                    new RenderedImage(validResultBitmap, null, dummyBins, 0, 0, 0, null, 0, NativeWidth: 16, NativeHeight: 16),
                    new RenderedImage(validResultBitmap, null, dummyBins, 0, 0, 0, null, 0, NativeWidth: 16, NativeHeight: 16));
                window.ReadEmbeddedPreviewHook = _ => new EmbeddedPreview(null, 0, 0);
                window.RenderPreviewHook = (_, _, _, _, _, _, _) => okFrame;
                var renderPhoto = Path.Combine(root, "main-preview-fallback.png");
                File.WriteAllBytes(renderPhoto, [1, 2, 3, 4]);
                window.OpenFile(renderPhoto);
                PumpUntil(app.Dispatcher, () => window.ExportPng.IsEnabled, "Timed out waiting for initial hooked render");

                window.RenderPreviewHook = (_, _, _, _, _, _, _) => throw new OverflowException("Simulated overflow in main preview render");
                window.ScheduleForTests(false, false);
                PumpUntil(app.Dispatcher, () =>
                    window.RenderFailed &&
                    !window.SchedulerBusy,
                    "Timed out waiting for main preview OverflowException fallback");

                check(observedExitCode == null &&
                      !app.Windows.OfType<Window>().Any(w => w.IsVisible && AutomationProperties.GetAutomationId(w) == "app.unhandledException"),
                    "Main preview OverflowException does not show exit modal dialog");
                check(ReferenceEquals(window.ResultCanvas.ImageSource, validResultBitmap),
                    "Main preview OverflowException preserves previous rendered frame without blanking out");
                check(window.RetryButton.Visibility == Visibility.Visible && !window.ExportPng.IsEnabled &&
                      window.Status.Text.Contains("Simulated overflow in main preview render", StringComparison.Ordinal),
                    "Main preview OverflowException shows visible error, locks export, and leaves retry available");

                window.RenderPreviewHook = (_, _, _, _, _, _, _) => okFrame;
                window.RetryButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                PumpUntil(app.Dispatcher, () => window.ExportPng.IsEnabled, "Timed out waiting for Retry recovery");
                check(!window.RenderFailed &&
                      window.RetryButton.Visibility != Visibility.Visible,
                    "Clicking Retry recovers main preview cleanly after OverflowException");

                var embeddedPlaceholder = BitmapSource.Create(16, 16, 96, 96, PixelFormats.Pbgra32, null, new byte[16 * 16 * 4], 16 * 4);
                embeddedPlaceholder.Freeze();
                window.ReadEmbeddedPreviewHook = _ => new EmbeddedPreview(embeddedPlaceholder, 16, 16);
                window.RenderPreviewHook = (_, _, _, _, _, _, _) => throw new OverflowException("Initial open main preview overflow");
                var initialOverflowPhoto = Path.Combine(root, "initial-overflow.png");
                File.WriteAllBytes(initialOverflowPhoto, [5, 6, 7, 8]);
                window.OpenFile(initialOverflowPhoto, embeddedPlaceholder);
                PumpUntil(app.Dispatcher, () =>
                    window.RenderFailed &&
                    !window.SchedulerBusy,
                    "Timed out waiting for initial-open OverflowException fallback");
                check(observedExitCode == null &&
                      ReferenceEquals(window.ResultCanvas.ImageSource, embeddedPlaceholder) &&
                      window.NeutralCanvas.ImageSource == null &&
                      window.RetryButton.Visibility == Visibility.Visible && !window.ExportPng.IsEnabled &&
                      window.Status.Text.Contains("Initial open main preview overflow", StringComparison.Ordinal),
                    "Initial open OverflowException keeps embedded fallback on ResultCanvas without crashing or allowing export");

                var vanishPhoto = Path.Combine(root, "vanish-during-render.png");
                File.WriteAllBytes(vanishPhoto, [9, 8, 7, 6]);
                window.ReadEmbeddedPreviewHook = _ => new EmbeddedPreview(null, 0, 0);
                window.RenderPreviewHook = (_, _, _, _, _, _, _) => okFrame;
                window.OpenFile(vanishPhoto);
                PumpUntil(app.Dispatcher, () => window.ExportPng.IsEnabled, "Timed out waiting for initial vanishPhoto render");

                window.RenderPreviewHook = (_, _, _, _, _, _, _) =>
                {
                    File.Delete(vanishPhoto);
                    throw new System.ComponentModel.Win32Exception(5, "Access denied during render");
                };
                window.ScheduleForTests(false, false);
                PumpUntil(app.Dispatcher, () =>
                    window.RenderFailed &&
                    !window.SchedulerBusy,
                    "Timed out waiting for Win32Exception with vanished CurrentViewSource to degrade");
                check(window.RetryButton.Visibility == Visibility.Visible && !window.ExportPng.IsEnabled &&
                      window.Status.Text.Contains("Access denied during render", StringComparison.Ordinal),
                    "Render failure with null CurrentViewSource still surfaces error and RetryButton");

                File.WriteAllBytes(vanishPhoto, [9, 8, 7, 6]);
                window.RenderPreviewHook = (_, _, _, _, _, _, _) => okFrame;
                window.RetryButton.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                PumpUntil(app.Dispatcher, () => window.ExportPng.IsEnabled, "Timed out waiting for vanishPhoto recovery");

                window.RenderPreviewHook = (_, _, _, _, _, _, _) =>
                {
                    File.Delete(vanishPhoto);
                    return okFrame;
                };
                window.ScheduleForTests(false, false);
                PumpUntil(app.Dispatcher, () =>
                    window.RenderFailed &&
                    !window.SchedulerBusy,
                    "Timed out waiting for null CurrentViewSource after clean render to degrade");
                check(window.RetryButton.Visibility == Visibility.Visible && !window.ExportPng.IsEnabled &&
                      window.Status.Text.Contains(Loc.Text("预览未更新"), StringComparison.Ordinal),
                    "Clean render finishing after file deleted transitions out of Developing to unupdated failure state");
            }
            finally
            {
                Trace.Listeners.Remove(traceListener);
                window.ReadEmbeddedPreviewHook = path => RenderEngine.ReadEmbeddedPreview(path);
                window.RenderPreviewHook = null;
            }

            window.Close();
            window = null;
            app.MainWindow = null;
            app.StartupCompleted = false;

            var startupDialogHandled = false;
            var startupContinueHidden = false;
            dialogDriver = new DispatcherTimer(DispatcherPriority.Background, app.Dispatcher) { Interval = TimeSpan.FromMilliseconds(20) };
            dialogDriver.Tick += (_, _) =>
            {
                var dialog = app.Windows.OfType<Window>().FirstOrDefault(candidate =>
                    candidate.IsVisible && AutomationProperties.GetAutomationId(candidate) == "app.unhandledException");
                if (dialog == null) return;
                dialogDriver.Stop();
                startupContinueHidden = !Descendants(dialog).OfType<Button>().Any(button =>
                    AutomationProperties.GetAutomationId(button) == "app.unhandledException.continue");
                var exit = Descendants(dialog).OfType<Button>().Single(button =>
                    AutomationProperties.GetAutomationId(button) == "app.unhandledException.exit");
                exit.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                startupDialogHandled = true;
            };
            dialogDriver.Start();

            app.Dispatcher.BeginInvoke(new Action(() => throw new InvalidOperationException("early startup fault")));
            PumpUntil(app.Dispatcher, () => startupDialogHandled && observedExitCode != null,
                "Timed out waiting for startup unhandled exception shutdown");

            check(startupContinueHidden && observedExitCode == 1,
                "Early startup unhandled exception hides Continue and shuts down with exit code 1");
            check(Directory.GetFiles(diagnostics.DirectoryPath, "*.json").Any(path =>
                  {
                      using var doc = JsonDocument.Parse(File.ReadAllText(path));
                      return doc.RootElement.GetProperty("operation").GetString() == "unhandled.startup" &&
                             doc.RootElement.GetProperty("error_type").GetString() == typeof(InvalidOperationException).FullName;
                  }),
                "Early startup unhandled exception records unhandled.startup diagnostic");
        }
        finally
        {
            dialogDriver?.Stop();
            if (window != null)
            {
                foreach (var owned in window.OwnedWindows.OfType<Window>().ToArray()) owned.Close();
                window.Close();
            }
            Loc.Initialize(previousLanguage);
            SynchronizationContext.SetSynchronizationContext(previousContext);
            if (observedExitCode == null) app.Shutdown();
            Environment.ExitCode = 0;
            try { Directory.Delete(root, recursive: true); } catch (IOException) { }
        }
    }

    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        foreach (var child in LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>())
        {
            yield return child;
            foreach (var descendant in Descendants(child)) yield return descendant;
        }
    }

    private static void Pump(Dispatcher dispatcher)
    {
        var frame = new DispatcherFrame();
        dispatcher.BeginInvoke(DispatcherPriority.ApplicationIdle, new Action(() => frame.Continue = false));
        Dispatcher.PushFrame(frame);
    }

    private static void PumpUntil(Dispatcher dispatcher, Func<bool> condition, string timeoutMessage)
    {
        var watch = Stopwatch.StartNew();
        while (!condition())
        {
            if (watch.Elapsed > TimeSpan.FromSeconds(10)) throw new TimeoutException(timeoutMessage);
            var frame = new DispatcherFrame();
            var timer = new DispatcherTimer(DispatcherPriority.Background, dispatcher) { Interval = TimeSpan.FromMilliseconds(20) };
            timer.Tick += (_, _) => { timer.Stop(); frame.Continue = false; };
            timer.Start();
            Dispatcher.PushFrame(frame);
        }
    }

    private sealed class FallbackTraceListener : TraceListener
    {
        private readonly Action<string> onLine;
        public FallbackTraceListener(Action<string> onLine) => this.onLine = onLine;
        public override void Write(string? message) { if (message != null) onLine(message); }
        public override void WriteLine(string? message) { if (message != null) onLine(message); }
    }
}
