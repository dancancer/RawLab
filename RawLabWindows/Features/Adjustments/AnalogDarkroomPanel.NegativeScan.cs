using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

public sealed partial class AnalogDarkroomPanel
{
    private readonly StackPanel scanSection = new() { Margin = new Thickness(0, 4, 0, 2) };
    private readonly TextBlock scanPresetLabel = new() { Margin = new Thickness(0, 2, 0, 2) };
    private readonly ComboBox scanPresetBox = new() { MinHeight = 28 };
    private readonly CheckBox scanAutoWbCheck = new() { Margin = new Thickness(0, 6, 0, 2) };
    private readonly ParameterRow scanExposureRow = new();
    private readonly ParameterRow scanContrastRow = new();
    private readonly ParameterRow scanCyanRow = new();
    private readonly ParameterRow scanMagentaRow = new();
    private readonly ParameterRow scanYellowRow = new();
    private readonly Expander scanSpectrumExpander = new() { Margin = new Thickness(0, 4, 0, 0) };
    private readonly ParameterRow scanRedNmRow = new();
    private readonly ParameterRow scanGreenNmRow = new();
    private readonly ParameterRow scanBlueNmRow = new();
    private readonly ParameterRow scanBandwidthNmRow = new();

    private void InitNegativeScanControls(StackPanel host)
    {
        AutomationProperties.SetAutomationId(scanPresetBox, "analog.film.scanPreset");
        AutomationProperties.SetAutomationId(scanAutoWbCheck, "analog.film.scan.autoWb");

        scanPresetLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        scanPresetLabel.SetResourceReference(ForegroundProperty, "Muted");

        scanSection.Children.Add(scanPresetLabel);
        scanSection.Children.Add(scanPresetBox);
        scanSection.Children.Add(scanAutoWbCheck);
        scanSection.Children.Add(scanExposureRow);
        scanSection.Children.Add(scanContrastRow);
        scanSection.Children.Add(scanCyanRow);
        scanSection.Children.Add(scanMagentaRow);
        scanSection.Children.Add(scanYellowRow);

        var spectrumPanel = new StackPanel { Margin = new Thickness(4, 4, 0, 0) };
        spectrumPanel.Children.Add(scanRedNmRow);
        spectrumPanel.Children.Add(scanGreenNmRow);
        spectrumPanel.Children.Add(scanBlueNmRow);
        spectrumPanel.Children.Add(scanBandwidthNmRow);
        scanSpectrumExpander.Content = spectrumPanel;
        scanSection.Children.Add(scanSpectrumExpander);

        host.Children.Add(scanSection);

        scanPresetBox.SelectionChanged += (_, _) =>
        {
            if (syncing || !IsEnabled || scanPresetBox.SelectedItem is not TaggedItem item) return;
            var preset = AnalogNegativeScanPreset.ById(item.Tag);
            if (preset == null) return;
            PublishFilm(film with { NegativeScan = preset.Settings }, false);
        };
        scanAutoWbCheck.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            var nextWb = scanAutoWbCheck.IsChecked == true ? "smaller_cast" : "off";
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { AutoWb = nextWb } }, false);
        };
        scanExposureRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { ExposureEv = Math.Clamp(v, -4.0, 4.0) } }, drag);
        };
        scanContrastRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { Contrast = Math.Clamp(v, 0.5, 2.0) } }, drag);
        };
        scanCyanRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { Cyan = Math.Clamp(v / 100.0, -1.0, 1.0) } }, drag);
        };
        scanMagentaRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { Magenta = Math.Clamp(v / 100.0, -1.0, 1.0) } }, drag);
        };
        scanYellowRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { Yellow = Math.Clamp(v / 100.0, -1.0, 1.0) } }, drag);
        };
        scanRedNmRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { RedNm = Math.Clamp(v, 590.0, 700.0) } }, drag);
        };
        scanGreenNmRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { GreenNm = Math.Clamp(v, 500.0, 590.0) } }, drag);
        };
        scanBlueNmRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { BlueNm = Math.Clamp(v, 410.0, 495.0) } }, drag);
        };
        scanBandwidthNmRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { NegativeScan = film.EffectiveNegativeScan with { BandwidthNm = Math.Clamp(v, 10.0, 100.0) } }, drag);
        };
    }

    private void RefreshNegativeScanUi(bool draggingOnly)
    {
        var isNegScan = string.Equals(film.OutputMode, "negative_scan", StringComparison.Ordinal);
        scanSection.Visibility = isNegScan ? Visibility.Visible : Visibility.Collapsed;
        var ns = film.EffectiveNegativeScan;
        var activePresetId = AnalogNegativeScanPreset.SelectionId(ns);

        if (!draggingOnly)
        {
            scanPresetLabel.Text = Loc.Text("扫描预设");
            var presetItems = AnalogNegativeScanPreset.All
                .Select(p => new TaggedItem(p.Id, Loc.Text(p.TitleKey)))
                .ToList();
            if (string.Equals(activePresetId, AnalogNegativeScanPreset.CustomId, StringComparison.Ordinal))
            {
                presetItems.Add(new TaggedItem(
                    AnalogNegativeScanPreset.CustomId,
                    Loc.Text(AnalogNegativeScanPreset.CustomTitleKey)));
            }
            PopulateCombo(scanPresetBox, presetItems, activePresetId);

            scanAutoWbCheck.Content = Loc.Text("扫描自动白平衡");
            scanAutoWbCheck.IsChecked = string.Equals(ns.AutoWb, "smaller_cast", StringComparison.Ordinal);
            scanSpectrumExpander.Header = Loc.Text("光源光谱参数");
        }
        else if (string.Equals(activePresetId, AnalogNegativeScanPreset.CustomId, StringComparison.Ordinal))
        {
            var presetItems = AnalogNegativeScanPreset.All
                .Select(p => new TaggedItem(p.Id, Loc.Text(p.TitleKey)))
                .Append(new TaggedItem(
                    AnalogNegativeScanPreset.CustomId,
                    Loc.Text(AnalogNegativeScanPreset.CustomTitleKey)))
                .ToList();
            PopulateCombo(scanPresetBox, presetItems, activePresetId);
        }

        scanExposureRow.Refresh(Loc.Text("扫描曝光"), new(-4, 4, Grid: 0.05, Wheel: 0.1, FineWheel: 0.05, FixedDecimals: 2),
            Math.Round(ns.ExposureEv, 2), 0, "EV", isNegScan);
        scanContrastRow.Refresh(Loc.Text("扫描反差"), new(0.5, 2.0, Grid: 0.05, Wheel: 0.05, FineWheel: 0.01, FixedDecimals: 2),
            Math.Round(ns.Contrast, 2), 1.0, "", isNegScan);
        scanCyanRow.Refresh(Loc.Text("青色滤色"), new(-100, 100), Math.Round(ns.Cyan * 100.0, 1), 0, "%", isNegScan);
        scanMagentaRow.Refresh(Loc.Text("品红滤色"), new(-100, 100), Math.Round(ns.Magenta * 100.0, 1), 0, "%", isNegScan);
        scanYellowRow.Refresh(Loc.Text("黄色滤色"), new(-100, 100), Math.Round(ns.Yellow * 100.0, 1), 0, "%", isNegScan);
        scanRedNmRow.Refresh(Loc.Text("红光波长"), new(590, 700, Grid: 1, Wheel: 5, FineWheel: 1, FixedDecimals: 0),
            Math.Round(ns.RedNm, 0), 650, "nm", isNegScan);
        scanGreenNmRow.Refresh(Loc.Text("绿光波长"), new(500, 590, Grid: 1, Wheel: 5, FineWheel: 1, FixedDecimals: 0),
            Math.Round(ns.GreenNm, 0), 545, "nm", isNegScan);
        scanBlueNmRow.Refresh(Loc.Text("蓝光波长"), new(410, 495, Grid: 1, Wheel: 5, FineWheel: 1, FixedDecimals: 0),
            Math.Round(ns.BlueNm, 0), 450, "nm", isNegScan);
        scanBandwidthNmRow.Refresh(Loc.Text("光源带宽"), new(10, 100, Grid: 1, Wheel: 5, FineWheel: 1, FixedDecimals: 0),
            Math.Round(ns.BandwidthNm, 0), 40, "nm", isNegScan);
    }
}
