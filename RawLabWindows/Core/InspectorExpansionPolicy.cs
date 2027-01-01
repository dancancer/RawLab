using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace RawLab.Windows;

public enum InspectorExpansionMode
{
    Exclusive,
    GroupExclusive,
    MultiByType
}

public enum AdjustmentExpansionCategory
{
    CoExpandable,
    ModalExclusive
}

public static class InspectorExpansionRules
{
    public static bool AllowsToolCoExpansion(InspectorExpansionMode mode) =>
        mode != InspectorExpansionMode.Exclusive;

    public static bool AllowsGroupCoExpansion(InspectorExpansionMode mode) =>
        mode == InspectorExpansionMode.MultiByType;

    public static AdjustmentExpansionCategory CategoryFor(EditorAdjustmentGroup group) => group switch
    {
        EditorAdjustmentGroup.Geometry => AdjustmentExpansionCategory.ModalExclusive,
        EditorAdjustmentGroup.Looks or
        EditorAdjustmentGroup.Light or
        EditorAdjustmentGroup.Color or
        EditorAdjustmentGroup.Effects or
        EditorAdjustmentGroup.Detail or
        EditorAdjustmentGroup.HdrRendition => AdjustmentExpansionCategory.CoExpandable,
        _ => throw new ArgumentOutOfRangeException(nameof(group))
    };

    public static bool IsCoExpandable(EditorAdjustmentGroup group) =>
        CategoryFor(group) == AdjustmentExpansionCategory.CoExpandable;

    public static bool UsesCanvasProbe(EditorAdjustmentTool tool) => tool is
        EditorAdjustmentTool.WhiteBalance or
        EditorAdjustmentTool.PointColor or
        EditorAdjustmentTool.Hsl or
        EditorAdjustmentTool.ToneCurve;

    public static bool IsToolAvailableInHdr(EditorAdjustmentTool tool) =>
        Enum.IsDefined(tool) && tool is not (
            EditorAdjustmentTool.Film or
            EditorAdjustmentTool.MasterRecipe or
            EditorAdjustmentTool.Strength or
            EditorAdjustmentTool.PointColor or
            EditorAdjustmentTool.SelectiveColor or
            EditorAdjustmentTool.BwMixer or
            EditorAdjustmentTool.CameraCalibration or
            EditorAdjustmentTool.Texture or
            EditorAdjustmentTool.Halation or
            EditorAdjustmentTool.Bloom or
            EditorAdjustmentTool.Lens);

    public static bool IsInlineSingleParameter(EditorAdjustmentTool tool) => tool is
        EditorAdjustmentTool.Exposure or
        EditorAdjustmentTool.Highlights or
        EditorAdjustmentTool.Shadows or
        EditorAdjustmentTool.BlackPoint or
        EditorAdjustmentTool.WhitePoint or
        EditorAdjustmentTool.Contrast or
        EditorAdjustmentTool.Saturation or
        EditorAdjustmentTool.Vibrance or
        EditorAdjustmentTool.Clarity or
        EditorAdjustmentTool.Dehaze or
        EditorAdjustmentTool.Texture or
        EditorAdjustmentTool.HdrPeakLimit or
        EditorAdjustmentTool.HdrSdrExposure or
        EditorAdjustmentTool.HdrSdrContrast or
        EditorAdjustmentTool.HdrSdrSaturation;

    public static string TitleKey(InspectorExpansionMode mode) => mode switch
    {
        InspectorExpansionMode.GroupExclusive => "仅大类互斥（细项可多开）",
        InspectorExpansionMode.MultiByType => "并行（按类型展开）",
        _ => "全部互斥（单项展开）"
    };

    public static string Serialize(InspectorExpansionMode mode) => mode switch
    {
        InspectorExpansionMode.GroupExclusive => "groupExclusive",
        InspectorExpansionMode.MultiByType => "multiByType",
        _ => "exclusive"
    };

    public static InspectorExpansionMode Parse(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw)) return InspectorExpansionMode.Exclusive;
        return raw.Trim().ToLowerInvariant() switch
        {
            "multibytype" or "multi_by_type" or "multi" => InspectorExpansionMode.MultiByType,
            "groupexclusive" or "group_exclusive" or "group" => InspectorExpansionMode.GroupExclusive,
            "exclusive" => InspectorExpansionMode.Exclusive,
            _ => InspectorExpansionMode.Exclusive
        };
    }
}

public sealed record InspectorExpansionSnapshot(
    IReadOnlySet<EditorAdjustmentGroup> Groups,
    IReadOnlySet<EditorAdjustmentTool> Tools,
    EditorAdjustmentGroup? PrimaryGroup,
    EditorAdjustmentTool PrimaryTool);

public sealed class InspectorExpansionState
{
    private InspectorExpansionMode mode = InspectorExpansionMode.Exclusive;
    private readonly HashSet<EditorAdjustmentGroup> expandedGroups = [];
    private readonly HashSet<EditorAdjustmentTool> expandedTools = [];
    private InspectorExpansionSnapshot? suspendedSnapshot;
    private EditorAdjustmentGroup? primaryGroup;

    public InspectorExpansionMode Mode => mode;
    public IReadOnlySet<EditorAdjustmentGroup> ExpandedGroups => expandedGroups;
    public IReadOnlySet<EditorAdjustmentTool> ExpandedTools => expandedTools;
    public InspectorExpansionSnapshot? SuspendedSnapshot => suspendedSnapshot;
    public EditorAdjustmentGroup? PrimaryGroup => primaryGroup;

    public (EditorAdjustmentGroup? PrimaryGroup, EditorAdjustmentTool PrimaryTool) SetMode(
        InspectorExpansionMode nextMode,
        EditorAdjustmentGroup? currentGroup,
        EditorAdjustmentTool currentTool,
        bool inModalMode)
    {
        if (!Enum.IsDefined(nextMode))
            throw new ArgumentOutOfRangeException(nameof(nextMode));
        if (nextMode == mode)
            return (currentGroup, currentTool);

        var previous = mode;
        mode = nextMode;

        if (nextMode == InspectorExpansionMode.MultiByType)
        {
            if (previous == InspectorExpansionMode.GroupExclusive)
            {
                if (inModalMode)
                {
                    primaryGroup = null;
                    if (suspendedSnapshot is { } snap)
                    {
                        var filteredTools = new HashSet<EditorAdjustmentTool>(
                            snap.Tools.Where(t => snap.Groups.Contains(EditorAdjustmentRules.GroupFor(t))));
                        suspendedSnapshot = snap with { Tools = filteredTools };
                    }
                    else
                    {
                        suspendedSnapshot = DefaultModalSnapshot();
                    }
                    return (currentGroup, currentTool);
                }

                expandedTools.RemoveWhere(t => !expandedGroups.Contains(EditorAdjustmentRules.GroupFor(t)));
                primaryGroup = currentGroup is { } cg && expandedGroups.Contains(cg) ? cg : FirstCanonicalGroup(expandedGroups);
                return (primaryGroup, currentTool);
            }

            expandedGroups.Clear();
            expandedTools.Clear();
            if (inModalMode)
            {
                primaryGroup = null;
                suspendedSnapshot ??= DefaultModalSnapshot();
                return (currentGroup, currentTool);
            }

            suspendedSnapshot = null;
            if (currentGroup is { } group && InspectorExpansionRules.IsCoExpandable(group))
            {
                expandedGroups.Add(group);
                primaryGroup = group;
                if (EditorAdjustmentRules.GroupFor(currentTool) == group && currentTool != EditorAdjustmentTool.Strength)
                    expandedTools.Add(currentTool);
                return (group, currentTool);
            }

            primaryGroup = null;
            return (null, currentTool);
        }

        if (nextMode == InspectorExpansionMode.GroupExclusive)
        {
            if (previous == InspectorExpansionMode.MultiByType)
            {
                if (inModalMode)
                {
                    primaryGroup = null;
                    if (suspendedSnapshot is { } snap)
                    {
                        var pg = snap.PrimaryGroup is { } spg && snap.Groups.Contains(spg)
                            ? spg
                            : FirstCanonicalGroup(snap.Groups);
                        var singleGroups = pg is { } single ? new HashSet<EditorAdjustmentGroup> { single } : new HashSet<EditorAdjustmentGroup>();
                        var filteredTools = new HashSet<EditorAdjustmentTool>(
                            snap.Tools.Where(t => singleGroups.Contains(EditorAdjustmentRules.GroupFor(t))));
                        var pt = pg is { } resolvedPg && EditorAdjustmentRules.GroupFor(snap.PrimaryTool) != resolvedPg
                            ? FirstCanonicalToolInGroup(resolvedPg, filteredTools) ?? EditorAdjustmentRules.DefaultTool(resolvedPg)
                            : snap.PrimaryTool;
                        suspendedSnapshot = new InspectorExpansionSnapshot(singleGroups, filteredTools, pg, pt);
                    }
                    else
                    {
                        suspendedSnapshot = DefaultModalSnapshot();
                    }
                    return (currentGroup, currentTool);
                }

                var keptGroup = currentGroup is { } cg && expandedGroups.Contains(cg)
                    ? cg
                    : this.primaryGroup is { } curPg && expandedGroups.Contains(curPg)
                        ? curPg
                        : FirstCanonicalGroup(expandedGroups);
                expandedGroups.Clear();
                if (keptGroup is { } kg)
                    expandedGroups.Add(kg);
                expandedTools.RemoveWhere(t => !expandedGroups.Contains(EditorAdjustmentRules.GroupFor(t)));
                primaryGroup = keptGroup;
                var nextTool = keptGroup is { } g && EditorAdjustmentRules.GroupFor(currentTool) == g &&
                    currentTool != EditorAdjustmentTool.Strength && expandedTools.Contains(currentTool)
                    ? currentTool
                    : keptGroup is { } g2
                        ? FirstCanonicalToolInGroup(g2, expandedTools) ?? EditorAdjustmentRules.DefaultTool(g2)
                        : currentTool;
                return (keptGroup, nextTool);
            }

            expandedGroups.Clear();
            expandedTools.Clear();
            if (inModalMode)
            {
                primaryGroup = null;
                suspendedSnapshot ??= DefaultModalSnapshot();
                return (currentGroup, currentTool);
            }

            suspendedSnapshot = null;
            if (currentGroup is { } exGroup && InspectorExpansionRules.IsCoExpandable(exGroup))
            {
                expandedGroups.Add(exGroup);
                primaryGroup = exGroup;
                if (EditorAdjustmentRules.GroupFor(currentTool) == exGroup && currentTool != EditorAdjustmentTool.Strength)
                    expandedTools.Add(currentTool);
                return (exGroup, currentTool);
            }

            primaryGroup = null;
            return (null, currentTool);
        }

        if (inModalMode)
        {
            expandedGroups.Clear();
            expandedTools.Clear();
            suspendedSnapshot = null;
            primaryGroup = null;
            return (currentGroup, currentTool);
        }

        var nextPrimaryGroup = currentGroup is { } candidate && expandedGroups.Contains(candidate)
            ? candidate
            : FirstCanonicalGroup(expandedGroups);
        EditorAdjustmentTool nextPrimaryTool;
        if (nextPrimaryGroup is { } resolvedGroup)
        {
            nextPrimaryTool = EditorAdjustmentRules.GroupFor(currentTool) == resolvedGroup &&
                currentTool != EditorAdjustmentTool.Strength &&
                expandedTools.Contains(currentTool)
                ? currentTool
                : FirstCanonicalToolInGroup(resolvedGroup, expandedTools) ?? EditorAdjustmentRules.DefaultTool(resolvedGroup);
        }
        else
        {
            nextPrimaryTool = currentTool;
        }

        expandedGroups.Clear();
        expandedTools.Clear();
        suspendedSnapshot = null;
        primaryGroup = null;
        return (nextPrimaryGroup, nextPrimaryTool);
    }

    private static InspectorExpansionSnapshot DefaultModalSnapshot() =>
        new(
            new HashSet<EditorAdjustmentGroup> { EditorAdjustmentGroup.Light },
            new HashSet<EditorAdjustmentTool> { EditorAdjustmentTool.Exposure },
            EditorAdjustmentGroup.Light,
            EditorAdjustmentTool.Exposure);

    public (bool Expanded, EditorAdjustmentGroup? PrimaryGroup, EditorAdjustmentTool? PrimaryTool) ToggleGroup(
        EditorAdjustmentGroup group,
        bool isHdrEditing)
    {
        if (!InspectorExpansionRules.AllowsToolCoExpansion(mode) || !InspectorExpansionRules.IsCoExpandable(group))
            return (false, primaryGroup, null);

        if (mode == InspectorExpansionMode.GroupExclusive)
        {
            if (expandedGroups.Contains(group))
            {
                expandedGroups.Remove(group);
                primaryGroup = null;
                return (false, null, null);
            }

            if (!EditorAdjustmentRules.IsGroupVisible(group, isHdrEditing))
                return (false, primaryGroup, null);

            expandedGroups.Clear();
            expandedGroups.Add(group);
            var remembered = FirstCanonicalToolInGroup(group, expandedTools);
            if (remembered == null && FirstAvailableTool(group, isHdrEditing) is { } defaultGroupTool)
            {
                expandedTools.Add(defaultGroupTool);
                remembered = defaultGroupTool;
            }
            primaryGroup = group;
            return (true, primaryGroup, remembered);
        }

        if (expandedGroups.Contains(group))
        {
            expandedGroups.Remove(group);
            expandedTools.RemoveWhere(tool => EditorAdjustmentRules.GroupFor(tool) == group);
            primaryGroup = FirstCanonicalGroup(expandedGroups);
            var fallbackTool = primaryGroup is { } remaining
                ? FirstCanonicalToolInGroup(remaining, expandedTools) ?? FirstAvailableTool(remaining, isHdrEditing)
                : null;
            return (false, primaryGroup, fallbackTool);
        }

        if (!EditorAdjustmentRules.IsGroupVisible(group, isHdrEditing))
            return (false, primaryGroup, null);

        expandedGroups.Add(group);
        var groupTool = FirstCanonicalToolInGroup(group, expandedTools);
        if (groupTool == null && FirstAvailableTool(group, isHdrEditing) is { } defaultTool)
        {
            expandedTools.Add(defaultTool);
            groupTool = defaultTool;
        }
        primaryGroup = group;
        return (true, primaryGroup, groupTool);
    }

    public (EditorAdjustmentGroup? PrimaryGroup, EditorAdjustmentTool? PrimaryTool) EnsureGroupExpanded(
        EditorAdjustmentGroup group,
        bool isHdrEditing)
    {
        if (!InspectorExpansionRules.AllowsToolCoExpansion(mode) ||
            !InspectorExpansionRules.IsCoExpandable(group) ||
            !EditorAdjustmentRules.IsGroupVisible(group, isHdrEditing))
        {
            return (primaryGroup, null);
        }

        if (mode == InspectorExpansionMode.GroupExclusive)
            expandedGroups.Clear();
        expandedGroups.Add(group);
        var groupTool = FirstCanonicalToolInGroup(group, expandedTools);
        if (groupTool == null && FirstAvailableTool(group, isHdrEditing) is { } defaultTool)
        {
            expandedTools.Add(defaultTool);
            groupTool = defaultTool;
        }
        primaryGroup = group;
        return (primaryGroup, groupTool);
    }

    public bool ToggleTool(EditorAdjustmentTool tool, bool isHdrEditing) =>
        ToggleTool(tool, tool, isHdrEditing).Expanded;

    public (bool Expanded, EditorAdjustmentGroup? PrimaryGroup, EditorAdjustmentTool ActiveTool) ToggleTool(
        EditorAdjustmentTool tool,
        EditorAdjustmentTool currentTool,
        bool isHdrEditing)
    {
        if (!InspectorExpansionRules.AllowsToolCoExpansion(mode) || tool == EditorAdjustmentTool.Strength)
            return (false, primaryGroup, currentTool);
        var group = EditorAdjustmentRules.GroupFor(tool);
        if (!InspectorExpansionRules.IsCoExpandable(group))
            return (false, primaryGroup, currentTool);

        if (expandedGroups.Contains(group) && expandedTools.Contains(tool))
        {
            expandedTools.Remove(tool);
            var nextTool = currentTool;
            if (currentTool == tool)
            {
                if (FirstCanonicalToolInGroup(group, expandedTools) is { } sibling)
                {
                    primaryGroup = group;
                    nextTool = sibling;
                }
                else if (mode == InspectorExpansionMode.MultiByType && FindFirstExpandedGroupAndTool() is { } other)
                {
                    primaryGroup = other.Group;
                    nextTool = other.Tool;
                }
                else
                {
                    primaryGroup = expandedGroups.Contains(group) ? group : FirstCanonicalGroup(expandedGroups);
                }
            }
            else if (primaryGroup == null || !expandedGroups.Contains(primaryGroup.Value))
            {
                primaryGroup = expandedGroups.Contains(group) ? group : FirstCanonicalGroup(expandedGroups);
            }
            return (false, primaryGroup, nextTool);
        }

        if (!EditorAdjustmentRules.IsGroupVisible(group, isHdrEditing) ||
            (isHdrEditing && !InspectorExpansionRules.IsToolAvailableInHdr(tool)))
        {
            return (false, primaryGroup, currentTool);
        }

        if (mode == InspectorExpansionMode.GroupExclusive)
            expandedGroups.Clear();
        expandedGroups.Add(group);
        expandedTools.Add(tool);
        primaryGroup = group;
        return (true, primaryGroup, tool);
    }

    public bool EnsureToolExpanded(EditorAdjustmentTool tool, bool isHdrEditing)
    {
        if (!InspectorExpansionRules.AllowsToolCoExpansion(mode) || tool == EditorAdjustmentTool.Strength)
            return false;
        var group = EditorAdjustmentRules.GroupFor(tool);
        if (!InspectorExpansionRules.IsCoExpandable(group) ||
            !EditorAdjustmentRules.IsGroupVisible(group, isHdrEditing) ||
            (isHdrEditing && !InspectorExpansionRules.IsToolAvailableInHdr(tool)))
        {
            return false;
        }

        if (mode == InspectorExpansionMode.GroupExclusive)
            expandedGroups.Clear();
        expandedGroups.Add(group);
        expandedTools.Add(tool);
        primaryGroup = group;
        return true;
    }

    public void SuspendForModal(EditorAdjustmentGroup? primaryGroup, EditorAdjustmentTool primaryTool)
    {
        if (!InspectorExpansionRules.AllowsToolCoExpansion(mode))
            return;

        if (suspendedSnapshot == null)
        {
            var resolvedPrimary = primaryGroup is { } pg && expandedGroups.Contains(pg)
                ? pg
                : this.primaryGroup is { } currentPg && expandedGroups.Contains(currentPg)
                    ? currentPg
                    : FirstCanonicalGroup(expandedGroups);
            suspendedSnapshot = new InspectorExpansionSnapshot(
                new HashSet<EditorAdjustmentGroup>(expandedGroups),
                new HashSet<EditorAdjustmentTool>(expandedTools),
                resolvedPrimary,
                primaryTool);
        }

        expandedGroups.Clear();
        expandedTools.Clear();
        this.primaryGroup = null;
    }

    public InspectorExpansionSnapshot? RestoreFromModal(bool isHdrEditing)
    {
        if (!InspectorExpansionRules.AllowsToolCoExpansion(mode) || suspendedSnapshot is not { } snapshot)
        {
            suspendedSnapshot = null;
            return null;
        }

        var normalized = NormalizeSnapshot(snapshot, isHdrEditing, mode == InspectorExpansionMode.GroupExclusive);
        suspendedSnapshot = null;
        expandedGroups.Clear();
        expandedGroups.UnionWith(normalized.Groups);
        expandedTools.Clear();
        expandedTools.UnionWith(normalized.Tools);
        primaryGroup = normalized.PrimaryGroup;
        return normalized;
    }

    public InspectorExpansionSnapshot RestoreFromModalAndEnsureGroup(EditorAdjustmentGroup group, bool isHdrEditing)
    {
        var restored = RestoreFromModal(isHdrEditing);
        if (InspectorExpansionRules.AllowsToolCoExpansion(mode) &&
            InspectorExpansionRules.IsCoExpandable(group) &&
            EditorAdjustmentRules.IsGroupVisible(group, isHdrEditing))
        {
            var (ensuredGroup, ensuredTool) = EnsureGroupExpanded(group, isHdrEditing);
            var primaryTool = ensuredTool ?? restored?.PrimaryTool ?? EditorAdjustmentTool.Exposure;
            if (!isHdrEditing && EditorAdjustmentRules.GroupFor(primaryTool) == EditorAdjustmentGroup.HdrRendition)
                primaryTool = EditorAdjustmentTool.Exposure;
            return new InspectorExpansionSnapshot(
                new HashSet<EditorAdjustmentGroup>(expandedGroups),
                new HashSet<EditorAdjustmentTool>(expandedTools),
                ensuredGroup,
                primaryTool);
        }

        return restored ?? new InspectorExpansionSnapshot(
            new HashSet<EditorAdjustmentGroup>(expandedGroups),
            new HashSet<EditorAdjustmentTool>(expandedTools),
            primaryGroup,
            EditorAdjustmentTool.Exposure);
    }

    public void Normalize(bool isHdrEditing)
    {
        var hadOnlyHdr = expandedGroups.Count == 1 && expandedGroups.Contains(EditorAdjustmentGroup.HdrRendition);
        if (!isHdrEditing)
        {
            expandedGroups.Remove(EditorAdjustmentGroup.HdrRendition);
            expandedTools.RemoveWhere(tool => EditorAdjustmentRules.GroupFor(tool) == EditorAdjustmentGroup.HdrRendition);
        }
        else
        {
            expandedTools.RemoveWhere(tool => !InspectorExpansionRules.IsToolAvailableInHdr(tool));
        }

        expandedGroups.RemoveWhere(group => !InspectorExpansionRules.IsCoExpandable(group));
        if (mode == InspectorExpansionMode.GroupExclusive && expandedGroups.Count > 1)
        {
            var kept = primaryGroup is { } pg && expandedGroups.Contains(pg) ? pg : FirstCanonicalGroup(expandedGroups);
            expandedGroups.Clear();
            if (kept is { } k) expandedGroups.Add(k);
        }

        if (mode == InspectorExpansionMode.GroupExclusive)
        {
            expandedTools.RemoveWhere(tool =>
                tool == EditorAdjustmentTool.Strength ||
                !InspectorExpansionRules.IsCoExpandable(EditorAdjustmentRules.GroupFor(tool)));
        }
        else
        {
            expandedTools.RemoveWhere(tool =>
                tool == EditorAdjustmentTool.Strength ||
                !expandedGroups.Contains(EditorAdjustmentRules.GroupFor(tool)));
        }

        if (!isHdrEditing && hadOnlyHdr && InspectorExpansionRules.AllowsToolCoExpansion(mode))
        {
            if (mode == InspectorExpansionMode.GroupExclusive)
                expandedGroups.Clear();
            expandedGroups.Add(EditorAdjustmentGroup.Light);
            expandedTools.Add(EditorAdjustmentTool.Exposure);
            primaryGroup = EditorAdjustmentGroup.Light;
        }
        else if (primaryGroup is { } pg && !expandedGroups.Contains(pg))
        {
            primaryGroup = FirstCanonicalGroup(expandedGroups);
        }

        if (suspendedSnapshot is { } snapshot)
            suspendedSnapshot = NormalizeSnapshot(snapshot, isHdrEditing, mode == InspectorExpansionMode.GroupExclusive);
    }

    public bool IsGroupExpanded(EditorAdjustmentGroup group, EditorAdjustmentGroup? legacyExpandedGroup) =>
        mode == InspectorExpansionMode.Exclusive
            ? legacyExpandedGroup == group
            : expandedGroups.Contains(group);

    public bool IsToolExpanded(
        EditorAdjustmentTool tool,
        EditorAdjustmentGroup? legacyExpandedGroup,
        EditorAdjustmentTool legacyCurrentTool)
    {
        if (mode == InspectorExpansionMode.Exclusive)
            return legacyExpandedGroup == EditorAdjustmentRules.GroupFor(tool) && legacyCurrentTool == tool;
        if (tool == EditorAdjustmentTool.Strength)
            return false;
        var group = EditorAdjustmentRules.GroupFor(tool);
        return expandedGroups.Contains(group) && expandedTools.Contains(tool);
    }

    internal EditorAdjustmentTool? FindExpandedTool(EditorAdjustmentGroup? preferredGroup = null)
    {
        if (preferredGroup is { } pg && expandedGroups.Contains(pg) &&
            FirstCanonicalToolInGroup(pg, expandedTools) is { } preferredTool)
            return preferredTool;
        return FindFirstExpandedGroupAndTool()?.Tool;
    }

    private (EditorAdjustmentGroup Group, EditorAdjustmentTool Tool)? FindFirstExpandedGroupAndTool()
    {
        foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
        {
            if (expandedGroups.Contains(group) && FirstCanonicalToolInGroup(group, expandedTools) is { } tool)
                return (group, tool);
        }
        return null;
    }

    private static InspectorExpansionSnapshot NormalizeSnapshot(
        InspectorExpansionSnapshot snapshot,
        bool isHdrEditing,
        bool preserveRememberedGroupTools = false)
    {
        var snapHadOnlyHdr = snapshot.Groups.Count == 1 && snapshot.Groups.Contains(EditorAdjustmentGroup.HdrRendition);
        var groups = new HashSet<EditorAdjustmentGroup>(
            snapshot.Groups.Where(group =>
                InspectorExpansionRules.IsCoExpandable(group) &&
                EditorAdjustmentRules.IsGroupVisible(group, isHdrEditing)));
        if (preserveRememberedGroupTools && groups.Count > 1)
        {
            var kept = snapshot.PrimaryGroup is { } spg && groups.Contains(spg) ? spg : FirstCanonicalGroup(groups);
            groups.Clear();
            if (kept is { } k) groups.Add(k);
        }

        var tools = new HashSet<EditorAdjustmentTool>(
            snapshot.Tools.Where(tool =>
                tool != EditorAdjustmentTool.Strength &&
                InspectorExpansionRules.IsCoExpandable(EditorAdjustmentRules.GroupFor(tool)) &&
                EditorAdjustmentRules.IsGroupVisible(EditorAdjustmentRules.GroupFor(tool), isHdrEditing) &&
                (preserveRememberedGroupTools || groups.Contains(EditorAdjustmentRules.GroupFor(tool))) &&
                (!isHdrEditing || InspectorExpansionRules.IsToolAvailableInHdr(tool))));

        if (!isHdrEditing && snapHadOnlyHdr)
        {
            groups.Clear();
            groups.Add(EditorAdjustmentGroup.Light);
            tools.Add(EditorAdjustmentTool.Exposure);
            return new InspectorExpansionSnapshot(
                groups,
                tools,
                EditorAdjustmentGroup.Light,
                EditorAdjustmentTool.Exposure);
        }

        var nextPrimaryGroup = snapshot.PrimaryGroup is { } pg && groups.Contains(pg)
            ? pg
            : FirstCanonicalGroup(groups);
        var nextPrimaryTool = snapshot.PrimaryTool;
        if (!isHdrEditing && EditorAdjustmentRules.GroupFor(nextPrimaryTool) == EditorAdjustmentGroup.HdrRendition)
            nextPrimaryTool = EditorAdjustmentTool.Exposure;

        if (nextPrimaryGroup is { } resolvedGroup)
        {
            var isInlineHdrLooks = isHdrEditing && resolvedGroup == EditorAdjustmentGroup.Looks;
            var toolValid =
                EditorAdjustmentRules.GroupFor(nextPrimaryTool) == resolvedGroup &&
                nextPrimaryTool != EditorAdjustmentTool.Strength &&
                (tools.Contains(nextPrimaryTool) || isInlineHdrLooks) &&
                (!isHdrEditing || isInlineHdrLooks || InspectorExpansionRules.IsToolAvailableInHdr(nextPrimaryTool));
            if (!toolValid)
            {
                if (FirstCanonicalToolInGroup(resolvedGroup, tools) is { } openInPrimary)
                {
                    nextPrimaryTool = openInPrimary;
                }
                else if (isInlineHdrLooks)
                {
                    nextPrimaryTool = EditorAdjustmentTool.Film;
                }
                else
                {
                    EditorAdjustmentGroup? groupWithOpenTool = null;
                    EditorAdjustmentTool? fallbackOpenTool = null;
                    foreach (var candidate in Enum.GetValues<EditorAdjustmentGroup>())
                    {
                        if (groups.Contains(candidate) && FirstCanonicalToolInGroup(candidate, tools) is { } candidateTool)
                        {
                            groupWithOpenTool = candidate;
                            fallbackOpenTool = candidateTool;
                            break;
                        }
                    }
                    if (groupWithOpenTool is { } openGroup && fallbackOpenTool is { } openTool)
                    {
                        nextPrimaryGroup = openGroup;
                        nextPrimaryTool = openTool;
                    }
                    else
                    {
                        nextPrimaryTool = EditorAdjustmentTool.Exposure;
                    }
                }
            }
        }
        else if (isHdrEditing && !InspectorExpansionRules.IsToolAvailableInHdr(nextPrimaryTool))
        {
            nextPrimaryTool = EditorAdjustmentTool.Exposure;
        }

        return new InspectorExpansionSnapshot(groups, tools, nextPrimaryGroup, nextPrimaryTool);
    }

    private static EditorAdjustmentGroup? FirstCanonicalGroup(IReadOnlySet<EditorAdjustmentGroup> groups)
    {
        foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
            if (groups.Contains(group)) return group;
        return null;
    }

    private static EditorAdjustmentTool? FirstCanonicalToolInGroup(
        EditorAdjustmentGroup group,
        IReadOnlySet<EditorAdjustmentTool> tools)
    {
        foreach (var tool in EditorAdjustmentRules.Tools(group))
            if (tool != EditorAdjustmentTool.Strength && tools.Contains(tool)) return tool;
        return null;
    }

    private static EditorAdjustmentTool? FirstAvailableTool(EditorAdjustmentGroup group, bool isHdrEditing)
    {
        foreach (var tool in EditorAdjustmentRules.Tools(group))
        {
            if (tool == EditorAdjustmentTool.Strength) continue;
            if (!isHdrEditing || InspectorExpansionRules.IsToolAvailableInHdr(tool))
                return tool;
        }
        return null;
    }
}

internal sealed record InspectorPreference(
    [property: JsonPropertyName("expansionMode")] string ExpansionMode = "exclusive",
    [property: JsonPropertyName("photoMargins")] bool PhotoMargins = false,
    [property: JsonPropertyName("objectPanTipHidden")] bool ObjectPanTipHidden = false,
    [property: JsonPropertyName("liveLookPreviews")] bool LiveLookPreviews = true);

internal sealed class InspectorPreferenceStore(string path)
{
    private const int MaxFileBytes = 16384;
    private static readonly JsonSerializerOptions ReadOptions = new() { PropertyNameCaseInsensitive = true };

    internal static string DefaultPath => AppPaths.Default.InspectorPreferencesPath;
    internal string PathName { get; } = path;

    internal InspectorPreference Read()
    {
        try
        {
            if (!File.Exists(PathName) || new FileInfo(PathName).Length > MaxFileBytes)
                return new();
            var bytes = AtomicJson.ReadBytes(PathName);
            if (bytes.Length > MaxFileBytes)
                return new();
            var span = bytes.AsSpan();
            if (span.Length >= 3 && span[0] == 0xEF && span[1] == 0xBB && span[2] == 0xBF)
                span = span[3..];
            var parsed = JsonSerializer.Deserialize<InspectorPreference>(span, ReadOptions);
            if (parsed == null)
                return new();
            if (parsed.ExpansionMode is { Length: > 64 })
                return new();
            return parsed with { ExpansionMode = InspectorExpansionRules.Serialize(InspectorExpansionRules.Parse(parsed.ExpansionMode)) };
        }
        catch (Exception error) when (error is IOException or InvalidDataException or UnauthorizedAccessException or JsonException)
        {
            return new();
        }
    }

    internal InspectorExpansionMode ReadMode() => InspectorExpansionRules.Parse(Read().ExpansionMode);

    internal bool ReadPhotoMargins() => Read().PhotoMargins;

    internal bool ReadLiveLookPreviews() => Read().LiveLookPreviews;

    internal void Save(InspectorPreference value)
    {
        ArgumentNullException.ThrowIfNull(value);
        if (value.ExpansionMode is not { Length: <= 64 })
            throw new ArgumentException("Invalid inspector preference.", nameof(value));
        AtomicJson.Write(PathName, value with { ExpansionMode = InspectorExpansionRules.Serialize(InspectorExpansionRules.Parse(value.ExpansionMode)) });
    }

    internal void SaveMode(InspectorExpansionMode mode) =>
        Save(Read() with { ExpansionMode = InspectorExpansionRules.Serialize(mode) });

    internal void SavePhotoMargins(bool enabled) => Save(Read() with { PhotoMargins = enabled });

    internal void SaveLiveLookPreviews(bool enabled) => Save(Read() with { LiveLookPreviews = enabled });

    internal void HideObjectPanTip() => Save(Read() with { ObjectPanTipHidden = true });
}
