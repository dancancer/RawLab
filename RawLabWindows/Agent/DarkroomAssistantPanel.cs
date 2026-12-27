using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;

namespace RawLab.Windows.Agent;

public sealed class DarkroomAssistantPanel : Border
{
    private readonly TextBlock headerTitle;
    private readonly Border providerBadgeBorder;
    private readonly TextBlock providerBadgeText;
    private readonly Button closeButton;
    private readonly CheckBox zeroWriteCheck;
    private readonly TextBlock anchorsLabel;
    private readonly ToggleButton pickAnchorToggle;
    private readonly WrapPanel anchorsWrap;
    private readonly TextBlock reasoningHeading;
    private readonly StackPanel stepsStack;
    private readonly TextBlock emptyTraceHint;
    private readonly TextBlock errorBannerText;
    private readonly TextBlock noticeBannerText = new();
    private readonly Border proposalCard;
    private readonly TextBlock proposalTitleText;
    private readonly TextBlock proposalDiffText;
    private readonly TextBlock proposalNoticeText = new();
    private readonly Button applyProposalButton;
    private readonly Button discardPreviewButton;
    private readonly Button savePresetButton;
    private readonly Button undoButton;
    private readonly TextBox goalInput;
    private readonly Button runButton;
    private readonly Button stopButton;
    private readonly WrapPanel quickPromptsPanel;
    private readonly Button[] quickPromptButtons;
    private readonly TextBlock skillLabel = new();
    private readonly ComboBox skillCombo = new();
    private readonly Button customSkillButton = new();
    private readonly Button clearCustomSkillButton = new();

    private bool syncingZeroWrite;
    private bool syncingSkill;

    public event Action? CloseRequested;
    public event Action<string, bool>? RunRequested;
    public event Action? StopRequested;
    public event Action<bool>? ZeroWriteModeChanged;
    public event Action<bool>? PickAnchorToggled;
    public event Action<Guid>? AnchorChipClicked;
    public event Action? ApplyZeroWriteProposalRequested;
    public event Action? DiscardZeroWritePreviewRequested;
    public event Action? SaveProposalAsPresetRequested;
    public event Action? UndoAssistantEditRequested;
    public event Action<string>? SkillProfileSelected;
    public event Action? AttachCustomSkillRequested;
    public event Action? ClearCustomSkillRequested;

    public string GoalText
    {
        get => goalInput.Text;
        set => goalInput.Text = value;
    }

    public bool IsZeroWritePreview => zeroWriteCheck.IsChecked == true;

    public DarkroomAssistantPanel()
    {
        BorderThickness = new Thickness(1, 0, 0, 0);
        Padding = new Thickness(12, 10, 12, 12);
        SetResourceReference(BackgroundProperty, "Surface");
        SetResourceReference(BorderBrushProperty, "Outline");
        AutomationProperties.SetAutomationId(this, "assistant.sidebar");

        var root = new Grid();
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });

        var header = new DockPanel { Margin = new Thickness(0, 0, 0, 8) };
        closeButton = new Button
        {
            Content = "×",
            Width = 28,
            Height = 28,
            MinHeight = 24,
            Padding = new Thickness(0),
            Margin = new Thickness(6, 0, 0, 0)
        };
        closeButton.SetResourceReference(StyleProperty, "QuietButton");
        AutomationProperties.SetAutomationId(closeButton, "assistant.close");
        closeButton.Click += (_, _) => CloseRequested?.Invoke();
        DockPanel.SetDock(closeButton, Dock.Right);
        header.Children.Add(closeButton);

        providerBadgeText = new TextBlock { FontWeight = FontWeights.SemiBold };
        providerBadgeText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        providerBadgeText.SetResourceReference(TextBlock.ForegroundProperty, "SelectedForeground");
        providerBadgeBorder = new Border
        {
            CornerRadius = new CornerRadius(5),
            Padding = new Thickness(7, 2, 7, 2),
            Margin = new Thickness(6, 0, 0, 0),
            VerticalAlignment = VerticalAlignment.Center,
            Child = providerBadgeText
        };
        providerBadgeBorder.SetResourceReference(BackgroundProperty, "SelectedSurface");
        DockPanel.SetDock(providerBadgeBorder, Dock.Right);
        header.Children.Add(providerBadgeBorder);

        headerTitle = new TextBlock
        {
            FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center,
            TextTrimming = TextTrimming.CharacterEllipsis
        };
        header.Children.Add(headerTitle);
        Grid.SetRow(header, 0);
        root.Children.Add(header);

        var controlsBand = new StackPanel { Margin = new Thickness(0, 0, 0, 8) };
        zeroWriteCheck = new CheckBox { Margin = new Thickness(0, 0, 0, 8) };
        AutomationProperties.SetAutomationId(zeroWriteCheck, "assistant.zeroWriteToggle");
        zeroWriteCheck.Checked += (_, _) => { if (!syncingZeroWrite) ZeroWriteModeChanged?.Invoke(true); };
        zeroWriteCheck.Unchecked += (_, _) => { if (!syncingZeroWrite) ZeroWriteModeChanged?.Invoke(false); };
        controlsBand.Children.Add(zeroWriteCheck);
        controlsBand.Children.Add(BuildSkillSelectorRow());

        var anchorCard = new Border
        {
            CornerRadius = new CornerRadius(7),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(9, 7, 9, 7)
        };
        anchorCard.SetResourceReference(BackgroundProperty, "WindowSurface");
        anchorCard.SetResourceReference(BorderBrushProperty, "Outline");

        var anchorStack = new StackPanel();
        var anchorHeader = new DockPanel { Margin = new Thickness(0, 0, 0, 5) };
        pickAnchorToggle = new ToggleButton
        {
            Padding = new Thickness(8, 2, 8, 2),
            MinHeight = 24,
            Margin = new Thickness(0)
        };
        pickAnchorToggle.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        AutomationProperties.SetAutomationId(pickAnchorToggle, "assistant.pickAnchors");
        pickAnchorToggle.Checked += (_, _) => PickAnchorToggled?.Invoke(true);
        pickAnchorToggle.Unchecked += (_, _) => PickAnchorToggled?.Invoke(false);
        DockPanel.SetDock(pickAnchorToggle, Dock.Right);
        anchorHeader.Children.Add(pickAnchorToggle);

        anchorsLabel = new TextBlock
        {
            FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center
        };
        anchorsLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        anchorsLabel.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        anchorHeader.Children.Add(anchorsLabel);
        anchorStack.Children.Add(anchorHeader);

        anchorsWrap = new WrapPanel();
        anchorStack.Children.Add(anchorsWrap);
        anchorCard.Child = anchorStack;
        controlsBand.Children.Add(anchorCard);
        Grid.SetRow(controlsBand, 1);
        root.Children.Add(controlsBand);

        var traceBody = new StackPanel();
        reasoningHeading = new TextBlock
        {
            FontWeight = FontWeights.SemiBold,
            Margin = new Thickness(0, 2, 0, 6)
        };
        reasoningHeading.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        reasoningHeading.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        traceBody.Children.Add(reasoningHeading);

        emptyTraceHint = new TextBlock
        {
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 8)
        };
        emptyTraceHint.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        emptyTraceHint.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        traceBody.Children.Add(emptyTraceHint);

        errorBannerText = new TextBlock
        {
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 8),
            Visibility = Visibility.Collapsed
        };
        errorBannerText.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
        errorBannerText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        traceBody.Children.Add(errorBannerText);
        traceBody.Children.Add(ConfigureNoticeText(noticeBannerText, "SelectedForeground", "assistant.noticeBanner"));

        stepsStack = new StackPanel();
        traceBody.Children.Add(stepsStack);

        proposalCard = new Border
        {
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(10, 8, 10, 6),
            Margin = new Thickness(0, 6, 0, 2),
            Visibility = Visibility.Collapsed
        };
        proposalCard.SetResourceReference(BackgroundProperty, "RaisedSurface");
        proposalCard.SetResourceReference(BorderBrushProperty, "Outline");
        AutomationProperties.SetAutomationId(proposalCard, "assistant.proposalCard");

        var proposalStack = new StackPanel();
        proposalTitleText = new TextBlock
        {
            FontWeight = FontWeights.SemiBold,
            Margin = new Thickness(0, 0, 0, 4),
            TextWrapping = TextWrapping.Wrap
        };
        proposalStack.Children.Add(proposalTitleText);

        proposalDiffText = new TextBlock
        {
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 8)
        };
        proposalDiffText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        proposalDiffText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        System.Windows.Documents.Typography.SetNumeralAlignment(proposalDiffText, FontNumeralAlignment.Tabular);
        proposalStack.Children.Add(proposalDiffText);
        proposalStack.Children.Add(ConfigureNoticeText(proposalNoticeText, "ErrorForeground", "assistant.proposalMaskNotice"));

        var proposalButtons = new WrapPanel();
        applyProposalButton = new Button { Padding = new Thickness(10, 4, 10, 4), MinHeight = 28, Margin = new Thickness(0, 0, 6, 4) };
        applyProposalButton.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(applyProposalButton, "assistant.applyProposal");
        applyProposalButton.Click += (_, _) => ApplyZeroWriteProposalRequested?.Invoke();

        discardPreviewButton = new Button { Padding = new Thickness(9, 4, 9, 4), MinHeight = 28, Margin = new Thickness(0, 0, 6, 4) };
        AutomationProperties.SetAutomationId(discardPreviewButton, "assistant.discardPreview");
        discardPreviewButton.Click += (_, _) => DiscardZeroWritePreviewRequested?.Invoke();

        savePresetButton = new Button { Padding = new Thickness(9, 4, 9, 4), MinHeight = 28, Margin = new Thickness(0, 0, 6, 4) };
        AutomationProperties.SetAutomationId(savePresetButton, "assistant.savePreset");
        savePresetButton.Click += (_, _) => SaveProposalAsPresetRequested?.Invoke();

        undoButton = new Button { Padding = new Thickness(9, 4, 9, 4), MinHeight = 28, Margin = new Thickness(0, 0, 6, 4) };
        AutomationProperties.SetAutomationId(undoButton, "assistant.undoProposal");
        undoButton.Click += (_, _) => UndoAssistantEditRequested?.Invoke();

        proposalButtons.Children.Add(applyProposalButton);
        proposalButtons.Children.Add(discardPreviewButton);
        proposalButtons.Children.Add(savePresetButton);
        proposalButtons.Children.Add(undoButton);
        proposalStack.Children.Add(proposalButtons);
        proposalCard.Child = proposalStack;

        var traceScroller = new ScrollViewer
        {
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Content = traceBody
        };
        Grid.SetRow(traceScroller, 2);
        root.Children.Add(traceScroller);
        Grid.SetRow(proposalCard, 3);
        root.Children.Add(proposalCard);

        var composer = new StackPanel { Margin = new Thickness(0, 8, 0, 0) };
        quickPromptsPanel = new WrapPanel { Margin = new Thickness(0, 0, 0, 6) };
        quickPromptButtons =
        [
            CreateQuickChip("assistant.chip.natural"),
            CreateQuickChip("assistant.chip.portrait"),
            CreateQuickChip("assistant.chip.highlight")
        ];
        foreach (var chip in quickPromptButtons) quickPromptsPanel.Children.Add(chip);
        composer.Children.Add(quickPromptsPanel);

        goalInput = new TextBox
        {
            MinHeight = 58,
            MaxHeight = 112,
            TextWrapping = TextWrapping.Wrap,
            AcceptsReturn = true,
            VerticalContentAlignment = VerticalAlignment.Top,
            Padding = new Thickness(8, 6, 8, 6)
        };
        AutomationProperties.SetAutomationId(goalInput, "assistant.goalInput");
        goalInput.KeyDown += (_, e) =>
        {
            if (e.Key == Key.Enter && Keyboard.Modifiers == ModifierKeys.Control)
            {
                e.Handled = true;
                TriggerRun();
            }
        };
        composer.Children.Add(goalInput);

        var footerRow = new DockPanel { Margin = new Thickness(0, 6, 0, 0) };
        stopButton = new Button
        {
            Padding = new Thickness(12, 5, 12, 5),
            MinHeight = 30,
            Visibility = Visibility.Collapsed
        };
        stopButton.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(stopButton, "assistant.stop");
        stopButton.Click += (_, _) => StopRequested?.Invoke();
        DockPanel.SetDock(stopButton, Dock.Right);
        footerRow.Children.Add(stopButton);

        runButton = new Button
        {
            Padding = new Thickness(14, 5, 14, 5),
            MinHeight = 30,
            HorizontalAlignment = HorizontalAlignment.Right
        };
        runButton.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(runButton, "assistant.run");
        runButton.Click += (_, _) => TriggerRun();
        DockPanel.SetDock(runButton, Dock.Right);
        footerRow.Children.Add(runButton);

        composer.Children.Add(footerRow);
        Grid.SetRow(composer, 4);
        root.Children.Add(composer);

        Child = root;
        RefreshTexts();
    }

    private static TextBlock ConfigureNoticeText(TextBlock block, string foregroundResource, string automationId)
    {
        block.TextWrapping = TextWrapping.Wrap;
        block.Margin = new Thickness(0, 0, 0, 8);
        block.Visibility = Visibility.Collapsed;
        block.SetResourceReference(TextBlock.ForegroundProperty, foregroundResource);
        block.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        AutomationProperties.SetAutomationId(block, automationId);
        return block;
    }

    private Border BuildSkillSelectorRow()
    {
        var card = new Border
        {
            CornerRadius = new CornerRadius(7),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(9, 6, 9, 6),
            Margin = new Thickness(0, 0, 0, 8)
        };
        card.SetResourceReference(BackgroundProperty, "WindowSurface");
        card.SetResourceReference(BorderBrushProperty, "Outline");

        var stack = new StackPanel();
        var topRow = new DockPanel { Margin = new Thickness(0, 0, 0, 4) };

        clearCustomSkillButton.Content = "×";
        clearCustomSkillButton.Width = 24;
        clearCustomSkillButton.Height = 22;
        clearCustomSkillButton.Padding = new Thickness(0);
        clearCustomSkillButton.Margin = new Thickness(4, 0, 0, 0);
        clearCustomSkillButton.Visibility = Visibility.Collapsed;
        clearCustomSkillButton.SetResourceReference(StyleProperty, "QuietButton");
        AutomationProperties.SetAutomationId(clearCustomSkillButton, "assistant.clearCustomSkillButton");
        clearCustomSkillButton.Click += (_, _) => ClearCustomSkillRequested?.Invoke();
        DockPanel.SetDock(clearCustomSkillButton, Dock.Right);
        topRow.Children.Add(clearCustomSkillButton);

        customSkillButton.Padding = new Thickness(7, 2, 7, 2);
        customSkillButton.MinHeight = 22;
        customSkillButton.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        AutomationProperties.SetAutomationId(customSkillButton, "assistant.customSkillButton");
        customSkillButton.Click += (_, _) => AttachCustomSkillRequested?.Invoke();
        DockPanel.SetDock(customSkillButton, Dock.Right);
        topRow.Children.Add(customSkillButton);

        skillLabel.FontWeight = FontWeights.SemiBold;
        skillLabel.VerticalAlignment = VerticalAlignment.Center;
        skillLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        skillLabel.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        topRow.Children.Add(skillLabel);
        stack.Children.Add(topRow);

        skillCombo.MinHeight = 24;
        skillCombo.HorizontalAlignment = HorizontalAlignment.Stretch;
        skillCombo.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        AutomationProperties.SetAutomationId(skillCombo, "assistant.skillPicker");
        skillCombo.SelectionChanged += (_, _) =>
        {
            if (syncingSkill) return;
            if (skillCombo.SelectedItem is ComboBoxItem item && item.Tag is string profile)
                SkillProfileSelected?.Invoke(profile);
        };
        stack.Children.Add(skillCombo);

        card.Child = stack;
        return card;
    }

    private Button CreateQuickChip(string automationId)
    {
        var btn = new Button
        {
            Padding = new Thickness(7, 3, 7, 3),
            Margin = new Thickness(0, 0, 4, 4),
            MinHeight = 24
        };
        btn.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        AutomationProperties.SetAutomationId(btn, automationId);
        btn.Click += (_, _) =>
        {
            if (btn.Content is string s && !string.IsNullOrWhiteSpace(s))
                goalInput.Text = s;
        };
        return btn;
    }

    private void TriggerRun()
    {
        var goal = goalInput.Text?.Trim() ?? "";
        if (string.IsNullOrEmpty(goal)) return;
        RunRequested?.Invoke(goal, IsZeroWritePreview);
    }

    public void RefreshTexts()
    {
        headerTitle.Text = Loc.Text("暗房助手");
        closeButton.ToolTip = Loc.Text("关闭暗房助手");
        AutomationProperties.SetName(closeButton, Loc.Text("关闭暗房助手"));
        zeroWriteCheck.Content = Loc.Text("零写入实时预览");
        anchorsLabel.Text = Loc.Text("色彩锚点");
        pickAnchorToggle.Content = Loc.Text("点选锚点");
        skillLabel.Text = Loc.Text("调色技能");
        customSkillButton.Content = Loc.Text("选择技能 (.md)…");
        clearCustomSkillButton.ToolTip = Loc.Text("移除自定义技能");
        AutomationProperties.SetName(clearCustomSkillButton, Loc.Text("移除自定义技能"));
        AutomationProperties.SetName(skillCombo, Loc.Text("调色技能"));
        reasoningHeading.Text = Loc.Text("推理轨迹");
        emptyTraceHint.Text = Loc.Text("输入调色目标并运行，助手将结合当前预览图与示波器指标分步给出调整。");
        applyProposalButton.Content = Loc.Text("应用方案");
        discardPreviewButton.Content = Loc.Text("退出试看");
        savePresetButton.Content = Loc.Text("暗房助手预设");
        undoButton.Content = Loc.Text("单步撤销调整");
        runButton.Content = Loc.Text("运行助手");
        stopButton.Content = Loc.Text("停止");
        quickPromptButtons[0].Content = Loc.Text("通透自然，压暗过曝高光并保留暗部层次");
        quickPromptButtons[1].Content = Loc.Text("柔和电影人像，肤色通透自然");
        quickPromptButtons[2].Content = Loc.Text("低饱和冷静纪实，增强纹理与对比");
    }

    internal void UpdateState(
        DarkroomAgentSettingsStore settingsStore,
        bool hasPhoto,
        bool isRunning,
        bool isLockedByExternal,
        bool isPinModeActive,
        IReadOnlyList<ScopeAnchorDisplayInfo> anchors,
        IReadOnlyList<DarkroomStepTrace> traces,
        DarkroomAgentRunResult? lastResult,
        bool hasAssistantUndo,
        string? errorMessage,
        string? noticeMessage = null,
        string? proposalMaskNotice = null,
        bool isPreviewActive = false)
    {
        var cfg = settingsStore.VlmConfig;
        providerBadgeText.Text = cfg.OfflineOnly || !cfg.ProviderKind.IsCloud()
            ? Loc.Text("离线")
            : Loc.Text("云端");
        providerBadgeBorder.ToolTip = $"{cfg.ProviderKind.ToWireString()} · {cfg.ModelName}";

        syncingZeroWrite = true;
        zeroWriteCheck.IsChecked = settingsStore.ZeroWritePreviewDefault;
        syncingZeroWrite = false;

        UpdateSkillControls(settingsStore, isRunning, isLockedByExternal);

        pickAnchorToggle.IsChecked = isPinModeActive;
        pickAnchorToggle.IsEnabled = hasPhoto && !isLockedByExternal;

        anchorsWrap.Children.Clear();
        if (anchors.Count == 0)
        {
            var none = new TextBlock { Text = Loc.Text("未钉选画布锚点") };
            none.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            none.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            anchorsWrap.Children.Add(none);
        }
        else
        {
            foreach (var anchor in anchors)
            {
                var chip = new Button
                {
                    Padding = new Thickness(7, 3, 7, 3),
                    Margin = new Thickness(0, 0, 4, 4),
                    MinHeight = 24,
                    Content = $"#{anchor.Number} Y{anchor.Luma * 100.0:0}%"
                };
                chip.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
                if (anchor.IsSelected) chip.Tag = "selected";
                var anchorId = anchor.Id;
                chip.Click += (_, _) => AnchorChipClicked?.Invoke(anchorId);
                anchorsWrap.Children.Add(chip);
            }
        }

        errorBannerText.Text = errorMessage ?? "";
        errorBannerText.Visibility = string.IsNullOrWhiteSpace(errorMessage) ? Visibility.Collapsed : Visibility.Visible;
        noticeBannerText.Text = noticeMessage ?? "";
        noticeBannerText.Visibility = string.IsNullOrWhiteSpace(noticeMessage) ? Visibility.Collapsed : Visibility.Visible;

        stepsStack.Children.Clear();
        emptyTraceHint.Visibility = traces.Count == 0 && string.IsNullOrWhiteSpace(errorMessage) && string.IsNullOrWhiteSpace(noticeMessage)
            ? Visibility.Visible
            : Visibility.Collapsed;

        foreach (var step in traces)
            stepsStack.Children.Add(BuildStepCard(step));

        var showProposal = lastResult is { Succeeded: true } && (lastResult.NetDiff.Count > 0 || hasAssistantUndo);
        proposalCard.Visibility = showProposal ? Visibility.Visible : Visibility.Collapsed;
        if (showProposal && lastResult != null)
        {
            proposalTitleText.Text = lastResult.ZeroWritePreview
                ? Loc.Text(isPreviewActive ? "零写入实时预览方案（尚未写入数据库）" : "暗房助手")
                : Loc.Text("暗房助手方案已应用");
            proposalDiffText.Text = lastResult.NetDiff.Count == 0
                ? Loc.Text("未产生参数变化")
                : string.Join(" · ", lastResult.NetDiff.Select(kv =>
                {
                    if (kv.Key == "local.masks")
                    {
                        var summary = AgentV25ParameterMapper.SummarizeMaskChanges(
                            lastResult.BaseMasks ?? new LocalMaskStackSettings(),
                            lastResult.FinalSettings.LocalMasks);
                        return string.IsNullOrEmpty(summary)
                            ? $"{kv.Key}: {FormatParameterValue(kv.Value)}"
                            : summary;
                    }
                    return $"{kv.Key}: {FormatParameterValue(kv.Value)}";
                }));
            proposalNoticeText.Text = proposalMaskNotice ?? "";
            proposalNoticeText.Visibility = proposalMaskNotice != null ? Visibility.Visible : Visibility.Collapsed;

            applyProposalButton.Visibility = lastResult.ZeroWritePreview ? Visibility.Visible : Visibility.Collapsed;
            discardPreviewButton.Content = Loc.Text(isPreviewActive ? "退出试看" : "关闭");
            discardPreviewButton.Visibility = lastResult.ZeroWritePreview ? Visibility.Visible : Visibility.Collapsed;
            savePresetButton.Visibility = Visibility.Visible;
            undoButton.Visibility = !lastResult.ZeroWritePreview && hasAssistantUndo ? Visibility.Visible : Visibility.Collapsed;
        }

        runButton.Visibility = isRunning ? Visibility.Collapsed : Visibility.Visible;
        stopButton.Visibility = isRunning ? Visibility.Visible : Visibility.Collapsed;
        runButton.IsEnabled = hasPhoto && !isLockedByExternal && !isRunning;
        goalInput.IsEnabled = hasPhoto && !isLockedByExternal && !isRunning;
        zeroWriteCheck.IsEnabled = !isRunning && !isLockedByExternal;
        foreach (var chip in quickPromptButtons) chip.IsEnabled = goalInput.IsEnabled;
    }

    private static Border BuildStepCard(DarkroomStepTrace step)
    {
        var card = new Border
        {
            CornerRadius = new CornerRadius(7),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(9, 7, 9, 7),
            Margin = new Thickness(0, 0, 0, 6)
        };
        card.SetResourceReference(BackgroundProperty, "WindowSurface");
        card.SetResourceReference(BorderBrushProperty, "Outline");

        var st = new StackPanel();
        var stepTitle = new TextBlock
        {
            Text = step.IsConvergencePass
                ? Loc.Format("收敛校准 #{0}", step.StepIndex)
                : Loc.Format("推理步骤 #{0}", step.StepIndex),
            FontWeight = FontWeights.SemiBold
        };
        stepTitle.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        stepTitle.SetResourceReference(TextBlock.ForegroundProperty, "SelectedForeground");
        st.Children.Add(stepTitle);

        st.Children.Add(new TextBlock
        {
            Text = step.Reasoning,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 3, 0, 0)
        });

        if (step.AppliedChanges.Count > 0)
        {
            var diffTb = new TextBlock
            {
                Text = string.Join(", ", step.AppliedChanges.Select(kv => $"{kv.Key}={FormatParameterValue(kv.Value)}")),
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(0, 4, 0, 0)
            };
            diffTb.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            diffTb.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            System.Windows.Documents.Typography.SetNumeralAlignment(diffTb, FontNumeralAlignment.Tabular);
            st.Children.Add(diffTb);
        }

        if (!string.IsNullOrWhiteSpace(step.MaskRefusalNotice))
        {
            var maskRefusalTb = new TextBlock
            {
                Text = step.MaskRefusalNotice,
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(0, 3, 0, 0)
            };
            maskRefusalTb.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
            maskRefusalTb.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            st.Children.Add(maskRefusalTb);
        }

        if (step.ClampedOrScrubbedFields.Count > 0)
        {
            var guardrailTb = new TextBlock
            {
                Text = Loc.Format("安全钳位：{0}", string.Join(", ", step.ClampedOrScrubbedFields)),
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(0, 3, 0, 0)
            };
            guardrailTb.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
            guardrailTb.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            st.Children.Add(guardrailTb);
        }

        card.Child = st;
        return card;
    }

    private void UpdateSkillControls(DarkroomAgentSettingsStore settingsStore, bool isRunning, bool isLockedByExternal)
    {
        syncingSkill = true;
        skillCombo.Items.Clear();
        var activeProfile = DarkroomSkillProfile.Normalize(settingsStore.SkillProfile);
        foreach (var profile in DarkroomSkillProfile.All)
        {
            var item = new ComboBoxItem { Content = DarkroomSkillProfile.GetLocalizedTitle(profile), Tag = profile };
            skillCombo.Items.Add(item);
            if (profile == activeProfile) skillCombo.SelectedItem = item;
        }
        syncingSkill = false;
        var customPath = (settingsStore.CustomSkillPath ?? "").Trim();
        var hasCustomSkill = !string.IsNullOrEmpty(customPath);
        customSkillButton.ToolTip = hasCustomSkill ? customPath : Loc.Text("未挂载自定义技能（使用内置暗房知识库）");
        clearCustomSkillButton.Visibility = hasCustomSkill ? Visibility.Visible : Visibility.Collapsed;
        skillCombo.IsEnabled = !isRunning && !isLockedByExternal;
        customSkillButton.IsEnabled = !isRunning && !isLockedByExternal;
        clearCustomSkillButton.IsEnabled = !isRunning && !isLockedByExternal;
    }

    private static string FormatParameterValue(object? value) => value switch
    {
        null => "null",
        double d => d.ToString("0.##", System.Globalization.CultureInfo.InvariantCulture),
        float f => f.ToString("0.##", System.Globalization.CultureInfo.InvariantCulture),
        System.Text.Json.JsonElement je when je.ValueKind == System.Text.Json.JsonValueKind.Null => "null",
        System.Text.Json.JsonElement je when je.ValueKind == System.Text.Json.JsonValueKind.Number && je.TryGetDouble(out var jd) =>
            jd.ToString("0.##", System.Globalization.CultureInfo.InvariantCulture),
        System.Text.Json.JsonElement je when je.ValueKind == System.Text.Json.JsonValueKind.Array => $"[{je.GetArrayLength()}]",
        System.Text.Json.JsonElement je when je.ValueKind == System.Text.Json.JsonValueKind.Object &&
            je.TryGetProperty("layers", out var layers) && layers.ValueKind == System.Text.Json.JsonValueKind.Array =>
            $"[{layers.GetArrayLength()}]",
        System.Collections.ICollection col => $"[{col.Count}]",
        _ => value.ToString() ?? ""
    };
}
