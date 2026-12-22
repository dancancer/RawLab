using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

public sealed partial class SettingsWindow
{
    private static readonly NumericRange CaptureSharpeningRadiusRange = new(
        CaptureSharpeningSettings.RadiusMin,
        CaptureSharpeningSettings.RadiusMax,
        Grid: 0.01,
        Wheel: 0.05,
        FineWheel: 0.01,
        FixedDecimals: 2);

    private CaptureSharpeningDefaults initialCaptureSharpeningDefaults = new();
    private double captureSharpeningRadiusPx = CaptureSharpeningSettings.DefaultRadius;
    private bool syncingCaptureSharpening;

    private readonly TextBlock captureSharpeningHeading = new()
    {
        FontWeight = FontWeights.SemiBold,
        Margin = new Thickness(0, 18, 0, 6)
    };
    private readonly CheckBox captureSharpeningEnabledCheck = new()
    {
        Margin = new Thickness(0, 2, 0, 8)
    };
    private readonly TextBlock captureSharpeningRadiusModeLabel = new()
    {
        Margin = new Thickness(0, 4, 0, 6)
    };
    private readonly ComboBox captureSharpeningRadiusModeCombo = new()
    {
        MinWidth = 240,
        HorizontalAlignment = HorizontalAlignment.Left
    };
    private readonly ParameterRow captureSharpeningRadiusRow = new()
    {
        Margin = new Thickness(0, 10, 0, 0)
    };
    private readonly TextBlock captureSharpeningHint = new()
    {
        TextWrapping = TextWrapping.Wrap,
        Margin = new Thickness(0, 8, 0, 0)
    };

    internal CaptureSharpeningDefaults CaptureSharpeningDefaults => new CaptureSharpeningDefaults
    {
        Enabled = captureSharpeningEnabledCheck.IsChecked == true,
        RadiusMode = captureSharpeningRadiusModeCombo.SelectedIndex == 1
            ? CaptureSharpeningDefaults.RadiusModeFixed
            : CaptureSharpeningDefaults.RadiusModeAuto,
        RadiusPx = captureSharpeningRadiusPx
    }.Normalized();

    private void BuildCaptureSharpeningGeneralSection(StackPanel generalPanel)
    {
        generalPanel.Children.Add(new Separator { Margin = new Thickness(0, 18, 0, 0) });
        generalPanel.Children.Add(captureSharpeningHeading);

        AutomationProperties.SetAutomationId(captureSharpeningEnabledCheck, "settings.captureSharpening.enabled");
        captureSharpeningEnabledCheck.IsChecked = initialCaptureSharpeningDefaults.Enabled;
        captureSharpeningEnabledCheck.Checked += (_, _) =>
        {
            if (!syncingCaptureSharpening) RefreshCaptureSharpeningControlsState();
        };
        captureSharpeningEnabledCheck.Unchecked += (_, _) =>
        {
            if (!syncingCaptureSharpening) RefreshCaptureSharpeningControlsState();
        };
        generalPanel.Children.Add(captureSharpeningEnabledCheck);

        generalPanel.Children.Add(captureSharpeningRadiusModeLabel);
        AutomationProperties.SetAutomationId(captureSharpeningRadiusModeCombo, "settings.captureSharpening.radiusMode");
        captureSharpeningRadiusModeCombo.SelectionChanged += (_, _) =>
        {
            if (!syncingCaptureSharpening) RefreshCaptureSharpeningControlsState();
        };
        generalPanel.Children.Add(captureSharpeningRadiusModeCombo);

        AutomationProperties.SetAutomationId(captureSharpeningRadiusRow, "settings.captureSharpening.radiusPx");
        captureSharpeningRadiusRow.Changed += (value, _) =>
        {
            if (syncingCaptureSharpening) return;
            captureSharpeningRadiusPx = Math.Clamp(
                Math.Round(value, 2, MidpointRounding.AwayFromZero),
                CaptureSharpeningSettings.RadiusMin,
                CaptureSharpeningSettings.RadiusMax);
        };
        generalPanel.Children.Add(captureSharpeningRadiusRow);

        captureSharpeningHint.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        generalPanel.Children.Add(captureSharpeningHint);
    }

    private void PopulateCaptureSharpeningSelections(int? selectedRadiusMode = null)
    {
        syncingCaptureSharpening = true;
        try
        {
            var modeIndex = selectedRadiusMode ?? (string.Equals(
                initialCaptureSharpeningDefaults.RadiusMode,
                CaptureSharpeningDefaults.RadiusModeFixed,
                StringComparison.OrdinalIgnoreCase) ? 1 : 0);
            captureSharpeningRadiusModeCombo.ItemsSource = new[]
            {
                Loc.Text("自动"),
                Loc.Text("固定数值")
            };
            captureSharpeningRadiusModeCombo.SelectedIndex = Math.Clamp(modeIndex, 0, 1);
        }
        finally
        {
            syncingCaptureSharpening = false;
        }
    }

    private void RefreshCaptureSharpeningLocalizedText()
    {
        captureSharpeningHeading.Text = Loc.Text("捕获锐化（新 RAW 默认）");
        captureSharpeningEnabledCheck.Content = Loc.Text("默认启用捕获锐化");
        AutomationProperties.SetName(captureSharpeningEnabledCheck, Loc.Text("默认启用捕获锐化"));
        captureSharpeningRadiusModeLabel.Text = Loc.Text("初始半径模式");
        AutomationProperties.SetName(captureSharpeningRadiusModeCombo, Loc.Text("初始半径模式"));
        captureSharpeningHint.Text = Loc.Text("仅在首次打开尚未编辑的 RAW 照片时应用，不会修改已保存的调整记录。");
        RefreshCaptureSharpeningControlsState();
    }

    private void RefreshCaptureSharpeningControlsState()
    {
        syncingCaptureSharpening = true;
        try
        {
            var enabled = captureSharpeningEnabledCheck.IsChecked == true;
            var fixedMode = captureSharpeningRadiusModeCombo.SelectedIndex == 1;
            captureSharpeningRadiusModeLabel.IsEnabled = enabled;
            captureSharpeningRadiusModeCombo.IsEnabled = enabled;
            captureSharpeningRadiusRow.Visibility = fixedMode ? Visibility.Visible : Visibility.Collapsed;
            captureSharpeningRadiusRow.Refresh(
                Loc.Text("固定半径"),
                CaptureSharpeningRadiusRange,
                captureSharpeningRadiusPx,
                CaptureSharpeningSettings.DefaultRadius,
                "px",
                enabled: enabled && fixedMode,
                inputScope: "settings.captureSharpening.radiusPx");
        }
        finally
        {
            syncingCaptureSharpening = false;
        }
    }

    private bool CommitCaptureSharpeningInput()
    {
        if (captureSharpeningRadiusRow.Visibility != Visibility.Visible || !captureSharpeningRadiusRow.IsEnabled)
            return true;
        return captureSharpeningRadiusRow.Commit();
    }
}
