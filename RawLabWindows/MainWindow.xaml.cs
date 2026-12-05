using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Threading;

namespace RawLab.Windows;

public partial class MainWindow : Window
{
    internal Slider ValueSlider => OrdinaryParameter.Slider;
    internal TextBox ValueText => OrdinaryParameter.Number;
    private Button ResetParameterButton => OrdinaryParameter.ResetButton;

    private readonly EditorDocumentController documentController;
    private readonly PreviewRenderCoordinator previewController;
    private readonly InspectorToolController inspectorController;
    private readonly ToolPaletteBuilder toolPaletteBuilder;
    private readonly CanvasInteractionController canvasController;
    private readonly WorkspaceLibraryController workspaceController;

    private readonly Viewport viewport = new();
    private Func<string>? localizedStatus;
    private readonly DispatcherTimer thumbnailRefresh = new() { Interval = TimeSpan.FromMilliseconds(80) };
    private readonly DispatcherTimer previewResize = new() { Interval = TimeSpan.FromMilliseconds(200) };

    public MainWindow() : this(AppPaths.Default) { }
    public MainWindow(UsageAnalytics usageAnalytics) : this(AppPaths.Default, usageAnalytics) { }
    internal MainWindow(string lookLibraryDirectory) : this(AppPaths.Default, new UsageAnalytics(), lookLibraryDirectory) { }
    internal MainWindow(UsageAnalytics usageAnalytics, string? lookLibraryDirectory, AIDenoiseJob? aiJob = null, DesktopUpdateController? desktopUpdates = null)
        : this(AppPaths.Default, usageAnalytics, lookLibraryDirectory, aiJob, desktopUpdates) { }

    internal MainWindow(
        AppPaths appPaths,
        UsageAnalytics? usageAnalytics = null,
        string? lookLibraryDirectory = null,
        AIDenoiseJob? aiJob = null,
        DesktopUpdateController? desktopUpdates = null,
        EditStore? editStore = null,
        BatchJournal? batchJournal = null,
        AdjustmentPresetStore? presetStore = null,
        Library? library = null,
        AIGpuPreferenceStore? aiPreferenceStore = null,
        AIDiagnosticStore? aiDiagnostics = null)
    {
        var resolvedUsage = usageAnalytics ?? new UsageAnalytics(appPaths.UsageSettingsPath);
        var resolvedAiPrefStore = aiPreferenceStore ?? new AIGpuPreferenceStore(appPaths.AiGpuPreferencesPath);
        var resolvedAiDiag = aiDiagnostics ?? new AIDiagnosticStore(appPaths.AiDiagnosticsDirectory);
        var resolvedDiagnostics = new DiagnosticSessionStore(appPaths.DiagnosticsDirectory);
        resolvedDiagnostics.ResumeOnLaunch();
        var resolvedUpdates = desktopUpdates ?? new DesktopUpdateController(
            new UnavailableUpdateAdapter("configuration"),
            new(),
            new(appPaths.UpdatesDirectory),
            typeof(App).Assembly.GetName().Version?.ToString(3) ?? "unknown",
            "");

        documentController = new EditorDocumentController(
            appPaths,
            resolvedUsage,
            editStore,
            () => new EditStore(this.documentController!.Paths.EditsDirectory),
            action => Dispatcher.BeginInvoke(action),
            batchJournal,
            resolvedDiagnostics)
        {
            LastExportedPath = null
        };
        documentController.Persistence.DeferredExternalCheckReady += FlushDeferredExternalEditsCheckIfNeeded;
        AnalogBridge.RestorePersistedLicenseIfNeeded(appPaths.AnalogLicensePath);

        previewController = new PreviewRenderCoordinator
        {
            ReadEmbeddedPreviewHook = path => RenderEngine.ReadEmbeddedPreview(path, appPaths: documentController.Paths)
        };

        inspectorController = new InspectorToolController(
            presetStore ?? new AdjustmentPresetStore(appPaths.PresetsDirectory),
            appPaths.RecentLooksPath);
        toolPaletteBuilder = new ToolPaletteBuilder();
        canvasController = new CanvasInteractionController();

        AIModelPackageManager? createdManager = null;
        var resolvedAiJob = aiJob ?? new AIDenoiseJob(
            (identity, snapshot, progress) =>
            {
                using var worker = CreateRenderEngine(gpuMode: 0, aiBackend: identity.Backend, aiDeviceID: identity.DeviceID);
                worker.PrepareAI(identity.Source.Path, snapshot, progress);
            },
            (error, identity) => workspaceController!.AiDiagnostics.Capture(
                error,
                new("prepare", identity.DeviceID, identity.Backend, identity.Source.Path,
                    Devices: RenderEngine.GetAIDevices().JSON, ModelDirectory: ResolveAIModelDirectory())));

        createdManager = CreateAIModelManagerCore(appPaths);
        workspaceController = new WorkspaceLibraryController(
            appPaths,
            library,
            resolvedAiJob,
            createdManager,
            resolvedAiPrefStore,
            resolvedAiDiag,
            resolvedAiPrefStore.Read(),
            resolvedUpdates);
        AttachAIModelManager(workspaceController.AiModelManager);
        exportStagingDirectory = appPaths.ExportStagingDirectory;

        InitializeComponent();
        InitializeAI();
        inspectorController.LoadLooks(lookLibraryDirectory, appPaths);

        AutomationProperties.SetAutomationId(this, "MainWindow");
        foreach (var control in new FrameworkElement[]
        {
            OpenPhoto, CompareButton, CompareModeButton, CompareOff, CompareSide, CompareSwipe,
            MenuCompareOff, MenuCompareSide, MenuCompareSwipe, NeutralCanvas, ResultCanvas, ExportButton, ExportPng, SaveState, Status, Files
        })
            AutomationProperties.SetAutomationId(control, control.Name);
        AutomationProperties.SetAutomationId(ValueSlider, "ParameterValueSlider");
        AutomationProperties.SetAutomationId(ValueText, "ParameterValueText");

        InitializeHDRPresentation();
        if (Application.Current != null) EditorAppearance.Apply(Application.Current.Resources);

        void RefreshLanguage()
        {
            RecipeStrip.Children.Clear();
            toolPaletteBuilder.RecipeButtons.Clear();
            RefreshLookCategories();
            BuildTools();
            BuildFilms();
            BuildMasterRecipes();
            BuildResetMenu();
            HslEditor.RefreshLanguage();
            GradingEditor.RefreshLanguage();
            PointColorEditor.RefreshLanguage();
            SelectiveColorEditor.RefreshLanguage();
            BwMixerEditor.RefreshLanguage();
            CalibrationEditor.RefreshLanguage();
            CurveEditor.RefreshLanguage();
            GeometryEditor.RefreshLanguage();
            PhotoEffectsEditor.RefreshLanguage();
            AnalogDarkroomEditor.RefreshLanguage();
            RefreshControls();
            RefreshPhotoInfo();
            RefreshExportSizeMenu();
            RefreshCopyLabels();
            RefreshRenderLabels();
            RefreshSaveNotice();
            RefreshInspection();
            if (localizedStatus != null)
            {
                var statusText = localizedStatus();
                Status.Text = statusText;
                Status.ToolTip = statusText;
            }
            RefreshWorkspaceBrowserLayout();
            foreach (var entry in galleries.SelectMany(gallery => gallery.Photos).Distinct()) entry.RefreshPhotoStatus();
        }

        Loc.Changed += RefreshLanguage;
        Closed += (_, _) => Loc.Changed -= RefreshLanguage;

        foreach (var navigation in new UIElement[] { Groups, Tools, OpenPhoto, AdjustToggleButton, MainMenu })
            navigation.AddHandler(PreviewMouseDownEvent, new MouseButtonEventHandler(ParameterNavigationPressed), true);
        PreviewKeyDown += (_, e) => { if (e.Key == Key.System && e.SystemKey is Key.F or Key.F4) CancelParameterInputs(); };

        InitializeWorkspace();
        thumbnailRefresh.Tick += (_, _) => { thumbnailRefresh.Stop(); RefreshVisibleThumbnails(); };
        EditorArea.SizeChanged += (_, _) => InfoOverlay.MaxWidth = Math.Max(80, Math.Min(380, EditorArea.ActualWidth - 32));
        NeutralCanvas.Viewport = ResultCanvas.Viewport = viewport;
        ResultCanvas.PreviewSizeChanged += UpdatePreviewSize;
        ResultCanvas.HoldStarted += BeginHoldingBefore;
        ResultCanvas.HoldEnded += EndHoldingBefore;
        NeutralCanvas.ImageBoundsChanged += RefreshPhotoLabels;
        ResultCanvas.ImageBoundsChanged += () =>
        {
            RefreshPhotoLabels();
            if (documentController.Settings.IsHDREditing) RefreshHDRPresentation();
        };
        PreviewKeyUp += ViewKeyReleased;
        Activated += (_, _) => SyncBeforeKeyState();
        AddHandler(Keyboard.GotKeyboardFocusEvent, new KeyboardFocusChangedEventHandler((_, _) => SyncBeforeKeyState()), true);
        Deactivated += (_, _) =>
        {
            if (!workspaceController.PreservingUpdateNavigation)
            {
                CancelViewingInput();
                CancelCanvasProbeInputs();
                GradingEditor.CancelInputs();
                PointColorEditor.CancelInputs();
                SelectiveColorEditor.CancelInputs();
                BwMixerEditor.CancelInputs();
                CalibrationEditor.CancelInputs();
                CurveEditor.CancelInputs();
            }
        };
        MainMenu.AddHandler(MenuItem.SubmenuOpenedEvent, new RoutedEventHandler((_, _) => CancelViewingInput()));
        CompareButton.ContextMenuOpening += (_, _) => CancelViewingInput();
        viewport.ResolutionChanged += () => { if (!documentController.Syncing) UpdatePreviewSize(viewport.ActualPixels ? 0 : ResultCanvas.PreviewLongEdge); };
        previewResize.Tick += (_, _) => CommitPreviewSize();

        LoadRecentLooks();
        RefreshLookCategories();
        BuildTools();
        BuildFilms();
        BuildMasterRecipes();
        BuildResetMenu();
        WireSubEditors();

        SetPhotoMargin(true);
        documentController.Ready = true;
        RefreshControls();
        RefreshRenderLabels();
        RefreshCopyLabels();
        InitializeEditWorkflow();
        InitializeSoftwareUpdates();
        Closing += WindowClosing;
        Loaded += async (_, _) =>
        {
            if (!documentController.StartupReported)
            {
                documentController.StartupReported = true;
                documentController.UsageAnalytics.BeginSession();
            }
            if (inspectorController.LookLibraryLoadError is { } loadError)
                SetStatus(() => loadError is LookLibraryException ? loadError.Message : Loc.Text("本地记录损坏。"), true);
            await workspaceController.DesktopUpdates.PerformStartupCheckAsync();
        };
    }

    private void WireSubEditors()
    {
        DenoiseEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.Denoise = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        DenoiseEditor.HDRChanged += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active ||
                documentController.Settings.HDR is not { Mode: HDRMode.Hdr } hdr) return;
            documentController.Settings.HDR = hdr.WithDetail(hdr.DetailSettings with { Denoise = value });
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        AnalogDarkroomEditor.Changed += (diffJson, filmJson, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active ||
                documentController.Settings.IsHDREditing) return;
            documentController.Settings.OpticalDiffusionJson = diffJson;
            documentController.Settings.FilmEmulsionJson = filmJson;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        AnalogDarkroomEditor.LicenseDialogRequested += ShowAnalogLicenseDialog;
        PhotoEffectsEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.EditingEffects = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        PhotoEffectsEditor.FilmOpticsChanged += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active ||
                documentController.Settings.IsHDREditing) return;
            documentController.Settings.FilmOptics = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        WhiteBalanceEditor.Changed += (parameter, value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            if (documentController.File != null && PhotoInput.IsRaster(documentController.File) && !documentController.Settings.IsHDREditing)
                documentController.Settings.SetRasterWhiteBalance(parameter, value);
            else
                documentController.Settings.Set(parameter, value);
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        WhiteBalanceEditor.ResetRequested += () =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.WhiteBalance));
        };
        GradingEditor.ResetRequested += RequestReset;
        CurveEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.EditingCurve = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        CurveEditor.LegacyChanged += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.Set(Parameter.ToneCurve, ParameterSpec.All[(int)Parameter.ToneCurve].ToCanonical(value));
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        GradingEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.EditingGrading = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        InitializeHslTarget();
        InitializeInspection();
        InitializeWbProbe();
        InitializePointColorProbe();
        HslEditor.ResetRequested += RequestReset;
        PointColorEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.PointColor = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        PointColorEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.PointColor));
        SelectiveColorEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.SelectiveColor = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        SelectiveColorEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.SelectiveColor));
        BwMixerEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.BwMixer = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        BwMixerEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.BwMixer));
        CalibrationEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.Calibration = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        CalibrationEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.CameraCalibration));
        PhotoEffectsEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: inspectorController.CurrentTool));
        HslEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Settings.EditingHsl = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        DenoiseEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Denoise));
        GeometryEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Geometry));
        LensEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Lens));
        LensEditor.Changed += UpdateLensDraft;
        GeometryEditor.Changed += UpdateGeometryDraft;
        GeometryEditor.OverlayChanged += RefreshCropDraft;
        ResultCanvas.CropChanged += UpdateGeometryDraft;
        ResultCanvas.PrepareCropInteraction = GeometryEditor.CommitInputs;

        OrdinaryParameter.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Interacting = dragging;
            if (inspectorController.SelectedHdrRenditionParameter is { } rendition)
                documentController.Settings.SetHDRRendition(rendition, value);
            else if (inspectorController.SelectedAtmosphereParameter is { } atmosphere)
                documentController.Settings.SetAtmosphere(atmosphere, value);
            else if (inspectorController.SelectedToneParameter is { } tone)
                documentController.Settings.SetTone(tone, value);
            else if (inspectorController.SelectedParameter == Parameter.Sharpening && !documentController.Settings.IsHDREditing)
                documentController.Settings.ApplySharpenV2Edit(amount: ParameterSpec.All[(int)Parameter.Sharpening].ToCanonical(value));
            else
                documentController.Settings.Set(inspectorController.SelectedParameter, ParameterSpec.All[(int)inspectorController.SelectedParameter].ToCanonical(value));
            MarkEdited();
            RefreshControls();
            Schedule();
        };
        SharpenRadiusRow.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active || documentController.Settings.IsHDREditing) return;
            documentController.Interacting = dragging;
            documentController.Settings.ApplySharpenV2Edit(radius: value);
            MarkEdited();
            RefreshControls();
            if (previewController.SharpenMaskPreviewActive) RefreshSharpenMaskPreview();
            Schedule();
        };
        SharpenDetailRow.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active || documentController.Settings.IsHDREditing) return;
            documentController.Interacting = dragging;
            documentController.Settings.ApplySharpenV2Edit(detail: value);
            MarkEdited();
            RefreshControls();
            Schedule();
        };
        SharpenMaskingRow.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active || documentController.Settings.IsHDREditing) return;
            documentController.Interacting = dragging;
            documentController.Settings.ApplySharpenV2Edit(masking: value);
            MarkEdited();
            RefreshControls();
            if (previewController.SharpenMaskPreviewActive) RefreshSharpenMaskPreview();
            Schedule();
        };
        SharpenMaskingRow.AltDraggingChanged += active => SetSharpenMaskPreview(active);
        SharpenRadiusRow.InvalidInput += () => SetStatus(() => Loc.Text("请输入有效数字"), true);
        SharpenDetailRow.InvalidInput += () => SetStatus(() => Loc.Text("请输入有效数字"), true);
        SharpenMaskingRow.InvalidInput += () => SetStatus(() => Loc.Text("请输入有效数字"), true);
        LookStrengthRow.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            documentController.Interacting = dragging;
            documentController.Settings.Set(Parameter.Strength, ParameterSpec.All[(int)Parameter.Strength].ToCanonical(value));
            MarkEdited();
            RefreshControls();
            Schedule();
        };
        LookStrengthRow.InvalidInput += () => SetStatus(() => Loc.Text("请输入有效数字"), true);
        HdrLookStrengthRow.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active ||
                documentController.Settings.HDR is not { Mode: HDRMode.Hdr } hdr || hdr.LookSettings.Sha256 == null) return;
            documentController.Interacting = dragging;
            documentController.Settings.HDR = hdr.WithLook(hdr.LookSettings with { Strength = value / 100 });
            MarkEdited();
            RefreshControls();
            Schedule();
        };
        HdrLookStrengthRow.InvalidInput += () => SetStatus(() => Loc.Text("请输入有效数字"), true);
        OrdinaryParameter.InvalidInput += () => SetStatus(() => Loc.Text("请输入有效数字"), true);
    }

    private void SharpenLuminanceV2Changed(object sender, RoutedEventArgs e)
    {
        if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active || documentController.Settings.IsHDREditing) return;
        documentController.Settings.ApplySharpenV2Edit(luminanceV2: SharpenLuminanceV2Check.IsChecked == true);
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private void SharpenMaskPreviewDown(object sender, MouseButtonEventArgs e) => SetSharpenMaskPreview(true);
    private void SharpenMaskPreviewUp(object sender, MouseButtonEventArgs e) => SetSharpenMaskPreview(false);
    private void SharpenMaskPreviewLost(object sender, MouseEventArgs e) => SetSharpenMaskPreview(false);
}
