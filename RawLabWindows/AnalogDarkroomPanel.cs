using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Media;

namespace RawLab.Windows;

public sealed class AnalogDarkroomPanel : UserControl
{
    private sealed record TaggedItem(string Tag, string Label)
    {
        public override string ToString() => Label;
    }

    private JsonElement? rawDiffusion;
    private JsonElement? rawFilm;
    private OpticalDiffusionSettings diffusion = OpticalDiffusionSettings.Default;
    private FilmEmulsionSettings film = FilmEmulsionSettings.Default;
    private double? exifFocal35mm;
    private AnalogLicenseStatus cachedLicense = AnalogLicenseStatus.Unlicensed;
    private bool licenseCached;
    private bool syncing;
    private bool publishing;
    private bool publishingDrag;

    private readonly TextBlock titleLabel = new() { FontWeight = FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
    private readonly Button licenseBadgeButton = new() { Padding = new Thickness(8, 2, 8, 2), Margin = new Thickness(0, 4, 0, 0) };
    private readonly Button resetAllButton = new() { Padding = new Thickness(8, 2, 8, 2) };

    // Stage 1: Diffusion
    private readonly CheckBox diffEnabledCheck = new() { FontWeight = FontWeights.SemiBold };
    private readonly TextBlock diffTierBadge = new() { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(6, 0, 0, 0) };
    private readonly StackPanel diffBody = new() { Margin = new Thickness(0, 6, 0, 0) };
    private readonly TextBlock diffFamilyLabel = new() { Margin = new Thickness(0, 2, 0, 2) };
    private readonly ComboBox diffFamilyBox = new() { MinHeight = 28 };
    private readonly TextBlock diffPresetLabel = new() { Margin = new Thickness(0, 6, 0, 2) };
    private readonly ComboBox diffPresetBox = new() { MinHeight = 28 };
    private readonly ParameterRow diffIntensityRow = new();
    private readonly TextBlock diffFocalReadout = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 4, 0, 4) };
    private readonly Expander diffAdvancedExpander = new() { Margin = new Thickness(0, 4, 0, 0) };
    private readonly CheckBox diffManualFocalCheck = new() { Margin = new Thickness(0, 4, 0, 2) };
    private readonly ParameterRow diffFocalRow = new();
    private readonly TextBlock diffEdgeModeLabel = new() { Margin = new Thickness(0, 6, 0, 2) };
    private readonly ComboBox diffEdgeModeBox = new() { MinHeight = 28 };
    private readonly ParameterRow diffBoostRow = new();
    private readonly CheckBox diffRecoveryCheck = new() { Margin = new Thickness(0, 6, 0, 2) };
    private readonly ParameterRow diffRecoveryRadiusRow = new();
    private readonly ParameterRow diffRecoverySatRow = new();

    // Stage 2: Film Emulsion
    private readonly CheckBox filmEnabledCheck = new() { FontWeight = FontWeights.SemiBold };
    private readonly TextBlock filmTierBadge = new() { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(6, 0, 0, 0) };
    private readonly StackPanel filmBody = new() { Margin = new Thickness(0, 6, 0, 0) };
    private readonly TextBlock filmStockLabel = new() { Margin = new Thickness(0, 2, 0, 2) };
    private readonly ComboBox filmStockBox = new() { MinHeight = 28 };
    private readonly TextBlock filmFormatLabel = new() { Margin = new Thickness(0, 6, 0, 2) };
    private readonly ComboBox filmFormatBox = new() { MinHeight = 28 };
    private readonly ParameterRow filmStrengthRow = new();
    private readonly ParameterRow filmExposureRow = new();
    private readonly Expander filmAdvancedExpander = new() { Margin = new Thickness(0, 4, 0, 0) };
    private readonly TextBlock filmPrintLabel = new() { Margin = new Thickness(0, 4, 0, 2) };
    private readonly ComboBox filmPrintBox = new() { MinHeight = 28 };
    private readonly CheckBox halEnabledCheck = new() { Margin = new Thickness(0, 6, 0, 2) };
    private readonly ParameterRow halAmountRow = new();
    private readonly ParameterRow halThresholdRow = new();
    private readonly ParameterRow halRadiusRow = new();
    private readonly CheckBox grainEnabledCheck = new() { Margin = new Thickness(0, 6, 0, 2) };
    private readonly ParameterRow grainAmountRow = new();
    private readonly ParameterRow grainIsoRow = new();
    private readonly TextBlock grainIsoHint = new() { TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 2, 0, 2) };
    private readonly ParameterRow grainExpCouplingRow = new();
    private readonly ParameterRow labVibRow = new();
    private readonly ParameterRow labDenRow = new();
    private readonly ParameterRow labSepRow = new();
    private readonly CheckBox acutanceEnabledCheck = new() { Margin = new Thickness(0, 6, 0, 2) };
    private readonly ParameterRow acutanceAmountRow = new();
    private readonly ParameterRow acutanceRadiusRow = new();
    private readonly ParameterRow acutanceRingingRow = new();

    // Pro export hint banner
    private readonly Border proBanner = new() { CornerRadius = new CornerRadius(5), BorderThickness = new Thickness(1), Padding = new Thickness(8, 6, 8, 6), Margin = new Thickness(0, 8, 0, 0), Visibility = Visibility.Collapsed };
    private readonly TextBlock proBannerText = new() { TextWrapping = TextWrapping.Wrap };
    private readonly Button proBannerActivateBtn = new() { Padding = new Thickness(8, 2, 8, 2), Margin = new Thickness(0, 6, 0, 0), HorizontalAlignment = HorizontalAlignment.Left };

    public event Action<string?, string?, bool>? Changed;
    public event Action? LicenseDialogRequested;

    public AnalogDarkroomPanel()
    {
        AutomationProperties.SetAutomationId(this, "analog.darkroom.panel");
        AutomationProperties.SetAutomationId(licenseBadgeButton, "analog.license.badge");
        AutomationProperties.SetAutomationId(resetAllButton, "analog.resetAll");
        AutomationProperties.SetAutomationId(diffEnabledCheck, "analog.diffusion.enabled");
        AutomationProperties.SetAutomationId(diffFamilyBox, "analog.diffusion.family");
        AutomationProperties.SetAutomationId(diffPresetBox, "analog.diffusion.preset");
        AutomationProperties.SetAutomationId(filmEnabledCheck, "analog.film.enabled");
        AutomationProperties.SetAutomationId(filmStockBox, "analog.film.stock");
        AutomationProperties.SetAutomationId(filmFormatBox, "analog.film.format");

        var container = new Border
        {
            CornerRadius = new CornerRadius(6),
            BorderThickness = new Thickness(1),
            Padding = new Thickness(8, 8, 8, 10)
        };
        container.SetResourceReference(Border.BackgroundProperty, "RaisedSurface");
        container.SetResourceReference(Border.BorderBrushProperty, "Outline");

        var root = new StackPanel();

        // Header
        var headerRow = new DockPanel();
        resetAllButton.SetResourceReference(StyleProperty, "QuietButton");
        resetAllButton.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            rawDiffusion = null;
            rawFilm = null;
            diffusion = OpticalDiffusionSettings.Default;
            film = FilmEmulsionSettings.Default;
            RefreshUi();
            Changed?.Invoke(null, null, false);
        };
        DockPanel.SetDock(resetAllButton, Dock.Right);
        headerRow.Children.Add(resetAllButton);
        headerRow.Children.Add(titleLabel);
        root.Children.Add(headerRow);

        licenseBadgeButton.SetResourceReference(StyleProperty, "QuietButton");
        licenseBadgeButton.HorizontalAlignment = HorizontalAlignment.Left;
        licenseBadgeButton.Click += (_, _) => LicenseDialogRequested?.Invoke();
        root.Children.Add(licenseBadgeButton);

        root.Children.Add(new Separator { Margin = new Thickness(0, 8, 0, 8) });

        // Stage 1: Diffusion
        var diffHeader = new StackPanel { Orientation = Orientation.Horizontal };
        diffTierBadge.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        diffTierBadge.SetResourceReference(ForegroundProperty, "Muted");
        diffHeader.Children.Add(diffEnabledCheck);
        diffHeader.Children.Add(diffTierBadge);
        root.Children.Add(diffHeader);

        diffFocalReadout.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        diffFocalReadout.SetResourceReference(ForegroundProperty, "Muted");
        diffFamilyLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        diffFamilyLabel.SetResourceReference(ForegroundProperty, "Muted");
        diffPresetLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        diffPresetLabel.SetResourceReference(ForegroundProperty, "Muted");
        diffEdgeModeLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        diffEdgeModeLabel.SetResourceReference(ForegroundProperty, "Muted");

        diffBody.Children.Add(diffFamilyLabel);
        diffBody.Children.Add(diffFamilyBox);
        diffBody.Children.Add(diffPresetLabel);
        diffBody.Children.Add(diffPresetBox);
        diffBody.Children.Add(diffIntensityRow);
        diffBody.Children.Add(diffFocalReadout);

        var diffAdv = new StackPanel { Margin = new Thickness(4, 4, 0, 0) };
        diffAdv.Children.Add(diffManualFocalCheck);
        diffAdv.Children.Add(diffFocalRow);
        diffAdv.Children.Add(diffEdgeModeLabel);
        diffAdv.Children.Add(diffEdgeModeBox);
        diffAdv.Children.Add(diffBoostRow);
        diffAdv.Children.Add(diffRecoveryCheck);
        diffAdv.Children.Add(diffRecoveryRadiusRow);
        diffAdv.Children.Add(diffRecoverySatRow);
        diffAdvancedExpander.Content = diffAdv;
        diffBody.Children.Add(diffAdvancedExpander);
        root.Children.Add(diffBody);

        root.Children.Add(new Separator { Margin = new Thickness(0, 10, 0, 8) });

        // Stage 2: Film Emulsion
        var filmHeader = new StackPanel { Orientation = Orientation.Horizontal };
        filmTierBadge.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        filmTierBadge.SetResourceReference(ForegroundProperty, "Muted");
        filmHeader.Children.Add(filmEnabledCheck);
        filmHeader.Children.Add(filmTierBadge);
        root.Children.Add(filmHeader);

        filmStockLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        filmStockLabel.SetResourceReference(ForegroundProperty, "Muted");
        filmFormatLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        filmFormatLabel.SetResourceReference(ForegroundProperty, "Muted");
        filmPrintLabel.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        filmPrintLabel.SetResourceReference(ForegroundProperty, "Muted");
        grainIsoHint.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        grainIsoHint.SetResourceReference(ForegroundProperty, "Muted");

        filmBody.Children.Add(filmStockLabel);
        filmBody.Children.Add(filmStockBox);
        filmBody.Children.Add(filmFormatLabel);
        filmBody.Children.Add(filmFormatBox);
        filmBody.Children.Add(filmStrengthRow);
        filmBody.Children.Add(filmExposureRow);

        var filmAdv = new StackPanel { Margin = new Thickness(4, 4, 0, 0) };
        filmAdv.Children.Add(filmPrintLabel);
        filmAdv.Children.Add(filmPrintBox);
        filmAdv.Children.Add(halEnabledCheck);
        filmAdv.Children.Add(halAmountRow);
        filmAdv.Children.Add(halThresholdRow);
        filmAdv.Children.Add(halRadiusRow);
        filmAdv.Children.Add(grainEnabledCheck);
        filmAdv.Children.Add(grainAmountRow);
        filmAdv.Children.Add(grainIsoRow);
        filmAdv.Children.Add(grainIsoHint);
        filmAdv.Children.Add(grainExpCouplingRow);
        filmAdv.Children.Add(labVibRow);
        filmAdv.Children.Add(labDenRow);
        filmAdv.Children.Add(labSepRow);
        filmAdv.Children.Add(acutanceEnabledCheck);
        filmAdv.Children.Add(acutanceAmountRow);
        filmAdv.Children.Add(acutanceRadiusRow);
        filmAdv.Children.Add(acutanceRingingRow);
        filmAdvancedExpander.Content = filmAdv;
        filmBody.Children.Add(filmAdvancedExpander);
        root.Children.Add(filmBody);

        // Pro notice banner
        proBanner.SetResourceReference(Border.BackgroundProperty, "Surface");
        proBanner.SetResourceReference(Border.BorderBrushProperty, "Outline");
        proBannerText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
        proBannerText.SetResourceReference(ForegroundProperty, "Muted");
        proBannerActivateBtn.SetResourceReference(StyleProperty, "AccentButton");
        proBannerActivateBtn.Click += (_, _) => LicenseDialogRequested?.Invoke();
        var bannerStack = new StackPanel();
        bannerStack.Children.Add(proBannerText);
        bannerStack.Children.Add(proBannerActivateBtn);
        proBanner.Child = bannerStack;
        root.Children.Add(proBanner);

        container.Child = root;
        Content = container;

        WireEvents();
        RefreshUi();
    }

    private void WireEvents()
    {
        diffEnabledCheck.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            PublishDiffusion(diffusion with { Enabled = diffEnabledCheck.IsChecked == true }, false);
        };
        diffFamilyBox.SelectionChanged += (_, _) =>
        {
            if (syncing || !IsEnabled || diffFamilyBox.SelectedItem is not TaggedItem item) return;
            var presets = AnalogBridge.Catalog()?.PresetsForFamily(item.Tag);
            var nextPreset = presets is { Count: > 0 } ? presets[0].Preset : diffusion.Preset;
            PublishDiffusion(diffusion with { Family = item.Tag, Preset = nextPreset }, false);
        };
        diffPresetBox.SelectionChanged += (_, _) =>
        {
            if (syncing || !IsEnabled || diffPresetBox.SelectedItem is not TaggedItem item) return;
            PublishDiffusion(diffusion with { Preset = item.Tag }, false);
        };
        diffIntensityRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishDiffusion(diffusion with { Intensity = Math.Clamp(v / 100.0, 0.0, 3.0) }, drag);
        };
        diffManualFocalCheck.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            PublishDiffusion(diffusion with { FocalMm = diffManualFocalCheck.IsChecked == true ? (exifFocal35mm ?? 50.0) : null }, false);
        };
        diffFocalRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishDiffusion(diffusion with { FocalMm = Math.Clamp(v, 12.0, 300.0) }, drag);
        };
        diffEdgeModeBox.SelectionChanged += (_, _) =>
        {
            if (syncing || !IsEnabled || diffEdgeModeBox.SelectedItem is not TaggedItem item) return;
            PublishDiffusion(diffusion with { EdgeMode = item.Tag }, false);
        };
        diffBoostRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishDiffusion(diffusion with { HighlightBoostEv = Math.Clamp(v, 0.0, 4.0) }, drag);
        };
        diffRecoveryCheck.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            PublishDiffusion(diffusion with { HighlightRecovery = diffusion.Recovery with { Enabled = diffRecoveryCheck.IsChecked == true } }, false);
        };
        diffRecoveryRadiusRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishDiffusion(diffusion with { HighlightRecovery = diffusion.Recovery with { Radius = Math.Clamp(v, 1.0, 32.0) } }, drag);
        };
        diffRecoverySatRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishDiffusion(diffusion with { HighlightRecovery = diffusion.Recovery with { Saturation = Math.Clamp(v / 100.0, 0.0, 3.0) } }, drag);
        };

        filmEnabledCheck.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Enabled = filmEnabledCheck.IsChecked == true }, false);
        };
        filmStockBox.SelectionChanged += (_, _) =>
        {
            if (syncing || !IsEnabled || filmStockBox.SelectedItem is not TaggedItem item) return;
            PublishFilm(film with { Stock = item.Tag }, false);
        };
        filmFormatBox.SelectionChanged += (_, _) =>
        {
            if (syncing || !IsEnabled || filmFormatBox.SelectedItem is not TaggedItem item) return;
            PublishFilm(film with { Format = item.Tag }, false);
        };
        filmStrengthRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Strength = Math.Clamp(v / 100.0, 0.0, 1.0) }, drag);
        };
        filmExposureRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { ExposureEv = Math.Clamp(v, -4.0, 4.0) }, drag);
        };
        filmPrintBox.SelectionChanged += (_, _) =>
        {
            if (syncing || !IsEnabled || filmPrintBox.SelectedItem is not TaggedItem item) return;
            PublishFilm(film with { PrintProfile = item.Tag }, false);
        };
        halEnabledCheck.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Halation = film.EffectiveHalation with { Enabled = halEnabledCheck.IsChecked == true } }, false);
        };
        halAmountRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Halation = film.EffectiveHalation with { Amount = Math.Clamp(v / 100.0, 0.0, 2.5) } }, drag);
        };
        halThresholdRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Halation = film.EffectiveHalation with { ThresholdEv = Math.Clamp(v, -1.0, 5.0) } }, drag);
        };
        halRadiusRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Halation = film.EffectiveHalation with { RadiusScale = Math.Clamp(v / 100.0, 0.25, 4.0) } }, drag);
        };
        grainEnabledCheck.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Grain = film.EffectiveGrain with { Enabled = grainEnabledCheck.IsChecked == true } }, false);
        };
        grainAmountRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Grain = film.EffectiveGrain with { Amount = Math.Clamp(v / 100.0, 0.0, 2.5) } }, drag);
        };
        grainIsoRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            var iso = v < 25.0 ? 0.0 : Math.Clamp(v, 25.0, 6400.0);
            PublishFilm(film with { Grain = film.EffectiveGrain with { Iso = iso } }, drag);
        };
        grainExpCouplingRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Grain = film.EffectiveGrain with { ExposureCoupling = Math.Clamp(v / 100.0, 0.0, 2.0) } }, drag);
        };
        labVibRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Lab = film.EffectiveLab with { Vibrance = Math.Clamp(v / 100.0, -1.0, 1.0) } }, drag);
        };
        labDenRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Lab = film.EffectiveLab with { Density = Math.Clamp(v / 100.0, -1.0, 1.0) } }, drag);
        };
        labSepRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Lab = film.EffectiveLab with { Separation = Math.Clamp(v / 100.0, -1.0, 1.0) } }, drag);
        };
        acutanceEnabledCheck.Click += (_, _) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Acutance = film.EffectiveAcutance with { Enabled = acutanceEnabledCheck.IsChecked == true } }, false);
        };
        acutanceAmountRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Acutance = film.EffectiveAcutance with { Amount = Math.Clamp(v / 100.0, 0.0, 1.5) } }, drag);
        };
        acutanceRadiusRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Acutance = film.EffectiveAcutance with { Radius = Math.Clamp(v, 0.4, 6.0) } }, drag);
        };
        acutanceRingingRow.Changed += (v, drag) =>
        {
            if (syncing || !IsEnabled) return;
            PublishFilm(film with { Acutance = film.EffectiveAcutance with { Ringing = Math.Clamp(v / 100.0, 0.0, 1.0) } }, drag);
        };
    }

    public void Refresh(string? diffusionJson, string? filmJson, double? focalLengthMm = null, double? cropFactor = null)
    {
        if (publishing)
        {
            if (!publishingDrag)
            {
                exifFocal35mm = focalLengthMm is > 0
                    ? focalLengthMm.Value * (cropFactor is > 0.1 ? cropFactor.Value : 1.0)
                    : null;
            }
            return;
        }
        rawDiffusion = ParseOptionalElement(diffusionJson);
        rawFilm = ParseOptionalElement(filmJson);
        diffusion = OpticalDiffusionSettings.FromJson(rawDiffusion);
        film = FilmEmulsionSettings.FromJson(rawFilm);
        exifFocal35mm = focalLengthMm is > 0
            ? focalLengthMm.Value * (cropFactor is > 0.1 ? cropFactor.Value : 1.0)
            : null;
        RefreshUi(refreshLicense: true, draggingOnly: false);
    }

    private static JsonElement? ParseOptionalElement(string? raw)
    {
        if (string.IsNullOrWhiteSpace(raw)) return null;
        try
        {
            using var doc = JsonDocument.Parse(raw);
            return doc.RootElement.ValueKind == JsonValueKind.Object ? doc.RootElement.Clone() : null;
        }
        catch (JsonException)
        {
            return null;
        }
    }

    public void RefreshLanguage() => RefreshUi(refreshLicense: true, draggingOnly: false);

    private void PublishDiffusion(OpticalDiffusionSettings next, bool dragging)
    {
        diffusion = next;
        rawDiffusion = next.ToNormalizedJsonElement(rawDiffusion);
        RefreshUi(refreshLicense: false, draggingOnly: dragging);
        publishing = true;
        publishingDrag = dragging;
        try
        {
            Changed?.Invoke(rawDiffusion?.GetRawText(), rawFilm?.GetRawText(), dragging);
        }
        finally
        {
            publishingDrag = false;
            publishing = false;
        }
    }

    private void PublishFilm(FilmEmulsionSettings next, bool dragging)
    {
        film = next;
        rawFilm = next.ToNormalizedJsonElement(rawFilm);
        RefreshUi(refreshLicense: false, draggingOnly: dragging);
        publishing = true;
        publishingDrag = dragging;
        try
        {
            Changed?.Invoke(rawDiffusion?.GetRawText(), rawFilm?.GetRawText(), dragging);
        }
        finally
        {
            publishingDrag = false;
            publishing = false;
        }
    }

    private static void PopulateCombo(ComboBox box, IEnumerable<TaggedItem> items, string selectedTag)
    {
        var list = items as IList<TaggedItem> ?? items.ToList();
        var selected = list.FirstOrDefault(item => string.Equals(item.Tag, selectedTag, StringComparison.Ordinal));
        if (selected == null && !string.IsNullOrEmpty(selectedTag))
        {
            selected = new TaggedItem(selectedTag, selectedTag);
            list = [.. list, selected];
        }
        var sameItems = box.Items.Count == list.Count;
        if (sameItems)
        {
            for (var i = 0; i < list.Count; i++)
            {
                if (box.Items[i] is not TaggedItem existing ||
                    !string.Equals(existing.Tag, list[i].Tag, StringComparison.Ordinal) ||
                    !string.Equals(existing.Label, list[i].Label, StringComparison.Ordinal))
                {
                    sameItems = false;
                    break;
                }
            }
        }
        if (!sameItems)
        {
            box.Items.Clear();
            foreach (var item in list) box.Items.Add(item);
        }
        if (selected != null)
        {
            for (var i = 0; i < box.Items.Count; i++)
            {
                if (box.Items[i] is TaggedItem existing &&
                    string.Equals(existing.Tag, selected.Tag, StringComparison.Ordinal))
                {
                    if (!ReferenceEquals(box.SelectedItem, existing)) box.SelectedItem = existing;
                    return;
                }
            }
        }
        box.SelectedItem = null;
    }

    private void RefreshUi(bool refreshLicense = true, bool draggingOnly = false)
    {
        syncing = true;
        try
        {
            var catalog = AnalogBridge.Catalog();
            if (refreshLicense || !licenseCached)
            {
                cachedLicense = AnalogBridge.LicenseStatus();
                licenseCached = true;
            }
            var license = cachedLicense;

            if (!draggingOnly)
            {
                titleLabel.Text = Loc.Text("光学暗房");
                resetAllButton.Content = Loc.Text("重置光学暗房");
                licenseBadgeButton.Content = license.Licensed
                    ? Loc.Text("Analog Pro 已激活")
                    : Loc.Text("免费体验版 · 激活 Pro");
            }
            resetAllButton.IsEnabled = rawDiffusion != null || rawFilm != null;

            // Stage 1: Diffusion
            var activeDiff = catalog?.FindDiffusion(diffusion.Family, diffusion.Preset);
            if (!draggingOnly)
            {
                diffEnabledCheck.Content = Loc.Text("1. 物理柔光镜");
                diffEnabledCheck.IsChecked = diffusion.Enabled;
                diffTierBadge.Text = diffusion.Enabled && activeDiff != null
                    ? (activeDiff.IsFree ? Loc.Text("免费") : "Pro")
                    : "";
                diffBody.Visibility = diffusion.Enabled ? Visibility.Visible : Visibility.Collapsed;

                diffFamilyLabel.Text = Loc.Text("滤镜系列");
                var families = catalog?.DiffusionFamilies ?? ["Black Pro-Mist", "Glimmer Glass"];
                PopulateCombo(diffFamilyBox, families.Select(fam =>
                {
                    var hasFree = catalog?.PresetsForFamily(fam).Any(p => p.IsFree) == true;
                    return new TaggedItem(fam, hasFree ? $"{fam} · {Loc.Text("含免费")}" : fam);
                }), diffusion.Family);

                diffPresetLabel.Text = Loc.Text("档位");
                var presets = catalog?.PresetsForFamily(diffusion.Family) ?? [];
                PopulateCombo(diffPresetBox, presets.Select(p =>
                    new TaggedItem(p.Preset, p.IsFree ? $"{p.Preset} [{Loc.Text("免费")}]" : $"{p.Preset} [Pro]")),
                    diffusion.Preset);

                diffAdvancedExpander.Header = Loc.Text("高级柔光参数");
                diffManualFocalCheck.Content = Loc.Text("手动指定等效焦距");
                diffManualFocalCheck.IsChecked = diffusion.FocalMm != null;
                diffFocalRow.Visibility = diffusion.FocalMm != null ? Visibility.Visible : Visibility.Collapsed;

                diffEdgeModeLabel.Text = Loc.Text("边缘边界");
                PopulateCombo(diffEdgeModeBox, [
                    new TaggedItem("mirrored", Loc.Text("镜像")),
                    new TaggedItem("repeated", Loc.Text("重复")),
                    new TaggedItem("vignette", Loc.Text("暗角"))
                ], diffusion.EdgeMode);
            }

            diffIntensityRow.Refresh(Loc.Text("柔光强度"), new(0, 300), Math.Round(diffusion.Intensity * 100.0, 1), 100, "%", true);

            if (diffusion.FocalMm is { } manualMm)
                diffFocalReadout.Text = Loc.Format("等效焦距：{0}mm（手动覆盖）", Math.Round(manualMm));
            else if (exifFocal35mm is { } exifMm)
                diffFocalReadout.Text = Loc.Format("等效焦距：{0}mm（自动 EXIF）", Math.Round(exifMm));
            else
                diffFocalReadout.Text = Loc.Text("等效焦距：自动读取 EXIF（默认 50mm）");

            diffFocalRow.Refresh(Loc.Text("焦距"), new(12, 300), Math.Round(diffusion.FocalMm ?? 50.0, 1), 50, "mm", diffusion.FocalMm != null);

            diffBoostRow.Refresh(Loc.Text("高光辉光增强"), new(0, 4, Grid: 0.05, Wheel: 0.1, FineWheel: 0.05, FixedDecimals: 2),
                Math.Round(diffusion.HighlightBoostEv, 2), 0, "EV", true);
            var rec = diffusion.Recovery;
            if (!draggingOnly)
            {
                diffRecoveryCheck.Content = Loc.Text("高光色相恢复（削波灯源着色）");
                diffRecoveryCheck.IsChecked = rec.Enabled;
                diffRecoveryRadiusRow.Visibility = diffRecoverySatRow.Visibility = rec.Enabled ? Visibility.Visible : Visibility.Collapsed;
            }
            diffRecoveryRadiusRow.Refresh(Loc.Text("恢复采样半径"), new(1, 32), Math.Round(rec.Radius, 1), 8, "px", rec.Enabled);
            diffRecoverySatRow.Refresh(Loc.Text("恢复饱和度"), new(0, 300), Math.Round(rec.Saturation * 100.0, 1), 200, "%", rec.Enabled);

            // Stage 2: Film Emulsion
            var activeStock = catalog?.FindStock(film.Stock);
            if (!draggingOnly)
            {
                filmEnabledCheck.Content = Loc.Text("2. 胶片显影");
                filmEnabledCheck.IsChecked = film.Enabled;
                filmTierBadge.Text = film.Enabled && activeStock != null
                    ? (activeStock.IsFree ? Loc.Text("免费") : "Pro")
                    : "";
                filmBody.Visibility = film.Enabled ? Visibility.Visible : Visibility.Collapsed;

                filmStockLabel.Text = Loc.Text("胶片乳剂");
                var stocks = catalog?.Stocks ?? [];
                PopulateCombo(filmStockBox, stocks.Select(s =>
                    new TaggedItem(s.Name, s.IsFree ? $"{s.Name} [{Loc.Text("免费")}]" : $"{s.Name} [Pro]")),
                    film.Stock);

                filmFormatLabel.Text = Loc.Text("片幅");
                var formats = (catalog?.Formats is { Count: > 0 } f ? f : FilmEmulsionSettings.StandardFormats);
                PopulateCombo(filmFormatBox, formats.Select(fmt => new TaggedItem(fmt, fmt)), film.Format);

                filmAdvancedExpander.Header = Loc.Text("高级胶片参数");
                filmPrintLabel.Text = Loc.Text("印片纸 / 扩印");
                var printItems = new List<TaggedItem>
                {
                    new("auto", Loc.Text("自动匹配")),
                    new("none", Loc.Text("无印片纸（负片直出）"))
                };
                if (catalog != null)
                {
                    foreach (var p in catalog.Prints) printItems.Add(new TaggedItem(p, p));
                }
                PopulateCombo(filmPrintBox, printItems, film.PrintProfile);
            }

            filmStrengthRow.Refresh(Loc.Text("显影强度"), new(0, 100), Math.Round(film.Strength * 100.0, 1), 100, "%", true);
            filmExposureRow.Refresh(Loc.Text("曝光密度补偿"), new(-4, 4, Grid: 0.05, Wheel: 0.1, FineWheel: 0.05, FixedDecimals: 2),
                Math.Round(film.ExposureEv, 2), 0, "EV", true);

            var hal = film.EffectiveHalation;
            if (!draggingOnly)
            {
                halEnabledCheck.Content = Loc.Text("片基红橙光晕（Halation）");
                halEnabledCheck.IsChecked = hal.Enabled;
                halAmountRow.Visibility = halThresholdRow.Visibility = halRadiusRow.Visibility =
                    hal.Enabled ? Visibility.Visible : Visibility.Collapsed;
            }
            halAmountRow.Refresh(Loc.Text("光晕强度"), new(0, 250), Math.Round(hal.Amount * 100.0, 1), 65, "%", hal.Enabled);
            halThresholdRow.Refresh(Loc.Text("触发阈值"), new(-1, 5, Grid: 0.05, Wheel: 0.1, FineWheel: 0.05, FixedDecimals: 2),
                Math.Round(hal.ThresholdEv, 2), 1.6, "EV", hal.Enabled);
            halRadiusRow.Refresh(Loc.Text("扩散半径"), new(25, 400), Math.Round(hal.RadiusScale * 100.0, 1), 100, "%", hal.Enabled);

            var gr = film.EffectiveGrain;
            if (!draggingOnly)
            {
                grainEnabledCheck.Content = Loc.Text("三向耦合银盐颗粒");
                grainEnabledCheck.IsChecked = gr.Enabled;
                grainAmountRow.Visibility = grainIsoRow.Visibility = grainIsoHint.Visibility = grainExpCouplingRow.Visibility =
                    gr.Enabled ? Visibility.Visible : Visibility.Collapsed;
            }
            grainAmountRow.Refresh(Loc.Text("颗粒强度"), new(0, 250), Math.Round(gr.Amount * 100.0, 1), 100, "%", gr.Enabled);
            grainIsoRow.Refresh(Loc.Text("颗粒 ISO 覆盖"), new(0, 6400, Grid: 25, Wheel: 100, FineWheel: 25, FixedDecimals: 0),
                Math.Round(gr.Iso, 0), 0, "", gr.Enabled);
            var nativeIso = activeStock?.NativeIso ?? 400.0;
            grainIsoHint.Text = gr.Iso >= 25.0
                ? Loc.Format("当前：ISO {0}（手动）", Math.Round(gr.Iso))
                : Loc.Format("当前：ISO {0}（原生）", Math.Round(nativeIso));
            grainExpCouplingRow.Refresh(Loc.Text("曝光联动强度"), new(0, 200), Math.Round(gr.ExposureCoupling * 100.0, 1), 100, "%", gr.Enabled);

            var lab = film.EffectiveLab;
            labVibRow.Refresh(Loc.Text("印相鲜艳度 [Pro]"), new(-100, 100), Math.Round(lab.Vibrance * 100.0, 1), 0, "%", true);
            labDenRow.Refresh(Loc.Text("印相密度 [Pro]"), new(-100, 100), Math.Round(lab.Density * 100.0, 1), 0, "%", true);
            labSepRow.Refresh(Loc.Text("色彩分离 [Pro]"), new(-100, 100), Math.Round(lab.Separation * 100.0, 1), 0, "%", true);

            var ac = film.EffectiveAcutance;
            if (!draggingOnly)
            {
                acutanceEnabledCheck.Content = Loc.Text("化学边缘锐度（Acutance）[Pro]");
                acutanceEnabledCheck.IsChecked = ac.Enabled;
                acutanceAmountRow.Visibility = acutanceRadiusRow.Visibility = acutanceRingingRow.Visibility =
                    ac.Enabled ? Visibility.Visible : Visibility.Collapsed;
            }
            acutanceAmountRow.Refresh(Loc.Text("化学锐度"), new(0, 150), Math.Round(ac.Amount * 100.0, 1), 25, "%", ac.Enabled);
            acutanceRadiusRow.Refresh(Loc.Text("邻近效应半径"), new(0.4, 6.0, Grid: 0.1, Wheel: 0.2, FineWheel: 0.1, FixedDecimals: 1),
                Math.Round(ac.Radius, 1), 1.5, "px", ac.Enabled);
            acutanceRingingRow.Refresh(Loc.Text("边缘过冲"), new(0, 100), Math.Round(ac.Ringing * 100.0, 1), 25, "%", ac.Enabled);

            var needsPro = AnalogBridge.RequiresProLicenseForExport(diffusion, film, catalog, license);
            proBanner.Visibility = needsPro ? Visibility.Visible : Visibility.Collapsed;
            if (!draggingOnly)
            {
                proBannerText.Text = Loc.Text("当前包含 Pro 配方或高阶暗房参数：交互预览完整可用，导出需激活离线 Pro 授权。");
                proBannerActivateBtn.Content = Loc.Text("激活 Pro 授权…");
            }
        }
        finally
        {
            syncing = false;
        }
    }
}
