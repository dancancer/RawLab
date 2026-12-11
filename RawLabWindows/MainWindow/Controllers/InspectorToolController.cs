using System.Diagnostics;
using System.IO;
using System.Text.Json;

namespace RawLab.Windows;

internal sealed record FilmEntry(
    string Name,
    string? Path,
    string? Artwork,
    FilmGroup Group = FilmGroup.Other,
    bool AppearanceUnverified = false,
    int CompatibilityMode = 0);

internal sealed record PendingAllReset(
    string File,
    long OpenRevision,
    EditorAdjustmentTool Tool,
    EditorAdjustmentGroup? Group);

internal sealed class InspectorToolController
{
    internal sealed record TransferHost(
        Func<string?> GetFile,
        Func<string?> GetLut,
        Func<Adjustments> GetSettings,
        Func<long> GetOpenRevision,
        Func<long> GetEditRevision,
        Func<PhotoEditState?> GetCurrentEditRecord,
        Func<EditStore?> GetEditStore,
        Func<AdjustmentTransferSession> GetTransferSession,
        Func<AppPaths> GetAppPaths,
        Func<HDRSourceInfo?> GetHdrSource,
        Func<bool> IsClosing,
        Func<bool> IsExporting,
        Func<bool> IsEditDirty,
        Func<bool> IsTransformActive,
        Func<bool> HasEditGesture,
        Func<bool> IsAiRunning,
        Func<bool> IsLookAvailable,
        Func<int, RenderEngine> CreateRenderEngine,
        Func<SavedEdit> CaptureVerifiedAdjustmentSource,
        Func<PhotoEditState, bool> TryAdoptSavedEdit,
        Func<string, bool> HistoryTargetIsCurrent,
        Action<PreparedAdjustmentTransfer, IReadOnlyList<AdjustmentOutcome>?, AdjustmentTransferNoticeOrigin, bool> ShowTransferNotices,
        Action<Func<string>?> BeginTransferPrepare,
        Action ClearQuickPresetNotices,
        Action RefreshQuickPresets,
        Action RefreshControls,
        Action CancelQuickPreset);

    private readonly List<FilmEntry> films = [];
    private readonly InspectorModificationCache inspectorModificationCache = new();
    private readonly InspectorExpansionState expansion = new();

    private EditorToolMode toolMode = EditorToolMode.Parameter;
    private Parameter selectedParameter = Parameter.Exposure;
    private ToneControlParameter? selectedToneParameter;
    private AtmosphereParameter? selectedAtmosphereParameter;
    private HDRRenditionParameter? selectedHdrRenditionParameter;
    private PhotoEffectTool selectedEffect = PhotoEffectTool.Vignette;
    private EditorAdjustmentGroup? expandedGroup = EditorAdjustmentGroup.Light;
    private EditorAdjustmentGroup? scrolledGroup;
    private (string?, long)? parameterRowSourceIdentity;
    private string? lastNavigationLanguage;

    private bool resetMenuInitialized, resetContinuationQueued, resolvingAllReset;
    private PendingAllReset? pendingAllReset;

    private LookLibrary? lookLibrary;
    private Exception? lookLibraryLoadError;
    private LookBrowserCategory lookCategory;
    private string lookQuery = "";
    private RecentLooks recentLooks = new();
    private string recentLooksPath = "";
    private bool updatingLookCategories;

    private bool quickPresetsVisible;
    private QuickPresetState quickPreset = new();
    private bool localGroupExpanded;
    private EditorToolMode lastActiveLocalToolMode = EditorToolMode.LocalMasks;
    private long quickPresetGeneration;
    private IReadOnlyList<AdjustmentPreset> quickPresetLibrary = [];
    private string? quickPresetLibraryError;

    private AdjustmentPresetStore presetStore;
    private bool transferPreparing;
    private int transferGeneration;
    private AdjustmentTransferNoticeBannerState transferNoticeBanner = AdjustmentTransferNoticeBannerState.Empty;

    internal InspectorToolController(AdjustmentPresetStore presetStore, string recentLooksPath)
    {
        this.presetStore = presetStore ?? throw new ArgumentNullException(nameof(presetStore));
        this.recentLooksPath = recentLooksPath ?? "";
    }

    internal List<FilmEntry> Films => films;
    internal InspectorModificationCache ModificationCache => inspectorModificationCache;
    internal InspectorExpansionState Expansion => expansion;
    internal InspectorExpansionMode ExpansionMode => expansion.Mode;
    internal bool LocalGroupExpanded { get => localGroupExpanded; set => localGroupExpanded = value; }
    internal EditorToolMode LastActiveLocalToolMode { get => lastActiveLocalToolMode; set => lastActiveLocalToolMode = value; }
    internal bool IsLocalCategoryActive => localGroupExpanded || toolMode is EditorToolMode.LocalMasks or EditorToolMode.SpotHeal;
    internal bool IsModalMode => quickPresetsVisible || IsLocalCategoryActive ||
        toolMode is EditorToolMode.Geometry or EditorToolMode.Lens;
    internal bool IsMultiExpandActive => InspectorExpansionRules.AllowsToolCoExpansion(expansion.Mode) && !IsModalMode;

    internal EditorToolMode ToolMode { get => toolMode; set => toolMode = value; }
    internal Parameter SelectedParameter { get => selectedParameter; set => selectedParameter = value; }
    internal ToneControlParameter? SelectedToneParameter { get => selectedToneParameter; set => selectedToneParameter = value; }
    internal AtmosphereParameter? SelectedAtmosphereParameter { get => selectedAtmosphereParameter; set => selectedAtmosphereParameter = value; }
    internal HDRRenditionParameter? SelectedHdrRenditionParameter { get => selectedHdrRenditionParameter; set => selectedHdrRenditionParameter = value; }
    internal PhotoEffectTool SelectedEffect { get => selectedEffect; set => selectedEffect = value; }
    internal EditorAdjustmentGroup? ExpandedGroup { get => expandedGroup; set => expandedGroup = value; }
    internal EditorAdjustmentGroup? ScrolledGroup { get => scrolledGroup; set => scrolledGroup = value; }
    internal (string?, long)? ParameterRowSourceIdentity { get => parameterRowSourceIdentity; set => parameterRowSourceIdentity = value; }
    internal string? LastNavigationLanguage { get => lastNavigationLanguage; set => lastNavigationLanguage = value; }

    internal bool ResetMenuInitialized { get => resetMenuInitialized; set => resetMenuInitialized = value; }
    internal bool ResetContinuationQueued { get => resetContinuationQueued; set => resetContinuationQueued = value; }
    internal bool ResolvingAllReset { get => resolvingAllReset; set => resolvingAllReset = value; }
    internal PendingAllReset? PendingAllReset { get => pendingAllReset; set => pendingAllReset = value; }

    internal LookLibrary? LookLibrary { get => lookLibrary; set => lookLibrary = value; }
    internal Exception? LookLibraryLoadError { get => lookLibraryLoadError; set => lookLibraryLoadError = value; }
    internal LookBrowserCategory LookCategory { get => lookCategory; set => lookCategory = value; }
    internal string LookQuery { get => lookQuery; set => lookQuery = value; }
    internal RecentLooks RecentLooks { get => recentLooks; set => recentLooks = value; }
    internal string RecentLooksPath { get => recentLooksPath; set => recentLooksPath = value; }
    internal bool UpdatingLookCategories { get => updatingLookCategories; set => updatingLookCategories = value; }

    internal bool QuickPresetsVisible { get => quickPresetsVisible; set => quickPresetsVisible = value; }
    internal QuickPresetState QuickPreset { get => quickPreset; set => quickPreset = value; }
    internal long QuickPresetGeneration { get => quickPresetGeneration; set => quickPresetGeneration = value; }
    internal IReadOnlyList<AdjustmentPreset> QuickPresetLibrary { get => quickPresetLibrary; set => quickPresetLibrary = value; }
    internal string? QuickPresetLibraryError { get => quickPresetLibraryError; set => quickPresetLibraryError = value; }
    internal Func<Task>? QuickPresetPrepared { get; set; }

    internal AdjustmentPresetStore PresetStore { get => presetStore; set => presetStore = value; }
    internal bool TransferPreparing { get => transferPreparing; set => transferPreparing = value; }
    internal int TransferGeneration { get => transferGeneration; set => transferGeneration = value; }
    internal AdjustmentTransferNoticeBannerState TransferNoticeBanner { get => transferNoticeBanner; set => transferNoticeBanner = value; }

    internal EditorAdjustmentTool CurrentTool => EditorToolModeRules.ResolveTool(
        toolMode,
        selectedParameter,
        selectedToneParameter,
        selectedAtmosphereParameter,
        selectedHdrRenditionParameter,
        selectedEffect.ToAdjustmentTool());

    internal static EditorAdjustmentTool ToolFor(Parameter parameter) => EditorToolModeRules.ToolFor(parameter);

    internal static bool IsBuiltInLook(string path) => StringComparer.OrdinalIgnoreCase.Equals(
        Path.GetFullPath(Path.GetDirectoryName(path) ?? ""),
        Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "LUTs")));

    internal void LoadLooks(string? lookLibraryDirectory, AppPaths appPaths)
    {
        if (!LookLibrary.TryLoad(lookLibraryDirectory ?? appPaths.LooksDirectory, out lookLibrary, out lookLibraryLoadError))
            lookLibrary = null;

        films.Clear();
        films.Add(new("中性", null, null));
        var artwork = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
        {
            ["PROVIA"] = "provia",
            ["Velvia"] = "velvia",
            ["ASTIA"] = "astia",
            ["ACROS"] = "acros",
            ["PRO Neg.Std"] = "pro-neg-std",
            ["CLASSIC Neg."] = "classic-neg",
            ["CLASSIC CHROME"] = "classic-chrome",
            ["ETERNA"] = "eterna",
            ["ETERNA BB"] = "eterna-bb",
            ["REALA ACE"] = "reala-ace"
        };
        var root = Path.Combine(AppContext.BaseDirectory, "LUTs");
        if (Directory.Exists(root))
        {
            foreach (var path in Directory.GetFiles(root, "*.cube").Order())
            {
                var name = Path.GetFileNameWithoutExtension(path).Replace("FLog2_to_", "").Replace("_65grid_V.1.00", "").Replace('-', ' ');
                BundledLook.All.TryGetValue(Path.GetFileName(path), out var bundled);
                name = bundled?.Name ?? name;
                var icon = bundled?.ArtworkName ?? (artwork.TryGetValue(name, out var oldIcon) ? oldIcon : null);
                films.Add(new(
                    name,
                    path,
                    icon != null ? Path.Combine(AppContext.BaseDirectory, "FilmIcons", icon + ".png") : null,
                    FilmGrouping.ForBuiltIn(Path.GetFileName(path))));
            }
        }
        foreach (var look in lookLibrary?.Looks ?? [])
            films.Add(new(look.Name, look.Path, null, AppearanceUnverified: look.AppearanceUnverified, CompatibilityMode: look.CompatibilityMode));
    }

    internal bool EnsureLookEntryForPath(string? lutPath)
    {
        if (lutPath == null || films.Any(f => StringComparer.OrdinalIgnoreCase.Equals(f.Path, lutPath)))
            return false;
        var managed = lookLibrary?.Looks.FirstOrDefault(look => StringComparer.OrdinalIgnoreCase.Equals(look.Path, lutPath));
        films.Add(new(
            managed?.Name ?? lookLibrary?.DisplayName(lutPath, Path.GetFileNameWithoutExtension(lutPath)) ?? Path.GetFileNameWithoutExtension(lutPath),
            lutPath,
            null,
            AppearanceUnverified: managed?.AppearanceUnverified ?? false,
            CompatibilityMode: managed?.CompatibilityMode ?? 0));
        return true;
    }

    // ┌─ 当前外观的显示名：标题栏、对比标签、批量任务和导出文件名共用 ─────────────┐
    // │ 大师配方与“中性”按界面语言显示；胶片和导入外观用自己的名字                    │
    // └────────────────────────────────────────────────────────────────────────────┘
    internal string LookTitle(Adjustments settings, string? lut) =>
        settings.HDR is { Mode: HDRMode.Hdr } hdr
            ? (!string.IsNullOrWhiteSpace(hdr.LookSettings.Name) ? hdr.LookSettings.Name : hdr.LookSettings.IsDefault ? Loc.Text("中性") : "HDR LUT")
            : settings.Recipe is { } recipe ? Loc.Text(recipe.Name)
            : lut == null ? Loc.Text("中性") : films.FirstOrDefault(film => film.Path == lut)?.Name ?? Path.GetFileNameWithoutExtension(lut);

    internal string InspectorLookTitle(Adjustments settings, string? lut)
    {
        var baseTitle = LookTitle(settings, lut);
        if (settings.HDR is { Mode: HDRMode.Hdr } hdr && !hdr.LookSettings.IsDefault)
        {
            var percent = (int)Math.Round(hdr.LookSettings.Strength * 100, MidpointRounding.AwayFromZero);
            if (percent != 100)
                return $"{baseTitle} · {percent}%";
        }
        return baseTitle;
    }

    internal string? AdjustmentSummaryLookName(string kind, string id)
    {
        if (kind == "recipe")
        {
            var recipe = MasterRecipe.Find(id);
            return recipe != null && recipe.IsLookAvailable() ? Loc.Text(recipe.Name) : null;
        }
        if (kind == "recipe_lut")
        {
            var recipe = MasterRecipe.Find(id);
            return recipe?.LegacyLutPath is { } legacy && File.Exists(legacy) ? Loc.Text(recipe.Name) : null;
        }
        var path = kind == "builtin" ? Path.Combine(AppContext.BaseDirectory, "LUTs", id) : lookLibrary?.ResolveIdentity(id);
        if (path == null || !File.Exists(path)) return null;
        return films.FirstOrDefault(film => StringComparer.OrdinalIgnoreCase.Equals(film.Path, path))?.Name
            ?? lookLibrary?.DisplayName(path, Path.GetFileNameWithoutExtension(path));
    }

    internal string LookBrowserID(FilmEntry film) => film.Path == null ? "" : IsBuiltInLook(film.Path)
        ? "builtin:" + Path.GetFileName(film.Path)
        : lookLibrary?.IdentityForPath(film.Path) ?? film.Path;

    internal IEnumerable<FilmEntry> AvailableBrowserFilms() =>
        films.Where(film => film.Path != null && File.Exists(film.Path));

    internal HashSet<string> AvailableBrowserIDs() =>
        AvailableBrowserFilms().Select(LookBrowserID).ToHashSet(StringComparer.Ordinal);

    internal void LoadRecentLooks()
    {
        try { recentLooks = new(File.Exists(recentLooksPath) ? AtomicJson.Read<string[]>(recentLooksPath) : []); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException or JsonException) { recentLooks = new(); }
    }

    internal bool RecordRecentLook(string? before, string? after)
    {
        if (after == null || before == after) return false;
        var available = AvailableBrowserIDs();
        if (!available.Contains(after)) return false;
        recentLooks.Record(after, available);
        try { AtomicJson.Write(recentLooksPath, recentLooks.IDs); }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException) { Debug.WriteLine(error); }
        return lookCategory == LookBrowserCategory.Recent;
    }

    internal IReadOnlyList<FilmEntry> VisibleBrowserFilms()
    {
        var available = AvailableBrowserFilms().ToArray();
        recentLooks.Prune(available.Select(LookBrowserID).ToHashSet(StringComparer.Ordinal));
        var items = available.Select(film => new LookBrowserItem(LookBrowserID(film), film.Name, film.Group, !IsBuiltInLook(film.Path!)));
        var ids = LookBrowser.Filter(items, lookCategory, lookQuery, recentLooks.IDs);
        var byID = available.GroupBy(LookBrowserID).ToDictionary(group => group.Key, group => group.First(), StringComparer.Ordinal);
        var visible = ids.Select(id => byID[id]).ToList();
        if (lookCategory == LookBrowserCategory.All && string.IsNullOrWhiteSpace(lookQuery))
            visible.InsertRange(0, films.Where(film => film.Path == null));
        return visible;
    }

    internal void ApplyToolSelection(EditorAdjustmentTool tool)
    {
        var next = EditorToolModeRules.SelectTool(
            new(toolMode, selectedParameter, selectedToneParameter, selectedAtmosphereParameter, selectedHdrRenditionParameter,
                selectedEffect.ToAdjustmentTool()),
            tool);
        toolMode = next.Mode;
        selectedParameter = next.SelectedParameter;
        selectedToneParameter = next.SelectedToneParameter;
        selectedAtmosphereParameter = next.SelectedAtmosphereParameter;
        selectedHdrRenditionParameter = next.SelectedHdrRenditionParameter;
        if (toolMode == EditorToolMode.PhotoEffects)
            selectedEffect = PhotoEffectToolExtensions.ToPhotoEffectTool(next.SelectedEffectTool);
    }

    internal bool IsGroupExpanded(EditorAdjustmentGroup group)
    {
        if (IsLocalCategoryActive)
            return false;
        if (InspectorExpansionRules.AllowsToolCoExpansion(expansion.Mode) && IsModalMode)
        {
            if (quickPresetsVisible) return group == EditorAdjustmentGroup.Looks;
            if (toolMode is EditorToolMode.Geometry or EditorToolMode.Lens) return group == EditorAdjustmentGroup.Geometry;
            return false;
        }
        return expansion.IsGroupExpanded(group, expandedGroup);
    }

    internal bool IsToolExpanded(EditorAdjustmentTool tool)
    {
        if (quickPresetsVisible || IsLocalCategoryActive)
            return false;
        if (InspectorExpansionRules.AllowsToolCoExpansion(expansion.Mode) &&
            toolMode is EditorToolMode.Geometry or EditorToolMode.Lens)
        {
            return expandedGroup == EditorAdjustmentGroup.Geometry && CurrentTool == tool;
        }
        return expansion.IsToolExpanded(tool, expandedGroup, CurrentTool);
    }

    internal void SetExpansionMode(InspectorExpansionMode nextMode, bool isHdrEditing = false)
    {
        var modal = IsModalMode;
        var (nextGroup, nextTool) = expansion.SetMode(nextMode, expandedGroup, CurrentTool, modal);
        if (InspectorExpansionRules.AllowsToolCoExpansion(nextMode))
        {
            expansion.Normalize(isHdrEditing);
            if (!modal)
            {
                expandedGroup = expansion.PrimaryGroup;
                if (!isHdrEditing && EditorAdjustmentRules.GroupFor(CurrentTool) == EditorAdjustmentGroup.HdrRendition)
                    ApplyToolSelection(EditorAdjustmentTool.Exposure);
                else if (isHdrEditing && !InspectorExpansionRules.IsToolAvailableInHdr(CurrentTool) &&
                         expansion.FindExpandedTool(expandedGroup) is { } hdrTool)
                    ApplyToolSelection(hdrTool);
                else if (nextGroup != null && CurrentTool != nextTool)
                    ApplyToolSelection(nextTool);
            }
            return;
        }

        if (!modal)
        {
            expandedGroup = nextGroup;
            if (nextGroup != null && CurrentTool != nextTool)
                ApplyToolSelection(nextTool);
        }
    }

    internal void NormalizeExpansion(bool isHdrEditing)
    {
        if (isHdrEditing && IsLocalCategoryActive)
        {
            localGroupExpanded = false;
            if (InspectorExpansionRules.AllowsToolCoExpansion(expansion.Mode))
            {
                if (expansion.SuspendedSnapshot != null)
                {
                    RestoreFromModalAndApply(isHdrEditing: true);
                }
                else
                {
                    expansion.Normalize(isHdrEditing: true);
                    var fallbackTool = expansion.FindExpandedTool(expansion.PrimaryGroup) ?? EditorAdjustmentTool.Exposure;
                    ApplyToolSelection(fallbackTool);
                    expandedGroup = expansion.PrimaryGroup ?? EditorAdjustmentGroup.Light;
                }
            }
            else
            {
                ApplyToolSelection(EditorAdjustmentTool.Exposure);
                if (expandedGroup is null or EditorAdjustmentGroup.Geometry)
                    expandedGroup = EditorAdjustmentGroup.Light;
            }
        }

        expansion.Normalize(isHdrEditing);
        if (!isHdrEditing && expandedGroup == EditorAdjustmentGroup.HdrRendition)
            expandedGroup = InspectorExpansionRules.AllowsToolCoExpansion(expansion.Mode)
                ? expansion.PrimaryGroup ?? EditorAdjustmentGroup.Light
                : EditorAdjustmentGroup.Light;
        if (InspectorExpansionRules.AllowsToolCoExpansion(expansion.Mode) && !IsModalMode)
        {
            if (expandedGroup is { } current && !expansion.ExpandedGroups.Contains(current))
                expandedGroup = expansion.PrimaryGroup;
            if (expandedGroup == null && expansion.PrimaryGroup is { } pg)
                expandedGroup = pg;
            if (expandedGroup is { } activePg)
            {
                var isInlineHdrLooks = activePg == EditorAdjustmentGroup.Looks && isHdrEditing;
                var currentInActive = EditorAdjustmentRules.GroupFor(CurrentTool) == activePg &&
                    (expansion.ExpandedTools.Contains(CurrentTool) || isInlineHdrLooks);
                if (!currentInActive && expansion.FindExpandedTool(activePg) is { } openTool)
                    ApplyToolSelection(openTool);
                else if (!isHdrEditing && EditorAdjustmentRules.GroupFor(CurrentTool) == EditorAdjustmentGroup.HdrRendition)
                    ApplyToolSelection(EditorAdjustmentTool.Exposure);
            }
        }
    }

    internal void ToggleGroupMulti(EditorAdjustmentGroup group, bool isHdrEditing)
    {
        var (expanded, nextGroup, nextTool) = expansion.ToggleGroup(group, isHdrEditing);
        expandedGroup = nextGroup;
        if (nextTool is { } pt && (expanded || EditorAdjustmentRules.GroupFor(CurrentTool) == group))
            ApplyToolSelection(pt);
    }

    internal void EnsureGroupExpandedMulti(EditorAdjustmentGroup group, bool isHdrEditing)
    {
        var (nextGroup, nextTool) = expansion.EnsureGroupExpanded(group, isHdrEditing);
        expandedGroup = nextGroup;
        if (nextTool is { } pt && (EditorAdjustmentRules.GroupFor(CurrentTool) != group || !expansion.ExpandedTools.Contains(CurrentTool)))
            ApplyToolSelection(pt);
    }

    internal void ToggleToolMulti(EditorAdjustmentTool tool, bool isHdrEditing)
    {
        var (expanded, nextGroup, nextTool) = expansion.ToggleTool(tool, CurrentTool, isHdrEditing);
        if (expanded)
        {
            ApplyToolSelection(nextTool);
            expandedGroup = nextGroup;
            return;
        }

        if (CurrentTool != nextTool)
            ApplyToolSelection(nextTool);
        if (nextGroup != null)
            expandedGroup = nextGroup;
    }

    internal void EnsureToolExpandedMulti(EditorAdjustmentTool tool, bool isHdrEditing)
    {
        if (!expansion.EnsureToolExpanded(tool, isHdrEditing)) return;
        ApplyToolSelection(tool);
        expandedGroup = EditorAdjustmentRules.GroupFor(tool);
    }

    internal void SuspendForModal() => expansion.SuspendForModal(expandedGroup, CurrentTool);

    internal void RestoreFromModalAndApply(bool isHdrEditing)
    {
        if (expansion.RestoreFromModal(isHdrEditing) is { } restored)
        {
            expandedGroup = restored.PrimaryGroup;
            ApplyToolSelection(restored.PrimaryTool);
            return;
        }

        expandedGroup = expansion.PrimaryGroup;
        if (toolMode is EditorToolMode.LocalMasks or EditorToolMode.SpotHeal or EditorToolMode.Geometry or EditorToolMode.Lens)
            ApplyToolSelection(EditorAdjustmentTool.Exposure);
    }

    internal void RestoreFromModalAndEnsureGroup(EditorAdjustmentGroup group, bool isHdrEditing)
    {
        var restored = expansion.RestoreFromModalAndEnsureGroup(group, isHdrEditing);
        expandedGroup = restored.PrimaryGroup;
        ApplyToolSelection(restored.PrimaryTool);
    }

    internal void RestoreFromModalAndEnsureTool(EditorAdjustmentTool tool, bool isHdrEditing)
    {
        var restored = expansion.RestoreFromModal(isHdrEditing);
        if (expansion.EnsureToolExpanded(tool, isHdrEditing))
        {
            expandedGroup = EditorAdjustmentRules.GroupFor(tool);
            ApplyToolSelection(tool);
            return;
        }

        if (restored != null)
        {
            expandedGroup = restored.PrimaryGroup;
            ApplyToolSelection(restored.PrimaryTool);
            return;
        }

        expandedGroup = expansion.PrimaryGroup;
        ApplyToolSelection(EditorAdjustmentTool.Exposure);
    }

    internal void EndTransformToolState(bool isHdrEditing = false)
    {
        var ended = EditorToolModeRules.EndTransform(
            new(toolMode, selectedParameter, selectedToneParameter, selectedAtmosphereParameter, selectedHdrRenditionParameter,
                selectedEffect.ToAdjustmentTool()));
        toolMode = ended.Mode;
        selectedParameter = ended.SelectedParameter;
        selectedToneParameter = ended.SelectedToneParameter;
        selectedAtmosphereParameter = ended.SelectedAtmosphereParameter;
        selectedHdrRenditionParameter = ended.SelectedHdrRenditionParameter;
        if (InspectorExpansionRules.AllowsToolCoExpansion(expansion.Mode) && !quickPresetsVisible)
        {
            if (expansion.RestoreFromModal(isHdrEditing) is { } restored)
            {
                expandedGroup = restored.PrimaryGroup;
                ApplyToolSelection(restored.PrimaryTool);
                return;
            }
            expandedGroup = expansion.PrimaryGroup;
            return;
        }
        expandedGroup = quickPresetsVisible ? EditorAdjustmentGroup.Looks : EditorAdjustmentGroup.Light;
    }

    internal SavedEdit? WorkspaceEdit(
        string? file,
        OriginalIdentity? currentViewSource,
        Adjustments settings,
        string? lookIdentity,
        bool transformActive,
        GeometrySettings draftGeometry,
        LensSettings draftLens)
    {
        if (file == null || currentViewSource is not { } identity) return null;
        var edit = new SavedEdit(identity, settings.Capture(), lookIdentity);
        if (!transformActive) return edit;
        var settingsSnapshot = edit.Settings.Copy();
        settingsSnapshot = settingsSnapshot.HDR is { Mode: HDRMode.Hdr } hdr
            ? settingsSnapshot with { HDR = hdr with { Geometry = draftGeometry }, Lens = draftLens }
            : settingsSnapshot with { Geometry = draftGeometry, Lens = draftLens };
        return edit with { Settings = settingsSnapshot };
    }

    internal IReadOnlySet<string> AvailableTransferLooks() =>
        films.Where(f => f.Path != null && File.Exists(f.Path)).Select(f =>
            StringComparer.OrdinalIgnoreCase.Equals(Path.GetDirectoryName(f.Path), Path.Combine(AppContext.BaseDirectory, "LUTs"))
                ? "builtin:" + Path.GetFileName(f.Path)
                : lookLibrary?.IdentityForPath(f.Path) ?? f.Path!)
        .Concat(MasterRecipe.All.Where(r => r.IsLookAvailable()).Select(r => "recipe:" + r.Id))
        .ToHashSet(StringComparer.Ordinal);

    internal AdjustmentTransferContext CurrentTransferContext(
        string file,
        Adjustments settings,
        bool hasUncommittedDraft,
        HDRSourceInfo? hdrSource) =>
        new(
            file,
            PhotoInput.IsRaw(file),
            AvailableTransferLooks(),
            HasUncommittedDraft: hasUncommittedDraft,
            CameraWhiteBalance: settings.AsShot,
            IsProRAW: hdrSource?.IsProRAW == true,
            SupportsCameraHDR: hdrSource?.IsCameraRaw == true);

    internal static string FormatTransferNotices(IReadOnlyList<AdjustmentTransferNotice> notices) =>
        string.Join("；", notices.Select(notice => Loc.Text(notice.PromptKey())));

    internal static bool CurrentAdoptedSuccessfully(string? file, IReadOnlyList<AdjustmentOutcome> outcomes) =>
        file != null && outcomes.Any(outcome =>
            outcome.Status == AdjustmentStatus.Applied && outcome.Error == null &&
            outcome.Saved is { } saved && StringComparer.OrdinalIgnoreCase.Equals(saved.Identity.Path, file));

    internal AdjustmentTransferBannerAction BeginTransferPrepare(Func<string>? localizedStatus)
    {
        var action = transferNoticeBanner.BeginPrepare(localizedStatus);
        transferNoticeBanner = action.NextState;
        return action;
    }

    internal AdjustmentTransferBannerAction InvalidateDialogTransferNotices(Func<string>? localizedStatus)
    {
        var action = transferNoticeBanner.Invalidate(localizedStatus);
        transferNoticeBanner = action.NextState;
        return action;
    }

    internal AdjustmentTransferBannerAction DisposeDialogTransferNotices(Func<string>? localizedStatus)
    {
        var action = transferNoticeBanner.DisposeDialog(localizedStatus);
        transferNoticeBanner = action.NextState;
        return action;
    }

    internal AdjustmentTransferBannerAction DisposeQuickPresetTransferNotices(Func<string>? localizedStatus)
    {
        var action = transferNoticeBanner.DisposeQuickPreset(localizedStatus);
        transferNoticeBanner = action.NextState;
        return action;
    }

    internal AdjustmentTransferBannerAction ClearTransferNoticesOnSourceChange()
    {
        var action = transferNoticeBanner.AfterSourceChange();
        transferNoticeBanner = action.NextState;
        return action;
    }

    internal AdjustmentTransferBannerAction ClearTransferNoticesOnUserEdit(Func<string>? localizedStatus)
    {
        var action = transferNoticeBanner.AfterUserEdit(localizedStatus);
        transferNoticeBanner = action.NextState;
        return action;
    }

    internal AdjustmentTransferBannerAction ShowAdjustmentTransferNotices(
        PreparedAdjustmentTransfer operation,
        IReadOnlyList<AdjustmentOutcome>? outcomes,
        AdjustmentTransferNoticeOrigin origin,
        bool appliedCurrentPhoto,
        long openRevision,
        long editRevision,
        Func<string>? localizedStatus)
    {
        var notices = outcomes == null
            ? operation.Targets.Where(target => target.Error == null).SelectMany(target => target.Notices ?? []).Distinct().ToArray()
            : operation.EffectiveNotices(outcomes);
        var action = transferNoticeBanner.Show(
            notices,
            origin,
            appliedCurrentPhoto,
            openRevision,
            editRevision,
            localizedStatus,
            visibleNotices => () => FormatTransferNotices(visibleNotices));
        transferNoticeBanner = action.NextState;
        return action;
    }

    internal Func<string> DeliverRenderNotices(
        long workOpenRevision,
        long currentEditRevision,
        bool isSettledFrame,
        Func<string> cleanPreviewStatus)
    {
        var (nextBannerState, status) = transferNoticeBanner.DeliverRender(
            workOpenRevision,
            currentEditRevision,
            isSettledFrame,
            cleanPreviewStatus,
            transferNotices => () => cleanPreviewStatus() + "；" + FormatTransferNotices(transferNotices));
        transferNoticeBanner = nextBannerState;
        return status;
    }

    internal void AfterRenderFailure() => transferNoticeBanner = transferNoticeBanner.AfterRenderFailure();

    internal static string QuickPresetError(Exception error) => error switch
    {
        AdjustmentTransferException { Failure: AdjustmentFailure.Incompatible, Detail: "hdr.camera_raw" } => Loc.Text("不支持此相机 RAW 的 HDR 显影。"),
        AdjustmentTransferException { Failure: AdjustmentFailure.Incompatible, Detail: "hdr.relative_white_balance" } => Loc.Text("此预设包含 HDR 相对白平衡，当前编辑模式不支持。"),
        AdjustmentTransferException { Failure: AdjustmentFailure.Incompatible, Detail: var detail } when detail?.StartsWith("select white balance mode", StringComparison.Ordinal) == true => Loc.Text("请将白平衡模式、色温和色调一起保存，再应用此预设。"),
        AdjustmentTransferException { Failure: AdjustmentFailure.Incompatible, Detail: "target camera white balance unavailable" } => Loc.Text("此照片没有可用的相机白平衡校准。"),
        AdjustmentTransferException { Failure: AdjustmentFailure.Incompatible } => Loc.Text("此预设与当前照片不兼容，请选择其他预设。"),
        AdjustmentTransferException { Failure: AdjustmentFailure.Unrepresentable } => Loc.Text("此预设无法保留照片的其他调整，请选择其他预设。"),
        _ => AdjustmentTransferPresentation.Error(error)
    };

    internal void ResetQuickPresetState()
    {
        ++quickPresetGeneration;
        if (quickPreset.Phase == QuickPresetPhase.Preparing)
        {
            ++transferGeneration;
            transferPreparing = false;
        }
        quickPreset = new();
    }

    internal void ClearPendingAllReset()
    {
        pendingAllReset = null;
        resetContinuationQueued = false;
    }

    internal async Task<PreparedAdjustmentTransfer?> PrepareAdjustmentTargets(
        AdjustmentPayload payload,
        IEnumerable<string> paths,
        TransferHost host,
        AdjustmentHistoryAction action = AdjustmentHistoryAction.Paste,
        OriginalIdentity? frozenSource = null,
        IReadOnlyDictionary<string, CollectionPhoto>? collectionTargets = null)
    {
        var generation = ++transferGeneration;
        var revision = host.GetEditRevision();
        var opened = host.GetOpenRevision();
        var current = host.GetFile();
        var activeIdentity = host.GetCurrentEditRecord()?.Identity;
        var session = host.GetTransferSession();
        var editStore = host.GetEditStore();
        var appPaths = host.GetAppPaths();
        var looks = AvailableTransferLooks();
        var selected = paths.Distinct(StringComparer.OrdinalIgnoreCase).ToArray();
        transferPreparing = true;
        try
        {
            var result = await Task.Run(() =>
            {
                var prepared = false;
                bool IsCurrent() => !host.IsClosing() && transferGeneration == generation &&
                    host.GetOpenRevision() == opened && host.GetFile() == current &&
                    (prepared ? !host.IsEditDirty() && !host.IsTransformActive() && !host.HasEditGesture()
                              : host.GetEditRevision() == revision);
                var targets = new List<AdjustmentTransferTarget>();
                foreach (var path in selected)
                {
                    if (!IsCurrent()) return null;
                    try
                    {
                        collectionTargets?.GetValueOrDefault(path)?.Validate();
                        var identity = OriginalIdentity.Read(path);
                        if (StringComparer.OrdinalIgnoreCase.Equals(path, current) &&
                            (activeIdentity == null || !activeIdentity.SameFile(identity)))
                            throw new PhotoChangedException();
                        var raw = PhotoInput.IsRaw(path);
                        HDRSourceInfo? cameraHDR = null;
                        if (raw && PhotoInput.ProbeCameraRaw(path, out var probed) == HDRProbeState.Supported)
                            cameraHDR = probed;
                        var record = editStore!.ReadState(path);
                        if (!record.Identity.SameFile(identity)) throw new PhotoChangedException();
                        var defaults = record.Edit?.Settings.Restore() ?? PhotoInput.PrepareDefaultSettings(path);
                        defaults.RepairLegacyNormalX3f(path);
                        (double Temperature, double Tint)? calibration = null;
                        if (raw)
                        {
                            using var native = host.CreateRenderEngine(1);
                            calibration = native.Render(path, defaults, null, 32, statistics: false, clipping: false)?.WhiteBalance;
                        }
                        if (!OriginalIdentity.Read(path).SameFile(identity)) throw new PhotoChangedException();
                        var context = new AdjustmentTransferContext(
                            path,
                            raw,
                            looks,
                            CameraWhiteBalance: calibration,
                            IsProRAW: cameraHDR?.IsProRAW == true,
                            SupportsCameraHDR: cameraHDR?.IsCameraRaw == true,
                            HdrLooksDirectory: appPaths.HdrLooksDirectory,
                            ValidateHDRCamera: candidate =>
                            {
                                if (PhotoInput.ProbeCameraRaw(path, out var source) != HDRProbeState.Supported ||
                                    source is not { IsCameraRaw: true, IsProRAW: false })
                                    throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "hdr.camera_development");
                                using var native = host.CreateRenderEngine(1);
                                var preflight = candidate.Clone();
                                preflight.HDRCameraAIEnabled = false;
                                _ = native.Render(path, preflight, null, 128, statistics: false, clipping: false);
                            },
                            ValidateLens: lens =>
                            {
                                var probe = X3fModeReset.CreateLensProbe(path, defaults, lens);
                                using var native = host.CreateRenderEngine(1);
                                var report = native.Render(path, probe, null, 32, statistics: false, clipping: false)?.Lens;
                                if (report == null || (lens.Distortion && !report.AppliedDistortion) ||
                                    (lens.Tca && !report.AppliedTca) || (lens.Vignetting && !report.AppliedVignetting))
                                    throw new AdjustmentTransferException(AdjustmentFailure.Incompatible, "target lens calibration unavailable");
                            });
                        if (calibration != null) defaults.ResolveWhiteBalance(calibration);
                        targets.Add(new(path, new(identity, defaults.Capture(), null), context, IsCurrent));
                    }
                    catch (Exception error)
                    {
                        // 让失败保持为独立目标，预检界面才能明确显示并允许用户跳过。
                        var failure = error;
                        targets.Add(new(path, new(new(Path.GetFullPath(path), 0, 0, 0), new Adjustments().Capture(), null),
                            new(path, PhotoInput.IsRaw(path)), () => throw failure));
                    }
                }
                if (!IsCurrent()) return null;
                var operation = session.Prepare(payload, targets, action, frozenSource);
                prepared = true;
                return operation;
            });
            return !host.IsClosing() && generation == transferGeneration &&
                revision == host.GetEditRevision() && opened == host.GetOpenRevision() &&
                host.GetFile() == current ? result : null;
        }
        finally
        {
            if (generation == transferGeneration) transferPreparing = false;
        }
    }

    internal IReadOnlyList<AdjustmentOutcome> AdoptAdjustmentOutcomes(
        IReadOnlyList<AdjustmentOutcome> outcomes,
        Dictionary<string, Exception?> adopted,
        string? currentFile,
        Action<PhotoEditState> adoptSavedEdit,
        Action cancelQuickPreset)
    {
        return outcomes.Select(outcome =>
        {
            if (outcome.Status != AdjustmentStatus.Applied || outcome.Saved is not { } saved ||
                !StringComparer.OrdinalIgnoreCase.Equals(saved.Identity.Path, currentFile))
                return outcome;
            var key = saved.Identity.Path;
            if (adopted.TryGetValue(key, out var previousError))
                return previousError == null ? outcome : outcome with { Error = previousError, RequiresHistoryDecision = false };
            try
            {
                adoptSavedEdit(saved);
                if (quickPresetsVisible && quickPreset.Phase != QuickPresetPhase.Preparing)
                    cancelQuickPreset();
                adopted[key] = null;
                return outcome;
            }
            catch (Exception error)
            {
                adopted[key] = error;
                return outcome with { Error = error, RequiresHistoryDecision = false };
            }
        }).ToArray();
    }

    internal async Task ApplyPresetToCurrentPhoto(
        AdjustmentPreset preset,
        TransferHost host,
        Func<Task<bool>> prepareQuickPresetCommandAsync,
        Func<IReadOnlyList<AdjustmentOutcome>, Dictionary<string, Exception?>, IReadOnlyList<AdjustmentOutcome>> adoptOutcomes)
    {
        var source = host.GetFile();
        if (!quickPresetsVisible || transferPreparing || quickPreset.Phase == QuickPresetPhase.Preparing || source == null) return;
        var opened = host.GetOpenRevision();
        if (!await prepareQuickPresetCommandAsync() || !quickPresetsVisible ||
            host.GetFile() != source || host.GetOpenRevision() != opened) return;
        host.BeginTransferPrepare(null);
        var generation = ++quickPresetGeneration;
        var revision = host.GetEditRevision();
        try
        {
            _ = host.CaptureVerifiedAdjustmentSource();
            var session = host.GetTransferSession();
            quickPreset = new(QuickPresetPhase.Preparing, preset);
            host.RefreshQuickPresets();
            host.RefreshControls();
            var operation = await PrepareAdjustmentTargets(preset.Payload, [source], host, AdjustmentHistoryAction.Preset);
            if (QuickPresetPrepared is { } prepared) await prepared();
            if (generation != quickPresetGeneration || !quickPresetsVisible) return;
            if (host.GetFile() != source || opened != host.GetOpenRevision() ||
                revision != host.GetEditRevision() || operation == null)
            {
                host.CancelQuickPreset();
                return;
            }
            if (operation.Targets.FirstOrDefault()?.Error is { } targetError) throw targetError;
            if (operation.Targets.Count != 1) throw new AdjustmentOperationExpiredException();
            var outcome = adoptOutcomes(session.Apply(operation), []).Single();
            host.ShowTransferNotices(operation, [outcome], AdjustmentTransferNoticeOrigin.QuickPreset, CurrentAdoptedSuccessfully(host.GetFile(), [outcome]));
            var currentRecord = host.GetCurrentEditRecord();
            if (outcome.Status == AdjustmentStatus.Applied && (outcome.Error != null || outcome.Saved?.SameAs(currentRecord) != true))
            {
                quickPreset = new(QuickPresetPhase.Failed, preset, Message: Loc.Text("调整已保存，界面未更新。"));
            }
            else if (outcome.Error == null && outcome.Saved?.SameAs(currentRecord) == true &&
                     outcome.Status is AdjustmentStatus.Applied or AdjustmentStatus.Unchanged)
            {
                quickPreset = new(outcome.Status == AdjustmentStatus.Applied ? QuickPresetPhase.Saved : QuickPresetPhase.Unchanged, preset, operation.ID);
            }
            else
            {
                throw outcome.Error ?? new AdjustmentOperationExpiredException();
            }
        }
        catch (Exception error)
        {
            if (generation == quickPresetGeneration)
                quickPreset = new(QuickPresetPhase.Failed, preset, Message: QuickPresetError(error));
        }
        finally
        {
            if (generation == quickPresetGeneration)
            {
                host.RefreshQuickPresets();
                host.RefreshControls();
            }
        }
    }

    internal void UndoQuickPreset(
        TransferHost host,
        Func<bool> prepareQuickPresetCommand,
        Func<IReadOnlyList<AdjustmentOutcome>, Dictionary<string, Exception?>, IReadOnlyList<AdjustmentOutcome>> adoptOutcomes)
    {
        var file = host.GetFile();
        if (!quickPresetsVisible ||
            quickPreset.Phase is not (QuickPresetPhase.Saved or QuickPresetPhase.UndoFailed) ||
            quickPreset.Transaction is not { } transaction ||
            quickPreset.Preset is not { } preset ||
            !prepareQuickPresetCommand() || file == null) return;
        host.ClearQuickPresetNotices();
        var outcomes = adoptOutcomes(host.GetTransferSession().UndoPhoto(file, transaction, host.HistoryTargetIsCurrent), []);
        var outcome = outcomes.SingleOrDefault();
        quickPreset = outcome?.Status == AdjustmentStatus.Applied && outcome.Error == null &&
            outcome.Saved?.SameAs(host.GetCurrentEditRecord()) == true
            ? new(QuickPresetPhase.Undone, preset)
            : new(QuickPresetPhase.UndoFailed, preset, transaction, AdjustmentTransferPresentation.Error(outcome?.Error));
        host.RefreshQuickPresets();
        host.RefreshControls();
    }
}
