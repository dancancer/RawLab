using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

public sealed class SpotHealPanel : StackPanel
{
    private readonly Border hdrBanner = new()
    {
        Margin = new Thickness(0, 0, 0, 8),
        Padding = new Thickness(8, 6, 8, 6),
        CornerRadius = new CornerRadius(6),
        Visibility = Visibility.Collapsed
    };
    private readonly TextBlock hdrBannerText = new() { TextWrapping = TextWrapping.Wrap, FontSize = 11 };

    private readonly TextBlock titleLabel = new() { FontWeight = FontWeights.SemiBold, VerticalAlignment = VerticalAlignment.Center };
    private readonly Button resetAllButton = new() { Padding = new Thickness(8, 3, 8, 3) };

    private readonly ComboBox modeCombo = new() { Margin = new Thickness(0, 4, 6, 6), MinWidth = 90 };
    private readonly ComboBox sourceModeCombo = new() { Margin = new Thickness(0, 4, 0, 6), MinWidth = 90 };

    private readonly ParameterRow radiusRow = new();
    private readonly ParameterRow featherRow = new();
    private readonly ParameterRow opacityRow = new();

    private readonly TextBlock emptyLabel = new() { Opacity = 0.7, FontSize = 12, Margin = new Thickness(0, 6, 0, 6) };
    private readonly StackPanel itemList = new() { Margin = new Thickness(0, 6, 0, 0) };

    private static readonly NumericRange SpotRadiusRange = new(0.0005, 0.25, 0.002, 0.01, 0.001, FixedDecimals: 4);
    private static readonly NumericRange PercentRange = new(0, 100, 1, 5, 1, FixedDecimals: 0);

    private SpotHealSettings settings = new();
    private object? sourceIdentity;
    private bool isHdr;
    private bool refreshing;
    private int selectedIndex = -1;

    public int SelectedIndex => selectedIndex;
    public SpotHealMode ActiveMode { get; private set; } = SpotHealMode.Heal;
    public SpotHealSourceMode ActiveSourceMode { get; private set; } = SpotHealSourceMode.Auto;
    public double ActiveRadius { get; private set; } = 0.02;
    public double ActiveFeather { get; private set; } = 50.0;
    public double ActiveOpacity { get; private set; } = 100.0;

    public event Action<SpotHealSettings, bool>? SettingsChanged;
    public event Action? ResetAllRequested;
    /// <summary>即将删除污点。窗口借此撤回画布上没松手的拖动，免得它的预览跟着保存。</summary>
    public event Action? SelectionChanging;
    public event Action<int>? SelectionChanged;
    public event Action? ActiveToolChanged;

    public SpotHealPanel()
    {
        Margin = new Thickness(0, 4, 0, 8);
        AutomationProperties.SetAutomationId(this, "spotHeal.panel");

        hdrBanner.SetResourceReference(Border.BackgroundProperty, "HoverBackground");
        hdrBanner.SetResourceReference(Border.BorderBrushProperty, "OutlineSubtle");
        hdrBanner.BorderThickness = new Thickness(1);
        hdrBanner.Child = hdrBannerText;
        Children.Add(hdrBanner);

        var header = new DockPanel { Margin = new Thickness(0, 0, 0, 6) };
        DockPanel.SetDock(resetAllButton, Dock.Right);
        resetAllButton.Click += (_, _) => ResetAllRequested?.Invoke();
        AutomationProperties.SetAutomationId(resetAllButton, "spotHeal.resetAll");
        header.Children.Add(resetAllButton);
        header.Children.Add(titleLabel);
        Children.Add(header);

        var modeRow = new WrapPanel { Margin = new Thickness(0, 0, 0, 4) };
        AutomationProperties.SetAutomationId(modeCombo, "spotHeal.mode");
        AutomationProperties.SetAutomationId(sourceModeCombo, "spotHeal.sourceMode");
        modeRow.Children.Add(modeCombo);
        modeRow.Children.Add(sourceModeCombo);
        Children.Add(modeRow);

        Children.Add(radiusRow);
        Children.Add(featherRow);
        Children.Add(opacityRow);
        Children.Add(emptyLabel);
        Children.Add(itemList);

        WireEvents();
        ApplyLocalization();
        Loc.Changed += ApplyLocalization;
    }

    public void StepRadius(bool increase)
    {
        var next = LocalMaskCanvasMath.StepRadius(ActiveRadius, increase, 0.0005, 0.25);
        ActiveRadius = next;
        if (CurrentItem != null && !isHdr)
            UpdateSelectedItem(i => i.With(radius: next), commit: true);
        else
            Refresh(settings, sourceIdentity, isHdr);
        ActiveToolChanged?.Invoke();
    }

    public void StepFeather(bool increase)
    {
        var next = LocalMaskCanvasMath.StepFeather(ActiveFeather, increase);
        ActiveFeather = next;
        if (CurrentItem != null && !isHdr)
            UpdateSelectedItem(i => i.With(feather: next), commit: true);
        else
            Refresh(settings, sourceIdentity, isHdr);
        ActiveToolChanged?.Invoke();
    }

    public void SelectItem(int index)
    {
        selectedIndex = settings.Items.Count == 0 ? -1 : Math.Clamp(index, 0, settings.Items.Count - 1);
        Refresh(settings, sourceIdentity, isHdr);
        SelectionChanged?.Invoke(selectedIndex);
    }

    public void Refresh(SpotHealSettings nextSettings, object? identity, bool hdrEditing)
    {
        refreshing = true;
        try
        {
            sourceIdentity = identity;
            isHdr = hdrEditing;
            settings = nextSettings.Copy();

            if (settings.Items.Count == 0) selectedIndex = -1;
            else selectedIndex = Math.Clamp(selectedIndex < 0 ? 0 : selectedIndex, 0, settings.Items.Count - 1);

            hdrBanner.Visibility = isHdr ? Visibility.Visible : Visibility.Collapsed;
            var enabled = !isHdr;
            modeCombo.IsEnabled = enabled;
            sourceModeCombo.IsEnabled = enabled;
            radiusRow.IsEnabled = enabled;
            featherRow.IsEnabled = enabled;
            opacityRow.IsEnabled = enabled;
            resetAllButton.IsEnabled = enabled && !settings.IsDefault;

            var item = CurrentItem;
            if (item != null)
            {
                ActiveMode = item.Mode;
                ActiveSourceMode = item.SourceMode;
                ActiveRadius = item.Radius;
                ActiveFeather = item.Feather;
                ActiveOpacity = item.Opacity;
            }

            modeCombo.SelectedIndex = (int)ActiveMode;
            sourceModeCombo.SelectedIndex = (int)ActiveSourceMode;

            var scope = (sourceIdentity, item?.Id);
            radiusRow.Refresh(Loc.Text("半径"), SpotRadiusRange, ActiveRadius, 0.02, "", enabled: enabled, inputScope: scope);
            featherRow.Refresh(Loc.Text("羽化"), PercentRange, ActiveFeather, 50.0, "%", enabled: enabled, inputScope: scope);
            opacityRow.Refresh(Loc.Text("不透明度"), PercentRange, ActiveOpacity, 100.0, "%", enabled: enabled, inputScope: scope);

            RebuildList();
        }
        finally
        {
            refreshing = false;
        }
    }

    private SpotHealItem? CurrentItem =>
        selectedIndex >= 0 && selectedIndex < settings.Items.Count ? settings.Items[selectedIndex] : null;

    private void WireEvents()
    {
        modeCombo.SelectionChanged += (_, _) =>
        {
            if (refreshing || modeCombo.SelectedIndex < 0) return;
            ActiveMode = (SpotHealMode)modeCombo.SelectedIndex;
            if (CurrentItem != null) UpdateSelectedItem(i => i.With(mode: ActiveMode), commit: true);
            ActiveToolChanged?.Invoke();
        };
        sourceModeCombo.SelectionChanged += (_, _) =>
        {
            if (refreshing || sourceModeCombo.SelectedIndex < 0) return;
            ActiveSourceMode = (SpotHealSourceMode)sourceModeCombo.SelectedIndex;
            if (CurrentItem != null)
            {
                var nextSource = ActiveSourceMode == SpotHealSourceMode.Manual
                    ? CurrentItem.Source ?? new SpotHealPoint(
                        Math.Clamp(CurrentItem.Target.X + 0.06, 0.0, 1.0),
                        Math.Clamp(CurrentItem.Target.Y, 0.0, 1.0))
                    : (SpotHealPoint?)null;
                UpdateSelectedItem(i => i.With(sourceMode: ActiveSourceMode, source: nextSource), commit: true);
            }
            ActiveToolChanged?.Invoke();
        };

        radiusRow.Changed += (val, interactive) =>
        {
            ActiveRadius = Math.Clamp(val, 0.0005, 0.25);
            if (CurrentItem != null) UpdateSelectedItem(i => i.With(radius: ActiveRadius), commit: !interactive);
            ActiveToolChanged?.Invoke();
        };
        featherRow.Changed += (val, interactive) =>
        {
            ActiveFeather = Math.Clamp(val, 0.0, 100.0);
            if (CurrentItem != null) UpdateSelectedItem(i => i.With(feather: ActiveFeather), commit: !interactive);
            ActiveToolChanged?.Invoke();
        };
        opacityRow.Changed += (val, interactive) =>
        {
            ActiveOpacity = Math.Clamp(val, 0.0, 100.0);
            if (CurrentItem != null) UpdateSelectedItem(i => i.With(opacity: ActiveOpacity), commit: !interactive);
            ActiveToolChanged?.Invoke();
        };
    }

    private void ApplyLocalization()
    {
        hdrBannerText.Text = Loc.Text("HDR 模式暂不支持局部蒙版与污点修复");
        titleLabel.Text = Loc.Text("污点修复");
        resetAllButton.Content = Loc.Text("重置全部");
        emptyLabel.Text = Loc.Text("暂无修复点");

        var wasRefreshing = refreshing;
        refreshing = true;
        modeCombo.Items.Clear();
        modeCombo.Items.Add(Loc.Text("修复"));
        modeCombo.Items.Add(Loc.Text("仿制"));
        modeCombo.SelectedIndex = (int)ActiveMode;

        sourceModeCombo.Items.Clear();
        sourceModeCombo.Items.Add(Loc.Text("自动"));
        sourceModeCombo.Items.Add(Loc.Text("手动"));
        sourceModeCombo.SelectedIndex = (int)ActiveSourceMode;
        refreshing = wasRefreshing;

        if (!refreshing) Refresh(settings, sourceIdentity, isHdr);
    }

    private void RebuildList()
    {
        itemList.Children.Clear();
        emptyLabel.Visibility = settings.Items.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        for (var i = 0; i < settings.Items.Count; i++)
        {
            var idx = i;
            var item = settings.Items[i];
            var selected = idx == selectedIndex;
            var card = new Border
            {
                Padding = new Thickness(6, 4, 6, 4),
                Margin = new Thickness(0, 0, 0, 3),
                CornerRadius = new CornerRadius(4),
                BorderThickness = new Thickness(1)
            };
            card.SetResourceReference(Border.BackgroundProperty, selected ? "SelectedBackground" : "CardSurface");
            card.SetResourceReference(Border.BorderBrushProperty, selected ? "FocusAccent" : "OutlineSubtle");

            var dock = new DockPanel();
            var del = new Button { Content = Loc.Text("删除"), Padding = new Thickness(4, 1, 4, 1), IsEnabled = !isHdr };
            del.Click += (_, _) => DeleteItem(idx);
            DockPanel.SetDock(del, Dock.Right);
            dock.Children.Add(del);

            var en = new CheckBox { IsChecked = item.Enabled, VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 6, 0), IsEnabled = !isHdr };
            en.Checked += (_, _) => { if (!refreshing) UpdateItemAt(idx, it => it.With(enabled: true), commit: true); };
            en.Unchecked += (_, _) => { if (!refreshing) UpdateItemAt(idx, it => it.With(enabled: false), commit: true); };
            DockPanel.SetDock(en, Dock.Left);
            dock.Children.Add(en);

            var modeText = Loc.Text(item.Mode == SpotHealMode.Heal ? "修复" : "仿制");
            var srcText = Loc.Text(item.SourceMode == SpotHealSourceMode.Auto ? "自动" : "手动");
            dock.Children.Add(new TextBlock
            {
                Text = $"{Loc.Format("污点 {0}", idx + 1)} · {modeText} · {srcText}",
                VerticalAlignment = VerticalAlignment.Center,
                FontWeight = selected ? FontWeights.SemiBold : FontWeights.Normal
            });
            card.Child = dock;
            card.MouseLeftButtonDown += (_, _) => SelectItem(idx);
            itemList.Children.Add(card);
        }
    }

    private void UpdateSelectedItem(Func<SpotHealItem, SpotHealItem> update, bool commit)
    {
        if (selectedIndex >= 0 && selectedIndex < settings.Items.Count)
            UpdateItemAt(selectedIndex, update, commit);
    }

    private void UpdateItemAt(int index, Func<SpotHealItem, SpotHealItem> update, bool commit)
    {
        if (isHdr || index < 0 || index >= settings.Items.Count) return;
        var items = settings.Items.ToList();
        var updated = update(items[index]);
        updated.Validate();
        items[index] = updated;
        settings = new SpotHealSettings(items);
        if (!refreshing) SettingsChanged?.Invoke(settings, commit);
        Refresh(settings, sourceIdentity, isHdr);
    }

    private void DeleteItem(int index)
    {
        if (isHdr || index < 0 || index >= settings.Items.Count) return;
        SelectionChanging?.Invoke();
        var items = settings.Items.ToList();
        items.RemoveAt(index);
        selectedIndex = items.Count == 0 ? -1 : Math.Clamp(index, 0, items.Count - 1);
        settings = new SpotHealSettings(items);
        if (!refreshing) SettingsChanged?.Invoke(settings, true);
        Refresh(settings, sourceIdentity, isHdr);
        SelectionChanged?.Invoke(selectedIndex);
    }
}
