using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Shapes;

namespace RawLab.Windows.Agent;

public sealed class AgentTakeoverStatusBar : Border
{
    private readonly Ellipse pulseDot;
    private readonly TextBlock titleText;
    private readonly TextBlock sourceText;
    private readonly ToggleButton stepsToggle;
    private readonly Button stopButton;
    private readonly Popup stepsPopup;
    private readonly StackPanel stepsList;
    private readonly TextBlock stepsHeaderText;
    private readonly TextBlock emptyStepsText;

    public event Action? StopRequested;

    public AgentTakeoverStatusBar()
    {
        CornerRadius = new CornerRadius(10);
        BorderThickness = new Thickness(1);
        Padding = new Thickness(12, 7, 10, 7);
        MaxWidth = 680;
        Visibility = Visibility.Collapsed;
        SetResourceReference(BackgroundProperty, "OverlaySurface");
        SetResourceReference(BorderBrushProperty, "Accent");
        AutomationProperties.SetAutomationId(this, "agent.takeover.banner");

        var row = new DockPanel { LastChildFill = true };

        stopButton = new Button
        {
            Padding = new Thickness(10, 4, 10, 4),
            MinHeight = 26,
            Margin = new Thickness(8, 0, 0, 0),
            FontWeight = FontWeights.SemiBold
        };
        stopButton.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(stopButton, "agent.takeover.stop");
        stopButton.Click += (_, _) => StopRequested?.Invoke();
        DockPanel.SetDock(stopButton, Dock.Right);
        row.Children.Add(stopButton);

        stepsToggle = new ToggleButton
        {
            Padding = new Thickness(9, 4, 9, 4),
            MinHeight = 26,
            Margin = new Thickness(8, 0, 0, 0)
        };
        AutomationProperties.SetAutomationId(stepsToggle, "agent.takeover.stepsButton");
        DockPanel.SetDock(stepsToggle, Dock.Right);
        row.Children.Add(stepsToggle);

        var leftInfo = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            VerticalAlignment = VerticalAlignment.Center
        };
        pulseDot = new Ellipse
        {
            Width = 8,
            Height = 8,
            Margin = new Thickness(0, 0, 8, 0),
            VerticalAlignment = VerticalAlignment.Center
        };
        pulseDot.SetResourceReference(Shape.FillProperty, "Accent");
        leftInfo.Children.Add(pulseDot);

        var textStack = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
        titleText = new TextBlock
        {
            FontWeight = FontWeights.SemiBold,
            TextTrimming = TextTrimming.CharacterEllipsis
        };
        titleText.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");
        textStack.Children.Add(titleText);

        sourceText = new TextBlock
        {
            TextTrimming = TextTrimming.CharacterEllipsis,
            MaxWidth = 340
        };
        sourceText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        sourceText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        textStack.Children.Add(sourceText);

        leftInfo.Children.Add(textStack);
        row.Children.Add(leftInfo);

        Child = row;

        stepsHeaderText = new TextBlock
        {
            FontWeight = FontWeights.SemiBold,
            Margin = new Thickness(0, 0, 0, 6)
        };
        stepsHeaderText.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");

        emptyStepsText = new TextBlock { TextWrapping = TextWrapping.Wrap };
        emptyStepsText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        emptyStepsText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");

        stepsList = new StackPanel();
        var scroller = new ScrollViewer
        {
            MaxHeight = 240,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled,
            Content = stepsList
        };

        var popupStack = new StackPanel();
        popupStack.Children.Add(stepsHeaderText);
        popupStack.Children.Add(emptyStepsText);
        popupStack.Children.Add(scroller);

        var popupCard = new Border
        {
            Width = 360,
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(12),
            Margin = new Thickness(0, 6, 0, 0),
            Child = popupStack
        };
        popupCard.SetResourceReference(BackgroundProperty, "PopupSurface");
        popupCard.SetResourceReference(BorderBrushProperty, "Outline");

        stepsPopup = new Popup
        {
            PlacementTarget = stepsToggle,
            Placement = PlacementMode.Bottom,
            StaysOpen = false,
            AllowsTransparency = true,
            Child = popupCard
        };
        stepsToggle.Checked += (_, _) => stepsPopup.IsOpen = true;
        stepsToggle.Unchecked += (_, _) => stepsPopup.IsOpen = false;
        stepsPopup.Closed += (_, _) => stepsToggle.IsChecked = false;

        RefreshTexts();
    }

    public void RefreshTexts()
    {
        titleText.Text = Loc.Text("Agent 接管中");
        stopButton.Content = Loc.Text("停止接管");
        AutomationProperties.SetName(stopButton, Loc.Text("停止接管"));
        stepsToggle.Content = Loc.Text("实时执行步骤");
        AutomationProperties.SetName(stepsToggle, Loc.Text("实时执行步骤"));
        stepsHeaderText.Text = Loc.Text("实时执行步骤");
        emptyStepsText.Text = Loc.Text("正在等待 Agent 发送调整步骤…");
    }

    public void UpdateState(AgentSessionController controller)
    {
        if (!controller.IsTakeoverActive)
        {
            Visibility = Visibility.Collapsed;
            stepsPopup.IsOpen = false;
            return;
        }

        Visibility = Visibility.Visible;
        var label = string.IsNullOrWhiteSpace(controller.ActiveSourceLabel)
            ? controller.ActiveSourceKind.ToWireString()
            : controller.ActiveSourceLabel;
        sourceText.Text = Loc.Format("来源：{0}", label);
        sourceText.ToolTip = label;

        var steps = controller.Steps;
        stepsList.Children.Clear();
        emptyStepsText.Visibility = steps.Count == 0 ? Visibility.Visible : Visibility.Collapsed;

        foreach (var step in steps.TakeLast(12).Reverse())
        {
            var card = new Border
            {
                BorderThickness = new Thickness(0, 0, 0, 1),
                Padding = new Thickness(0, 5, 0, 6)
            };
            card.SetResourceReference(Border.BorderBrushProperty, "Outline");

            var inner = new StackPanel();
            var topLine = new DockPanel();
            var tsText = new TextBlock
            {
                Text = step.Timestamp.ToLocalTime().ToString("HH:mm:ss"),
                Margin = new Thickness(8, 0, 0, 0)
            };
            tsText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            tsText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            System.Windows.Documents.Typography.SetNumeralAlignment(tsText, FontNumeralAlignment.Tabular);
            DockPanel.SetDock(tsText, Dock.Right);
            topLine.Children.Add(tsText);

            var methodText = new TextBlock
            {
                Text = step.Summary,
                FontWeight = FontWeights.SemiBold,
                TextWrapping = TextWrapping.Wrap
            };
            methodText.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");
            topLine.Children.Add(methodText);
            inner.Children.Add(topLine);

            if (step.ChangedFields.Count > 0)
            {
                var fieldsText = new TextBlock
                {
                    Text = string.Join(", ", step.ChangedFields),
                    TextWrapping = TextWrapping.Wrap,
                    Margin = new Thickness(0, 2, 0, 0)
                };
                fieldsText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
                fieldsText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
                inner.Children.Add(fieldsText);
            }

            card.Child = inner;
            stepsList.Children.Add(card);
        }
    }
}

public sealed class RecentAgentEditBannerView : Border
{
    private readonly TextBlock titleText;
    private readonly TextBlock summaryText;
    private readonly Button restoreButton;
    private readonly Button dismissButton;

    public event Action? RestoreRequested;
    public event Action? DismissRequested;

    public RecentAgentEditBannerView()
    {
        CornerRadius = new CornerRadius(10);
        BorderThickness = new Thickness(1);
        Padding = new Thickness(12, 8, 10, 8);
        MaxWidth = 660;
        Visibility = Visibility.Collapsed;
        SetResourceReference(BackgroundProperty, "OverlaySurface");
        SetResourceReference(BorderBrushProperty, "Outline");
        AutomationProperties.SetAutomationId(this, "agent.recent.banner");

        var row = new DockPanel { LastChildFill = true };

        dismissButton = new Button
        {
            Padding = new Thickness(8, 4, 8, 4),
            MinHeight = 26,
            Margin = new Thickness(6, 0, 0, 0)
        };
        dismissButton.SetResourceReference(StyleProperty, "QuietButton");
        AutomationProperties.SetAutomationId(dismissButton, "agent.recent.dismiss");
        dismissButton.Click += (_, _) => DismissRequested?.Invoke();
        DockPanel.SetDock(dismissButton, Dock.Right);
        row.Children.Add(dismissButton);

        restoreButton = new Button
        {
            Padding = new Thickness(10, 4, 10, 4),
            MinHeight = 26,
            Margin = new Thickness(10, 0, 0, 0),
            FontWeight = FontWeights.SemiBold
        };
        restoreButton.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(restoreButton, "agent.recent.restore");
        restoreButton.Click += (_, _) => RestoreRequested?.Invoke();
        DockPanel.SetDock(restoreButton, Dock.Right);
        row.Children.Add(restoreButton);

        var textStack = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
        titleText = new TextBlock { FontWeight = FontWeights.SemiBold };
        titleText.SetResourceReference(TextBlock.ForegroundProperty, "Foreground");
        textStack.Children.Add(titleText);

        summaryText = new TextBlock
        {
            TextTrimming = TextTrimming.CharacterEllipsis,
            MaxWidth = 340
        };
        summaryText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        summaryText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        textStack.Children.Add(summaryText);

        row.Children.Add(textStack);
        Child = row;
        RefreshTexts();
    }

    public void RefreshTexts()
    {
        titleText.Text = Loc.Text("最近由 Agent 调整");
        restoreButton.Content = Loc.Text("恢复到接管前");
        dismissButton.Content = Loc.Text("关闭提示");
    }

    public void UpdateState(RecentAgentEditBannerState? banner, bool isTakeoverActive)
    {
        if (banner == null || isTakeoverActive)
        {
            Visibility = Visibility.Collapsed;
            return;
        }
        Visibility = Visibility.Visible;
        summaryText.Text = banner.Summary;
        summaryText.ToolTip = banner.Summary;
    }
}

public sealed class AgentTakeoverConfirmationWindow : Window
{
    public bool Allowed { get; private set; }

    public AgentTakeoverConfirmationWindow(PendingTakeoverConfirmation prompt)
    {
        Style = (Style)Application.Current.FindResource(typeof(Window));
        Title = Loc.Text("允许外部 Agent 接管当前窗口？");
        Width = 460;
        SizeToContent = SizeToContent.Height;
        ResizeMode = ResizeMode.NoResize;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        ShowInTaskbar = false;
        AutomationProperties.SetAutomationId(this, "agent.confirm.modal");

        var root = new StackPanel();

        var title = new TextBlock
        {
            Text = Loc.Text("允许外部 Agent 接管当前窗口？"),
            FontSize = 15,
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 10)
        };
        root.Children.Add(title);

        var detailCard = new Border
        {
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(12, 10, 12, 10),
            Margin = new Thickness(0, 0, 0, 12)
        };
        detailCard.SetResourceReference(BackgroundProperty, "Surface");
        detailCard.SetResourceReference(BorderBrushProperty, "Outline");

        var detailStack = new StackPanel();
        var srcKind = new TextBlock
        {
            Text = Loc.Format("来源：{0}", prompt.SourceKind.ToWireString()),
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap
        };
        detailStack.Children.Add(srcKind);

        if (!string.IsNullOrWhiteSpace(prompt.SourceNote))
        {
            var srcNote = new TextBlock
            {
                Text = Loc.Format("说明：{0}", prompt.SourceNote),
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(0, 4, 0, 0)
            };
            srcNote.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            detailStack.Children.Add(srcNote);
        }
        detailCard.Child = detailStack;
        root.Children.Add(detailCard);

        var desc = new TextBlock
        {
            Text = Loc.Text("接管期间将自动锁定滑块与导出，保留缩放、A/B 对比与示波器检查，并创建接管前基线快照。可随时点击“停止接管”。"),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 16)
        };
        desc.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        root.Children.Add(desc);

        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
        var denyButton = new Button
        {
            Content = Loc.Text("拒绝"),
            IsCancel = true,
            MinWidth = 88,
            Margin = new Thickness(0, 0, 8, 0)
        };
        AutomationProperties.SetAutomationId(denyButton, "agent.confirm.deny");
        denyButton.Click += (_, _) =>
        {
            Allowed = false;
            DialogResult = false;
        };

        var allowButton = new Button
        {
            Content = Loc.Text("允许接管"),
            IsDefault = true,
            MinWidth = 104
        };
        allowButton.SetResourceReference(StyleProperty, "AccentButton");
        AutomationProperties.SetAutomationId(allowButton, "agent.confirm.allow");
        allowButton.Click += (_, _) =>
        {
            Allowed = true;
            DialogResult = true;
        };

        actions.Children.Add(denyButton);
        actions.Children.Add(allowButton);
        root.Children.Add(actions);

        var confirmShell = new Border { Padding = new Thickness(20), Child = root };
        confirmShell.SetResourceReference(Border.BackgroundProperty, "WindowSurface");
        Content = confirmShell;
    }
}

public sealed class AgentCloudUploadConsentWindow : Window
{
    public bool Allowed { get; private set; }

    public AgentCloudUploadConsentWindow(PendingCloudUploadConsent prompt)
    {
        Style = (Style)Application.Current.FindResource(typeof(Window));
        Title = Loc.Text("确认上传缩放预览图到云端 VLM？");
        Width = 460;
        SizeToContent = SizeToContent.Height;
        ResizeMode = ResizeMode.NoResize;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        ShowInTaskbar = false;
        AutomationProperties.SetAutomationId(this, "agent.cloudConsent.modal");

        var root = new StackPanel();

        var title = new TextBlock
        {
            Text = Loc.Text("确认上传缩放预览图到云端 VLM？"),
            FontSize = 15,
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 10)
        };
        root.Children.Add(title);

        var targetInfo = new Border
        {
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(12, 10, 12, 10),
            Margin = new Thickness(0, 0, 0, 12)
        };
        targetInfo.SetResourceReference(BackgroundProperty, "Surface");
        targetInfo.SetResourceReference(BorderBrushProperty, "Outline");
        targetInfo.Child = new TextBlock
        {
            Text = $"{prompt.ProviderKind.ToWireString()} · {prompt.EndpointHost} ({prompt.ModelName})",
            FontWeight = FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap
        };
        root.Children.Add(targetInfo);

        var body = new TextBlock
        {
            Text = Loc.Text("暗房助手仅发送当前预览缩放 JPEG 与直方图遥测数据，绝不会上传您的原始 RAW 文件。可在设置中随时重置授权或切换回本地离线模型。"),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 16)
        };
        body.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        root.Children.Add(body);

        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
        var cancelBtn = new Button
        {
            Content = Loc.Text("取消"),
            IsCancel = true,
            MinWidth = 88,
            Margin = new Thickness(0, 0, 8, 0)
        };
        cancelBtn.Click += (_, _) =>
        {
            Allowed = false;
            DialogResult = false;
        };

        var allowBtn = new Button
        {
            Content = Loc.Text("允许云端预览"),
            IsDefault = true,
            MinWidth = 112
        };
        allowBtn.SetResourceReference(StyleProperty, "AccentButton");
        allowBtn.Click += (_, _) =>
        {
            Allowed = true;
            DialogResult = true;
        };

        actions.Children.Add(cancelBtn);
        actions.Children.Add(allowBtn);
        root.Children.Add(actions);

        var consentShell = new Border { Padding = new Thickness(20), Child = root };
        consentShell.SetResourceReference(Border.BackgroundProperty, "WindowSurface");
        Content = consentShell;
    }
}
