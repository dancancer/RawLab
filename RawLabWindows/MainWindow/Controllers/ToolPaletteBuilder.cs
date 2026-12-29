using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed partial class ToolPaletteBuilder
{
    private readonly Dictionary<Parameter, (Button Button, AdjustmentRing Ring)> toolButtons = [];
    private readonly Dictionary<PhotoEffectTool, (Button Button, AdjustmentRing Ring)> effectToolButtons = [];
    private readonly Dictionary<ToneControlParameter, (Button Button, AdjustmentRing Ring)> toneToolButtons = [];
    private readonly Dictionary<AtmosphereParameter, (Button Button, AdjustmentRing Ring)> atmosphereToolButtons = [];
    private readonly Dictionary<HDRRenditionParameter, (Button Button, AdjustmentRing Ring)> hdrRenditionToolButtons = [];
    private readonly Dictionary<EditorAdjustmentGroup, Button> groupButtons = [];
    private readonly Dictionary<EditorAdjustmentGroup, Button> groupSectionHeaders = [];
    private readonly Dictionary<EditorAdjustmentGroup, TextBlock> groupSectionTitles = [];
    private readonly Dictionary<EditorAdjustmentTool, (Button Button, AdjustmentRing Ring)> workspaceTools = [];
    private readonly Dictionary<EditorAdjustmentTool, TextBlock> workspaceToolSummaries = [];
    private sealed record RecipeTileArtwork(Image Image, ImageSource? FallbackSource, EditorIcon? FallbackIcon);

    private readonly Dictionary<string, Button> filmButtons = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, Button> recipeButtons = new();
    private readonly Dictionary<string, RecipeTileArtwork> recipeArtwork = new(StringComparer.Ordinal);

    private Button? importLookButton;
    private Button? presetLibraryButton;
    private Button? localGroupButton;
    private Button? localMaskCategoryButton;
    private Button? spotHealCategoryButton;
    private TextBlock? localMaskSummaryBlock;
    private TextBlock? spotHealSummaryBlock;
    private bool multiExpandLayoutActive;

    internal Dictionary<Parameter, (Button Button, AdjustmentRing Ring)> ToolButtons => toolButtons;
    internal Dictionary<PhotoEffectTool, (Button Button, AdjustmentRing Ring)> EffectToolButtons => effectToolButtons;
    internal Dictionary<ToneControlParameter, (Button Button, AdjustmentRing Ring)> ToneToolButtons => toneToolButtons;
    internal Dictionary<AtmosphereParameter, (Button Button, AdjustmentRing Ring)> AtmosphereToolButtons => atmosphereToolButtons;
    internal Dictionary<HDRRenditionParameter, (Button Button, AdjustmentRing Ring)> HdrRenditionToolButtons => hdrRenditionToolButtons;
    internal Dictionary<EditorAdjustmentGroup, Button> GroupButtons => groupButtons;
    internal Button? LocalGroupButton => localGroupButton;
    internal IReadOnlyDictionary<EditorAdjustmentGroup, Button> GroupSectionHeaders => groupSectionHeaders;
    internal Dictionary<EditorAdjustmentTool, (Button Button, AdjustmentRing Ring)> WorkspaceTools => workspaceTools;
    internal IReadOnlyDictionary<EditorAdjustmentTool, TextBlock> WorkspaceToolSummaries => workspaceToolSummaries;
    internal string GetToolSummaryText(EditorAdjustmentTool tool) =>
        workspaceToolSummaries.TryGetValue(tool, out var block) && block.Visibility == Visibility.Visible ? block.Text : "";
    internal Dictionary<string, Button> FilmButtons => filmButtons;
    internal Dictionary<string, Button> RecipeButtons => recipeButtons;
    internal Button? ImportLookButton => importLookButton;
    internal Button? PresetLibraryButton => presetLibraryButton;

    internal void BuildTools(
        StackPanel toolsPanel,
        WrapPanel groupsPanel,
        FrameworkElement toolBody,
        Button filmCategory, AdjustmentRing filmRing,
        Button masterRecipeCategory, AdjustmentRing masterRecipeRing,
        Button hslCategory, AdjustmentRing hslRing,
        Button whiteBalanceCategory, AdjustmentRing whiteBalanceRing,
        Button denoiseCategory, AdjustmentRing denoiseRing,
        Button gradingCategory, AdjustmentRing gradingRing,
        Button pointColorCategory, AdjustmentRing pointColorRing,
        Button selectiveColorCategory, AdjustmentRing selectiveColorRing,
        Button bwMixerCategory, AdjustmentRing bwMixerRing,
        Button calibrationCategory, AdjustmentRing calibrationRing,
        Button geometryCategory, AdjustmentRing geometryRing,
        Button perspectiveCategory,
        Button lensCategory, AdjustmentRing lensRing,
        Button localMaskCategory,
        Button spotHealCategory,
        ScrollViewer toolsScroller,
        InspectorToolController inspector,
        Func<string, object> findResource,
        Action<EditorAdjustmentTool> selectTool,
        Action<EditorAdjustmentGroup> selectGroup,
        Action selectLocalGroup,
        Action preserveQuickPresetInputs,
        Action toggleQuickPresets,
        Action refreshQuickPresets)
    {
        toolsPanel.Children.Clear();
        toolButtons.Clear();
        effectToolButtons.Clear();
        toneToolButtons.Clear();
        atmosphereToolButtons.Clear();
        hdrRenditionToolButtons.Clear();

        toolsPanel.Children.Add(filmCategory);
        toolsPanel.Children.Add(masterRecipeCategory);
        foreach (var id in new[]
        {
            Parameter.Strength, Parameter.Exposure, Parameter.Highlights, Parameter.Shadows, Parameter.Contrast,
            Parameter.ToneCurve, Parameter.Saturation, Parameter.Sharpening
        })
        {
            if (id == Parameter.Sharpening)
            {
                toolsPanel.Children.Add(hslCategory);
                toolsPanel.Children.Add(whiteBalanceCategory);
                toolsPanel.Children.Add(denoiseCategory);
            }
            var spec = ParameterSpec.All[(int)id];
            var ring = new AdjustmentRing { Width = 18, Height = 18, Compact = true };
            var grid = new Grid();
            grid.Children.Add(ring);
            grid.Children.Add(new EditorIcon { Kind = spec.Id.ToString(), Width = 16, Height = 16 });
            var caption = new TextBlock
            {
                Text = Loc.Text(id == Parameter.ToneCurve ? "曲线" : spec.Title),
                TextWrapping = TextWrapping.NoWrap,
                TextAlignment = TextAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(6, 0, 0, 0)
            };
            caption.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            var stack = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
            stack.Children.Add(grid);
            stack.Children.Add(caption);
            var button = new Button
            {
                Content = stack,
                Style = (Style)findResource("ToolButton"),
                ToolTip = Loc.Text(id == Parameter.ToneCurve ? "曲线" : spec.Title)
            };
            AutomationProperties.SetName(button, Loc.Text(id == Parameter.ToneCurve ? "曲线" : spec.Title));
            button.Click += (_, _) => selectTool(InspectorToolController.ToolFor(spec.Id));
            toolsPanel.Children.Add(button);
            toolButtons[spec.Id] = (button, ring);
        }

        foreach (var (tool, title, icon) in new[]
        {
            (PhotoEffectTool.Vignette, Loc.Text("暗角"), "Vignette"),
            (PhotoEffectTool.Grain, Loc.Text("颗粒"), "Grain"),
            (PhotoEffectTool.Halation, Loc.Text("光晕"), "Halation"),
            (PhotoEffectTool.Bloom, Loc.Text("柔光"), "Bloom")
        })
        {
            var ring = new AdjustmentRing { Width = 18, Height = 18, Compact = true };
            var grid = new Grid();
            grid.Children.Add(ring);
            grid.Children.Add(new EditorIcon { Kind = icon, Width = 16, Height = 16 });
            var caption = new TextBlock
            {
                Text = title,
                TextWrapping = TextWrapping.NoWrap,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(6, 0, 0, 0)
            };
            caption.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            var stack = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
            stack.Children.Add(grid);
            stack.Children.Add(caption);
            var button = new Button { Content = stack, Style = (Style)findResource("ToolButton"), ToolTip = title };
            AutomationProperties.SetName(button, title);
            AutomationProperties.SetAutomationId(button, tool.ToString());
            button.Click += (_, _) => selectTool(tool.ToAdjustmentTool());
            toolsPanel.Children.Add(button);
            effectToolButtons[tool] = (button, ring);
        }

        foreach (var spec in ToneControlSpec.All)
        {
            var ring = new AdjustmentRing { Width = 18, Height = 18, Compact = true };
            var grid = new Grid();
            grid.Children.Add(ring);
            grid.Children.Add(new EditorIcon { Kind = spec.Id.ToString(), Width = 16, Height = 16 });
            var caption = new TextBlock
            {
                Text = Loc.Text(spec.Title),
                TextWrapping = TextWrapping.NoWrap,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(6, 0, 0, 0)
            };
            caption.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            var stack = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
            stack.Children.Add(grid);
            stack.Children.Add(caption);
            var button = new Button { Content = stack, Style = (Style)findResource("ToolButton"), ToolTip = Loc.Text(spec.Title) };
            AutomationProperties.SetName(button, Loc.Text(spec.Title));
            button.Click += (_, _) => selectTool(EditorAdjustmentRules.ToolFor(spec.Id));
            toneToolButtons[spec.Id] = (button, ring);
        }

        foreach (var spec in AtmosphereSpec.All)
        {
            var ring = new AdjustmentRing { Width = 18, Height = 18, Compact = true };
            var grid = new Grid();
            grid.Children.Add(ring);
            grid.Children.Add(new EditorIcon { Kind = spec.Id.ToString(), Width = 16, Height = 16 });
            var caption = new TextBlock
            {
                Text = Loc.Text(spec.Title),
                TextWrapping = TextWrapping.NoWrap,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(6, 0, 0, 0)
            };
            caption.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            var stack = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
            stack.Children.Add(grid);
            stack.Children.Add(caption);
            var button = new Button { Content = stack, Style = (Style)findResource("ToolButton"), ToolTip = Loc.Text(spec.Title) };
            AutomationProperties.SetName(button, Loc.Text(spec.Title));
            button.Click += (_, _) => selectTool(EditorAdjustmentRules.ToolFor(spec.Id));
            atmosphereToolButtons[spec.Id] = (button, ring);
        }

        foreach (var spec in HDRRenditionSpec.All)
        {
            var ring = new AdjustmentRing { Width = 18, Height = 18, Compact = true };
            var grid = new Grid();
            grid.Children.Add(ring);
            grid.Children.Add(new EditorIcon { Kind = EditorAdjustmentRules.ToolFor(spec.Id).ToString(), Width = 16, Height = 16 });
            var caption = new TextBlock
            {
                Text = Loc.Text(spec.Title),
                TextWrapping = TextWrapping.NoWrap,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(6, 0, 0, 0)
            };
            caption.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            var stack = new StackPanel { Orientation = Orientation.Horizontal, VerticalAlignment = VerticalAlignment.Center };
            stack.Children.Add(grid);
            stack.Children.Add(caption);
            var button = new Button { Content = stack, Style = (Style)findResource("ToolButton"), ToolTip = Loc.Text(spec.Title) };
            AutomationProperties.SetName(button, Loc.Text(spec.Title));
            button.Click += (_, _) => selectTool(EditorAdjustmentRules.ToolFor(spec.Id));
            hdrRenditionToolButtons[spec.Id] = (button, ring);
        }

        toolsPanel.Children.Add(geometryCategory);
        toolsPanel.Children.Add(lensCategory);

        BuildWorkspaceNavigation(
            toolsPanel, groupsPanel, toolBody,
            filmCategory, filmRing,
            masterRecipeCategory, masterRecipeRing,
            whiteBalanceCategory, whiteBalanceRing,
            gradingCategory, gradingRing,
            hslCategory, hslRing,
            pointColorCategory, pointColorRing,
            selectiveColorCategory, selectiveColorRing,
            bwMixerCategory, bwMixerRing,
            calibrationCategory, calibrationRing,
            denoiseCategory, denoiseRing,
            geometryCategory, geometryRing,
            perspectiveCategory,
            lensCategory, lensRing,
            localMaskCategory,
            spotHealCategory,
            toolsScroller, inspector, findResource, selectGroup, selectLocalGroup, preserveQuickPresetInputs, toggleQuickPresets, refreshQuickPresets);
    }

    private void BuildWorkspaceNavigation(
        StackPanel toolsPanel,
        WrapPanel groupsPanel,
        FrameworkElement toolBody,
        Button filmCategory, AdjustmentRing filmRing,
        Button masterRecipeCategory, AdjustmentRing masterRecipeRing,
        Button whiteBalanceCategory, AdjustmentRing whiteBalanceRing,
        Button gradingCategory, AdjustmentRing gradingRing,
        Button hslCategory, AdjustmentRing hslRing,
        Button pointColorCategory, AdjustmentRing pointColorRing,
        Button selectiveColorCategory, AdjustmentRing selectiveColorRing,
        Button bwMixerCategory, AdjustmentRing bwMixerRing,
        Button calibrationCategory, AdjustmentRing calibrationRing,
        Button denoiseCategory, AdjustmentRing denoiseRing,
        Button geometryCategory, AdjustmentRing geometryRing,
        Button perspectiveCategory,
        Button lensCategory, AdjustmentRing lensRing,
        Button localMaskCategory,
        Button spotHealCategory,
        ScrollViewer toolsScroller,
        InspectorToolController inspector,
        Func<string, object> findResource,
        Action<EditorAdjustmentGroup> selectGroup,
        Action selectLocalGroup,
        Action preserveQuickPresetInputs,
        Action toggleQuickPresets,
        Action refreshQuickPresets)
    {
        groupsPanel.Children.Clear();
        groupButtons.Clear();
        groupSectionHeaders.Clear();
        groupSectionTitles.Clear();
        workspaceTools.Clear();
        workspaceToolSummaries.Clear();
        localMaskCategoryButton = localMaskCategory;
        spotHealCategoryButton = spotHealCategory;
        multiExpandLayoutActive = false;

        foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
        {
            if (group == EditorAdjustmentGroup.Geometry)
            {
                localGroupButton = new Button { Style = (Style)findResource("ToolButton"), MinHeight = 30, MaxWidth = 248 };
                localGroupButton.Content = new TextBlock { TextWrapping = TextWrapping.Wrap };
                AutomationProperties.SetAutomationId(localGroupButton, "editor.group.local");
                localGroupButton.Click += (_, _) => selectLocalGroup();
                groupsPanel.Children.Add(localGroupButton);
            }
            var button = new Button { Style = (Style)findResource("ToolButton"), MinHeight = 30, MaxWidth = 248 };
            button.Content = new TextBlock { TextWrapping = TextWrapping.Wrap };
            AutomationProperties.SetAutomationId(button, "editor.group." + EditorAdjustmentRules.Id(group));
            button.Click += (_, _) => selectGroup(group);
            groupButtons[group] = button;
            groupsPanel.Children.Add(button);

            if (InspectorExpansionRules.IsCoExpandable(group))
            {
                var chevron = new EditorIcon { Kind = "ChevronDown", Width = 12, Height = 12, VerticalAlignment = VerticalAlignment.Center };
                var titleBlock = new TextBlock
                {
                    FontWeight = FontWeights.SemiBold,
                    TextWrapping = TextWrapping.Wrap,
                    VerticalAlignment = VerticalAlignment.Center,
                    Margin = new Thickness(5, 0, 0, 0)
                };
                titleBlock.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
                var headerRow = new DockPanel { IsHitTestVisible = false };
                DockPanel.SetDock(chevron, Dock.Left);
                headerRow.Children.Add(chevron);
                headerRow.Children.Add(titleBlock);
                var sectionButton = new Button
                {
                    Content = headerRow,
                    Style = (Style)findResource("ToolButton"),
                    HorizontalContentAlignment = HorizontalAlignment.Stretch,
                    MinHeight = 26,
                    Padding = new Thickness(6, 3, 6, 3),
                    Margin = new Thickness(0, 6, 0, 2)
                };
                sectionButton.SetResourceReference(Control.BackgroundProperty, "RaisedSurface");
                AutomationProperties.SetAutomationId(sectionButton, "editor.section." + EditorAdjustmentRules.Id(group));
                sectionButton.Click += (_, _) => selectGroup(group);
                groupSectionHeaders[group] = sectionButton;
                groupSectionTitles[group] = titleBlock;
            }
        }

        workspaceTools[EditorAdjustmentTool.Film] = (filmCategory, filmRing);
        workspaceTools[EditorAdjustmentTool.MasterRecipe] = (masterRecipeCategory, masterRecipeRing);
        workspaceTools[EditorAdjustmentTool.WhiteBalance] = (whiteBalanceCategory, whiteBalanceRing);
        workspaceTools[EditorAdjustmentTool.ColorGrading] = (gradingCategory, gradingRing);
        workspaceTools[EditorAdjustmentTool.Hsl] = (hslCategory, hslRing);
        workspaceTools[EditorAdjustmentTool.PointColor] = (pointColorCategory, pointColorRing);
        workspaceTools[EditorAdjustmentTool.SelectiveColor] = (selectiveColorCategory, selectiveColorRing);
        workspaceTools[EditorAdjustmentTool.BwMixer] = (bwMixerCategory, bwMixerRing);
        workspaceTools[EditorAdjustmentTool.CameraCalibration] = (calibrationCategory, calibrationRing);
        workspaceTools[EditorAdjustmentTool.Denoise] = (denoiseCategory, denoiseRing);
        workspaceTools[EditorAdjustmentTool.Geometry] = (geometryCategory, geometryRing);
        workspaceTools[EditorAdjustmentTool.Lens] = (lensCategory, lensRing);

        foreach (var (parameter, controls) in toolButtons) workspaceTools[InspectorToolController.ToolFor(parameter)] = controls;
        foreach (var (parameter, controls) in toneToolButtons) workspaceTools[EditorAdjustmentRules.ToolFor(parameter)] = controls;
        foreach (var (parameter, controls) in atmosphereToolButtons) workspaceTools[EditorAdjustmentRules.ToolFor(parameter)] = controls;
        foreach (var (parameter, controls) in hdrRenditionToolButtons) workspaceTools[EditorAdjustmentRules.ToolFor(parameter)] = controls;
        foreach (var (tool, controls) in effectToolButtons) workspaceTools[tool.ToAdjustmentTool()] = controls;

        foreach (var (tool, controls) in workspaceTools)
        {
            AutomationProperties.SetAutomationId(controls.Button, tool.ToString());
            if (StyleInspectorToolWithSummary(controls.Button, tool) is { } summary)
                workspaceToolSummaries[tool] = summary;
        }
        StyleInspectorTool(perspectiveCategory);
        localMaskSummaryBlock = StyleInspectorToolWithSummaryKey(localMaskCategory, "localMasks");
        spotHealSummaryBlock = StyleInspectorToolWithSummaryKey(spotHealCategory, "spotHeal");

        toolsPanel.Children.Clear();
        foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
        {
            foreach (var tool in EditorAdjustmentRules.Tools(group))
            {
                InsertCaptureSharpeningBeforeDenoise(toolsPanel.Children, tool); toolsPanel.Children.Add(workspaceTools[tool].Button);
                if (tool == EditorAdjustmentTool.Geometry) toolsPanel.Children.Add(perspectiveCategory);
            }
        }
        toolsPanel.Children.Add(localMaskCategory);
        toolsPanel.Children.Add(spotHealCategory);

        presetLibraryButton = new Button
        {
            Content = new TextBlock { Text = Loc.Text("我的预设"), TextWrapping = TextWrapping.Wrap },
            Style = (Style)findResource("ToolButton"),
            MinHeight = 32,
            HorizontalContentAlignment = HorizontalAlignment.Left
        };
        AutomationProperties.SetName(presetLibraryButton, Loc.Text("我的预设"));
        AutomationProperties.SetAutomationId(presetLibraryButton, "preset.quick.open");
        presetLibraryButton.PreviewMouseDown += (_, _) => preserveQuickPresetInputs();
        presetLibraryButton.PreviewGotKeyboardFocus += (_, _) => preserveQuickPresetInputs();
        presetLibraryButton.Click += (_, _) => toggleQuickPresets();
        toolsPanel.Children.Add(presetLibraryButton);
        if (inspector.QuickPresetsVisible) refreshQuickPresets();
        _ = toolBody;
        _ = toolsScroller;
    }

    internal static void StyleInspectorTool(Button button) =>
        _ = StyleInspectorToolWithSummary(button, null);

    private static TextBlock? StyleInspectorToolWithSummary(Button button, EditorAdjustmentTool? tool) =>
        StyleInspectorToolWithSummaryKey(button, tool?.ToString());

    private static TextBlock? StyleInspectorToolWithSummaryKey(Button button, string? summaryIdSuffix)
    {
        button.HorizontalContentAlignment = HorizontalAlignment.Stretch;
        if (button.Content is DockPanel existingDock)
        {
            return existingDock.Children.OfType<TextBlock>()
                .FirstOrDefault(tb => Equals(tb.Tag, "tool-summary"));
        }
        if (button.Content is not StackPanel stack || stack.Children.Count != 2 ||
            stack.Children[1] is not TextBlock title) return null;
        var icon = stack.Children[0];
        stack.Children.Clear();
        var row = new DockPanel { IsHitTestVisible = false };
        DockPanel.SetDock(icon, Dock.Left);
        row.Children.Add(icon);
        TextBlock? summary = null;
        if (summaryIdSuffix is { Length: > 0 } idSuffix)
        {
            summary = new TextBlock
            {
                Tag = "tool-summary",
                FontFamily = new FontFamily("Cascadia Mono, Consolas, Segoe UI"),
                TextAlignment = TextAlignment.Right,
                TextWrapping = TextWrapping.NoWrap,
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(8, 0, 2, 0),
                Visibility = Visibility.Collapsed
            };
            Typography.SetNumeralAlignment(summary, FontNumeralAlignment.Tabular);
            summary.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            summary.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            AutomationProperties.SetAutomationId(summary, "tool.summary." + idSuffix);
            DockPanel.SetDock(summary, Dock.Right);
            row.Children.Add(summary);
        }
        title.TextWrapping = TextWrapping.Wrap;
        title.TextAlignment = TextAlignment.Left;
        row.Children.Add(title);
        button.Content = row;
        return summary;
    }

    internal static void DetachFromParent(FrameworkElement element)
    {
        switch (element.Parent)
        {
            case Panel panel:
                panel.Children.Remove(element);
                break;
            case Decorator decorator when ReferenceEquals(decorator.Child, element):
                decorator.Child = null;
                break;
            case ContentControl contentControl when ReferenceEquals(contentControl.Content, element):
                contentControl.Content = null;
                break;
        }
    }

    internal static void ReconcilePanelChildren(Panel panel, IReadOnlyList<UIElement> desired)
    {
        var desiredSet = new HashSet<UIElement>(desired, ReferenceEqualityComparer.Instance);
        for (var i = panel.Children.Count - 1; i >= 0; i--)
        {
            if (!desiredSet.Contains(panel.Children[i]))
                panel.Children.RemoveAt(i);
        }
        for (var i = 0; i < desired.Count; i++)
        {
            var element = desired[i];
            if (i < panel.Children.Count && ReferenceEquals(panel.Children[i], element))
                continue;
            var existingIndex = panel.Children.IndexOf(element);
            if (existingIndex >= 0)
                panel.Children.RemoveAt(existingIndex);
            else if (element is FrameworkElement fe)
                DetachFromParent(fe);
            panel.Children.Insert(i, element);
        }
    }

    internal void RestoreExclusiveToolsOrder(StackPanel toolsPanel, Button perspectiveCategory, Func<EditorAdjustmentTool, Border>? resolveMultiToolHost = null)
    {
        var desired = new List<UIElement>();
        foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
        {
            foreach (var tool in EditorAdjustmentRules.Tools(group))
            {
                if (workspaceTools.TryGetValue(tool, out var controls)) { InsertCaptureSharpeningBeforeDenoise(desired, tool); desired.Add(controls.Button); }
                if (resolveMultiToolHost != null && InspectorExpansionRules.IsInlineSingleParameter(tool))
                    desired.Add(resolveMultiToolHost(tool));
                if (tool == EditorAdjustmentTool.Geometry)
                    desired.Add(perspectiveCategory);
            }
        }
        if (localMaskCategoryButton != null)
            desired.Add(localMaskCategoryButton);
        if (spotHealCategoryButton != null)
            desired.Add(spotHealCategoryButton);
        if (presetLibraryButton != null)
            desired.Add(presetLibraryButton);
        ReconcilePanelChildren(toolsPanel, desired);
        multiExpandLayoutActive = false;
    }

    internal void PositionInspectorContent(
        StackPanel toolsPanel,
        FrameworkElement toolBody,
        ScrollViewer toolsScroller,
        Button filmCategory,
        Button lensCategory,
        InspectorToolController inspector,
        Func<EditorAdjustmentTool, Border>? resolveMultiToolHost = null)
    {
        var isLocalModal = inspector.ToolMode is EditorToolMode.LocalMasks or EditorToolMode.SpotHeal;
        var isLocalCategory = inspector.IsLocalCategoryActive;
        var index = toolsPanel.Children.IndexOf(toolBody);
        if (inspector.ExpandedGroup != null || isLocalModal)
        {
            FrameworkElement? anchor = inspector.ToolMode == EditorToolMode.LocalMasks ? localMaskCategoryButton :
                inspector.ToolMode == EditorToolMode.SpotHeal ? spotHealCategoryButton :
                inspector.QuickPresetsVisible ? presetLibraryButton :
                inspector.ExpandedGroup == EditorAdjustmentGroup.Geometry ? lensCategory :
                inspector.CurrentTool == EditorAdjustmentTool.Strength ? filmCategory :
                resolveMultiToolHost != null && InspectorExpansionRules.IsInlineSingleParameter(inspector.CurrentTool)
                    ? resolveMultiToolHost(inspector.CurrentTool)
                    : workspaceTools.GetValueOrDefault(inspector.CurrentTool).Button;
            var after = anchor == null ? -1 : toolsPanel.Children.IndexOf(anchor);
            if (index != after + 1 || index < 0)
            {
                if (index >= 0) toolsPanel.Children.RemoveAt(index);
                after = anchor == null ? -1 : toolsPanel.Children.IndexOf(anchor);
                toolsPanel.Children.Insert(after + 1, toolBody);
            }
        }
        if (!isLocalCategory && inspector.ScrolledGroup != inspector.ExpandedGroup)
        {
            inspector.ScrolledGroup = inspector.ExpandedGroup;
            toolsScroller.ScrollToTop();
        }
    }

    internal void BuildFilms(
        Panel filmStrip,
        Panel unreadableLooksPanel,
        FrameworkElement lookEmpty,
        Button lookImport,
        Button lookEmptyAction,
        FrameworkElement lookSearchClear,
        InspectorToolController inspector,
        Func<string, object> findResource,
        bool hasFile,
        bool exporting,
        bool transformActive,
        Func<bool> resolveTransformDraft,
        Func<bool> isRawOrNoFile,
        Action<Adjustments> clearMasterRecipe,
        Action<FilmEntry> selectFilm,
        Action<string> renameImportedLook,
        Action<UnreadableLook> removeUnreadableLook)
    {
        filmStrip.Children.Clear();
        filmButtons.Clear();
        importLookButton = lookImport;
        var visible = inspector.VisibleBrowserFilms();
        lookEmptyAction.Content = Loc.Text(string.IsNullOrWhiteSpace(inspector.LookQuery) ? "全部外观" : "清除搜索");
        lookSearchClear.Visibility = string.IsNullOrWhiteSpace(inspector.LookQuery) ? Visibility.Collapsed : Visibility.Visible;
        var ordered = inspector.LookCategory == LookBrowserCategory.Recent
            ? visible
            : FilmGrouping.Arrange(visible, film => film.Path == null, film => film.Group).Select(item => item.Value);

        foreach (var film in ordered)
        {
            var stack = new StackPanel();
            var artwork = new Grid { Width = 46, Height = 46 };
            if (film.Artwork != null && File.Exists(film.Artwork))
                artwork.Children.Add(new Image { Source = new BitmapImage(new Uri(film.Artwork)), Width = 46, Height = 46 });
            else
                artwork.Children.Add(new EditorIcon { Kind = film.Path == null ? "Neutral" : "Film", Width = 28, Height = 46 });

            if (film.CompatibilityMode != 0)
            {
                var badge = new EditorIcon { Kind = "Clipping", Width = 18, Height = 18 };
                badge.SetResourceReference(TextElement.ForegroundProperty, "Accent");
                var backing = new Border
                {
                    Child = badge,
                    Padding = new Thickness(3),
                    CornerRadius = new CornerRadius(3),
                    HorizontalAlignment = HorizontalAlignment.Right,
                    VerticalAlignment = VerticalAlignment.Top
                };
                backing.SetResourceReference(Border.BackgroundProperty, "Surface");
                AutomationProperties.SetName(backing, Loc.Text("兼容导入"));
                artwork.Children.Add(backing);
            }

            stack.Children.Add(artwork);
            var displayName = film.Path == null ? Loc.Text("中性") : film.Name;
            if (film.CompatibilityMode != 0)
                displayName += " · " + Loc.Text(film.CompatibilityMode == 8 ? "近似基础 · 未验证" : "兼容导入 · 未验证");
            else if (film.AppearanceUnverified)
                displayName += " · " + Loc.Text("效果未验证");

            var caption = new TextBlock
            {
                Text = displayName,
                MinHeight = 29,
                TextWrapping = TextWrapping.Wrap,
                TextAlignment = TextAlignment.Center,
                Margin = new Thickness(0, 5, 0, 0)
            };
            caption.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            stack.Children.Add(caption);

            var button = new Button
            {
                Content = stack,
                Style = (Style)findResource("QuietButton"),
                Padding = new Thickness(3, 5, 3, 5),
                HorizontalContentAlignment = HorizontalAlignment.Stretch,
                ToolTip = displayName
            };
            AutomationProperties.SetName(button, displayName);
            if (film.Path != null && !InspectorToolController.IsBuiltInLook(film.Path))
            {
                var menu = new ContextMenu();
                var rename = new MenuItem { Header = Loc.Text("重命名外观") };
                AutomationProperties.SetAutomationId(rename, "look.rename.open");
                rename.Click += (_, _) => renameImportedLook(film.Path);
                menu.Items.Add(rename);
                button.ContextMenu = menu;
            }
            button.Click += (_, _) => selectFilm(film);
            filmStrip.Children.Add(button);
            filmButtons[film.Path ?? ""] = button;
        }

        BuildUnreadableLooks(unreadableLooksPanel, inspector, findResource, exporting, transformActive, removeUnreadableLook);
        lookEmpty.Visibility = visible.Count == 0 && unreadableLooksPanel.Visibility != Visibility.Visible ? Visibility.Visible : Visibility.Collapsed;
        _ = hasFile;
        _ = resolveTransformDraft;
        _ = isRawOrNoFile;
        _ = clearMasterRecipe;
    }

    private static void BuildUnreadableLooks(
        Panel unreadableLooksPanel,
        InspectorToolController inspector,
        Func<string, object> findResource,
        bool exporting,
        bool transformActive,
        Action<UnreadableLook> removeUnreadableLook)
    {
        unreadableLooksPanel.Children.Clear();
        var unreadable = inspector.LookLibrary?.ListUnreadable() ?? Array.Empty<UnreadableLook>();
        var show = unreadable.Count > 0 &&
            inspector.LookCategory is LookBrowserCategory.All or LookBrowserCategory.Custom &&
            string.IsNullOrWhiteSpace(inspector.LookQuery);
        unreadableLooksPanel.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
        if (!show) return;

        var index = 0;
        var rowIds = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var bad in unreadable)
        {
            index++;
            var rowId = bad.Id is { Length: > 0 } badId && Guid.TryParseExact(badId, "D", out _) && rowIds.Add(badId)
                ? badId
                : "unreadable." + index;
            var displayName = !string.IsNullOrWhiteSpace(bad.Name) ? Loc.Format("{0}（损坏）", bad.Name) : Loc.Text("损坏的预设");
            var row = new Border { Padding = new Thickness(0, 6, 0, 6), Opacity = 0.75 };
            AutomationProperties.SetAutomationId(row, "looks.unreadable.row." + rowId);
            var dock = new DockPanel();
            var delete = new Button
            {
                Content = Loc.Text("删除"),
                Style = (Style)findResource("ToolButton"),
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(8, 0, 0, 0),
                IsEnabled = !exporting && !transformActive
            };
            AutomationProperties.SetAutomationId(delete, "looks.unreadable.delete." + rowId);
            AutomationProperties.SetName(delete, Loc.Text("删除"));
            delete.Click += (_, _) => removeUnreadableLook(bad);
            DockPanel.SetDock(delete, Dock.Right);
            dock.Children.Add(delete);
            var labels = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
            var title = new TextBlock { Text = displayName, FontWeight = FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap };
            title.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            labels.Children.Add(title);
            var warning = new TextBlock { Text = Loc.Text("本地记录损坏。"), TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 2, 0, 0) };
            warning.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            warning.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            labels.Children.Add(warning);
            dock.Children.Add(labels);
            var stack = new StackPanel();
            stack.Children.Add(new Separator { Margin = new Thickness(0, 0, 0, 6) });
            stack.Children.Add(dock);
            row.Child = stack;
            unreadableLooksPanel.Children.Add(row);
        }
    }

    internal void BuildMasterRecipes(
        Panel recipeStrip,
        Func<string, object> findResource,
        Action<MasterRecipe?> selectRecipe)
    {
        recipeArtwork.Clear();
        Add(null);
        foreach (var recipe in MasterRecipe.All) Add(recipe);

        void Add(MasterRecipe? recipe)
        {
            var content = new StackPanel();
            var artwork = new Grid { Width = 46, Height = 46, ClipToBounds = true };
            if (recipe != null)
            {
                var fallbackSource = LoadStaticRecipeArtwork(recipe.ArtworkPath);
                EditorIcon? fallbackIcon = null;
                if (fallbackSource == null)
                {
                    fallbackIcon = new EditorIcon { Kind = "Photo", Width = 28, Height = 46 };
                    artwork.Children.Add(fallbackIcon);
                }
                var image = new Image
                {
                    Source = fallbackSource,
                    Width = 46,
                    Height = 46,
                    Stretch = Stretch.Uniform,
                    ClipToBounds = true,
                    HorizontalAlignment = HorizontalAlignment.Center,
                    VerticalAlignment = VerticalAlignment.Center,
                    Visibility = fallbackSource != null ? Visibility.Visible : Visibility.Collapsed
                };
                RenderOptions.SetBitmapScalingMode(image, BitmapScalingMode.HighQuality);
                artwork.Children.Add(image);
                recipeArtwork[recipe.Id] = new RecipeTileArtwork(image, fallbackSource, fallbackIcon);
            }
            else
            {
                artwork.Children.Add(new EditorIcon { Kind = "Neutral", Width = 28, Height = 46 });
            }
            content.Children.Add(artwork);
            var title = new TextBlock
            {
                Text = Loc.Text(recipe?.Name ?? "无配方"),
                FontWeight = FontWeights.SemiBold,
                TextWrapping = TextWrapping.Wrap,
                TextAlignment = TextAlignment.Center,
                Margin = new Thickness(0, 5, 0, 0)
            };
            title.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            content.Children.Add(title);
            var caption = new TextBlock
            {
                Text = Loc.Text(recipe?.Subtitle ?? "中性直出"),
                MinHeight = 28,
                TextWrapping = TextWrapping.Wrap,
                TextAlignment = TextAlignment.Center,
                Margin = new Thickness(0, 2, 0, 0)
            };
            caption.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            content.Children.Add(caption);
            var button = new Button
            {
                Content = content,
                Style = (Style)findResource("QuietButton"),
                Padding = new Thickness(3, 5, 3, 5),
                HorizontalContentAlignment = HorizontalAlignment.Stretch,
                VerticalContentAlignment = VerticalAlignment.Top,
                ToolTip = recipe == null ? Loc.Text("中性直出") : $"{Loc.Text(recipe.Name)} · {Loc.Text(recipe.Summary)}"
            };
            AutomationProperties.SetAutomationId(button, "recipe." + (recipe?.Id ?? "neutral"));
            AutomationProperties.SetName(button, Loc.Text(recipe?.Name ?? "无配方"));
            button.Click += (_, _) => selectRecipe(recipe);
            recipeStrip.Children.Add(button);
            recipeButtons[recipe?.Id ?? ""] = button;
        }
    }

    internal bool SetMasterRecipePreview(string recipeId, ImageSource? livePreview)
    {
        if (string.IsNullOrEmpty(recipeId) || !recipeArtwork.TryGetValue(recipeId, out var entry))
            return false;
        if (livePreview != null)
        {
            entry.Image.Source = livePreview;
            entry.Image.Stretch = Stretch.UniformToFill;
            entry.Image.Visibility = Visibility.Visible;
            if (entry.FallbackIcon != null)
                entry.FallbackIcon.Visibility = Visibility.Collapsed;
        }
        else
        {
            RestoreStaticRecipeArtwork(entry);
        }
        return true;
    }

    internal void ResetMasterRecipePreviews()
    {
        foreach (var entry in recipeArtwork.Values)
            RestoreStaticRecipeArtwork(entry);
    }

    internal Image? TryGetMasterRecipeImage(string recipeId) =>
        recipeArtwork.TryGetValue(recipeId, out var entry) ? entry.Image : null;

    internal ImageSource? TryGetMasterRecipeFallbackArtwork(string recipeId) =>
        recipeArtwork.TryGetValue(recipeId, out var entry) ? entry.FallbackSource : null;

    private static void RestoreStaticRecipeArtwork(RecipeTileArtwork entry)
    {
        entry.Image.Source = entry.FallbackSource;
        entry.Image.Stretch = Stretch.Uniform;
        entry.Image.Visibility = entry.FallbackSource != null ? Visibility.Visible : Visibility.Collapsed;
        if (entry.FallbackIcon != null)
            entry.FallbackIcon.Visibility = entry.FallbackSource == null ? Visibility.Visible : Visibility.Collapsed;
    }

    private static ImageSource? LoadStaticRecipeArtwork(string artworkPath)
    {
        if (string.IsNullOrEmpty(artworkPath) || !File.Exists(artworkPath))
            return null;
        try
        {
            var bitmap = new BitmapImage();
            bitmap.BeginInit();
            bitmap.CacheOption = BitmapCacheOption.OnLoad;
            bitmap.UriSource = new Uri(artworkPath, UriKind.Absolute);
            bitmap.EndInit();
            bitmap.Freeze();
            return bitmap;
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or NotSupportedException or FormatException or ArgumentException)
        {
            return null;
        }
    }

    internal static void UpdateParameterToolRing(
        Parameter id,
        (Button Button, AdjustmentRing Ring) controls,
        bool hasFile,
        bool exporting,
        bool hdrEditing,
        EditorToolMode toolMode,
        HDRRenditionParameter? selectedHdrRenditionParameter,
        ToneControlParameter? selectedToneParameter,
        AtmosphereParameter? selectedAtmosphereParameter,
        Parameter selectedParameter,
        Adjustments settings,
        bool? selectedOverride = null)
    {
        controls.Button.IsEnabled = hasFile && !exporting && (!hdrEditing || HDRSettings.Supports(id));
        var selected = selectedOverride ?? (toolMode == EditorToolMode.Parameter && selectedHdrRenditionParameter == null &&
            selectedToneParameter == null && selectedAtmosphereParameter == null && id == selectedParameter);
        controls.Button.Tag = selected ? "selected" : null;
        controls.Ring.Selected = selected;
        var p = ParameterSpec.All[(int)id];
        var range = NumericRange.For(p);
        var origin = range.Position(p.ToDisplay(settings.Default(id)));
        var offset = range.Position(p.ToDisplay(settings[id])) - origin;
        controls.Ring.Progress = id == Parameter.ToneCurve && !settings.EditingCurve.IsDefault
            ? settings.EditingCurve.Progress
            : offset == 0
                ? (id == Parameter.Sharpening && !hdrEditing && !settings.SharpenV2.IsDefault ? 1 : 0)
                : offset / (offset < 0 ? origin : 1 - origin);
        controls.Ring.InvalidateVisual();
    }

    internal static void UpdateToneToolRing(
        ToneControlParameter id,
        (Button Button, AdjustmentRing Ring) controls,
        EditorAdjustmentTool currentTool,
        bool hasFile,
        bool exporting,
        bool hdrEditing,
        Adjustments settings,
        bool? selectedOverride = null)
    {
        var selected = selectedOverride ?? (currentTool == EditorAdjustmentRules.ToolFor(id));
        controls.Button.IsEnabled = hasFile && !exporting && (!hdrEditing || HDRSettings.Supports(id));
        controls.Button.Tag = selected ? "selected" : null;
        controls.Ring.Selected = selected;
        controls.Ring.Progress = settings.EditingToneValue(id) / 100;
        controls.Ring.InvalidateVisual();
    }

    internal static void UpdateAtmosphereToolRing(
        AtmosphereParameter id,
        (Button Button, AdjustmentRing Ring) controls,
        EditorAdjustmentTool currentTool,
        bool hasFile,
        bool exporting,
        bool hdrEditing,
        Adjustments settings,
        bool? selectedOverride = null)
    {
        var selected = selectedOverride ?? (currentTool == EditorAdjustmentRules.ToolFor(id));
        controls.Button.IsEnabled = hasFile && !exporting && (!hdrEditing || id != AtmosphereParameter.Texture);
        controls.Button.Tag = selected ? "selected" : null;
        controls.Ring.Selected = selected;
        controls.Ring.Progress = settings.EditingAtmosphereValue(id) / 100;
        controls.Ring.InvalidateVisual();
    }

    internal static void UpdateHdrRenditionToolRing(
        HDRRenditionParameter id,
        (Button Button, AdjustmentRing Ring) controls,
        EditorAdjustmentTool currentTool,
        bool hasFile,
        bool exporting,
        bool hdrEditing,
        Adjustments settings,
        bool? selectedOverride = null)
    {
        var selected = selectedOverride ?? (currentTool == EditorAdjustmentRules.ToolFor(id));
        var renditionSpec = HDRRenditionSpec.For(id);
        controls.Button.IsEnabled = hasFile && !exporting && hdrEditing;
        controls.Button.Tag = selected ? "selected" : null;
        controls.Ring.Selected = selected;
        var val = settings.EditingHDRRenditionValue(id);
        controls.Ring.Progress = val / renditionSpec.Max;
        controls.Ring.InvalidateVisual();
    }

    internal static void RefreshUnavailableToolReasons(
        StackPanel toolsPanel,
        string? file,
        Adjustments settings,
        bool exporting,
        Button lensCategory,
        Button whiteBalanceCategory,
        Button geometryCategory,
        Button filmCategory,
        Button masterRecipeCategory,
        IEnumerable<Button>? skipButtons = null)
    {
        var hdr = settings.IsHDREditing;
        var raster = file != null && LibraryEntry.IsRaster(file);
        var skipped = skipButtons == null ? null : new HashSet<Button>(skipButtons, ReferenceEqualityComparer.Instance);
        foreach (var button in toolsPanel.Children.OfType<Button>())
        {
            if (skipped != null && skipped.Contains(button)) continue;
            string? reason = null;
            if (file != null && !exporting)
            {
                if (hdr && !button.IsEnabled) reason = "HDR 模式暂不支持此工具。";
                else if (ReferenceEquals(button, lensCategory) && PhotoInput.IsNormalX3f(file, settings)) reason = "此输入不支持镜头校正";
                else if (ReferenceEquals(button, whiteBalanceCategory) && !hdr && !raster && settings.AsShot == null) reason = "此照片没有可用的相机白平衡校准。";
            }
            AutomationProperties.SetHelpText(button, reason == null ? "" : Loc.Text(reason));
            ToolTipService.SetShowOnDisabled(button, true);
            if (reason != null) button.ToolTip = Loc.Text(reason);
            else if (ReferenceEquals(button, geometryCategory)) button.SetResourceReference(FrameworkElement.ToolTipProperty, "裁切、旋转、翻转和拉直");
            else if (ReferenceEquals(button, lensCategory)) button.SetResourceReference(FrameworkElement.ToolTipProperty, "镜头匹配");
            else if (ReferenceEquals(button, filmCategory)) button.SetResourceReference(FrameworkElement.ToolTipProperty, "选择胶片模拟");
            else if (ReferenceEquals(button, masterRecipeCategory)) button.SetResourceReference(FrameworkElement.ToolTipProperty, "选择大师配方");
            else button.ToolTip = AutomationProperties.GetName(button);
        }
    }

    internal void RefreshWorkspaceNavigation(
        SavedEdit? edit,
        bool dragFastPath,
        bool hasFile,
        bool exporting,
        bool closing,
        bool hdrEditing,
        bool aiRunning,
        bool lensEnabled,
        InspectorToolController inspector,
        StackPanel toolsPanel,
        FrameworkElement toolBody,
        ScrollViewer toolsScroller,
        Button filmCategory,
        Button lensCategory,
        Button perspectiveCategory,
        FrameworkElement lookStrengthRow,
        FrameworkElement quickPresetContainer,
        FrameworkElement hdrLookPanel,
        FrameworkElement quickPresetSurface,
        IReadOnlyList<FrameworkElement> allInspectorPanels,
        Func<EditorAdjustmentTool, Border>? resolveMultiToolHost = null,
        Action? restoreExclusiveLayout = null,
        Action? restoreUnusedMultiSurfaces = null,
        Adjustments? currentSettings = null,
        string? currentLut = null,
        CaptureSharpeningSettings? baselineCaptureSharpening = null,
        DenoiseSettings? baselineWaveletDenoise = null)
    {
        inspector.NormalizeExpansion(hdrEditing);
        var multiActive = inspector.IsMultiExpandActive && resolveMultiToolHost != null;
        var activeTool = inspector.CurrentTool;
        var activeGroup = inspector.ExpandedGroup ?? EditorAdjustmentRules.GroupFor(activeTool);
        if (!string.Equals(inspector.LastNavigationLanguage, Loc.Language, StringComparison.Ordinal))
        {
            inspector.LastNavigationLanguage = Loc.Language;
            inspector.ModificationCache.Invalidate();
        }
        var scope = inspector.ModificationCache.Update(
            edit,
            hdrEditing,
            dragFastPath,
            activeGroup,
            activeTool,
            out var modifiedGroups,
            out var modifiedTools,
            baselineCaptureSharpening: baselineCaptureSharpening,
            baselineWaveletDenoise: baselineWaveletDenoise);
        bool ModifiedGroup(EditorAdjustmentGroup group) => modifiedGroups.TryGetValue(group, out var value) && value;
        bool ModifiedTool(EditorAdjustmentTool tool) => modifiedTools.TryGetValue(tool, out var value) && value;
        var expandedGroup = inspector.ExpandedGroup;

        void UpdateGroupButton(EditorAdjustmentGroup group, Button button)
        {
            button.Visibility = EditorAdjustmentRules.IsGroupVisible(group, hdrEditing) ? Visibility.Visible : Visibility.Collapsed;
            var modified = ModifiedGroup(group);
            var selected = inspector.IsGroupExpanded(group);
            var title = Loc.Text(EditorAdjustmentRules.Title(group));
            ((TextBlock)button.Content).Text = title + (modified ? " •" : "");
            button.Tag = selected ? "selected" : null;
            AutomationProperties.SetName(button, title);
            AutomationProperties.SetItemStatus(button, string.Join(" · ", new[]
            {
                selected ? Loc.Format("收起{0}组", title) : Loc.Format("展开{0}组", title),
                modified ? Loc.Text("已调整") : ""
            }.Where(value => value.Length > 0)));
            button.IsEnabled = hasFile && !exporting && inspector.PendingAllReset == null;
        }

        void UpdateSectionHeader(EditorAdjustmentGroup group, bool? isFirst = null)
        {
            if (!groupSectionHeaders.TryGetValue(group, out var header) ||
                !groupSectionTitles.TryGetValue(group, out var titleBlock))
                return;
            var modified = ModifiedGroup(group);
            var title = Loc.Text(EditorAdjustmentRules.Title(group));
            var collapseLabel = Loc.Format("收起{0}组", title);
            titleBlock.Text = title + (modified ? " •" : "");
            if (isFirst is { } first)
                header.Margin = new Thickness(0, first ? 0 : 8, 0, 2);
            header.ToolTip = collapseLabel;
            AutomationProperties.SetName(header, title);
            AutomationProperties.SetItemStatus(header, string.Join(" · ", new[]
            {
                collapseLabel,
                modified ? Loc.Text("已调整") : ""
            }.Where(value => value.Length > 0)));
            header.IsEnabled = hasFile && !exporting && inspector.PendingAllReset == null;
        }

        void UpdateWorkspaceTool(EditorAdjustmentTool tool, (Button Button, AdjustmentRing Ring) controls)
        {
            var inlineSingle = InspectorExpansionRules.IsInlineSingleParameter(tool);
            controls.Button.Visibility = !inlineSingle && tool != EditorAdjustmentTool.Strength && inspector.IsGroupExpanded(EditorAdjustmentRules.GroupFor(tool))
                ? Visibility.Visible
                : Visibility.Collapsed;
            controls.Button.IsEnabled = hasFile && !exporting && (tool != EditorAdjustmentTool.Lens || lensEnabled) &&
                (!hdrEditing || InspectorExpansionRules.IsToolAvailableInHdr(tool));
            var modified = ModifiedTool(tool);
            controls.Ring.Progress = modified ? (controls.Ring.Progress == 0 ? 1 : controls.Ring.Progress) : 0;
            controls.Ring.InvalidateVisual();
            var isExpanded = inspector.IsToolExpanded(tool);
            if (workspaceToolSummaries.TryGetValue(tool, out var summaryBlock))
            {
                if (!isExpanded && modified && (currentSettings != null || edit != null))
                {
                    var summarySource = currentSettings ?? edit!.Settings.Restore();
                    var lookText = tool == EditorAdjustmentTool.Film
                        ? inspector.InspectorLookTitle(summarySource, currentLut)
                        : null;
                    var summaryText = EditorAdjustmentRules.CollapsedSummary(tool, summarySource, lookText);
                    if (!string.IsNullOrEmpty(summaryText))
                    {
                        summaryBlock.Text = summaryText;
                        summaryBlock.Visibility = Visibility.Visible;
                    }
                    else
                    {
                        summaryBlock.Text = "";
                        summaryBlock.Visibility = Visibility.Collapsed;
                    }
                }
                else
                {
                    summaryBlock.Text = "";
                    summaryBlock.Visibility = Visibility.Collapsed;
                }
            }
            var isSelected = multiActive ? isExpanded : activeTool == tool;
            AutomationProperties.SetItemStatus(controls.Button, string.Join(" · ", new[]
            {
                isSelected ? Loc.Text("当前工具") : "",
                modified ? Loc.Text("已调整") : ""
            }.Where(value => value.Length > 0)));
        }

        void UpdateLocalGroupAndTools()
        {
            var isLocalCategory = inspector.IsLocalCategoryActive && !inspector.QuickPresetsVisible &&
                inspector.ToolMode is not (EditorToolMode.Geometry or EditorToolMode.Lens);
            var masksModified = (currentSettings != null && !currentSettings.LocalMasks.IsDefault) ||
                (currentSettings == null && edit != null && !edit.Settings.Restore().LocalMasks.IsDefault);
            var spotsModified = (currentSettings != null && !currentSettings.SpotHeal.IsDefault) ||
                (currentSettings == null && edit != null && !edit.Settings.Restore().SpotHeal.IsDefault);
            var localModified = masksModified || spotsModified;

            if (localGroupButton is { } localBtn)
            {
                var localTitle = Loc.Text("局部");
                ((TextBlock)localBtn.Content).Text = localTitle + (localModified ? " •" : "");
                localBtn.Tag = isLocalCategory ? "selected" : null;
                localBtn.IsEnabled = hasFile && !exporting && !hdrEditing && inspector.PendingAllReset == null;
                localBtn.ToolTip = hdrEditing ? Loc.Text("HDR 模式暂不支持局部蒙版与污点修复") : null;
                AutomationProperties.SetName(localBtn, localTitle);
                AutomationProperties.SetItemStatus(localBtn, string.Join(" · ", new[]
                {
                    isLocalCategory ? Loc.Format("收起{0}组", localTitle) : Loc.Format("展开{0}组", localTitle),
                    localModified ? Loc.Text("已调整") : ""
                }.Where(value => value.Length > 0)));
            }

            if (localMaskCategoryButton != null)
            {
                localMaskCategoryButton.Visibility = isLocalCategory ? Visibility.Visible : Visibility.Collapsed;
                if (localMaskSummaryBlock != null)
                {
                    var masksOpen = inspector.ToolMode == EditorToolMode.LocalMasks;
                    if (isLocalCategory && !masksOpen && masksModified && currentSettings != null)
                    {
                        localMaskSummaryBlock.Text = currentSettings.LocalMasks.Layers.Count.ToString();
                        localMaskSummaryBlock.Visibility = Visibility.Visible;
                    }
                    else
                    {
                        localMaskSummaryBlock.Text = "";
                        localMaskSummaryBlock.Visibility = Visibility.Collapsed;
                    }
                }
            }

            if (spotHealCategoryButton != null)
            {
                spotHealCategoryButton.Visibility = isLocalCategory ? Visibility.Visible : Visibility.Collapsed;
                if (spotHealSummaryBlock != null)
                {
                    var spotsOpen = inspector.ToolMode == EditorToolMode.SpotHeal;
                    if (isLocalCategory && !spotsOpen && spotsModified && currentSettings != null)
                    {
                        spotHealSummaryBlock.Text = currentSettings.SpotHeal.Items.Count.ToString();
                        spotHealSummaryBlock.Visibility = Visibility.Visible;
                    }
                    else
                    {
                        spotHealSummaryBlock.Text = "";
                        spotHealSummaryBlock.Visibility = Visibility.Collapsed;
                    }
                }
            }
        }

        if (scope == InspectorRefreshScope.DragFastPath)
        {
            if (groupButtons.TryGetValue(activeGroup, out var activeGroupButton))
                UpdateGroupButton(activeGroup, activeGroupButton);
            if (multiActive && inspector.ExpansionMode == InspectorExpansionMode.MultiByType)
                UpdateSectionHeader(activeGroup);
            if (workspaceTools.TryGetValue(activeTool, out var activeControls))
                UpdateWorkspaceTool(activeTool, activeControls);
            if ((lookStrengthRow.Visibility == Visibility.Visible || hdrLookPanel.Visibility == Visibility.Visible) &&
                groupButtons.TryGetValue(EditorAdjustmentGroup.Looks, out var looksButton))
            {
                UpdateGroupButton(EditorAdjustmentGroup.Looks, looksButton);
                if (multiActive && inspector.ExpansionMode == InspectorExpansionMode.MultiByType)
                    UpdateSectionHeader(EditorAdjustmentGroup.Looks);
            }
            UpdateLocalGroupAndTools();
            return;
        }

        foreach (var (group, button) in groupButtons) UpdateGroupButton(group, button);
        foreach (var (tool, controls) in workspaceTools) UpdateWorkspaceTool(tool, controls);
        UpdateLocalGroupAndTools();

        if (multiActive)
        {
            restoreUnusedMultiSurfaces?.Invoke();
            quickPresetContainer.Visibility = Visibility.Collapsed;
            hdrLookPanel.Visibility = Visibility.Collapsed;
            quickPresetSurface.Visibility = Visibility.Collapsed;
            quickPresetSurface.IsEnabled = hasFile && !exporting && !closing && !aiRunning;
            perspectiveCategory.Visibility = Visibility.Collapsed;
            if (localMaskCategoryButton != null) localMaskCategoryButton.Visibility = Visibility.Collapsed;
            if (spotHealCategoryButton != null) spotHealCategoryButton.Visibility = Visibility.Collapsed;
            toolBody.Visibility = Visibility.Collapsed;

            var desired = new List<UIElement>();
            var isFirst = true;
            var anyExpanded = false;
            var showGroupSectionHeaders = inspector.ExpansionMode == InspectorExpansionMode.MultiByType;
            var looksExpanded = inspector.IsGroupExpanded(EditorAdjustmentGroup.Looks);
            foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
            {
                if (!InspectorExpansionRules.IsCoExpandable(group) ||
                    !EditorAdjustmentRules.IsGroupVisible(group, hdrEditing) ||
                    !inspector.IsGroupExpanded(group))
                    continue;
                anyExpanded = true;
                if (showGroupSectionHeaders)
                {
                    UpdateSectionHeader(group, isFirst);
                    isFirst = false;
                    if (groupSectionHeaders.TryGetValue(group, out var header))
                        desired.Add(header);
                }
                AppendGroupHeaderAccessoryMulti(desired, group, hdrEditing, hdrLookPanel, lookStrengthRow);
                if (!(group == EditorAdjustmentGroup.Looks && hdrEditing))
                {
                    foreach (var tool in EditorAdjustmentRules.Tools(group))
                    {
                        if (tool == EditorAdjustmentTool.Strength) continue;
                        if (InspectorExpansionRules.IsInlineSingleParameter(tool))
                        {
                            workspaceTools[tool].Button.Visibility = Visibility.Collapsed;
                            var host = resolveMultiToolHost!(tool);
                            host.Visibility = Visibility.Visible;
                            desired.Add(host);
                            continue;
                        }
                        desired.Add(workspaceTools[tool].Button);
                        if (inspector.IsToolExpanded(tool))
                        {
                            var host = resolveMultiToolHost!(tool);
                            host.Visibility = Visibility.Visible;
                            desired.Add(host);
                        }
                    }
                }
                if (group == EditorAdjustmentGroup.Looks && presetLibraryButton is { } multiPresetBtn)
                {
                    multiPresetBtn.Visibility = Visibility.Visible;
                    multiPresetBtn.IsEnabled = hasFile && !exporting && !inspector.TransferPreparing;
                    multiPresetBtn.Tag = null;
                    desired.Add(multiPresetBtn);
                }
            }
            if (!looksExpanded || hdrEditing)
                lookStrengthRow.Visibility = Visibility.Collapsed;
            if (!looksExpanded || !hdrEditing)
                hdrLookPanel.Visibility = Visibility.Collapsed;
            if (!looksExpanded && presetLibraryButton is { } collapsedPresetBtn)
                collapsedPresetBtn.Visibility = Visibility.Collapsed;
            SyncCaptureSharpeningMultiVisibility(inspector.IsGroupExpanded(EditorAdjustmentGroup.Detail));
            desired.Add(toolBody);
            ReconcilePanelChildren(toolsPanel, desired);
            toolsScroller.Visibility = anyExpanded ? Visibility.Visible : Visibility.Collapsed;
            multiExpandLayoutActive = true;
            return;
        }

        if (multiExpandLayoutActive)
        {
            restoreExclusiveLayout?.Invoke();
            RestoreExclusiveToolsOrder(toolsPanel, perspectiveCategory, resolveMultiToolHost);
        }
        var isLocalModal = inspector.ToolMode is EditorToolMode.LocalMasks or EditorToolMode.SpotHeal;
        var isLocalCategoryOnly = inspector.LocalGroupExpanded && !isLocalModal;
        toolBody.Visibility = isLocalCategoryOnly ? Visibility.Collapsed : Visibility.Visible;

        if (resolveMultiToolHost != null)
        {
            foreach (var group in Enum.GetValues<EditorAdjustmentGroup>())
            {
                foreach (var tool in EditorAdjustmentRules.Tools(group))
                {
                    if (!InspectorExpansionRules.IsInlineSingleParameter(tool)) continue;
                    var host = resolveMultiToolHost(tool);
                    if (host.Parent == null && workspaceTools.TryGetValue(tool, out var anchorControls))
                    {
                        var anchorIndex = toolsPanel.Children.IndexOf(anchorControls.Button);
                        if (anchorIndex >= 0)
                            toolsPanel.Children.Insert(anchorIndex + 1, host);
                    }
                    var showHost = !inspector.IsLocalCategoryActive && !inspector.QuickPresetsVisible &&
                        expandedGroup == group && EditorAdjustmentRules.IsGroupVisible(group, hdrEditing);
                    host.Visibility = showHost ? Visibility.Visible : Visibility.Collapsed;
                }
            }
        }

        if (presetLibraryButton is { } presetBtn)
        {
            presetBtn.Visibility = !inspector.IsLocalCategoryActive && expandedGroup == EditorAdjustmentGroup.Looks ? Visibility.Visible : Visibility.Collapsed;
            presetBtn.IsEnabled = hasFile && !exporting;
            presetBtn.Tag = inspector.QuickPresetsVisible ? "selected" : null;
        }
        var expanded = inspector.IsLocalCategoryActive || expandedGroup != null;
        var quickVisible = inspector.QuickPresetsVisible;
        quickPresetContainer.Visibility = expanded && quickVisible ? Visibility.Visible : Visibility.Collapsed;
        hdrLookPanel.Visibility = expanded && quickVisible && hdrEditing ? Visibility.Visible : Visibility.Collapsed;
        quickPresetSurface.Visibility = expanded && quickVisible ? Visibility.Visible : Visibility.Collapsed;
        quickPresetSurface.IsEnabled = hasFile && !exporting && !closing && !aiRunning;
        if (expanded && quickVisible)
        {
            foreach (var panel in allInspectorPanels)
                panel.Visibility = Visibility.Collapsed;
            foreach (var controls in workspaceTools.Values)
            {
                controls.Button.Tag = null;
                controls.Ring.Selected = false;
                controls.Ring.InvalidateVisual();
            }
        }
        var showStrength = expandedGroup == EditorAdjustmentGroup.Looks && !hdrEditing && !quickVisible && !inspector.IsLocalCategoryActive;
        lookStrengthRow.Visibility = showStrength ? Visibility.Visible : Visibility.Collapsed;
        SyncCaptureSharpeningExclusiveVisibility(expandedGroup, quickVisible, inspector.IsLocalCategoryActive);
        toolsScroller.Visibility = expanded ? Visibility.Visible : Visibility.Collapsed;
        PositionInspectorContent(toolsPanel, toolBody, toolsScroller, filmCategory, lensCategory, inspector, resolveMultiToolHost);
        perspectiveCategory.Visibility = !inspector.IsLocalCategoryActive && expandedGroup == EditorAdjustmentGroup.Geometry ? Visibility.Visible : Visibility.Collapsed;
        if (!expanded)
        {
            foreach (var panel in allInspectorPanels)
                panel.Visibility = Visibility.Collapsed;
        }
    }
}
