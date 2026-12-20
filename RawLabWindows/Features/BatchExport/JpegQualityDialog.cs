using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;

namespace RawLab.Windows;

internal sealed class JpegQualityDialog : Window
{
    private readonly Slider slider;
    private readonly TextBlock valueText;
    private readonly TextBlock estimateText;
    private readonly List<(int Quality, Button Button)> presetButtons = [];
    private readonly Func<int, CancellationToken, Task<JpegSizeEstimate?>>? estimator;
    private CancellationTokenSource? estimateCts;
    private int currentQuality;
    private int? result;

    internal JpegQualityDialog(int current, Window owner, Func<int, CancellationToken, Task<JpegSizeEstimate?>>? estimator = null)
    {
        Style = (Style)FindResource(typeof(Window));
        Owner = owner;
        WindowStartupLocation = WindowStartupLocation.CenterOwner;
        Title = Loc.Text("JPEG 质量");
        SizeToContent = SizeToContent.WidthAndHeight;
        MinWidth = 380;
        ResizeMode = ResizeMode.NoResize;
        this.estimator = estimator;
        currentQuality = ExportJpegQuality.Clamp(current);

        var panel = new StackPanel { Margin = new Thickness(20) };

        var header = new DockPanel { Margin = new Thickness(0, 0, 0, 10) };
        valueText = new TextBlock
        {
            Text = currentQuality.ToString(),
            FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center,
            HorizontalAlignment = HorizontalAlignment.Right,
        };
        System.Windows.Documents.Typography.SetNumeralAlignment(valueText, FontNumeralAlignment.Tabular);
        DockPanel.SetDock(valueText, Dock.Right);
        header.Children.Add(valueText);
        header.Children.Add(new TextBlock
        {
            Text = Loc.Text("JPEG 质量"),
            FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center,
        });
        panel.Children.Add(header);

        slider = new Slider
        {
            Minimum = ExportJpegQuality.Min,
            Maximum = ExportJpegQuality.Max,
            Value = currentQuality,
            TickFrequency = 1,
            IsSnapToTickEnabled = true,
            IsMoveToPointEnabled = true,
            Margin = new Thickness(0, 0, 0, 12),
        };
        AutomationProperties.SetName(slider, Loc.Text("JPEG 质量"));
        AutomationProperties.SetAutomationId(slider, "export.jpeg-quality.slider");
        slider.ValueChanged += (_, args) => SetQuality((int)Math.Round(args.NewValue));
        panel.Children.Add(slider);

        var presetsRow = new UniformGridCompatPanel();
        foreach (var preset in ExportJpegQuality.Presets)
        {
            var btn = new Button
            {
                Content = preset.ToString(),
                MinWidth = 64,
                Height = 30,
                Margin = new Thickness(0, 0, 8, 0),
                Padding = new Thickness(10, 4, 10, 4),
            };
            System.Windows.Documents.Typography.SetNumeralAlignment(btn, FontNumeralAlignment.Tabular);
            AutomationProperties.SetAutomationId(btn, $"export.jpeg-quality.preset-{preset}");
            btn.Click += (_, _) => SetQuality(preset);
            presetButtons.Add((preset, btn));
            presetsRow.Children.Add(btn);
        }
        panel.Children.Add(presetsRow);

        var estimateRow = new DockPanel { Margin = new Thickness(0, 12, 0, 16) };
        estimateText = new TextBlock
        {
            Text = estimator == null ? "—" : Loc.Text("估算中…"),
            HorizontalAlignment = HorizontalAlignment.Right,
            VerticalAlignment = VerticalAlignment.Center,
        };
        estimateText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        System.Windows.Documents.Typography.SetNumeralAlignment(estimateText, FontNumeralAlignment.Tabular);
        AutomationProperties.SetAutomationId(estimateText, "export.jpeg-quality.estimate");
        DockPanel.SetDock(estimateText, Dock.Right);
        estimateRow.Children.Add(estimateText);
        var estimateTitle = new TextBlock { Text = Loc.Text("估算文件大小"), VerticalAlignment = VerticalAlignment.Center };
        estimateTitle.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        estimateRow.Children.Add(estimateTitle);
        panel.Children.Add(estimateRow);

        var buttons = new StackPanel { Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right };
        var cancel = new Button { Content = Loc.Text("取消"), IsCancel = true, MinWidth = 72 };
        var accept = new Button { Content = Loc.Text("确定"), IsDefault = true, MinWidth = 72 };
        accept.SetResourceReference(StyleProperty, "AccentButton");
        accept.Click += (_, _) => { result = currentQuality; DialogResult = true; };
        buttons.Children.Add(cancel);
        buttons.Children.Add(accept);
        panel.Children.Add(buttons);

        Content = panel;
        Closed += (_, _) => CancelEstimate();
        UpdateVisuals();
        ScheduleEstimate();
    }

    private void SetQuality(int quality)
    {
        var clamped = ExportJpegQuality.Clamp(quality);
        if (currentQuality == clamped && (int)Math.Round(slider.Value) == clamped)
        {
            UpdateVisuals();
            return;
        }
        currentQuality = clamped;
        if ((int)Math.Round(slider.Value) != clamped)
            slider.Value = clamped;
        UpdateVisuals();
        ScheduleEstimate();
    }

    private void UpdateVisuals()
    {
        valueText.Text = currentQuality.ToString();
        var accent = (SolidColorBrush)new BrushConverter().ConvertFromString("#F2CE48")!;
        var accentFill = new SolidColorBrush(Color.FromArgb(36, 242, 206, 72));
        foreach (var (preset, btn) in presetButtons)
        {
            if (preset == currentQuality)
            {
                btn.BorderBrush = accent;
                btn.Background = accentFill;
                btn.Foreground = accent;
            }
            else
            {
                btn.ClearValue(Control.BorderBrushProperty);
                btn.ClearValue(Control.BackgroundProperty);
                btn.ClearValue(Control.ForegroundProperty);
            }
        }
    }

    private void ScheduleEstimate()
    {
        CancelEstimate();
        if (estimator == null)
        {
            estimateText.Text = "—";
            return;
        }
        var cts = new CancellationTokenSource();
        estimateCts = cts;
        var q = currentQuality;
        estimateText.Text = Loc.Text("估算中…");
        _ = RunEstimateAsync(q, cts.Token);
    }

    private async Task RunEstimateAsync(int quality, CancellationToken token)
    {
        try
        {
            await Task.Delay(80, token);
            var est = await estimator!(quality, token);
            if (token.IsCancellationRequested) return;
            estimateText.Text = est != null ? ExportJpegQuality.FormatApproximateBytes(est.EstimatedBytes) : "—";
        }
        catch (OperationCanceledException) { }
        catch { if (!token.IsCancellationRequested) estimateText.Text = "—"; }
    }

    private void CancelEstimate()
    {
        estimateCts?.Cancel();
        estimateCts?.Dispose();
        estimateCts = null;
    }

    internal static int? Show(Window owner, int current, Func<int, CancellationToken, Task<JpegSizeEstimate?>>? estimator = null)
    {
        var dialog = new JpegQualityDialog(current, owner, estimator);
        return dialog.ShowDialog() == true ? dialog.result : null;
    }

    private sealed class UniformGridCompatPanel : StackPanel
    {
        internal UniformGridCompatPanel()
        {
            Orientation = Orientation.Horizontal;
        }
    }
}
