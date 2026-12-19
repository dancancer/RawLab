using System.Formats.Tar;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Threading;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class SettingsWindowTests
{
    [Fact]
    [Trait("Category", "Model")]
    public void CacheSizeAndCleanupOnlyDeletePreviewAndTempFiles()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-settings-cache-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var previewA = Path.Combine(root, new string('a', 64) + ".preview");
            var previewB = Path.Combine(root, new string('b', 64) + ".preview");
            var tempPart = Path.Combine(root, "preview-123.tmp");
            var unrelated = Path.Combine(root, "keep-note.json");

            File.WriteAllBytes(previewA, new byte[40 * 1024]);
            File.WriteAllBytes(previewB, new byte[60 * 1024]);
            File.WriteAllBytes(tempPart, new byte[10 * 1024]);
            File.WriteAllText(unrelated, "{\"keep\":true}");

            var expectedBytes = (40 + 60 + 10) * 1024L;
            Assert.Equal(expectedBytes, SettingsWindow.ComputeCacheSizeBytes(root));

            SettingsWindow.ClearCacheDirectoryFiles(root);

            Assert.Equal(0L, SettingsWindow.ComputeCacheSizeBytes(root));
            Assert.False(File.Exists(previewA));
            Assert.False(File.Exists(previewB));
            Assert.False(File.Exists(tempPart));
            Assert.True(File.Exists(unrelated));
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "about")]
    public void SettingsWindowCtrlCommaCategoriesCacheCleanupAndEmptyStateAiModelWork()
    {
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-settings-wpf-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(root);
            MainWindow? mainWindow = null;
            try
            {
                Loc.Initialize("zh-Hans");
                mainWindow = TestWindowState.CreateIsolatedWindow(root);
                mainWindow.Show();

                // 1. Verify Ctrl+, KeyBinding is registered and executable when zero photos are open
                Assert.Null(mainWindow.CurrentFile);
                var ctrlCommaBinding = mainWindow.InputBindings.OfType<KeyBinding>()
                    .SingleOrDefault(kb => kb.Key == Key.OemComma && kb.Modifiers == ModifierKeys.Control);
                Assert.NotNull(ctrlCommaBinding);
                Assert.True(ctrlCommaBinding!.Command.CanExecute(null));

                var openedViaShortcut = false;
                Dispatcher.CurrentDispatcher.BeginInvoke(DispatcherPriority.ApplicationIdle, new Action(() =>
                {
                    var dialog = mainWindow.OwnedWindows.OfType<SettingsWindow>().SingleOrDefault();
                    if (dialog != null)
                    {
                        openedViaShortcut = dialog.IsVisible;
                        var cancel = LogicalDescendants(dialog).OfType<Button>()
                            .Single(b => AutomationProperties.GetAutomationId(b) == "settings.cancel");
                        cancel.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                    }
                }));
                ctrlCommaBinding.Command.Execute(null);
                Assert.True(openedViaShortcut);

                // 2. Verify all preserved & new AutomationIds, cache cleanup, and empty-state AI model download/remove
                var cacheDir = Path.Combine(root, "edited-previews");
                Directory.CreateDirectory(cacheDir);
                var cachedFile = Path.Combine(cacheDir, new string('c', 64) + ".preview");
                File.WriteAllBytes(cachedFile, new byte[128 * 1024]);
                var clearCallbackCount = 0;

                var aiRoot = Path.Combine(root, "ai-models");
                var archive = BuildSyntheticAiArchive();
                var descriptor = archive.Descriptor("https://models.example.test/dualdn.tar.gz");
                var store = new AIModelPackageStore(
                    aiRoot,
                    descriptor,
                    availableSpaceProvider: _ => 512UL * 1024 * 1024,
                    httpClientFactory: () => new HttpClient(new FixedBytesHandler(archive.ArchiveBytes)));
                var manager = new AIModelPackageManager(
                    store,
                    isRuntimeSupported: () => true,
                    isHardwareAvailable: () => true,
                    dispatch: action => Dispatcher.CurrentDispatcher.Invoke(action));

                var confirmPrompts = 0;
                var beforeRemoveCalls = 0;
                var liveAiBusy = false;
                var becomeBusyDuringNextConfirm = false;
                var paths = AppPaths.CreateIsolated(Path.Combine(root, "app-paths"));
                Directory.CreateDirectory(paths.Root);
                var diagSession = new DiagnosticSessionStore(paths.DiagnosticsDirectory);
                var updatesOpened = false;

                var settings = new SettingsWindow(
                    currentBackend: 0,
                    preference: new AIGpuPreference("", ""),
                    inventory: new AIDeviceInventory(),
                    aiBusy: false,
                    exportDiagnostics: _ => Task.FromResult(true),
                    hasReport: true,
                    openSoftwareUpdates: () => updatesOpened = true,
                    languagePreferencePath: paths.LanguagePreferencePath,
                    diagnosticSession: diagSession,
                    currentExpansionMode: InspectorExpansionMode.Exclusive,
                    aiPackageManager: manager,
                    editedPreviewsDirectory: cacheDir,
                    onClearEditedPreviews: () => clearCallbackCount++,
                    usageAnalytics: TestWindowState.CreateDisabledAnalytics(paths),
                    appPaths: paths,
                    beforeRemoveAiModel: () => beforeRemoveCalls++,
                    confirmRemoveAiModel: _ =>
                    {
                        confirmPrompts++;
                        if (becomeBusyDuringNextConfirm)
                        {
                            liveAiBusy = true;
                            becomeBusyDuringNextConfirm = false;
                        }
                        return true;
                    },
                    isAiBusyGetter: () => liveAiBusy);

                try
                {
                    foreach (var requiredId in new[]
                    {
                        "settings.categories",
                        "settings.language",
                        "settings.inspectorExpansionMode",
                        "settings.photoMargins",
                        "settings.backend",
                        "settings.aiGpu",
                        "settings.clearCache",
                        "settings.usageConsent",
                        "settings.diagnosticRecording",
                        "settings.openDiagnostics",
                        "settings.exportAiDiagnostics",
                        "settings.softwareUpdates",
                        "settings.cancel",
                        "settings.apply",
                    })
                    {
                        Assert.Contains(
                            LogicalDescendants(settings).OfType<UIElement>(),
                            el => AutomationProperties.GetAutomationId(el) == requiredId);
                    }

                    var expansionCombo = LogicalDescendants(settings).OfType<ComboBox>()
                        .Single(cb => AutomationProperties.GetAutomationId(cb) == "settings.inspectorExpansionMode");
                    Assert.Equal(3, expansionCombo.Items.Count);
                    Assert.Equal(0, expansionCombo.SelectedIndex);
                    expansionCombo.SelectedIndex = 1;
                    Assert.Equal(InspectorExpansionMode.GroupExclusive, settings.ExpansionMode);
                    expansionCombo.SelectedIndex = 2;
                    Assert.Equal(InspectorExpansionMode.MultiByType, settings.ExpansionMode);

                    // Storage & Cache category cleanup (async size computation & single-pass off-UI-thread clear)
                    settings.SelectedCategoryIndex = 2;
                    var cacheSize = LogicalDescendants(settings).OfType<TextBlock>()
                        .Single(tb => AutomationProperties.GetAutomationId(tb) == "settings.cacheSize");
                    var expectedInitialSize = SettingsWindow.FormatCacheMegabytes(128 * 1024L);
                    WpfTestHost.PumpUntil(() => cacheSize.Text == expectedInitialSize);

                    var clearBtn = LogicalDescendants(settings).OfType<Button>()
                        .Single(b => AutomationProperties.GetAutomationId(b) == "settings.clearCache");
                    var cacheFeedback = LogicalDescendants(settings).OfType<TextBlock>()
                        .Single(tb => AutomationProperties.GetAutomationId(tb) == "settings.cacheFeedback");
                    Assert.Equal(Visibility.Collapsed, cacheFeedback.Visibility);

                    clearBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                    WpfTestHost.PumpUntil(() => clearCallbackCount == 1 && cacheFeedback.Visibility == Visibility.Visible && clearBtn.IsEnabled);
                    Assert.False(File.Exists(cachedFile));
                    Assert.Equal(1, clearCallbackCount);
                    Assert.Equal(SettingsWindow.FormatCacheMegabytes(0L), cacheSize.Text);
                    Assert.Equal(Visibility.Visible, cacheFeedback.Visibility);
                    Assert.Equal(Loc.Text("已清理缓存。"), cacheFeedback.Text);

                    // Performance & AI category: download & remove AI model without any open photo,
                    // including post-confirmation TOCTOU re-check when background AI becomes busy during dialog
                    settings.SelectedCategoryIndex = 1;
                    var aiGpuBox = LogicalDescendants(settings).OfType<ComboBox>()
                        .Single(cb => AutomationProperties.GetAutomationId(cb) == "settings.aiGpu");
                    var downloadBtn = LogicalDescendants(settings).OfType<Button>()
                        .Single(b => AutomationProperties.GetAutomationId(b) == "settings.aiModel.download");
                    var removeBtn = LogicalDescendants(settings).OfType<Button>()
                        .Single(b => AutomationProperties.GetAutomationId(b) == "settings.aiModel.remove");
                    Assert.Equal(Visibility.Visible, downloadBtn.Visibility);
                    Assert.Equal(Visibility.Collapsed, removeBtn.Visibility);

                    downloadBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                    WpfTestHost.PumpUntil(() => manager.State.Status == AIModelPackageStatus.Installed);
                    Assert.Equal(Visibility.Visible, removeBtn.Visibility);
                    Assert.True(removeBtn.IsEnabled);
                    Assert.True(aiGpuBox.IsEnabled);

                    // Simulate background AI task starting while the modal confirmation dialog is open: removal must abort!
                    becomeBusyDuringNextConfirm = true;
                    removeBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                    Assert.Equal(1, confirmPrompts);
                    Assert.Equal(0, beforeRemoveCalls);
                    Assert.Equal(AIModelPackageStatus.Installed, manager.State.Status);
                    Assert.False(aiGpuBox.IsEnabled);
                    Assert.False(removeBtn.IsEnabled);

                    // Once background AI completes and window reactivates, controls re-enable and removal succeeds
                    liveAiBusy = false;
                    settings.SimulateActivatedForTests();
                    WpfTestHost.PumpUntil(() => aiGpuBox.IsEnabled && removeBtn.IsEnabled);

                    removeBtn.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                    Assert.Equal(2, confirmPrompts);
                    Assert.Equal(1, beforeRemoveCalls);
                    Assert.Equal(AIModelPackageStatus.NotInstalled, manager.State.Status);
                    Assert.False(updatesOpened);
                }
                finally
                {
                    settings.Close();
                }
            }
            finally
            {
                mainWindow?.Close();
                try { Directory.Delete(root, recursive: true); } catch (IOException) { }
            }
        });
    }

    private static IEnumerable<DependencyObject> LogicalDescendants(DependencyObject root)
    {
        foreach (var child in LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>())
        {
            yield return child;
            foreach (var nested in LogicalDescendants(child)) yield return nested;
        }
    }

    private sealed class FixedBytesHandler(byte[] payload) : HttpMessageHandler
    {
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken cancellationToken) =>
            Task.FromResult(new HttpResponseMessage(HttpStatusCode.OK)
            {
                Content = new ByteArrayContent(payload),
            });
    }

    private sealed record SyntheticAiArchive(
        byte[] ArchiveBytes,
        string ManifestSha256,
        IReadOnlyList<AIModelArchiveEntry> Entries,
        ulong UnpackedBytes)
    {
        internal AIModelPackageDescriptor Descriptor(string url) => new(
            SchemaVersion: 1,
            Platform: AIModelCatalog.WindowsX64Platform,
            Url: url,
            ArchiveName: "synthetic-dualdn.tar.gz",
            ArchiveSha256: Convert.ToHexString(SHA256.HashData(ArchiveBytes)).ToLowerInvariant(),
            ArchiveBytes: (ulong)ArchiveBytes.LongLength,
            ManifestSha256: ManifestSha256,
            UnpackedBytes: UnpackedBytes,
            Entries: Entries);
    }

    private static SyntheticAiArchive BuildSyntheticAiArchive()
    {
        var manifest = Encoding.UTF8.GetBytes("{\"version\":1,\"tag\":\"settings-test\"}\n");
        var files = new (string Name, byte[] Data)[]
        {
            ("DualDn-LICENSE.txt", Encoding.UTF8.GetBytes("CC BY-NC 4.0 license text\n")),
            ("Restormer-LICENSE.txt", Encoding.UTF8.GetBytes("Academic Public License text\n")),
            ("manifest.json", manifest),
        };
        using var ms = new MemoryStream();
        using (var gz = new GZipStream(ms, CompressionLevel.Fastest, leaveOpen: true))
        using (var tar = new TarWriter(gz, TarEntryFormat.Pax, leaveOpen: true))
        {
            foreach (var (name, data) in files)
            {
                var entry = new PaxTarEntry(TarEntryType.RegularFile, name)
                {
                    DataStream = new MemoryStream(data, writable: false),
                };
                tar.WriteEntry(entry);
            }
        }
        var archiveBytes = ms.ToArray();
        var entries = files
            .Select(f => new AIModelArchiveEntry(
                f.Name,
                AIModelArchiveEntryKind.File,
                (ulong)f.Data.LongLength,
                Convert.ToHexString(SHA256.HashData(f.Data)).ToLowerInvariant()))
            .OrderBy(e => e.Path, StringComparer.Ordinal)
            .ToArray();
        var unpacked = (ulong)files.Sum(f => f.Data.LongLength);
        return new SyntheticAiArchive(
            archiveBytes,
            Convert.ToHexString(SHA256.HashData(manifest)).ToLowerInvariant(),
            entries,
            unpacked);
    }
}
