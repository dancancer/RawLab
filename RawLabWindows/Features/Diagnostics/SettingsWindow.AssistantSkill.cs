using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using Microsoft.Win32;
using RawLab.Windows.Agent;

namespace RawLab.Windows;

public sealed partial class SettingsWindow
{
    private readonly TextBlock agentSkillHeading = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 0, 0, 4) };
    private readonly TextBlock agentSkillDesc = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 0, 0, 8) };
    private readonly TextBlock agentSkillLabel = new() { Margin = new Thickness(0, 0, 0, 4) };
    private readonly ComboBox agentSkillCombo = new() { MinWidth = 220, HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(0, 0, 0, 10) };
    private readonly TextBlock agentCustomSkillLabel = new() { Margin = new Thickness(0, 0, 0, 4) };
    private readonly TextBlock agentCustomSkillPathText = new() { TextTrimming = TextTrimming.CharacterEllipsis, Margin = new Thickness(0, 0, 0, 8) };
    private readonly Button agentChooseSkillButton = new() { Margin = new Thickness(0, 0, 8, 0) };
    private readonly Button agentClearSkillButton = new() { Visibility = Visibility.Collapsed };
    private bool syncingAgentSkill;

    private Border BuildAssistantSkillCard()
    {
        var skillCard = new Border
        {
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(14, 12, 14, 12),
            Margin = new Thickness(0, 12, 0, 0)
        };
        skillCard.SetResourceReference(Border.BackgroundProperty, "Surface");
        skillCard.SetResourceReference(Border.BorderBrushProperty, "Outline");

        var stack = new StackPanel();
        stack.Children.Add(agentSkillHeading);
        agentSkillDesc.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        agentSkillDesc.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        stack.Children.Add(agentSkillDesc);

        stack.Children.Add(agentSkillLabel);
        AutomationProperties.SetAutomationId(agentSkillCombo, "settings.agent.skillPicker");
        agentSkillCombo.SelectionChanged += (_, _) =>
        {
            if (syncingAgentSkill) return;
            if (agentSkillCombo.SelectedItem is ComboBoxItem item && item.Tag is string profile)
                agentSettingsStore.SkillProfile = profile;
        };
        stack.Children.Add(agentSkillCombo);

        stack.Children.Add(agentCustomSkillLabel);
        agentCustomSkillPathText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        stack.Children.Add(agentCustomSkillPathText);

        var buttonsRow = new WrapPanel();
        AutomationProperties.SetAutomationId(agentChooseSkillButton, "settings.agent.chooseSkillButton");
        agentChooseSkillButton.Click += (_, _) =>
        {
            var dlg = new OpenFileDialog
            {
                Filter = "Markdown (*.md;*.markdown)|*.md;*.markdown|Text (*.txt)|*.txt|All (*.*)|*.*",
                Title = Loc.Text("自定义技能文件")
            };
            if (dlg.ShowDialog(this) == true && !string.IsNullOrWhiteSpace(dlg.FileName))
            {
                agentSettingsStore.CustomSkillPath = dlg.FileName;
                RefreshAssistantSkillSection();
            }
        };
        buttonsRow.Children.Add(agentChooseSkillButton);

        AutomationProperties.SetAutomationId(agentClearSkillButton, "settings.agent.clearSkillButton");
        agentClearSkillButton.Click += (_, _) =>
        {
            agentSettingsStore.CustomSkillPath = "";
            RefreshAssistantSkillSection();
        };
        buttonsRow.Children.Add(agentClearSkillButton);
        stack.Children.Add(buttonsRow);

        skillCard.Child = stack;
        RefreshAssistantSkillSection();
        return skillCard;
    }

    private void RefreshAssistantSkillSection()
    {
        agentSkillHeading.Text = Loc.Text("调色技能与知识库");
        agentSkillDesc.Text = Loc.Text("内置 B→S→H 影调与色彩知识库，可按场景切换流派或挂载本地 Markdown 技能文件指导调色。");
        agentSkillLabel.Text = Loc.Text("调色技能");
        agentCustomSkillLabel.Text = Loc.Text("自定义技能文件");
        agentChooseSkillButton.Content = Loc.Text("选择技能 (.md)…");
        agentClearSkillButton.Content = Loc.Text("移除自定义技能");

        syncingAgentSkill = true;
        agentSkillCombo.Items.Clear();
        var activeProfile = DarkroomSkillProfile.Normalize(agentSettingsStore.SkillProfile);
        foreach (var profile in DarkroomSkillProfile.All)
        {
            var item = new ComboBoxItem { Content = DarkroomSkillProfile.GetLocalizedTitle(profile), Tag = profile };
            agentSkillCombo.Items.Add(item);
            if (profile == activeProfile)
                agentSkillCombo.SelectedItem = item;
        }
        syncingAgentSkill = false;

        var customPath = (agentSettingsStore.CustomSkillPath ?? "").Trim();
        agentCustomSkillPathText.Text = string.IsNullOrEmpty(customPath)
            ? Loc.Text("未挂载自定义技能（使用内置暗房知识库）")
            : Path.GetFileName(customPath);
        agentCustomSkillPathText.ToolTip = string.IsNullOrEmpty(customPath) ? null : customPath;
        agentCustomSkillPathText.SetResourceReference(TextBlock.ForegroundProperty, string.IsNullOrEmpty(customPath) ? "Muted" : "Foreground");
        agentClearSkillButton.Visibility = string.IsNullOrEmpty(customPath) ? Visibility.Collapsed : Visibility.Visible;
    }
}
