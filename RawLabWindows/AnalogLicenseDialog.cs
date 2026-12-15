using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;

namespace RawLab.Windows;

public sealed class AnalogLicenseDialog : Window
{
    private readonly TextBlock statusHeading = new() { FontWeight = FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap };
    private readonly TextBlock statusDetail = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 4, 0, 0) };
    private readonly TextBox tokenInput = new()
    {
        AcceptsReturn = true,
        TextWrapping = TextWrapping.Wrap,
        MinHeight = 76,
        MaxHeight = 140,
        VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
        FontFamily = new FontFamily("Consolas, Courier New"),
        Margin = new Thickness(0, 6, 0, 0)
    };
    private readonly TextBlock feedbackText = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 0), Visibility = Visibility.Collapsed };
    private readonly Button activateButton = new() { Padding = new Thickness(14, 5, 14, 5), Margin = new Thickness(0, 0, 8, 0) };
    private readonly Button clearButton = new() { Padding = new Thickness(12, 5, 12, 5), Margin = new Thickness(0, 0, 8, 0) };
    private readonly Button closeButton = new() { Padding = new Thickness(12, 5, 12, 5), IsCancel = true };

    public bool LicenseChanged { get; private set; }

    public AnalogLicenseDialog(Window? owner = null)
    {
        Owner = owner;
        Title = Loc.Text("RawLab Analog Pro 离线授权");
        Width = 460;
        SizeToContent = SizeToContent.Height;
        ResizeMode = ResizeMode.NoResize;
        WindowStartupLocation = owner != null ? WindowStartupLocation.CenterOwner : WindowStartupLocation.CenterScreen;
        SetResourceReference(BackgroundProperty, "Surface");
        SetResourceReference(ForegroundProperty, "Foreground");

        AutomationProperties.SetAutomationId(this, "analog.license.dialog");
        AutomationProperties.SetAutomationId(tokenInput, "analog.license.tokenInput");
        AutomationProperties.SetAutomationId(activateButton, "analog.license.activate");
        AutomationProperties.SetAutomationId(clearButton, "analog.license.clear");

        statusDetail.SetResourceReference(ForegroundProperty, "Muted");
        activateButton.Content = Loc.Text("离线激活");
        activateButton.SetResourceReference(StyleProperty, "AccentButton");
        clearButton.Content = Loc.Text("移除授权");
        clearButton.SetResourceReference(StyleProperty, "QuietButton");
        closeButton.Content = Loc.Text("关闭");
        closeButton.SetResourceReference(StyleProperty, "QuietButton");

        activateButton.Click += ActivateClicked;
        clearButton.Click += ClearClicked;
        closeButton.Click += (_, _) => Close();

        var root = new StackPanel { Margin = new Thickness(18) };

        var statusCard = new Border
        {
            CornerRadius = new CornerRadius(6),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(12, 10, 12, 10),
            Margin = new Thickness(0, 0, 0, 12)
        };
        statusCard.SetResourceReference(Border.BackgroundProperty, "RaisedSurface");
        statusCard.SetResourceReference(Border.BorderBrushProperty, "Outline");
        var statusStack = new StackPanel();
        statusStack.Children.Add(statusHeading);
        statusStack.Children.Add(statusDetail);
        statusCard.Child = statusStack;
        root.Children.Add(statusCard);

        var desc = new TextBlock
        {
            Text = Loc.Text("所有 52 档物理柔光与 20 款胶片乳剂均支持完整交互预览，精选 2+2 免费配方可直接导出；激活离线 Pro 授权后解锁全部 52+20 配方与高阶暗房导出，全程本地 Ed25519 验签，无需联网。"),
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 10)
        };
        desc.SetResourceReference(ForegroundProperty, "Muted");
        root.Children.Add(desc);

        var label = new TextBlock { Text = Loc.Text("粘贴离线授权码（RLA1-...）"), FontWeight = FontWeights.SemiBold };
        root.Children.Add(label);
        root.Children.Add(tokenInput);
        root.Children.Add(feedbackText);

        var actions = new DockPanel { Margin = new Thickness(0, 14, 0, 0) };
        var right = new StackPanel { Orientation = Orientation.Horizontal };
        right.Children.Add(activateButton);
        right.Children.Add(clearButton);
        right.Children.Add(closeButton);
        DockPanel.SetDock(right, Dock.Right);
        actions.Children.Add(right);
        root.Children.Add(actions);

        Content = root;
        RefreshStatus();
    }

    private void RefreshStatus()
    {
        var status = AnalogBridge.LicenseStatus();
        if (status.Licensed)
        {
            statusHeading.Text = Loc.Text("Analog Pro 已激活");
            var uidPart = !string.IsNullOrWhiteSpace(status.Uid) ? status.Uid : "Pro";
            var majorPart = status.MaxMajor is { } m ? $"v{m}" : "v1";
            statusDetail.Text = Loc.Format("授权用户：{0} · 覆盖主版本：{1}", uidPart, majorPart);
            clearButton.Visibility = Visibility.Visible;
        }
        else
        {
            statusHeading.Text = Loc.Text("免费体验版 · 激活 Pro");
            statusDetail.Text = Loc.Text("当前仅免费 2+2 配方可导出，全部 52+20 配方可实时预览。");
            clearButton.Visibility = Visibility.Collapsed;
        }
    }

    private void ActivateClicked(object sender, RoutedEventArgs e)
    {
        var token = tokenInput.Text.Trim();
        if (token.Length == 0)
        {
            ShowFeedback(Loc.Text("请先粘贴离线授权码（以 RLA1- 开头）。"), isError: true);
            return;
        }
        var (ok, status) = AnalogBridge.ActivateLicense(token);
        if (ok && status.Licensed)
        {
            LicenseChanged = true;
            tokenInput.Clear();
            ShowFeedback(Loc.Text("离线授权验证成功，已解锁全部 Analog Pro 配方导出。"), isError: false);
            RefreshStatus();
        }
        else
        {
            ShowFeedback(ActivationFailureMessage(status.Reason), isError: true);
        }
    }

    // 凭据库存不下授权码时单独说明原因；其他原因码照旧附在通用提示后。
    internal static string ActivationFailureMessage(string? reason) =>
        reason == AnalogBridge.CredentialStoreUnavailableReason
            ? Loc.Text("无法在本机安全保存授权码，请稍后重试。")
            : Loc.Format("授权验证失败：{0}", string.IsNullOrWhiteSpace(reason) ? "invalid_token" : reason);

    private void ClearClicked(object sender, RoutedEventArgs e)
    {
        AnalogBridge.ClearLicense();
        LicenseChanged = true;
        ShowFeedback(Loc.Text("已移除当前设备的 Analog Pro 离线授权。"), isError: false);
        RefreshStatus();
    }

    private void ShowFeedback(string message, bool isError)
    {
        feedbackText.Text = message;
        feedbackText.SetResourceReference(ForegroundProperty, isError ? "ErrorForeground" : "Accent");
        feedbackText.Visibility = Visibility.Visible;
    }
}
