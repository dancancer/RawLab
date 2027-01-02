using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

/// <summary>「选择主体」按钮、进度、下载提示和结果说明，内容都来自 <see cref="SubjectMaskState"/>。</summary>
public sealed partial class MaskPanel
{
    private readonly ThreeTierButtonPanel subjectSelectButtons = new() { Margin = new Thickness(0, 0, 0, 4) };
    private readonly Button subjectButton = SubjectButton("mask.subject.select", default);
    private readonly Button backgroundButton = SubjectButton("mask.subject.background", default);
    private readonly StackPanel subjectProgress = new() { Margin = new Thickness(0, 0, 0, 4) };
    private readonly TextBlock subjectProgressText = Note("mask.subject.progress");
    private readonly ProgressBar subjectProgressBar = new() { Height = 3, Margin = new Thickness(0, 0, 0, 6) };
    private readonly Button subjectDownload = SubjectButton("mask.subject.download", new Thickness(0, 0, 6, 0));
    private readonly Button subjectCancel = SubjectButton("mask.subject.cancel", default);
    private readonly TextBlock subjectNotice = Note("mask.subject.notice");
    private SubjectMaskState? subject;

    internal bool IsRenaming => editingLayerNameIndex != null;

    private static Button SubjectButton(string automationId, Thickness margin)
    {
        var button = new Button { Padding = new Thickness(8, 4, 8, 4), Margin = margin };
        AutomationProperties.SetAutomationId(button, automationId);
        return button;
    }

    private StackPanel BuildSubjectSection()
    {
        AutomationProperties.SetLiveSetting(subjectNotice, AutomationLiveSetting.Polite);
        AutomationProperties.SetLiveSetting(subjectProgressText, AutomationLiveSetting.Polite);
        subjectButton.Click += (_, _) => subject?.Select(SubjectMaskTarget.Subject);
        backgroundButton.Click += (_, _) => subject?.Select(SubjectMaskTarget.Background);
        subjectDownload.Click += (_, _) => subject?.Download();
        subjectCancel.Click += (_, _) => subject?.Cancel();
        var buttons = new WrapPanel();
        buttons.Children.Add(subjectDownload);
        buttons.Children.Add(subjectCancel);
        subjectProgress.Children.Add(buttons);
        var section = new StackPanel { Margin = new Thickness(0, 0, 0, 6) };
        subjectSelectButtons.Children.Add(subjectButton);
        subjectSelectButtons.Children.Add(backgroundButton);
        BuildObjectControls(subjectSelectButtons);
        section.Children.Add(subjectSelectButtons);
        section.Children.Add(subjectProgressText);
        section.Children.Add(objectHintText);
        section.Children.Add(subjectProgressBar);
        section.Children.Add(subjectProgress);
        section.Children.Add(objectButtonsPanel);
        section.Children.Add(subjectNotice);
        section.Children.Add(objectNotice);
        RefreshSubject();
        return section;
    }

    internal void BindSubject(SubjectMaskState state)
    {
        subject = state;
        RefreshSubject();
    }

    internal void RefreshSubject()
    {
        var objectOpen = objectUi?.IsOpen == true;
        var phase = subject?.Phase ?? SubjectMaskPhase.Idle;
        subjectSelectButtons.Visibility = Shown(!objectOpen && phase == SubjectMaskPhase.Idle);
        subjectButton.Visibility = Shown(!objectOpen && phase == SubjectMaskPhase.Idle);
        subjectButton.IsEnabled = subject?.CanSelect == true;
        backgroundButton.Visibility = Shown(!objectOpen && phase == SubjectMaskPhase.Idle);
        backgroundButton.IsEnabled = subject?.CanSelect == true;
        subjectProgress.Visibility = Shown(!objectOpen && phase != SubjectMaskPhase.Idle);
        subjectProgressText.Visibility = Shown(!objectOpen && phase != SubjectMaskPhase.Idle);
        subjectProgressText.Text = subject?.ProgressText() ?? "";
        subjectProgressBar.Visibility = Shown(!objectOpen && phase is not (SubjectMaskPhase.Idle or SubjectMaskPhase.NeedsModel));
        subjectProgressBar.IsIndeterminate = phase != SubjectMaskPhase.Downloading;
        subjectProgressBar.Maximum = Math.Max(1, subject?.TotalMegabytes ?? 1);
        subjectProgressBar.Value = subject?.DoneMegabytes ?? 0;
        subjectDownload.Visibility = Shown(!objectOpen && phase == SubjectMaskPhase.NeedsModel);
        subjectNotice.Text = subject?.NoticeText() ?? "";
        subjectNotice.Visibility = Shown(!objectOpen && subjectNotice.Text.Length > 0);
        RefreshObjectControls();
    }

    private void LocalizeSubject()
    {
        subjectButton.Content = Loc.Text("选择主体");
        backgroundButton.Content = Loc.Text("选择背景");
        subjectDownload.Content = Loc.Text("下载并选择");
        subjectCancel.Content = Loc.Text("取消");
        LocalizeObject();
        RefreshSubject();
    }

    /// <summary>加成新图层并选中。蒙版数据超过上限时返回 false，什么都不改。</summary>
    internal bool AddImageLayer(string name, LocalMaskRasterParams raster, bool inverted = false)
    {
        var next = new LocalMaskStackSettings([.. stack.Layers, new LocalMaskLayer(
            id: Guid.NewGuid().ToString("N")[..12], name: name, inverted: inverted,
            components: [new LocalMaskComponent(LocalMaskComponentKind.Raster, id: Guid.NewGuid().ToString("N")[..12], raster: raster)])]);
        if (isHdr || !next.IsValid) return false;
        selectedLayerIndex = next.Layers.Count - 1;
        selectedComponentIndex = 0;
        CommitStack(next, commit: true);
        SelectionChanged?.Invoke(selectedLayerIndex, selectedComponentIndex);
        return true;
    }
}
