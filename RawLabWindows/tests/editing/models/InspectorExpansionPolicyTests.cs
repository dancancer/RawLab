using System.Text;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class InspectorExpansionPolicyTests
{
    private static string CreateTempDirectory()
    {
        var dir = Path.Combine(Path.GetTempPath(), "rawlab-inspector-exp-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        return dir;
    }

    [Fact]
    public void RulesClassifyGroupsProbesHdrAvailabilityAndSerialization()
    {
        foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
        {
            var expectedCategory = group == EditorAdjustmentGroup.Geometry
                ? AdjustmentExpansionCategory.ModalExclusive
                : AdjustmentExpansionCategory.CoExpandable;
            Assert.Equal(expectedCategory, InspectorExpansionRules.CategoryFor(group));
            Assert.Equal(expectedCategory == AdjustmentExpansionCategory.CoExpandable, InspectorExpansionRules.IsCoExpandable(group));
        }

        Assert.Throws<ArgumentOutOfRangeException>(() => InspectorExpansionRules.CategoryFor((EditorAdjustmentGroup)999));

        var probeTools = new HashSet<EditorAdjustmentTool>
        {
            EditorAdjustmentTool.WhiteBalance,
            EditorAdjustmentTool.PointColor,
            EditorAdjustmentTool.Hsl,
            EditorAdjustmentTool.ToneCurve
        };
        var sdrOnlyTools = new HashSet<EditorAdjustmentTool>
        {
            EditorAdjustmentTool.Film,
            EditorAdjustmentTool.MasterRecipe,
            EditorAdjustmentTool.Strength,
            EditorAdjustmentTool.PointColor,
            EditorAdjustmentTool.SelectiveColor,
            EditorAdjustmentTool.BwMixer,
            EditorAdjustmentTool.CameraCalibration,
            EditorAdjustmentTool.Texture,
            EditorAdjustmentTool.Halation,
            EditorAdjustmentTool.Bloom,
            EditorAdjustmentTool.Lens
        };

        foreach (var tool in Enum.GetValues<EditorAdjustmentTool>())
        {
            Assert.Equal(probeTools.Contains(tool), InspectorExpansionRules.UsesCanvasProbe(tool));
            Assert.Equal(!sdrOnlyTools.Contains(tool), InspectorExpansionRules.IsToolAvailableInHdr(tool));
        }

        Assert.False(InspectorExpansionRules.IsToolAvailableInHdr((EditorAdjustmentTool)999));

        Assert.Equal("exclusive", InspectorExpansionRules.Serialize(InspectorExpansionMode.Exclusive));
        Assert.Equal("groupExclusive", InspectorExpansionRules.Serialize(InspectorExpansionMode.GroupExclusive));
        Assert.Equal("multiByType", InspectorExpansionRules.Serialize(InspectorExpansionMode.MultiByType));

        Assert.Equal(InspectorExpansionMode.Exclusive, InspectorExpansionRules.Parse(null));
        Assert.Equal(InspectorExpansionMode.Exclusive, InspectorExpansionRules.Parse(""));
        Assert.Equal(InspectorExpansionMode.Exclusive, InspectorExpansionRules.Parse("   "));
        Assert.Equal(InspectorExpansionMode.Exclusive, InspectorExpansionRules.Parse("exclusive"));
        Assert.Equal(InspectorExpansionMode.Exclusive, InspectorExpansionRules.Parse("EXCLUSIVE"));
        Assert.Equal(InspectorExpansionMode.Exclusive, InspectorExpansionRules.Parse("unknown-mode"));
        Assert.Equal(InspectorExpansionMode.GroupExclusive, InspectorExpansionRules.Parse("groupExclusive"));
        Assert.Equal(InspectorExpansionMode.GroupExclusive, InspectorExpansionRules.Parse("GROUPEXCLUSIVE"));
        Assert.Equal(InspectorExpansionMode.GroupExclusive, InspectorExpansionRules.Parse("group_exclusive"));
        Assert.Equal(InspectorExpansionMode.MultiByType, InspectorExpansionRules.Parse("multiByType"));
        Assert.Equal(InspectorExpansionMode.MultiByType, InspectorExpansionRules.Parse("MultiByType"));
        Assert.Equal(InspectorExpansionMode.MultiByType, InspectorExpansionRules.Parse("  MULTIBYTYPE  "));
    }

    [Fact]
    public void DefaultExclusiveModeDelegatesStrictlyToLegacySingleSelection()
    {
        var state = new InspectorExpansionState();
        Assert.Equal(InspectorExpansionMode.Exclusive, state.Mode);
        Assert.Empty(state.ExpandedGroups);
        Assert.Empty(state.ExpandedTools);
        Assert.Null(state.SuspendedSnapshot);

        Assert.True(state.IsGroupExpanded(EditorAdjustmentGroup.Light, EditorAdjustmentGroup.Light));
        Assert.False(state.IsGroupExpanded(EditorAdjustmentGroup.Color, EditorAdjustmentGroup.Light));
        Assert.False(state.IsGroupExpanded(EditorAdjustmentGroup.Light, null));

        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Exposure, EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure));
        Assert.False(state.IsToolExpanded(EditorAdjustmentTool.Contrast, EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure));
        Assert.False(state.IsToolExpanded(EditorAdjustmentTool.Exposure, null, EditorAdjustmentTool.Exposure));
        Assert.False(state.IsToolExpanded(EditorAdjustmentTool.WhiteBalance, EditorAdjustmentGroup.Light, EditorAdjustmentTool.WhiteBalance));

        // Toggles and suspend are no-ops while Exclusive.
        var (expanded, _, _) = state.ToggleGroup(EditorAdjustmentGroup.Color, isHdrEditing: false);
        Assert.False(expanded);
        Assert.False(state.ToggleTool(EditorAdjustmentTool.Hsl, isHdrEditing: false));
        state.SuspendForModal(EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure);
        Assert.Null(state.SuspendedSnapshot);
    }

    [Fact]
    public void MultiByTypeSupportsCoExpandingMultipleGroupsAndNestedTools()
    {
        var state = new InspectorExpansionState();
        var (seededGroup, seededTool) = state.SetMode(
            InspectorExpansionMode.MultiByType,
            EditorAdjustmentGroup.Light,
            EditorAdjustmentTool.Exposure,
            inModalMode: false);

        Assert.Equal(InspectorExpansionMode.MultiByType, state.Mode);
        Assert.Equal(EditorAdjustmentGroup.Light, seededGroup);
        Assert.Equal(EditorAdjustmentTool.Exposure, seededTool);
        Assert.True(state.IsGroupExpanded(EditorAdjustmentGroup.Light, null));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Exposure, null, EditorAdjustmentTool.Film));

        // Expand Looks, Color, Effects, Detail simultaneously.
        Assert.True(state.ToggleGroup(EditorAdjustmentGroup.Looks, isHdrEditing: false).Expanded);
        Assert.True(state.ToggleGroup(EditorAdjustmentGroup.Color, isHdrEditing: false).Expanded);
        Assert.True(state.ToggleGroup(EditorAdjustmentGroup.Effects, isHdrEditing: false).Expanded);
        Assert.True(state.ToggleGroup(EditorAdjustmentGroup.Detail, isHdrEditing: false).Expanded);

        Assert.Equal(
            new[]
            {
                EditorAdjustmentGroup.Looks,
                EditorAdjustmentGroup.Light,
                EditorAdjustmentGroup.Color,
                EditorAdjustmentGroup.Effects,
                EditorAdjustmentGroup.Detail
            },
            state.ExpandedGroups.OrderBy(g => (int)g).ToArray());

        // Geometry is modal-exclusive and cannot co-expand.
        Assert.False(state.ToggleGroup(EditorAdjustmentGroup.Geometry, isHdrEditing: false).Expanded);
        Assert.False(state.ToggleTool(EditorAdjustmentTool.Geometry, isHdrEditing: false));
        Assert.False(state.ToggleTool(EditorAdjustmentTool.Lens, isHdrEditing: false));
        Assert.False(state.ExpandedGroups.Contains(EditorAdjustmentGroup.Geometry));

        // Strength is never expanded as an inline tool.
        Assert.False(state.ToggleTool(EditorAdjustmentTool.Strength, isHdrEditing: false));
        Assert.False(state.EnsureToolExpanded(EditorAdjustmentTool.Strength, isHdrEditing: false));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.Strength));

        // Co-expand multiple tools inside Light (Exposure + Contrast + ToneCurve).
        Assert.True(state.ToggleTool(EditorAdjustmentTool.Contrast, isHdrEditing: false));
        Assert.True(state.ToggleTool(EditorAdjustmentTool.ToneCurve, isHdrEditing: false));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Exposure, null, EditorAdjustmentTool.ToneCurve));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Contrast, null, EditorAdjustmentTool.ToneCurve));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.ToneCurve, null, EditorAdjustmentTool.ToneCurve));

        // Co-expand multiple tools inside Color (WhiteBalance + Hsl + ColorGrading).
        Assert.True(state.ToggleTool(EditorAdjustmentTool.Hsl, isHdrEditing: false));
        Assert.True(state.ToggleTool(EditorAdjustmentTool.ColorGrading, isHdrEditing: false));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.WhiteBalance));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Hsl));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.ColorGrading));

        // Co-expand Vignette + Grain simultaneously inside Effects.
        Assert.True(state.ToggleTool(EditorAdjustmentTool.Vignette, isHdrEditing: false));
        Assert.True(state.ToggleTool(EditorAdjustmentTool.Grain, isHdrEditing: false));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Vignette));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Grain));

        // EnsureToolExpanded adds without toggling off an already expanded tool.
        Assert.True(state.EnsureToolExpanded(EditorAdjustmentTool.Grain, isHdrEditing: false));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Grain));

        // Collapsing a single tool keeps sibling tools and groups intact.
        Assert.False(state.ToggleTool(EditorAdjustmentTool.Contrast, isHdrEditing: false));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.Contrast));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Exposure));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.ToneCurve));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Hsl));

        // Collapsing a group removes only that group and its tools, keeping others intact.
        var collapseColor = state.ToggleGroup(EditorAdjustmentGroup.Color, isHdrEditing: false);
        Assert.False(collapseColor.Expanded);
        Assert.Equal(EditorAdjustmentGroup.Looks, collapseColor.PrimaryGroup);
        Assert.False(state.ExpandedGroups.Contains(EditorAdjustmentGroup.Color));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.WhiteBalance));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.Hsl));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.ColorGrading));
        Assert.True(state.ExpandedGroups.Contains(EditorAdjustmentGroup.Light));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.ToneCurve));
        Assert.True(state.ExpandedGroups.Contains(EditorAdjustmentGroup.Effects));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Vignette));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Grain));
    }

    [Fact]
    public void ModalSuspendAndRestorePreservesOriginalSnapshotAcrossChainedTransitions()
    {
        var state = new InspectorExpansionState();
        state.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure, inModalMode: false);
        state.ToggleTool(EditorAdjustmentTool.ToneCurve, isHdrEditing: false);
        state.ToggleGroup(EditorAdjustmentGroup.Color, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.Hsl, isHdrEditing: false);

        // Enter LocalMasks -> captures snapshot.
        state.SuspendForModal(EditorAdjustmentGroup.Color, EditorAdjustmentTool.Hsl);
        Assert.Empty(state.ExpandedGroups);
        Assert.Empty(state.ExpandedTools);
        Assert.NotNull(state.SuspendedSnapshot);

        // Chain into SpotHeal -> then QuickPresets -> then Geometry without overwriting original snapshot.
        state.SuspendForModal(null, EditorAdjustmentTool.Exposure);
        state.SuspendForModal(EditorAdjustmentGroup.Looks, EditorAdjustmentTool.Film);
        state.SuspendForModal(EditorAdjustmentGroup.Geometry, EditorAdjustmentTool.Geometry);

        var restored = state.RestoreFromModal(isHdrEditing: false);
        Assert.NotNull(restored);
        Assert.Null(state.SuspendedSnapshot);
        Assert.Equal(EditorAdjustmentGroup.Color, restored!.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Hsl, restored.PrimaryTool);
        Assert.Equal(
            new[] { EditorAdjustmentGroup.Light, EditorAdjustmentGroup.Color },
            state.ExpandedGroups.OrderBy(g => (int)g).ToArray());
        Assert.Equal(
            new[]
            {
                EditorAdjustmentTool.Exposure,
                EditorAdjustmentTool.ToneCurve,
                EditorAdjustmentTool.WhiteBalance,
                EditorAdjustmentTool.Hsl
            },
            state.ExpandedTools.OrderBy(t => (int)t).ToArray());

        // RestoreFromModalAndEnsureGroup restores original groups and ensures clicked group is open.
        state.SuspendForModal(EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure);
        var ensured = state.RestoreFromModalAndEnsureGroup(EditorAdjustmentGroup.Effects, isHdrEditing: false);
        Assert.Null(state.SuspendedSnapshot);
        Assert.Equal(EditorAdjustmentGroup.Effects, ensured.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Clarity, ensured.PrimaryTool);
        Assert.Equal(
            new[] { EditorAdjustmentGroup.Light, EditorAdjustmentGroup.Color, EditorAdjustmentGroup.Effects },
            state.ExpandedGroups.OrderBy(g => (int)g).ToArray());
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.ToneCurve));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Hsl));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Clarity));

        // Exiting modal by clicking a group already inside snapshot keeps its existing expanded tool without collapsing it.
        state.ToggleTool(EditorAdjustmentTool.WhiteBalance, isHdrEditing: false);
        state.SuspendForModal(EditorAdjustmentGroup.Effects, EditorAdjustmentTool.Clarity);
        var ensuredExisting = state.RestoreFromModalAndEnsureGroup(EditorAdjustmentGroup.Color, isHdrEditing: false);
        Assert.Equal(EditorAdjustmentGroup.Color, ensuredExisting.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Hsl, ensuredExisting.PrimaryTool);
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.WhiteBalance));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Hsl));

        // All-collapsed state stays all-collapsed after modal exit.
        var emptyState = new InspectorExpansionState();
        emptyState.SetMode(InspectorExpansionMode.MultiByType, null, EditorAdjustmentTool.Exposure, inModalMode: false);
        emptyState.SuspendForModal(null, EditorAdjustmentTool.Exposure);
        var restoredEmpty = emptyState.RestoreFromModal(isHdrEditing: false);
        Assert.NotNull(restoredEmpty);
        Assert.Null(restoredEmpty!.PrimaryGroup);
        Assert.Empty(emptyState.ExpandedGroups);
        Assert.Empty(emptyState.ExpandedTools);
    }

    [Fact]
    public void SwitchingToMultiWhileInModalSeedsDefaultSnapshotAndKeepsLiveSetsEmpty()
    {
        var state = new InspectorExpansionState();
        var (group, tool) = state.SetMode(
            InspectorExpansionMode.MultiByType,
            EditorAdjustmentGroup.Geometry,
            EditorAdjustmentTool.Geometry,
            inModalMode: true);

        Assert.Equal(EditorAdjustmentGroup.Geometry, group);
        Assert.Equal(EditorAdjustmentTool.Geometry, tool);
        Assert.Empty(state.ExpandedGroups);
        Assert.Empty(state.ExpandedTools);
        Assert.NotNull(state.SuspendedSnapshot);

        var restored = state.RestoreFromModal(isHdrEditing: false);
        Assert.NotNull(restored);
        Assert.Equal(EditorAdjustmentGroup.Light, restored!.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Exposure, restored.PrimaryTool);
        Assert.True(state.ExpandedGroups.Contains(EditorAdjustmentGroup.Light));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Exposure));
    }

    [Fact]
    public void NormalizePrunesHdrRenditionInSdrAndSdrOnlyToolsInHdrForLiveAndSuspendedState()
    {
        var state = new InspectorExpansionState();
        state.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure, inModalMode: false);
        state.ToggleTool(EditorAdjustmentTool.HdrPeakLimit, isHdrEditing: true);
        state.ToggleTool(EditorAdjustmentTool.HdrSdrExposure, isHdrEditing: true);
        Assert.True(state.ExpandedGroups.Contains(EditorAdjustmentGroup.HdrRendition));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.HdrPeakLimit));

        // Prune HdrRendition from live state when returning to SDR.
        state.Normalize(isHdrEditing: false);
        Assert.False(state.ExpandedGroups.Contains(EditorAdjustmentGroup.HdrRendition));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.HdrPeakLimit));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.HdrSdrExposure));
        Assert.True(state.ExpandedGroups.Contains(EditorAdjustmentGroup.Light));

        // Prune HdrRendition from SuspendedSnapshot when returning to SDR while inside a modal.
        state.ToggleTool(EditorAdjustmentTool.HdrPeakLimit, isHdrEditing: true);
        state.SuspendForModal(EditorAdjustmentGroup.HdrRendition, EditorAdjustmentTool.HdrPeakLimit);
        Assert.True(state.SuspendedSnapshot!.Groups.Contains(EditorAdjustmentGroup.HdrRendition));
        state.Normalize(isHdrEditing: false);
        Assert.False(state.SuspendedSnapshot!.Groups.Contains(EditorAdjustmentGroup.HdrRendition));
        Assert.False(state.SuspendedSnapshot!.Tools.Contains(EditorAdjustmentTool.HdrPeakLimit));
        Assert.Equal(EditorAdjustmentGroup.Light, state.SuspendedSnapshot!.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Exposure, state.SuspendedSnapshot!.PrimaryTool);

        var restoredSdr = state.RestoreFromModal(isHdrEditing: false);
        Assert.NotNull(restoredSdr);
        Assert.False(state.ExpandedGroups.Contains(EditorAdjustmentGroup.HdrRendition));

        // Prune SDR-only tools when entering HDR (both live and suspended).
        state.ToggleTool(EditorAdjustmentTool.Film, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.MasterRecipe, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.WhiteBalance, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.PointColor, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.SelectiveColor, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.BwMixer, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.CameraCalibration, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.Clarity, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.Texture, isHdrEditing: false);

        state.Normalize(isHdrEditing: true);
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.Film));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.MasterRecipe));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.PointColor));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.SelectiveColor));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.BwMixer));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.CameraCalibration));
        Assert.False(state.ExpandedTools.Contains(EditorAdjustmentTool.Texture));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Exposure));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.WhiteBalance));
        Assert.True(state.ExpandedTools.Contains(EditorAdjustmentTool.Clarity));

        // Disallow expanding SDR-only tools directly in HDR.
        Assert.False(state.ToggleTool(EditorAdjustmentTool.PointColor, isHdrEditing: true));
        Assert.False(state.EnsureToolExpanded(EditorAdjustmentTool.Texture, isHdrEditing: true));
        Assert.False(state.ToggleTool(EditorAdjustmentTool.HdrPeakLimit, isHdrEditing: false));

        // HdrRendition-only live state falls back to Light + Exposure when leaving HDR.
        var hdrOnlyLive = new InspectorExpansionState();
        hdrOnlyLive.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.HdrRendition, EditorAdjustmentTool.HdrPeakLimit, inModalMode: false);
        hdrOnlyLive.Normalize(isHdrEditing: false);
        Assert.Equal([EditorAdjustmentGroup.Light], hdrOnlyLive.ExpandedGroups);
        Assert.Equal([EditorAdjustmentTool.Exposure], hdrOnlyLive.ExpandedTools);
        Assert.Equal(EditorAdjustmentGroup.Light, hdrOnlyLive.PrimaryGroup);

        // HdrRendition-only suspended snapshot also falls back to Light + Exposure when leaving HDR.
        var hdrOnlySuspended = new InspectorExpansionState();
        hdrOnlySuspended.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.HdrRendition, EditorAdjustmentTool.HdrPeakLimit, inModalMode: false);
        hdrOnlySuspended.SuspendForModal(EditorAdjustmentGroup.HdrRendition, EditorAdjustmentTool.HdrPeakLimit);
        hdrOnlySuspended.Normalize(isHdrEditing: false);
        Assert.NotNull(hdrOnlySuspended.SuspendedSnapshot);
        Assert.Equal([EditorAdjustmentGroup.Light], hdrOnlySuspended.SuspendedSnapshot!.Groups);
        Assert.Equal([EditorAdjustmentTool.Exposure], hdrOnlySuspended.SuspendedSnapshot!.Tools);
        Assert.Equal(EditorAdjustmentGroup.Light, hdrOnlySuspended.SuspendedSnapshot!.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Exposure, hdrOnlySuspended.SuspendedSnapshot!.PrimaryTool);

        // SDR -> HDR snapshot normalization does not silently select a collapsed sibling tool.
        var sdrOnlyToolSnap = new InspectorExpansionState();
        sdrOnlyToolSnap.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure, inModalMode: false);
        sdrOnlyToolSnap.ToggleTool(EditorAdjustmentTool.PointColor, isHdrEditing: false);
        sdrOnlyToolSnap.SuspendForModal(EditorAdjustmentGroup.Color, EditorAdjustmentTool.PointColor);
        sdrOnlyToolSnap.Normalize(isHdrEditing: true);
        Assert.NotNull(sdrOnlyToolSnap.SuspendedSnapshot);
        Assert.False(sdrOnlyToolSnap.SuspendedSnapshot!.Tools.Contains(EditorAdjustmentTool.WhiteBalance));
        Assert.Equal(EditorAdjustmentGroup.Light, sdrOnlyToolSnap.SuspendedSnapshot!.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Exposure, sdrOnlyToolSnap.SuspendedSnapshot!.PrimaryTool);

        // Controller exiting LocalMasks/SpotHeal automatically on entering HDR restores suspended snapshot.
        var root = CreateTempDirectory();
        try
        {
            var presetStore = new AdjustmentPresetStore(Path.Combine(root, "presets"));
            var controller = new InspectorToolController(presetStore, Path.Combine(root, "recent.json"));
            controller.SetExpansionMode(InspectorExpansionMode.MultiByType, isHdrEditing: false);
            controller.ToggleGroupMulti(EditorAdjustmentGroup.Color, isHdrEditing: false);
            controller.SuspendForModal();
            controller.ToolMode = EditorToolMode.LocalMasks;
            controller.NormalizeExpansion(isHdrEditing: true);
            Assert.NotEqual(EditorToolMode.LocalMasks, controller.ToolMode);
            Assert.Null(controller.Expansion.SuspendedSnapshot);
            Assert.True(controller.IsGroupExpanded(EditorAdjustmentGroup.Light));
            Assert.True(controller.IsGroupExpanded(EditorAdjustmentGroup.Color));
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [Fact]
    public void SwitchingMultiByTypeBackToExclusiveCollapsesToPrimaryGroupAndTool()
    {
        // Prefers currentGroup and currentTool when still expanded.
        var state = new InspectorExpansionState();
        state.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure, inModalMode: false);
        state.ToggleGroup(EditorAdjustmentGroup.Color, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.Hsl, isHdrEditing: false);

        var (primaryGroup, primaryTool) = state.SetMode(
            InspectorExpansionMode.Exclusive,
            EditorAdjustmentGroup.Color,
            EditorAdjustmentTool.Hsl,
            inModalMode: false);
        Assert.Equal(EditorAdjustmentGroup.Color, primaryGroup);
        Assert.Equal(EditorAdjustmentTool.Hsl, primaryTool);
        Assert.Empty(state.ExpandedGroups);
        Assert.Empty(state.ExpandedTools);
        Assert.Null(state.SuspendedSnapshot);

        // Falls back to first canonical group and first canonical expanded tool in that group.
        state.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.Light, EditorAdjustmentTool.Contrast, inModalMode: false);
        state.ToggleGroup(EditorAdjustmentGroup.Detail, isHdrEditing: false);
        (primaryGroup, primaryTool) = state.SetMode(
            InspectorExpansionMode.Exclusive,
            EditorAdjustmentGroup.Effects,
            EditorAdjustmentTool.Clarity,
            inModalMode: false);
        Assert.Equal(EditorAdjustmentGroup.Light, primaryGroup);
        Assert.Equal(EditorAdjustmentTool.Contrast, primaryTool);

        // Falls back to DefaultTool when primary group has zero expanded tools.
        state.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.Color, EditorAdjustmentTool.Hsl, inModalMode: false);
        state.ToggleTool(EditorAdjustmentTool.Hsl, isHdrEditing: false);
        (primaryGroup, primaryTool) = state.SetMode(
            InspectorExpansionMode.Exclusive,
            EditorAdjustmentGroup.Color,
            EditorAdjustmentTool.Hsl,
            inModalMode: false);
        Assert.Equal(EditorAdjustmentGroup.Color, primaryGroup);
        Assert.Equal(EditorAdjustmentTool.WhiteBalance, primaryTool);

        // Preserves all-collapsed state when no groups were expanded.
        state.SetMode(InspectorExpansionMode.MultiByType, null, EditorAdjustmentTool.Exposure, inModalMode: false);
        (primaryGroup, primaryTool) = state.SetMode(
            InspectorExpansionMode.Exclusive,
            EditorAdjustmentGroup.Light,
            EditorAdjustmentTool.Exposure,
            inModalMode: false);
        Assert.Null(primaryGroup);
        Assert.Equal(EditorAdjustmentTool.Exposure, primaryTool);

        // Keeps active modal selection intact when switching back to Exclusive while inside a modal.
        state.SetMode(InspectorExpansionMode.MultiByType, EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure, inModalMode: false);
        state.SuspendForModal(EditorAdjustmentGroup.Light, EditorAdjustmentTool.Exposure);
        (primaryGroup, primaryTool) = state.SetMode(
            InspectorExpansionMode.Exclusive,
            EditorAdjustmentGroup.Geometry,
            EditorAdjustmentTool.Geometry,
            inModalMode: true);
        Assert.Equal(EditorAdjustmentGroup.Geometry, primaryGroup);
        Assert.Equal(EditorAdjustmentTool.Geometry, primaryTool);
        Assert.Null(state.SuspendedSnapshot);
    }

    [Fact]
    public void PreferenceStoreRoundTripsAndFallsBackSafelyOnInvalidInputs()
    {
        var root = CreateTempDirectory();
        try
        {
            var path = Path.Combine(root, "inspector-preferences.json");
            var store = new InspectorPreferenceStore(path);

            // Missing file defaults to Exclusive.
            Assert.Equal("exclusive", store.Read().ExpansionMode);
            Assert.Equal(InspectorExpansionMode.Exclusive, store.ReadMode());

            // Round-trip MultiByType.
            store.SaveMode(InspectorExpansionMode.MultiByType);
            Assert.True(File.Exists(path));
            Assert.Equal("multiByType", store.Read().ExpansionMode);
            Assert.Equal(InspectorExpansionMode.MultiByType, store.ReadMode());
            Assert.Contains("\"expansionMode\":\"multiByType\"", File.ReadAllText(path), StringComparison.Ordinal);

            // Round-trip Exclusive.
            store.Save(new InspectorPreference("exclusive"));
            Assert.Equal(InspectorExpansionMode.Exclusive, store.ReadMode());

            // Case-insensitive property & value accepted.
            File.WriteAllText(path, "{\"ExpansionMode\":\"MULTIBYTYPE\"}", Encoding.UTF8);
            Assert.Equal(InspectorExpansionMode.MultiByType, store.ReadMode());

            // Unknown value falls back to Exclusive.
            File.WriteAllText(path, "{\"expansionMode\":\"mosaic\"}", Encoding.UTF8);
            Assert.Equal(InspectorExpansionMode.Exclusive, store.ReadMode());

            // Null literal / null property fall back to Exclusive.
            File.WriteAllText(path, "null", Encoding.UTF8);
            Assert.Equal(InspectorExpansionMode.Exclusive, store.ReadMode());
            File.WriteAllText(path, "{\"expansionMode\":null}", Encoding.UTF8);
            Assert.Equal(InspectorExpansionMode.Exclusive, store.ReadMode());

            // Corrupt JSON falls back to Exclusive.
            File.WriteAllText(path, "{not valid json", Encoding.UTF8);
            Assert.Equal(InspectorExpansionMode.Exclusive, store.ReadMode());

            // Oversized (> 16384 bytes) file falls back to Exclusive.
            var oversized = "{\"expansionMode\":\"multiByType\",\"pad\":\"" + new string('a', 17000) + "\"}";
            File.WriteAllText(path, oversized, Encoding.UTF8);
            Assert.Equal(InspectorExpansionMode.Exclusive, store.ReadMode());

            // AppPaths exposes expected filename under isolated root.
            var isolatedPaths = AppPaths.CreateIsolated(root);
            Assert.Equal(Path.Combine(isolatedPaths.Root, "inspector-preferences.json"), isolatedPaths.InspectorPreferencesPath);
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [Fact]
    public void InspectorToolControllerIntegratesMultiExpandAndEndTransformRestore()
    {
        var root = CreateTempDirectory();
        try
        {
            var inspector = new InspectorToolController(
                new AdjustmentPresetStore(Path.Combine(root, "presets")),
                Path.Combine(root, "recent-looks.json"));

            // Exclusive defaults.
            Assert.Equal(InspectorExpansionMode.Exclusive, inspector.ExpansionMode);
            Assert.False(inspector.IsMultiExpandActive);
            Assert.True(inspector.IsGroupExpanded(EditorAdjustmentGroup.Light));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.Exposure));
            Assert.False(inspector.IsToolExpanded(EditorAdjustmentTool.Contrast));

            // Switch to MultiByType and expand Color (WhiteBalance + Hsl) alongside Light (Exposure + ToneCurve).
            inspector.SetExpansionMode(InspectorExpansionMode.MultiByType, isHdrEditing: false);
            Assert.True(inspector.IsMultiExpandActive);
            inspector.ToggleToolMulti(EditorAdjustmentTool.ToneCurve, isHdrEditing: false);
            inspector.ToggleGroupMulti(EditorAdjustmentGroup.Color, isHdrEditing: false);
            inspector.ToggleToolMulti(EditorAdjustmentTool.Hsl, isHdrEditing: false);

            Assert.True(inspector.IsGroupExpanded(EditorAdjustmentGroup.Light));
            Assert.True(inspector.IsGroupExpanded(EditorAdjustmentGroup.Color));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.Exposure));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.ToneCurve));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.WhiteBalance));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.Hsl));

            // Enter LocalMasks -> suppresses co-expandable groups/tools and preserves snapshot through SpotHeal & Geometry.
            inspector.SuspendForModal();
            inspector.ExpandedGroup = null;
            inspector.ToolMode = EditorToolMode.LocalMasks;
            Assert.True(inspector.IsModalMode);
            Assert.False(inspector.IsMultiExpandActive);
            Assert.False(inspector.IsGroupExpanded(EditorAdjustmentGroup.Light));
            Assert.False(inspector.IsToolExpanded(EditorAdjustmentTool.Hsl));

            inspector.SuspendForModal();
            inspector.ToolMode = EditorToolMode.SpotHeal;
            inspector.SuspendForModal();
            inspector.ToolMode = EditorToolMode.Geometry;
            inspector.ExpandedGroup = EditorAdjustmentGroup.Geometry;
            Assert.True(inspector.IsGroupExpanded(EditorAdjustmentGroup.Geometry));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.Geometry));
            Assert.False(inspector.IsToolExpanded(EditorAdjustmentTool.Hsl));

            // EndTransformToolState restores original pre-modal co-expanded snapshot.
            inspector.EndTransformToolState(isHdrEditing: false);
            Assert.True(inspector.IsMultiExpandActive);
            Assert.True(inspector.IsGroupExpanded(EditorAdjustmentGroup.Light));
            Assert.True(inspector.IsGroupExpanded(EditorAdjustmentGroup.Color));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.Exposure));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.ToneCurve));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.WhiteBalance));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.Hsl));
            Assert.Equal(EditorAdjustmentTool.Hsl, inspector.CurrentTool);

            // EndTransformToolState honors QuickPresetsVisible without dropping suspended snapshot.
            inspector.SuspendForModal();
            inspector.QuickPresetsVisible = true;
            inspector.ToolMode = EditorToolMode.Geometry;
            inspector.ExpandedGroup = EditorAdjustmentGroup.Geometry;
            inspector.EndTransformToolState(isHdrEditing: false);
            Assert.Equal(EditorAdjustmentGroup.Looks, inspector.ExpandedGroup);
            Assert.NotNull(inspector.Expansion.SuspendedSnapshot);

            inspector.QuickPresetsVisible = false;
            inspector.RestoreFromModalAndApply(isHdrEditing: false);
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.ToneCurve));
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.Hsl));

            // HDR normalization via controller drops SDR-only tools and HdrRendition on return to SDR.
            inspector.ToggleToolMulti(EditorAdjustmentTool.PointColor, isHdrEditing: false);
            Assert.True(inspector.IsToolExpanded(EditorAdjustmentTool.PointColor));
            inspector.NormalizeExpansion(isHdrEditing: true);
            Assert.False(inspector.IsToolExpanded(EditorAdjustmentTool.PointColor));
            inspector.ToggleToolMulti(EditorAdjustmentTool.HdrPeakLimit, isHdrEditing: true);
            Assert.True(inspector.IsGroupExpanded(EditorAdjustmentGroup.HdrRendition));
            inspector.NormalizeExpansion(isHdrEditing: false);
            Assert.False(inspector.IsGroupExpanded(EditorAdjustmentGroup.HdrRendition));
            Assert.NotEqual(EditorAdjustmentGroup.HdrRendition, inspector.ExpandedGroup);

            // Collapsing back to Exclusive keeps single primary group/tool.
            inspector.SetExpansionMode(InspectorExpansionMode.Exclusive, isHdrEditing: false);
            Assert.Equal(InspectorExpansionMode.Exclusive, inspector.ExpansionMode);
            Assert.False(inspector.IsMultiExpandActive);
            Assert.NotNull(inspector.ExpandedGroup);
            Assert.True(inspector.IsToolExpanded(inspector.CurrentTool));
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [Fact]
    public void GroupExclusiveKeepsSingleMajorGroupWhileCoExpandingAndRememberingSubTools()
    {
        var state = new InspectorExpansionState();
        var (seededGroup, seededTool) = state.SetMode(
            InspectorExpansionMode.GroupExclusive,
            EditorAdjustmentGroup.Light,
            EditorAdjustmentTool.Exposure,
            inModalMode: false);

        Assert.Equal(InspectorExpansionMode.GroupExclusive, state.Mode);
        Assert.Equal(EditorAdjustmentGroup.Light, seededGroup);
        Assert.Equal(EditorAdjustmentTool.Exposure, seededTool);
        Assert.Equal(new[] { EditorAdjustmentGroup.Light }, state.ExpandedGroups.ToArray());

        // Co-expand Contrast and ToneCurve inside Light while Light remains the sole expanded group.
        Assert.True(state.ToggleTool(EditorAdjustmentTool.Contrast, isHdrEditing: false));
        Assert.True(state.ToggleTool(EditorAdjustmentTool.ToneCurve, isHdrEditing: false));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Exposure, EditorAdjustmentGroup.Light, EditorAdjustmentTool.ToneCurve));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Contrast, EditorAdjustmentGroup.Light, EditorAdjustmentTool.ToneCurve));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.ToneCurve, EditorAdjustmentGroup.Light, EditorAdjustmentTool.ToneCurve));

        // Switching to Color collapses Light as the active major group while co-expanding WhiteBalance + Hsl inside Color.
        var switchColor = state.ToggleGroup(EditorAdjustmentGroup.Color, isHdrEditing: false);
        Assert.True(switchColor.Expanded);
        Assert.Equal(new[] { EditorAdjustmentGroup.Color }, state.ExpandedGroups.ToArray());
        Assert.False(state.IsGroupExpanded(EditorAdjustmentGroup.Light, EditorAdjustmentGroup.Color));
        Assert.False(state.IsToolExpanded(EditorAdjustmentTool.ToneCurve, EditorAdjustmentGroup.Color, EditorAdjustmentTool.WhiteBalance));
        Assert.True(state.ToggleTool(EditorAdjustmentTool.Hsl, isHdrEditing: false));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.WhiteBalance, EditorAdjustmentGroup.Color, EditorAdjustmentTool.Hsl));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Hsl, EditorAdjustmentGroup.Color, EditorAdjustmentTool.Hsl));

        // Returning to Light restores Light's previously co-expanded sub-tools (Exposure + Contrast + ToneCurve).
        var returnLight = state.ToggleGroup(EditorAdjustmentGroup.Light, isHdrEditing: false);
        Assert.True(returnLight.Expanded);
        Assert.NotNull(returnLight.PrimaryTool);
        Assert.Equal(new[] { EditorAdjustmentGroup.Light }, state.ExpandedGroups.ToArray());
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Exposure, EditorAdjustmentGroup.Light, returnLight.PrimaryTool!.Value));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.Contrast, EditorAdjustmentGroup.Light, returnLight.PrimaryTool!.Value));
        Assert.True(state.IsToolExpanded(EditorAdjustmentTool.ToneCurve, EditorAdjustmentGroup.Light, returnLight.PrimaryTool!.Value));
    }

    [Fact]
    public void MultiByTypeCollapsingLastOpenToolInActiveGroupFallsBackToAnotherExpandedGroup()
    {
        var state = new InspectorExpansionState();
        state.SetMode(
            InspectorExpansionMode.MultiByType,
            EditorAdjustmentGroup.Light,
            EditorAdjustmentTool.ToneCurve,
            inModalMode: false);

        state.ToggleGroup(EditorAdjustmentGroup.Color, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.Hsl, EditorAdjustmentTool.WhiteBalance, isHdrEditing: false);
        Assert.Equal(EditorAdjustmentGroup.Color, state.PrimaryGroup);

        // Collapsing a non-active tool in another group keeps active PrimaryGroup and ActiveTool unchanged.
        state.ToggleGroup(EditorAdjustmentGroup.Effects, isHdrEditing: false);
        state.ToggleTool(EditorAdjustmentTool.Vignette, EditorAdjustmentTool.Clarity, isHdrEditing: false);
        var collapseInactive = state.ToggleTool(EditorAdjustmentTool.Hsl, EditorAdjustmentTool.Vignette, isHdrEditing: false);
        Assert.False(collapseInactive.Expanded);
        Assert.Equal(EditorAdjustmentGroup.Effects, collapseInactive.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Vignette, collapseInactive.ActiveTool);

        // Re-activate Color with WhiteBalance + Hsl open; collapsing Hsl falls back to sibling WhiteBalance first.
        var reopenHsl = state.ToggleTool(EditorAdjustmentTool.Hsl, collapseInactive.ActiveTool, isHdrEditing: false);
        Assert.True(reopenHsl.Expanded);
        Assert.Equal(EditorAdjustmentGroup.Color, reopenHsl.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.Hsl, reopenHsl.ActiveTool);

        var collapseToSibling = state.ToggleTool(EditorAdjustmentTool.Hsl, reopenHsl.ActiveTool, isHdrEditing: false);
        Assert.False(collapseToSibling.Expanded);
        Assert.Equal(EditorAdjustmentGroup.Color, collapseToSibling.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.WhiteBalance, collapseToSibling.ActiveTool);

        // Collapsing the LAST open tool in Color keeps Color group expanded while falling back ActiveTool & PrimaryGroup to Light's ToneCurve.
        var collapseLastInColor = state.ToggleTool(EditorAdjustmentTool.WhiteBalance, collapseToSibling.ActiveTool, isHdrEditing: false);
        Assert.False(collapseLastInColor.Expanded);
        Assert.True(state.ExpandedGroups.Contains(EditorAdjustmentGroup.Color));
        Assert.Equal(EditorAdjustmentGroup.Light, collapseLastInColor.PrimaryGroup);
        Assert.Equal(EditorAdjustmentGroup.Light, state.PrimaryGroup);
        Assert.Equal(EditorAdjustmentTool.ToneCurve, collapseLastInColor.ActiveTool);

        // Controller integration: ToggleToolMulti updates CurrentTool and ExpandedGroup identically.
        var root = CreateTempDirectory();
        try
        {
            var controller = new InspectorToolController(
                new AdjustmentPresetStore(Path.Combine(root, "presets")),
                Path.Combine(root, "recent.json"));
            controller.SetExpansionMode(InspectorExpansionMode.MultiByType, isHdrEditing: false);
            controller.ToggleToolMulti(EditorAdjustmentTool.ToneCurve, isHdrEditing: false);
            controller.ToggleToolMulti(EditorAdjustmentTool.Exposure, isHdrEditing: false); // collapse default Exposure so ToneCurve is sole open tool in Light
            controller.ToggleGroupMulti(EditorAdjustmentGroup.Color, isHdrEditing: false);
            Assert.Equal(EditorAdjustmentGroup.Color, controller.ExpandedGroup);
            Assert.Equal(EditorAdjustmentTool.WhiteBalance, controller.CurrentTool);

            controller.ToggleToolMulti(EditorAdjustmentTool.WhiteBalance, isHdrEditing: false);
            Assert.True(controller.IsGroupExpanded(EditorAdjustmentGroup.Color));
            Assert.Equal(EditorAdjustmentGroup.Light, controller.ExpandedGroup);
            Assert.Equal(EditorAdjustmentGroup.Light, controller.Expansion.PrimaryGroup);
            Assert.Equal(EditorAdjustmentTool.ToneCurve, controller.CurrentTool);

            // GroupExclusive must NOT jump to a remembered tool in an inactive group when collapsing the last open tool.
            controller.SetExpansionMode(InspectorExpansionMode.GroupExclusive, isHdrEditing: false);
            controller.ToggleGroupMulti(EditorAdjustmentGroup.Color, isHdrEditing: false);
            Assert.Equal(EditorAdjustmentGroup.Color, controller.ExpandedGroup);
            Assert.Equal(EditorAdjustmentTool.WhiteBalance, controller.CurrentTool);
            controller.ToggleToolMulti(EditorAdjustmentTool.WhiteBalance, isHdrEditing: false);
            Assert.Equal(EditorAdjustmentGroup.Color, controller.ExpandedGroup);
            Assert.Equal(EditorAdjustmentTool.WhiteBalance, controller.CurrentTool);
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }
}
