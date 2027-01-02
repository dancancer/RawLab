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
        inspectorController.SetExpansionMode(workspaceController.InspectorPreferenceStore.ReadMode(), isHdrEditing: false);
        AttachAIModelManager(workspaceController.AiModelManager);
        exportStagingDirectory = appPaths.ExportStagingDirectory;

        InitializeUiAndLocalization(appPaths, lookLibraryDirectory);
        WireWindowAndCanvasLifecycle();
    }

    private void InitializeUiAndLocalization(AppPaths appPaths, string? lookLibraryDirectory)
    {
        InitializeComponent();
        var openSettingsCommand = new RoutedUICommand("OpenSettings", "OpenSettings", typeof(MainWindow));
        CommandBindings.Add(new CommandBinding(
            openSettingsCommand,
            (_, _) => OpenSettings(),
            (_, args) => args.CanExecute = CanOpenSettings));
        InputBindings.Add(new KeyBinding(openSettingsCommand, Key.OemComma, ModifierKeys.Control));
        CaptureInspectorElementHomes();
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
        InitializeAgentSubsystem(appPaths);
        if (Application.Current != null) EditorAppearance.Apply(Application.Current.Resources);

        Loc.Changed += RefreshLanguage;
        Closed += (_, _) =>
        {
            Loc.Changed -= RefreshLanguage;
            CancelPendingCloudOpen();
            documentController.StopActiveStoreMaintenance();
            documentController.EditStore?.Dispose();
            ShutdownAgentSubsystem();
            InvalidateMaskOverlayCache();
            DisposeLookPreviews();
            ClearScopesCache();
        };
    }

    private void RefreshLanguage()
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
        foreach (var (_, editor) in secondaryPhotoEffectsSurfaces.Values) editor.RefreshLanguage();
        RefreshControls();
        RefreshPhotoInfo();
        RefreshExportSizeMenu();
        RefreshCopyLabels();
        RefreshRenderLabels();
        RefreshSaveNotice();
        RefreshStoreRecoveryBanner();
        RefreshInspection();
        ScopesPanelHost?.RefreshLocalization();
        RefreshAgentUiState();
        if (localizedStatus != null)
        {
            var statusText = localizedStatus();
            Status.Text = statusText;
            Status.ToolTip = statusText;
        }
        RefreshWorkspaceBrowserLayout();
        foreach (var entry in galleries.SelectMany(gallery => gallery.Photos).Distinct()) entry.RefreshPhotoStatus();
    }

    private void WireWindowAndCanvasLifecycle()
    {
        foreach (var navigation in new UIElement[] { Groups, Tools, OpenPhoto, AdjustToggleButton, MainMenu })
            navigation.AddHandler(PreviewMouseDownEvent, new MouseButtonEventHandler(ParameterNavigationPressed), true);
        PreviewKeyDown += (_, e) =>
        {
            if (CurveEditor.HandleWindowDragModifierKey(e, isDown: true) ||
                MaskEditor.HandleWindowDragModifierKey(e, isDown: true))
                return;
            if (e.Key == Key.System && e.SystemKey is Key.F or Key.F4) CancelParameterInputs();
        };
        PreviewKeyUp += (_, e) =>
        {
            _ = CurveEditor.HandleWindowDragModifierKey(e, isDown: false) ||
                MaskEditor.HandleWindowDragModifierKey(e, isDown: false);
        };

        InitializeWorkspace();
        thumbnailRefresh.Tick += (_, _) => { thumbnailRefresh.Stop(); RefreshVisibleThumbnails(); };
        EditorArea.SizeChanged += (_, _) => InfoOverlay.MaxWidth = Math.Max(80, Math.Min(380, EditorArea.ActualWidth - 32));
        NeutralCanvas.Viewport = ResultCanvas.Viewport = viewport;
        ResultCanvas.PreviewSizeChanged += UpdatePreviewSize;
        ResultCanvas.HoldStarted += BeginHoldingBefore;
        ResultCanvas.HoldEnded += EndHoldingBefore;
        ResultCanvas.SpacePanDragged += NoteSpacePanDragged;
        ResultCanvas.ContextMenuOpening += ResultCanvasContextMenuOpening;
        NeutralCanvas.SpacePanDragged += NoteSpacePanDragged;
        NeutralCanvas.ContextMenuOpening += ResultCanvasContextMenuOpening;
        NeutralCanvas.ImageBoundsChanged += RefreshPhotoLabels;
        ResultCanvas.ImageBoundsChanged += () =>
        {
            RefreshPhotoLabels();
            if (documentController.Settings.IsHDREditing) RefreshHDRPresentation();
        };
        PreviewKeyUp += ViewKeyReleased;
        Activated += (_, _) => { SyncBeforeKeyState(); SyncSpaceKeyState(); OnLookWindowActivationChanged(true); };
        AddHandler(Keyboard.GotKeyboardFocusEvent, new KeyboardFocusChangedEventHandler((_, _) => { SyncBeforeKeyState(); SyncSpaceKeyState(); }), true);
        Deactivated += (_, _) =>
        {
            OnLookWindowActivationChanged(false);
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
                MaskEditor.CancelInputs();
            }
        };
        MainMenu.AddHandler(MenuItem.SubmenuOpenedEvent, new RoutedEventHandler((_, _) => CancelViewingInput()));
        CompareButton.ContextMenuOpening += (_, _) => CancelViewingInput();
        ToolsScroller.ScrollChanged += (_, _) => OnLookViewportChanged();
        ToolsScroller.SizeChanged += (_, _) => OnLookViewportChanged();
        FilmStrip.SizeChanged += (_, _) => OnLookViewportChanged();
        RecipeStrip.SizeChanged += (_, _) => OnLookViewportChanged();
        StateChanged += (_, _) =>
        {
            if (WindowState == WindowState.Minimized) { CancelAutoAdjust(); ExitMaskLayerIsolation(reschedule: true); }
            OnLookWindowActivationChanged(WindowState != WindowState.Minimized);
        };
        viewport.ResolutionChanged += () => { if (!documentController.Syncing) UpdatePreviewSize(viewport.ActualPixels ? 0 : ResultCanvas.PreviewLongEdge); };
        previewResize.Tick += (_, _) => CommitPreviewSize();
        renderIndicatorDelay.Tick += (_, _) => RenderIndicatorDelayElapsed();

        LoadRecentLooks();
        RefreshLookCategories();
        BuildTools();
        BuildFilms();
        BuildMasterRecipes();
        BuildResetMenu();
        WireSubEditors();

        SetPhotoMargin(workspaceController.InspectorPreferenceStore.ReadPhotoMargins(), persist: false);
        InitializeLiveLookPreviews();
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
        WireToneAndEffectSubEditors();
        WireColorSubEditors();
        InitializeHslTarget();
        InitializeInspection();
        InitializeScopes();
        InitializeWbProbe();
        InitializePointColorProbe();
        InitializeLocalTools();
        WireCaptureSharpeningPanel();
        WireGeometryAndLookRows();
    }

    private void WireToneAndEffectSubEditors()
    {
        CurveEditor.Changed += (curve, legacyPercent, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            PromoteActiveToolForEdit(EditorAdjustmentTool.ToneCurve);
            documentController.Settings.Set(
                Parameter.ToneCurve,
                ParameterSpec.All[(int)Parameter.ToneCurve].ToCanonical(legacyPercent));
            documentController.Settings.EditingCurve = curve;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        DenoiseEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            PromoteActiveToolForEdit(EditorAdjustmentTool.Denoise);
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
            PromoteActiveToolForEdit(EditorAdjustmentTool.Denoise);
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
        PhotoEffectsEditor.Changed += (value, dragging) =>
            ApplyPhotoEffectsEdit(
                value,
                dragging,
                inspectorController.IsMultiExpandActive
                    ? EditorAdjustmentTool.Vignette
                    : inspectorController.SelectedEffect.ToAdjustmentTool());
        PhotoEffectsEditor.FilmOpticsChanged += (value, dragging) =>
            ApplyFilmOpticsEdit(
                value,
                dragging,
                inspectorController.IsMultiExpandActive
                    ? EditorAdjustmentTool.Vignette
                    : inspectorController.SelectedEffect.ToAdjustmentTool());
        DenoiseEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Denoise));
        PhotoEffectsEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool,
            Tool: inspectorController.IsMultiExpandActive ? EditorAdjustmentTool.Vignette : inspectorController.CurrentTool));
    }

    private void WireColorSubEditors()
    {
        WhiteBalanceEditor.Changed += (parameter, value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            PromoteActiveToolForEdit(EditorAdjustmentTool.WhiteBalance);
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
        GradingEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            PromoteActiveToolForEdit(EditorAdjustmentTool.ColorGrading);
            documentController.Settings.EditingGrading = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        HslEditor.ResetRequested += RequestReset;
        HslEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            PromoteActiveToolForEdit(EditorAdjustmentTool.Hsl);
            documentController.Settings.EditingHsl = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        PointColorEditor.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active) return;
            PromoteActiveToolForEdit(EditorAdjustmentTool.PointColor);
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
            PromoteActiveToolForEdit(EditorAdjustmentTool.SelectiveColor);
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
            PromoteActiveToolForEdit(EditorAdjustmentTool.BwMixer);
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
            PromoteActiveToolForEdit(EditorAdjustmentTool.CameraCalibration);
            documentController.Settings.Calibration = value;
            documentController.Interacting = dragging;
            RefreshControls();
            MarkEdited();
            Schedule();
        };
        CalibrationEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.CameraCalibration));
    }

    private void WireGeometryAndLookRows()
    {
        GeometryEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Geometry));
        LensEditor.ResetRequested += () => RequestReset(new(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Lens));
        LensEditor.Changed += UpdateLensDraft;
        GeometryEditor.Changed += UpdateGeometryDraft;
        GeometryEditor.OverlayChanged += RefreshCropDraft;
        ResultCanvas.CropChanged += UpdateGeometryDraft;
        ResultCanvas.PrepareCropInteraction = GeometryEditor.CommitInputs;
        OrdinaryParameter.Changed += (value, dragging) =>
            ApplyScalarToolValue(inspectorController.CurrentTool, value, dragging);
        SharpenRadiusRow.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active || documentController.Settings.IsHDREditing) return;
            PromoteActiveToolForEdit(EditorAdjustmentTool.Sharpening);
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
            PromoteActiveToolForEdit(EditorAdjustmentTool.Sharpening);
            documentController.Interacting = dragging;
            documentController.Settings.ApplySharpenV2Edit(detail: value);
            MarkEdited();
            RefreshControls();
            Schedule();
        };
        SharpenMaskingRow.Changed += (value, dragging) =>
        {
            if (!documentController.Ready || documentController.Syncing || documentController.Exporting || canvasController.Transform.Active || documentController.Settings.IsHDREditing) return;
            PromoteActiveToolForEdit(EditorAdjustmentTool.Sharpening);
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
            PromoteActiveToolForEdit(EditorAdjustmentTool.Strength);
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
            PromoteActiveToolForEdit(EditorAdjustmentTool.Strength);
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
        PromoteActiveToolForEdit(EditorAdjustmentTool.Sharpening);
        documentController.Settings.ApplySharpenV2Edit(luminanceV2: SharpenLuminanceV2Check.IsChecked == true);
        MarkEdited();
        RefreshControls();
        Schedule();
    }

    private void SharpenMaskPreviewDown(object sender, MouseButtonEventArgs e) => SetSharpenMaskPreview(true);
    private void SharpenMaskPreviewUp(object sender, MouseButtonEventArgs e) => SetSharpenMaskPreview(false);
    private void SharpenMaskPreviewLost(object sender, MouseEventArgs e) => SetSharpenMaskPreview(false);
}
