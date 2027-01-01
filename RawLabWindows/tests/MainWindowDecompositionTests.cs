using System.Reflection;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using System.Xml.Linq;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class MainWindowDecompositionTests
{
    private static string CreateTempDirectory()
    {
        var dir = Path.Combine(Path.GetTempPath(), "rawlab-mw-decomp-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        return dir;
    }

    private static string WriteTestPngFile(string directory, string name = "sample.png")
    {
        Directory.CreateDirectory(directory);
        var path = Path.Combine(directory, name);
        var bmp = BitmapSource.Create(8, 8, 96, 96, PixelFormats.Bgra32, null, new byte[8 * 8 * 4], 8 * 4);
        bmp.Freeze();
        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        encoder.Save(fs);
        return path;
    }

    private static BitmapSource CreateSolidBitmap(byte r, byte g, byte b, int width = 4, int height = 4)
    {
        var pixels = new byte[width * height * 4];
        for (var i = 0; i < pixels.Length; i += 4)
        {
            pixels[i] = b;
            pixels[i + 1] = g;
            pixels[i + 2] = r;
            pixels[i + 3] = 255;
        }
        var bmp = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, pixels, width * 4);
        bmp.Freeze();
        return bmp;
    }

    private static string FindRawLabWindowsDirectory()
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
        {
            if (File.Exists(Path.Combine(dir.FullName, "RawLabWindows.csproj")))
                return dir.FullName;
        }
        throw new DirectoryNotFoundException("Cannot locate RawLabWindows.csproj above " + AppContext.BaseDirectory);
    }

    [Fact]
    [Trait("Category", "Model")]
    public void EditorDocumentController_ManagesGesturesSavesExternalReloadAndIsolation()
    {
        var root = CreateTempDirectory();
        try
        {
            var paths1 = AppPaths.CreateIsolated(Path.Combine(root, "p1"));
            Directory.CreateDirectory(paths1.Root);
            File.WriteAllText(paths1.UsageSettingsPath, "{\"Enabled\":false}");
            var photo = WriteTestPngFile(Path.Combine(root, "photos"));
            var identity = OriginalIdentity.Read(photo);

            var analytics = new UsageAnalytics(paths1.UsageSettingsPath, new UnavailableUsageAnalyticsTransport());
            var store = new EditStore(paths1.EditsDirectory);
            using var controller = new EditorDocumentController(
                paths1,
                analytics,
                store,
                () => new EditStore(paths1.EditsDirectory),
                null);

            var initial = new Adjustments { ExposureMode = 2 };
            initial.Set(Parameter.Exposure, 0.4);
            store.SaveState(identity, new SavedEdit(identity, initial.Capture(), null));

            controller.File = photo;
            controller.Persistence.AdvanceOpenRevision();
            var (_, hasSaved) = controller.ApplyRestoredEdits(photo, null, (_, _) => false);
            Assert.True(hasSaved);
            Assert.Equal(0.4, controller.Settings[Parameter.Exposure], precision: 6);
            Assert.False(controller.EditDirty);

            controller.Ready = true;
            var noticeCleared = false;
            var saveTimerStopped = false;
            var saveQueued = false;

            controller.BeginEditGesture(
                transformActive: false,
                cancelPreviousGesture: () => { },
                getOrReadViewSource: () => identity,
                lookLibrary: null,
                setSaveNotice: (_, _, _) => { });
            Assert.NotNull(controller.EditGesture);

            controller.Interacting = true;
            controller.Settings.Set(Parameter.Exposure, -1.25);
            controller.MarkEdited(
                clearMigrationReceipt: false,
                cancelMigration: () => { },
                cancelQuickPresetIfPreparing: () => { },
                clearTransferNoticesOnUserEdit: () => noticeCleared = true,
                clearSaveNoticeIfNotFailed: () => { },
                stopSaveTimer: () => saveTimerStopped = true,
                enqueueSave: () => saveQueued = true);

            Assert.True(noticeCleared);
            Assert.True(saveTimerStopped);
            Assert.False(saveQueued);
            Assert.True(controller.EditDirty);

            var refreshed = false;
            var scheduled = false;
            var reverted = controller.CancelEditGesture(
                lookLibrary: null,
                stopSaveTimer: () => { },
                clearTransferNotices: () => { },
                refreshControls: () => refreshed = true,
                coversMaskChange: () => true,
                schedule: () => scheduled = true,
                enqueueSave: () => { });

            Assert.True(reverted);
            Assert.True(refreshed);
            Assert.True(scheduled);
            Assert.Null(controller.EditGesture);
            Assert.False(controller.EditDirty);
            Assert.Equal(0.4, controller.Settings[Parameter.Exposure], precision: 6);

            controller.Settings.Set(Parameter.Exposure, 0.85);
            controller.MarkEdited(false, () => { }, () => { }, () => { }, () => { }, () => { }, () => { });
            var savedOk = controller.SaveEditsSync(
                clearMigrationReceipt: false,
                stopSaveTimer: () => { },
                getOrReadViewSource: () => identity,
                lookLibrary: null,
                onApplied: _ => { },
                onFailed: _ => { },
                onDeferredReloadReady: () => { },
                setSaveNotice: (_, _, _) => { });
            Assert.True(savedOk);
            Assert.False(controller.EditDirty);
            Assert.Equal(0.85, store.ReadState(photo).Edit!.Settings.Restore()[Parameter.Exposure], precision: 6);

            var ext1 = new Adjustments { ExposureMode = 2 };
            ext1.Set(Parameter.Exposure, 1.35);
            var disk1 = new PhotoEditState(identity, new SavedEdit(identity, ext1.Capture(), null));
            var cleanReload = controller.EvaluateExternalEditsRecord(
                disk1,
                null,
                (new SavedEdit(identity, controller.Settings.Capture(), null), false, controller.Settings.AsShot));
            Assert.Equal(ExternalReloadAction.AutoReload, cleanReload.Action);
            Assert.False(cleanReload.BannerState.Visible);
            Assert.NotNull(cleanReload.AdoptedRecord);

            controller.Settings.Set(Parameter.Exposure, -0.5);
            controller.MarkEdited(false, () => { }, () => { }, () => { }, () => { }, () => { }, () => { });
            var ext2 = new Adjustments { ExposureMode = 2 };
            ext2.Set(Parameter.Exposure, 1.75);
            var disk2 = new PhotoEditState(identity, new SavedEdit(identity, ext2.Capture(), null));
            var dirtyReload = controller.EvaluateExternalEditsRecord(
                disk2,
                null,
                (new SavedEdit(identity, controller.Settings.Capture(), null), true, controller.Settings.AsShot));
            Assert.Equal(ExternalReloadAction.BannerUpdated, dirtyReload.Action);
            Assert.True(controller.Persistence.ExternalReloadBanner.Visible);

            controller.KeepManualDraftOnExternalUpdate();
            Assert.False(controller.Persistence.ExternalReloadBanner.Visible);

            var paths2 = AppPaths.CreateIsolated(Path.Combine(root, "p2"));
            Directory.CreateDirectory(paths2.Root);
            File.WriteAllText(paths2.UsageSettingsPath, "{\"Enabled\":false}");
            var analytics2 = new UsageAnalytics(paths2.UsageSettingsPath, new UnavailableUsageAnalyticsTransport());
            controller.IsolatePaths(paths2, analytics2);
            Assert.Equal(paths2.Root, controller.Paths.Root);
            Assert.NotSame(store, controller.EditStore);
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    [Trait("Suite", "editing")]
    public void EditorDocumentController_CancellingAGestureRendersOnlyWhenThePhotoChanged()
    {
        var root = CreateTempDirectory();
        try
        {
            var paths = AppPaths.CreateIsolated(Path.Combine(root, "state"));
            Directory.CreateDirectory(paths.Root);
            File.WriteAllText(paths.UsageSettingsPath, "{\"Enabled\":false}");
            var photo = WriteTestPngFile(Path.Combine(root, "photos"));
            using var controller = new EditorDocumentController(
                paths,
                new UsageAnalytics(paths.UsageSettingsPath, new UnavailableUsageAnalyticsTransport()),
                new EditStore(paths.EditsDirectory),
                () => new EditStore(paths.EditsDirectory),
                null) { File = photo, Ready = true };
            var masks = new LocalMaskStackSettings([new LocalMaskLayer("sky", components: [new(LocalMaskComponentKind.LinearGradient, id: "linear")])]);
            controller.Settings.LocalMasks = masks;

            bool RendersAfter(Action<Adjustments> change, bool photoStillCurrent)
            {
                controller.BeginEditGesture(false, () => { }, () => OriginalIdentity.Read(photo), null, (_, message, _) => Assert.Fail(message));
                change(controller.Settings);
                var renders = 0;
                Assert.True(controller.CancelEditGesture(null, () => { }, () => { }, () => { },
                    coversMaskChange: () => photoStillCurrent, schedule: () => renders++, enqueueSave: () => { }));
                Assert.Equal(masks, controller.Settings.LocalMasks);
                Assert.Equal(0, controller.Settings[Parameter.Exposure]);
                Assert.True(controller.Settings.SpotHeal.IsDefault);
                return renders == 1;
            }

            static void MoveGradient(Adjustments settings) => settings.LocalMasks = new([new LocalMaskLayer("sky",
                components: [new(LocalMaskComponentKind.LinearGradient, id: "linear", linear: new() { End = new(0.8, 0.8) })])]);
            Assert.False(RendersAfter(MoveGradient, photoStillCurrent: true));
            Assert.True(RendersAfter(MoveGradient, photoStillCurrent: false));
            Assert.True(RendersAfter(settings => settings.Set(Parameter.Exposure, 0.7), photoStillCurrent: true));
            Assert.True(RendersAfter(settings => settings.SpotHeal = new([new SpotHealItem(id: "spot")]), photoStillCurrent: true));
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void PreviewRenderCoordinator_PreservesDisplayImagePassThroughAndHandlesLifecycle()
    {
        using var preview = new PreviewRenderCoordinator();

        Assert.Equal(2000, preview.RenderEdge(proxy: false));
        preview.PreviewLongEdge = 0;
        Assert.Equal(2000, preview.RenderEdge(proxy: true));
        Assert.Equal(0, preview.RenderEdge(proxy: false));

        var resultBitmap = CreateSolidBitmap(200, 100, 50);
        var resultDisplaySource = new DrawingImage();
        resultDisplaySource.Freeze();

        var neutralBitmap = CreateSolidBitmap(100, 100, 100);
        var neutralDisplaySource = new DrawingImage();
        neutralDisplaySource.Freeze();

        var maskBitmap = CreateSolidBitmap(255, 0, 0);
        var sharpenBitmap = CreateSolidBitmap(0, 255, 0);
        var overlayBitmap = CreateSolidBitmap(128, 128, 128);
        var placeholder = CreateSolidBitmap(10, 20, 30);

        preview.OpeningPreview = placeholder;
        preview.Result = new RenderedImage(resultBitmap, null, new uint[768], 0.01, 0.02, 0f, null, Backend: 3)
        {
            DisplayImage = resultDisplaySource,
            PixelWidth = 1920,
            PixelHeight = 1080
        };
        preview.NeutralResult = new RenderedImage(neutralBitmap, maskBitmap, new uint[768], 0, 0, 0f, null, Backend: 3)
        {
            DisplayImage = neutralDisplaySource,
            PixelWidth = 1920,
            PixelHeight = 1080
        };
        preview.ClippingOverlay = (resultBitmap, maskBitmap);

        var normalDisplays = preview.ResolveViewingFrameDisplays(
            hasFile: true,
            isClosing: false,
            isRenderFailed: false,
            isReferenceCurrent: true,
            isOverlayActive: false,
            isHdrEditing: false,
            sharpenRadius: 1.0,
            sharpenMasking: 0.0,
            getHdrPresentationBitmap: frame => frame?.Image,
            ensureInspectionOverlayBitmap: _ => overlayBitmap);

        Assert.Same(resultDisplaySource, normalDisplays.ResultDisplay);
        Assert.Same(neutralDisplaySource, normalDisplays.NeutralDisplay);
        Assert.Same(neutralDisplaySource, normalDisplays.ComparisonDisplay);
        Assert.Same(maskBitmap, normalDisplays.ResultClipping);
        Assert.Same(maskBitmap, normalDisplays.NeutralClipping);
        Assert.Null(preview.OpeningPreview);

        var overlayDisplays = preview.ResolveViewingFrameDisplays(
            hasFile: true,
            isClosing: false,
            isRenderFailed: false,
            isReferenceCurrent: true,
            isOverlayActive: true,
            isHdrEditing: false,
            sharpenRadius: 1.0,
            sharpenMasking: 0.0,
            getHdrPresentationBitmap: frame => frame?.Image,
            ensureInspectionOverlayBitmap: _ => overlayBitmap);

        Assert.Same(overlayBitmap, overlayDisplays.ResultDisplay);

        preview.SharpenMaskPreviewActive = true;
        preview.SharpenMaskOverlay = (resultBitmap, sharpenBitmap, 1.5, 40.0);
        var sharpenDisplays = preview.ResolveViewingFrameDisplays(
            hasFile: true,
            isClosing: false,
            isRenderFailed: false,
            isReferenceCurrent: true,
            isOverlayActive: false,
            isHdrEditing: false,
            sharpenRadius: 1.5,
            sharpenMasking: 40.0,
            getHdrPresentationBitmap: frame => frame?.Image,
            ensureInspectionOverlayBitmap: _ => overlayBitmap);

        Assert.Same(sharpenBitmap, sharpenDisplays.ResultDisplay);
        Assert.Null(sharpenDisplays.ResultClipping);
        Assert.False(sharpenDisplays.NeedSharpenMaskRefresh);

        preview.ResetForNewSource(placeholder);
        Assert.Null(preview.Result);
        Assert.Null(preview.NeutralResult);
        Assert.Same(placeholder, preview.OpeningPreview);
        Assert.Equal(2000, preview.PreviewLongEdge);
        Assert.False(preview.SharpenMaskPreviewActive);

        preview.Dispose();
        preview.Dispose();
        preview.InvalidateHDRFalseColor();
    }

    [Fact]
    [Trait("Category", "Model")]
    public void InspectorToolController_TracksToolModesLooksAndQuickPresetCancellation()
    {
        var root = CreateTempDirectory();
        try
        {
            var presetStore = new AdjustmentPresetStore(Path.Combine(root, "presets"));
            var recentLooksPath = Path.Combine(root, "recent-looks.json");
            var inspector = new InspectorToolController(presetStore, recentLooksPath);

            Assert.Equal(EditorAdjustmentTool.Exposure, inspector.CurrentTool);

            inspector.ApplyToolSelection(EditorAdjustmentTool.ToneCurve);
            Assert.Equal(EditorToolMode.Parameter, inspector.ToolMode);
            Assert.Equal(Parameter.ToneCurve, inspector.SelectedParameter);
            Assert.Equal(EditorAdjustmentTool.ToneCurve, inspector.CurrentTool);

            inspector.ApplyToolSelection(EditorAdjustmentTool.Grain);
            Assert.Equal(EditorToolMode.PhotoEffects, inspector.ToolMode);
            Assert.Equal(PhotoEffectTool.Grain, inspector.SelectedEffect);
            Assert.Equal(EditorAdjustmentTool.Grain, inspector.CurrentTool);

            inspector.EndTransformToolState();
            Assert.Equal(EditorToolMode.Parameter, inspector.ToolMode);
            Assert.Equal(EditorAdjustmentGroup.Light, inspector.ExpandedGroup);

            inspector.QuickPresetsVisible = true;
            inspector.QuickPreset = new QuickPresetState(QuickPresetPhase.Preparing);
            inspector.TransferPreparing = true;
            inspector.EndTransformToolState();
            Assert.Equal(EditorAdjustmentGroup.Looks, inspector.ExpandedGroup);

            var prevGen = inspector.QuickPresetGeneration;
            var prevTransferGen = inspector.TransferGeneration;
            inspector.ResetQuickPresetState();
            Assert.Equal(prevGen + 1, inspector.QuickPresetGeneration);
            Assert.Equal(prevTransferGen + 1, inspector.TransferGeneration);
            Assert.False(inspector.TransferPreparing);
            Assert.Equal(QuickPresetPhase.Idle, inspector.QuickPreset.Phase);

            var fakeLut = Path.Combine(root, "CustomFilm.cube");
            File.WriteAllText(fakeLut, "# test lut");
            inspector.Films.Add(new FilmEntry("中性", null, null));
            inspector.Films.Add(new FilmEntry("Custom Film", fakeLut, null));
            Assert.Equal(2, inspector.VisibleBrowserFilms().Count);

            var settings = new Adjustments();
            Assert.Equal("Custom Film", inspector.LookTitle(settings, fakeLut));
            Assert.Equal("Custom Film", inspector.InspectorLookTitle(settings, fakeLut));
            inspector.RecordRecentLook(null, fakeLut);
            Assert.Contains(fakeLut, inspector.RecentLooks.IDs);

            var hdrNeutral = new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Hdr } };
            Assert.Equal(Loc.Text("中性"), inspector.LookTitle(hdrNeutral, fakeLut));
            Assert.Equal(Loc.Text("中性"), inspector.InspectorLookTitle(hdrNeutral, fakeLut));

            var sha = new string('a', 64);
            var hdrFull = new Adjustments
            {
                HDR = new HDRSettings { Mode = HDRMode.Hdr }.WithLook(new HDRLookSettings(sha, "HDR Silver", 1.0))
            };
            Assert.Equal("HDR Silver", inspector.LookTitle(hdrFull, null));
            Assert.Equal("HDR Silver", inspector.InspectorLookTitle(hdrFull, null));

            var hdrPartial = new Adjustments
            {
                HDR = new HDRSettings { Mode = HDRMode.Hdr }.WithLook(new HDRLookSettings(sha, "HDR Silver", 0.65))
            };
            Assert.Equal("HDR Silver", inspector.LookTitle(hdrPartial, null));
            Assert.Equal("HDR Silver · 65%", inspector.InspectorLookTitle(hdrPartial, null));

            var hdrUnnamed = new Adjustments
            {
                HDR = new HDRSettings { Mode = HDRMode.Hdr }.WithLook(new HDRLookSettings(sha, null, 0.8))
            };
            Assert.Equal("HDR LUT", inspector.LookTitle(hdrUnnamed, null));
            Assert.Equal("HDR LUT · 80%", inspector.InspectorLookTitle(hdrUnnamed, null));
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void CanvasInteractionController_EnforcesProbeMutualExclusionAndEffectiveSourceSize()
    {
        var canvas = new CanvasInteractionController();
        var deactivated = new List<CanvasProbeMode>();
        var heldEnded = 0;
        var inspectionRefreshed = 0;

        canvas.Inspection.PinModeEnabled = true;
        canvas.ActivateCanvasProbe(
            CanvasProbeMode.HslTarget,
            mode => deactivated.Add(mode),
            () => heldEnded++,
            () => inspectionRefreshed++);

        Assert.True(canvas.CanvasProbes.IsHslTarget);
        Assert.False(canvas.Inspection.PinModeEnabled);
        Assert.Equal(1, heldEnded);
        Assert.Equal(1, inspectionRefreshed);
        Assert.Empty(deactivated);

        canvas.ActivateCanvasProbe(
            CanvasProbeMode.WhiteBalance,
            mode => deactivated.Add(mode),
            () => heldEnded++,
            () => inspectionRefreshed++);

        Assert.True(canvas.CanvasProbes.IsWhiteBalance);
        Assert.False(canvas.CanvasProbes.IsHslTarget);
        Assert.Equal([CanvasProbeMode.HslTarget], deactivated);

        Assert.True(canvas.TryHandleCanvasProbeEscape(mode => deactivated.Add(mode)));
        Assert.Equal(CanvasProbeMode.None, canvas.CanvasProbes.ActiveMode);
        Assert.False(canvas.TryHandleCanvasProbeEscape(mode => deactivated.Add(mode)));

        Assert.Null(canvas.EffectiveInspectionSourceSize(null, new Adjustments()));
        canvas.SourceNativeSize = (4000, 3000);
        Assert.Equal((4000, 3000), canvas.EffectiveInspectionSourceSize(null, new Adjustments()));
        canvas.ResetForNewSource();
        Assert.Null(canvas.SourceNativeSize);
        Assert.Null(canvas.EffectiveInspectionSourceSize(null, new Adjustments()));
    }

    [Fact]
    [Trait("Category", "Model")]
    public void WorkspaceLibraryController_PreservesLayoutSelectionAndAiResetState()
    {
        var root = CreateTempDirectory();
        try
        {
            var paths = AppPaths.CreateIsolated(root);
            Directory.CreateDirectory(paths.Root);
            var aiPrefStore = new AIGpuPreferenceStore(paths.AiGpuPreferencesPath);
            var aiDiagStore = new AIDiagnosticStore(paths.AiDiagnosticsDirectory);
            var updates = new DesktopUpdateController(
                new UnavailableUpdateAdapter("configuration"),
                new(),
                new(paths.UpdatesDirectory),
                "0.14.1",
                "0");
            var aiJob = new AIDenoiseJob((_, _, _) => { }, (_, _) => null);
            var pkgManager = new AIModelPackageManager(
                AIModelPackageStore.CreateForAppPaths(paths),
                () => false,
                () => false,
                () => null,
                () => null,
                action => action());

            using var workspace = new WorkspaceLibraryController(
                paths,
                library: null,
                aiJob,
                pkgManager,
                aiPrefStore,
                aiDiagStore,
                new AIGpuPreference(),
                updates);

            workspace.SaveWorkspaceWidth(1440, libraryPane: true, columnWidth: 260);
            workspace.SaveWorkspaceWidth(1440, libraryPane: false, columnWidth: 320);

            workspace.LoadWorkspaceWidths();
            Assert.Equal(260, workspace.WorkspaceLayout.LibraryWidth);
            Assert.Equal(320, workspace.WorkspaceLayout.InspectorWidth);

            workspace.SaveWorkspaceWidth(900, libraryPane: true, columnWidth: 180);
            Assert.Equal(260, workspace.WorkspaceLayout.LibraryWidth);

            workspace.AiManuallyRequested = true;
            workspace.AiNotReadyAttempts = 2;
            Assert.True(workspace.HasPendingAIReset(new EditorResetScope(EditorResetKind.All)));
            workspace.ResetAITask();
            Assert.False(workspace.AiManuallyRequested);
            Assert.Equal(0, workspace.AiNotReadyAttempts);

            Assert.True(workspace.CollectionBusy(closing: false, exporting: true, transferPreparing: false));
            Assert.False(workspace.CollectionBusy(closing: false, exporting: false, transferPreparing: false));
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void MainWindow_PreservesAllXamlEventHandlersAutomationIdsAndTestSeams()
    {
        var sourceDir = FindRawLabWindowsDirectory();
        var xamlPath = Path.Combine(sourceDir, "MainWindow", "MainWindow.xaml");
        Assert.True(File.Exists(xamlPath), "MainWindow.xaml must exist.");

        var doc = XDocument.Load(xamlPath);
        XNamespace xNs = "http://schemas.microsoft.com/winfx/2006/xaml";
        XNamespace winNs = "http://schemas.microsoft.com/winfx/2006/xaml/presentation";

        var namedElements = doc.Descendants().Attributes(xNs + "Name").Select(a => a.Value).ToList();
        Assert.True(namedElements.Count >= 309, $"Expected >= 309 x:Name elements, found {namedElements.Count}");

        var automationIds = doc.Descendants()
            .Where(e => e.Attributes().Any(a =>
                a.Name.LocalName is "AutomationProperties.AutomationId" or "AutomationId"))
            .ToList();
        Assert.True(automationIds.Count >= 85, $"Expected >= 85 AutomationId attributes, found {automationIds.Count}");

        var eventAttributeNames = new HashSet<string>(StringComparer.Ordinal)
        {
            "Expanded", "TreeViewItem.Expanded", "Click", "Checked", "Unchecked", "SelectionChanged", "TextChanged", "SizeChanged",
            "PreviewKeyDown", "PreviewKeyUp", "Drop", "PreviewDragEnter", "PreviewDragOver", "PreviewDrop",
            "Opened", "Loaded", "Unloaded", "PreviewMouseLeftButtonDown", "PreviewMouseRightButtonDown",
            "PreviewMouseLeftButtonUp", "LostMouseCapture", "PreviewMouseDown", "SubmenuOpened",
            "SelectedItemChanged"
        };

        var mainWindowType = typeof(MainWindow);
        var allMethods = mainWindowType
            .GetMethods(BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic)
            .ToLookup(m => m.Name, StringComparer.Ordinal);

        var checkedHandlers = 0;
        foreach (var attr in doc.Descendants().Attributes())
        {
            var localName = attr.Name.LocalName;
            if (!eventAttributeNames.Contains(localName))
                continue;
            checkedHandlers++;
            Assert.True(allMethods.Contains(attr.Value),
                $"XAML event handler '{attr.Value}' (for '{attr.Name}') missing on MainWindow.");
        }
        Assert.True(checkedHandlers >= 170, $"Expected >= 170 XAML event handlers, verified {checkedHandlers}");

        var requiredMembers = new[]
        {
            "Paths", "EditStoreInstance", "BatchJournalInstance", "PresetStoreInstance", "LibraryInstance",
            "LookLibraryInstance", "UsageAnalyticsInstance", "DesktopUpdates", "AiPreferenceStoreInstance",
            "AiPreferenceValue", "AiDiagnosticsInstance", "EngineInstance", "Settings", "CurrentFile",
            "CurrentLut", "CurrentResult", "NeutralResult", "AcceptedReference", "RenderFailed", "ExactReady",
            "EditDirty", "EditRevision", "OpenRevision", "ExportLongEdge", "ExportOutputSharpening",
            "LastExportedPath", "PreviewLongEdge", "RequestedPreviewLongEdge", "PreviewDeferred",
            "Interacting", "ForegroundBusy", "ClosingFlag", "CloseFinished", "UpdateQuitApproved",
            "AutoAdjusting", "TransferPreparing", "AnalyticsDisposed", "ReadingFolder", "BrowsedFolder",
            "OpeningPreview", "PhotoInfoModeValue", "ViewState", "WorkspaceLayoutInstance",
            "RecentLooksInstance", "RecentLooksPath", "WorkspaceWidthsPath", "ExportStagingDirectory",
            "PhotoPreviewCacheDirectory", "TransformDraft", "TransformPreviewReady", "HasHslAcceptedWork",
            "HslAcceptedWorkToken", "HslTarget", "HslHistoryActive", "HslTargetEnabled", "HslTargetNotice",
            "EditGestureInstance", "ToolMode", "SelectedParameter", "SelectedToneParameter", "ExpandedGroup",
            "CurrentToolForTests", "RequestedAIBackendForTests", "ReferenceCurrentForTests",
            "ViewInputBlockedForTests", "TransferSessionForTests", "AdjustmentSessionInstance",
            "GroupButtons", "WorkspaceTools", "AtmosphereToolButtons", "FilmButtons", "RecipeButtons",
            "CurrentEditRecord", "ProcessingMigrationReceiptValue", "HdrFalseColorCache",
            "PreviewResizeTimer", "EditSaveTimer", "EditNoticeTimer", "ThumbnailRefreshTimer",
            "PhotoFolderRefreshTimer", "AboutWindowInstance", "BatchWindowInstance",
            "CollectionWindowInstance", "SoftwareUpdateWindowInstance", "SchedulerBusy",
            "SchedulerHasActive", "SchedulerPending", "SchedulerRevision", "EmbeddedSchedulerBusy",
            "VisibleThumbnails", "HasPendingAllReset", "InspectionState", "Collection",
            "IsolateForTests", "OpenFile", "ExportPhoto", "FormatFallbackToolTip",
            "SetComparisonMode", "TryOpenSystemPhotos", "UpdateDataHealthy",
            "SynchronizeCollection", "PrepareCollectionExport", "PrepareCollectionExportAsync",
            "FreezeCollectionExportAsync", "ResolveCollectionDraft", "ImportLookFiles"
        };

        var members = mainWindowType
            .GetMembers(BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic)
            .Select(m => m.Name)
            .ToHashSet(StringComparer.Ordinal);

        foreach (var member in requiredMembers)
        {
            Assert.True(members.Contains(member), $"Required MainWindow seam/member '{member}' is missing.");
        }

        var assembly = mainWindowType.Assembly;
        foreach (var controllerName in new[]
        {
            "RawLab.Windows.EditorDocumentController",
            "RawLab.Windows.PreviewRenderCoordinator",
            "RawLab.Windows.InspectorToolController",
            "RawLab.Windows.ToolPaletteBuilder",
            "RawLab.Windows.CanvasInteractionController",
            "RawLab.Windows.WorkspaceLibraryController"
        })
        {
            Assert.NotNull(assembly.GetType(controllerName));
        }

        foreach (var (buttonName, ringName, iconKind, automationId) in new[]
        {
            ("LocalMaskToolButton", "LocalMaskToolRing", "LocalMask", "tool.localMasks"),
            ("SpotHealToolButton", "SpotHealToolRing", "SpotHeal", "tool.spotHeal")
        })
        {
            var btn = doc.Descendants().Single(e => (string?)e.Attribute(xNs + "Name") == buttonName);
            Assert.Equal(automationId, (string?)btn.Attributes().Single(a => a.Name.LocalName is "AutomationProperties.AutomationId" or "AutomationId"));
            var grid = btn.Descendants(winNs + "Grid").Single();
            Assert.Equal("18", (string?)grid.Attribute("Width"));
            Assert.Equal("18", (string?)grid.Attribute("Height"));
            Assert.Contains(grid.Elements(), e => e.Name.LocalName == "AdjustmentRing" && (string?)e.Attribute(xNs + "Name") == ringName);
            Assert.Contains(grid.Elements(), e => e.Name.LocalName == "EditorIcon" && (string?)e.Attribute("Kind") == iconKind);
        }

        var lookBtn = doc.Descendants().Single(e => (string?)e.Attribute(xNs + "Name") == "InspectorLookButton");
        Assert.Equal("InspectorLookClicked", (string?)lookBtn.Attribute("Click"));
        Assert.Equal("inspector.activeLook", (string?)lookBtn.Attributes().Single(a => a.Name.LocalName is "AutomationProperties.AutomationId" or "AutomationId"));
        Assert.Contains(lookBtn.Descendants(), e => (string?)e.Attribute(xNs + "Name") == "InspectorLook");

        var dockHeader = doc.Descendants().Single(e => (string?)e.Attribute(xNs + "Name") == "DockHeader");
        var groupsHeaderBar = dockHeader.Elements().Single(e => (string?)e.Attribute(xNs + "Name") == "GroupsHeaderBar");
        Assert.Contains(groupsHeaderBar.Descendants(), e => (string?)e.Attribute(xNs + "Name") == "Groups");
        Assert.Contains(groupsHeaderBar.Descendants(), e => (string?)e.Attribute(xNs + "Name") == "InspectorExpansionModeButton");
        var toolsPanel = doc.Descendants().Single(e => (string?)e.Attribute(xNs + "Name") == "Tools");
        Assert.Contains(toolsPanel.Elements(), e => (string?)e.Attribute(xNs + "Name") == "LocalMaskToolButton");
        Assert.Contains(toolsPanel.Elements(), e => (string?)e.Attribute(xNs + "Name") == "SpotHealToolButton");

        var shapesField = typeof(EditorIcon).GetField("Shapes", BindingFlags.NonPublic | BindingFlags.Static);
        Assert.NotNull(shapesField);
        var shapes = (System.Collections.IDictionary)shapesField!.GetValue(null)!;
        var distinctRequired = new[] { "LocalMask", "SpotHeal", "Halation", "Bloom" };
        static string CanonicalPath(object geom) =>
            PathGeometry.CreateFromGeometry((Geometry)geom).ToString(System.Globalization.CultureInfo.InvariantCulture);
        var requiredGeoms = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var iconName in distinctRequired)
        {
            Assert.True(shapes.Contains(iconName), $"Expected EditorIcon.Shapes to contain '{iconName}'");
            var path = CanonicalPath(shapes[iconName]!);
            Assert.False(string.IsNullOrWhiteSpace(path));
            requiredGeoms[iconName] = path;
        }
        Assert.Equal(distinctRequired.Length, requiredGeoms.Values.Distinct(StringComparer.Ordinal).Count());
        foreach (System.Collections.DictionaryEntry entry in shapes)
        {
            var key = (string)entry.Key;
            if (requiredGeoms.ContainsKey(key)) continue;
            var otherGeom = CanonicalPath(entry.Value!);
            foreach (var (iconName, requiredGeom) in requiredGeoms)
                Assert.NotEqual(requiredGeom, otherGeom);
        }
    }

    [Fact]
    [Trait("Category", "Model")]
    public void EditorDocumentController_LegacyNormalX3fWriteFailureDegradesWithDiagnosticError()
    {
        var root = CreateTempDirectory();
        try
        {
            var paths = AppPaths.CreateIsolated(Path.Combine(root, "x3f-open"));
            Directory.CreateDirectory(paths.Root);
            File.WriteAllText(paths.UsageSettingsPath, "{\"Enabled\":false}");
            var photosDir = Path.Combine(root, "photos");
            Directory.CreateDirectory(photosDir);
            var x3fPath = Path.Combine(photosDir, "legacy.X3F");
            File.WriteAllText(x3fPath, "FOVb-legacy-x3f-write-fail");
            var identity = OriginalIdentity.Read(x3fPath);

            var seedStore = new EditStore(paths.EditsDirectory);
            var isNativeSqlite = seedStore.IsNativeSqliteBacked;
            var broken = new Adjustments
            {
                X3fMode = X3fMode.Normal,
                AIDenoiseEnabled = true,
                Lens = new LensSettings(
                    Distortion: true,
                    Tca: false,
                    AutoCrop: false,
                    Manual: true,
                    ProfileId: "sigma-40",
                    FocalLength: 40,
                    CropFactor: 1.5,
                    Vignetting: true),
            };
            broken.Set(Parameter.Exposure, 0.65);
            seedStore.Save(x3fPath, broken.Capture(), null);

            var failWrites = true;
            var store = new EditStore(paths.EditsDirectory, (path, value) =>
            {
                if (failWrites) throw new IOException("simulated read-only edit store");
                if (!isNativeSqlite) AtomicJson.Write(path, value);
            });
            var analytics = new UsageAnalytics(paths.UsageSettingsPath, new UnavailableUsageAnalyticsTransport());
            using var controller = new EditorDocumentController(
                paths,
                analytics,
                store,
                () => store,
                null);

            controller.File = x3fPath;
            controller.Persistence.AdvanceOpenRevision();
            var (restored, hasSaved) = controller.ApplyRestoredEdits(x3fPath, null, (_, _) => false);

            Assert.True(hasSaved);
            Assert.False(controller.EditDirty);
            Assert.False(controller.Settings.AIDenoiseEnabled);
            Assert.False(controller.Settings.Lens.Enabled);
            Assert.Equal("sigma-40", controller.Settings.Lens.ProfileId);
            Assert.Equal(0.65, controller.Settings[Parameter.Exposure], precision: 6);
            Assert.False(restored.Edit!.Settings.AIDenoiseEnabled);
            Assert.False(restored.Edit.Settings.Lens!.Enabled);
            Assert.True(seedStore.ReadState(x3fPath).Edit!.Settings.AIDenoiseEnabled);

            var snapshot = controller.DiagnosticSession.GetSnapshot();
            Assert.Equal(1, snapshot.RecentErrorCount);
            var report = controller.DiagnosticSession.BuildReportPackage();
            Assert.Contains("editPersistence", report.RecentErrorsJson, StringComparison.Ordinal);
            Assert.Contains("repairLegacyNormalX3fOnOpen", report.RecentErrorsJson, StringComparison.Ordinal);

            var rawUnrepairedOnDisk = seedStore.ReadState(x3fPath);
            var cleanNoop = controller.EvaluateExternalEditsRecord(
                rawUnrepairedOnDisk,
                null,
                (new SavedEdit(identity, controller.Settings.Capture(), null), false, controller.Settings.AsShot));
            Assert.Equal(ExternalReloadAction.None, cleanNoop.Action);
            Assert.False(cleanNoop.BannerState.Visible);
            Assert.False(controller.Settings.AIDenoiseEnabled);
            Assert.False(controller.Settings.Lens.Enabled);

            var dirtyDraft = controller.Settings.Clone();
            dirtyDraft.Set(Parameter.Exposure, 0.9);
            var dirtyNoop = controller.EvaluateExternalEditsRecord(
                rawUnrepairedOnDisk,
                null,
                (new SavedEdit(identity, dirtyDraft.Capture(), null), true, controller.Settings.AsShot));
            Assert.Equal(ExternalReloadAction.None, dirtyNoop.Action);
            Assert.False(dirtyNoop.BannerState.Visible);

            var externalBroken = broken.Clone();
            externalBroken.Set(Parameter.Exposure, 0.25);
            var externalBrokenRecord = new PhotoEditState(identity, new SavedEdit(identity, externalBroken.Capture(), null));
            var adoptedResult = controller.EvaluateExternalEditsRecord(
                externalBrokenRecord,
                null,
                (new SavedEdit(identity, controller.Settings.Capture(), null), false, controller.Settings.AsShot));
            Assert.Equal(ExternalReloadAction.AutoReload, adoptedResult.Action);
            Assert.NotNull(adoptedResult.AdoptedRecord);
            Assert.False(adoptedResult.AdoptedRecord!.Edit!.Settings.AIDenoiseEnabled);
            Assert.False(adoptedResult.AdoptedRecord.Edit.Settings.Lens!.Enabled);
            Assert.Equal(0.25, adoptedResult.AdoptedRecord.Edit.Settings.Restore()[Parameter.Exposure], precision: 6);

            failWrites = false;
            controller.Ready = true;
            controller.Settings.Set(Parameter.Exposure, 1.1);
            controller.MarkEdited(false, () => { }, () => { }, () => { }, () => { }, () => { }, () => { });
            var savedOk = controller.SaveEditsSync(
                clearMigrationReceipt: false,
                stopSaveTimer: () => { },
                getOrReadViewSource: () => identity,
                lookLibrary: null,
                onApplied: _ => { },
                onFailed: _ => { },
                onDeferredReloadReady: () => { },
                setSaveNotice: (_, _, _) => { });
            Assert.True(savedOk);
            var persisted = seedStore.ReadState(x3fPath).Edit!.Settings;
            Assert.False(persisted.AIDenoiseEnabled);
            Assert.False(persisted.Lens!.Enabled);
            Assert.Equal(1.1, persisted.Restore()[Parameter.Exposure], precision: 6);
        }
        finally
        {
            EditStore.ReleaseNativeStoresUnder(root);
            Directory.Delete(root, recursive: true);
        }
    }
}

public sealed class MainWindowCanvasGeometryTests
{
    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "inspection-suite")]
    public void CanvasInteractionController_EffectiveInspectionSourceSizeFallsBackToPixelDimensions()
    {
        var canvas = new CanvasInteractionController();
        var pixels = new byte[16 * 12 * 4];
        var bmp = BitmapSource.Create(16, 12, 96, 96, PixelFormats.Bgra32, null, pixels, 16 * 4);
        bmp.Freeze();
        var rendered = new RenderedImage(bmp, null, new uint[768], 0, 0, 0f, null, Backend: 0)
        {
            PixelWidth = 3200,
            PixelHeight = 2400
        };

        var size = canvas.EffectiveInspectionSourceSize(rendered, new Adjustments());
        Assert.NotNull(size);
        Assert.Equal((3200, 2400), size!.Value);
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editor-shell")]
    public void AdjustmentRing_StandaloneInStackPanelNeverCollapsesToZeroWidthAndStretchesInGrid()
    {
        var standaloneRing = new AdjustmentRing { Compact = true, Progress = 1.0 };
        var stack = new System.Windows.Controls.StackPanel { Orientation = System.Windows.Controls.Orientation.Horizontal };
        stack.Children.Add(standaloneRing);
        stack.Measure(new Size(200, 24));
        stack.Arrange(new Rect(0, 0, 200, 24));
        Assert.Equal(6, standaloneRing.DesiredSize.Width);
        Assert.True(standaloneRing.ActualWidth >= 6);

        var gridRing = new AdjustmentRing { Compact = true, Progress = 1.0 };
        var grid = new System.Windows.Controls.Grid { Width = 18, Height = 18 };
        grid.Children.Add(gridRing);
        grid.Measure(new Size(18, 18));
        grid.Arrange(new Rect(0, 0, 18, 18));
        Assert.Equal(18, gridRing.ActualWidth);
        Assert.Equal(18, gridRing.ActualHeight);
    }
}
