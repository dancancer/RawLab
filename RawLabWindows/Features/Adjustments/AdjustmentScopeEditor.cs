using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

internal sealed class AdjustmentScopeEditor : Grid
{
    private readonly ComboBox scope = new() { MinWidth = 180, Margin = new Thickness(0, 4, 0, 12) };
    private readonly Dictionary<AdjustmentField, CheckBox> fields = [];
    internal IReadOnlyDictionary<AdjustmentField, CheckBox> Fields => fields;
    private readonly CheckBox? masksCheck;
    private readonly CheckBox? healCheck;
    private readonly CheckBox? captureSharpeningCheck;
    private readonly CheckBox? captureSharpeningQuickCheck;
    private readonly TextBlock? captureSharpeningValue;
    private bool syncingCaptureSharpening;
    internal CheckBox? MasksCheckBox => masksCheck;
    internal CheckBox? HealCheckBox => healCheck;
    internal CheckBox? CaptureSharpeningCheckBox => captureSharpeningCheck;
    internal CheckBox? CaptureSharpeningQuickCheckBox => captureSharpeningQuickCheck;
    private readonly bool hdr;
    private readonly bool? analogAvailable;
    private readonly Func<AdjustmentScope, AdjustmentPayload>? capture;
    private readonly Func<string, string, string?>? lookName;
    private readonly string prefix;
    private readonly StackPanel summary = new();
    private readonly Dictionary<AdjustmentField, TextBlock> values = [];
    private readonly Dictionary<string, (TextBlock Title, AdjustmentField[] Members)> groupTitles = [];
    private AdjustmentPayload? preview;
    internal event Action? SelectionChanged;
    internal bool IsCustom => scope.SelectedIndex == 3;
    internal bool HasSelection => capture != null ? preview != null :
        !IsCustom || fields.Values.Any(field => field.IsChecked == true) || masksCheck?.IsChecked == true || healCheck?.IsChecked == true || captureSharpeningCheck?.IsChecked == true;
    internal AdjustmentScope SelectedScope => scope.SelectedIndex switch {
        0 => hdr ? AdjustmentScope.Custom(AdjustmentFields.HDRCommon)
            : AdjustmentScope.Custom(AdjustmentFields.Common, includeCaptureSharpening: captureSharpeningCheck?.IsChecked == true),
        1 => AdjustmentScope.All with { IncludeCaptureSharpening = !hdr && captureSharpeningCheck?.IsChecked == true },
        2 => AdjustmentScope.Modified with { IncludeCaptureSharpening = !hdr && captureSharpeningCheck?.IsChecked == true },
        _ => AdjustmentScope.Custom(
            fields.Where(pair => pair.Value.IsChecked == true).Select(pair => pair.Key),
            includeMasks: masksCheck?.IsChecked == true,
            includeHeal: healCheck?.IsChecked == true,
            includeCaptureSharpening: !hdr && captureSharpeningCheck?.IsChecked == true)
    };

    internal AdjustmentScopeEditor(string prefix,bool hdr=false, Func<AdjustmentScope, AdjustmentPayload>? capture=null,
        Func<string, string, string?>? lookName=null,bool cameraRaw=false,bool? analogAvailable=null,
        bool supportsCaptureSharpening=false)
    {
        this.analogAvailable=analogAvailable; this.hdr=hdr; this.capture=capture; this.lookName=lookName; this.prefix=prefix;
        RowDefinitions.Add(new() { Height = GridLength.Auto }); RowDefinitions.Add(new() { Height = new(1, GridUnitType.Star) });
        var heading = new StackPanel(); Children.Add(heading);
        foreach (var key in new[] { "默认范围", "全部调整", "仅已修改", "自定义" }) scope.Items.Add(Loc.Text(key));
        AutomationProperties.SetAutomationId(scope, prefix + ".scope"); heading.Children.Add(scope);
        if (capture == null) heading.Children.Add(AdjustmentDialogLayout.Text(Loc.Text("默认不包含几何与镜头。自定义可逐项选择。")));
        if (!hdr && supportsCaptureSharpening)
        {
            captureSharpeningQuickCheck = new CheckBox { Content = AdjustmentDialogLayout.Text(Loc.Text("捕获锐化")), IsChecked = false, Margin = new Thickness(0, 0, 0, 8) };
            AutomationProperties.SetName(captureSharpeningQuickCheck, Loc.Text("捕获锐化"));
            AutomationProperties.SetAutomationId(captureSharpeningQuickCheck, prefix + ".capture_sharpening");
            captureSharpeningQuickCheck.Checked += (_, _) => SyncCaptureSharpeningCheck(true);
            captureSharpeningQuickCheck.Unchecked += (_, _) => SyncCaptureSharpeningCheck(false);
            heading.Children.Add(captureSharpeningQuickCheck);
        }
        var content = new StackPanel();
        var clear = AdjustmentDialogLayout.Button("清空选择", prefix + ".clear", () => {
            foreach (var check in fields.Values) check.IsChecked = false;
            if (masksCheck != null) masksCheck.IsChecked = false;
            if (healCheck != null) healCheck.IsChecked = false;
            if (captureSharpeningCheck != null) captureSharpeningCheck.IsChecked = false;
        });
        clear.HorizontalAlignment = HorizontalAlignment.Left; content.Children.Add(clear);
        var (allowed,defaults)=ScopeFields(hdr,cameraRaw,analogAvailable ?? AnalogBridge.IsAvailable);
        foreach (var group in allowed.OrderBy(field=>(int)field).GroupBy(field => field.Group())) {
            var title = AdjustmentDialogLayout.Text(AdjustmentTransferPresentation.Group(group.Key));
            title.FontWeight = FontWeights.SemiBold; title.Margin = new Thickness(0, 14, 0, 6); content.Children.Add(title);
            var members = group.ToArray();
            groupTitles[group.Key] = (title, members);
            var select = AdjustmentDialogLayout.Button("选择此组", "adjustment.group." + group.Key, () => {
                foreach (var field in members) fields[field].IsChecked = true;
                if (group.Key == "detail" && captureSharpeningCheck != null) captureSharpeningCheck.IsChecked = true;
            });
            select.HorizontalAlignment = HorizontalAlignment.Left; content.Children.Add(select);
            var grid = new System.Windows.Controls.Primitives.UniformGrid { Columns = 2 }; content.Children.Add(grid);
            if (group.Key == "detail" && !hdr && supportsCaptureSharpening)
            {
                var csLabel = new StackPanel();
                csLabel.Children.Add(AdjustmentDialogLayout.Text(Loc.Text("捕获锐化")));
                var csDetail = AdjustmentDialogLayout.Text(""); csDetail.Visibility = Visibility.Collapsed;
                AutomationProperties.SetAutomationId(csDetail, prefix + ".custom.value.capture_sharpening");
                csLabel.Children.Add(csDetail); captureSharpeningValue = csDetail;
                captureSharpeningCheck = new CheckBox { Content = csLabel, IsChecked = false, Margin = new Thickness(0, 4, 12, 4) };
                AutomationProperties.SetName(captureSharpeningCheck, Loc.Text("捕获锐化"));
                AutomationProperties.SetAutomationId(captureSharpeningCheck, "adjustment.field.capture_sharpening");
                captureSharpeningCheck.Checked += (_, _) => SyncCaptureSharpeningCheck(true);
                captureSharpeningCheck.Unchecked += (_, _) => SyncCaptureSharpeningCheck(false);
                grid.Children.Add(captureSharpeningCheck);
            }
            foreach (var field in group) {
                var label = new StackPanel();
                label.Children.Add(AdjustmentDialogLayout.Text(AdjustmentTransferPresentation.Title(field)));
                var detail = AdjustmentDialogLayout.Text(""); detail.Visibility = Visibility.Collapsed;
                AutomationProperties.SetAutomationId(detail, prefix + ".custom.value." + field.ID()); label.Children.Add(detail); values[field] = detail;
                var check = new CheckBox { Content = label,
                    IsChecked = defaults.Contains(field), Margin = new Thickness(0, 4, 12, 4) };
                AutomationProperties.SetName(check, AdjustmentTransferPresentation.Title(field));
                AutomationProperties.SetAutomationId(check, "adjustment.field." + field.ID());
                check.Checked += (_, _) => Changed(); check.Unchecked += (_, _) => Changed();
                fields[field] = check; grid.Children.Add(check);
            }
        }
        if (!hdr)
        {
            var localTitle = AdjustmentDialogLayout.Text(Loc.Text("局部编辑"));
            localTitle.FontWeight = FontWeights.SemiBold;
            localTitle.Margin = new Thickness(0, 14, 0, 6);
            content.Children.Add(localTitle);
            var localGrid = new System.Windows.Controls.Primitives.UniformGrid { Columns = 2 };
            content.Children.Add(localGrid);
            masksCheck = new CheckBox { Content = AdjustmentDialogLayout.Text(Loc.Text("局部蒙版")), IsChecked = false, Margin = new Thickness(0, 4, 12, 4) };
            AutomationProperties.SetName(masksCheck, Loc.Text("局部蒙版"));
            AutomationProperties.SetAutomationId(masksCheck, "adjustment.field.local_masks");
            masksCheck.Checked += (_, _) => Changed();
            masksCheck.Unchecked += (_, _) => Changed();
            localGrid.Children.Add(masksCheck);

            healCheck = new CheckBox { Content = AdjustmentDialogLayout.Text(Loc.Text("污点修复")), IsChecked = false, Margin = new Thickness(0, 4, 12, 4) };
            AutomationProperties.SetName(healCheck, Loc.Text("污点修复"));
            AutomationProperties.SetAutomationId(healCheck, "adjustment.field.spot_heal");
            healCheck.Checked += (_, _) => Changed();
            healCheck.Unchecked += (_, _) => Changed();
            localGrid.Children.Add(healCheck);
        }
        var body = new StackPanel(); body.Children.Add(summary); body.Children.Add(content);
        var scroll = new ScrollViewer { Content = body, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        SetRow(scroll, 1); Children.Add(scroll);
        scope.SelectionChanged += (_, _) => {
            content.Visibility = IsCustom ? Visibility.Visible : Visibility.Collapsed;
            if (captureSharpeningQuickCheck != null)
                captureSharpeningQuickCheck.Visibility = IsCustom ? Visibility.Collapsed : Visibility.Visible;
            Changed();
        };
        scope.SelectedIndex = 0;
    }

    private void SyncCaptureSharpeningCheck(bool value)
    {
        if (syncingCaptureSharpening) return;
        syncingCaptureSharpening = true;
        try
        {
            if (captureSharpeningCheck != null && captureSharpeningCheck.IsChecked != value)
                captureSharpeningCheck.IsChecked = value;
            if (captureSharpeningQuickCheck != null && captureSharpeningQuickCheck.IsChecked != value)
                captureSharpeningQuickCheck.IsChecked = value;
        }
        finally { syncingCaptureSharpening = false; }
        Changed();
    }

    internal static (IReadOnlySet<AdjustmentField> Allowed, IReadOnlySet<AdjustmentField> Defaults) ScopeFields(bool hdr, bool cameraRaw, bool analogAvailable) => (
        AdjustmentFields.Visible(hdr ? AdjustmentFields.HDRTransferFields(cameraRaw) : AdjustmentFields.All.ToHashSet(), analogAvailable),
        AdjustmentFields.Visible(hdr ? AdjustmentFields.HDRCommon : AdjustmentFields.Common, analogAvailable));

    private void Changed()
    {
        summary.Children.Clear(); preview = null;
        if (capture != null) {
            try {
                preview = capture(SelectedScope);
                summary.Children.Add(AdjustmentSummaryView.Build(preview, lookName, prefix + ".summary", !IsCustom));
            } catch (Exception error) {
                var empty = error is AdjustmentTransferException { Failure: AdjustmentFailure.EmptyScope };
                var isModified = SelectedScope.Kind == "modified";
                var message = AdjustmentDialogLayout.Text(empty ? Loc.Text(isModified ? "尚无已修改的调整。" : "未选择任何调整。")
                    : AdjustmentTransferPresentation.Error(error));
                AutomationProperties.SetAutomationId(message, prefix + ".summary." + (empty ? "empty" : "error"));
                summary.Children.Add(message);
            }
        }
        var model = preview == null ? null : new AdjustmentSummary(preview, analogAvailable: analogAvailable);
        foreach (var pair in values) {
            var selected = preview?.Fields.Contains(pair.Key) == true;
            pair.Value.Text = selected ? model!.ValueText(pair.Key, lookName) : "";
            pair.Value.Visibility = selected ? Visibility.Visible : Visibility.Collapsed;
        }
        if (captureSharpeningValue != null)
        {
            var selected = preview?.CaptureSharpening != null;
            captureSharpeningValue.Text = selected ? model!.CaptureSharpeningText ?? "" : "";
            captureSharpeningValue.Visibility = selected ? Visibility.Visible : Visibility.Collapsed;
        }
        foreach (var pair in groupTitles)
        {
            var extraTotal = pair.Key == "detail" && captureSharpeningCheck != null ? 1 : 0;
            var extraSelected = extraTotal == 1 && captureSharpeningCheck?.IsChecked == true ? 1 : 0;
            pair.Value.Title.Text = AdjustmentTransferPresentation.Group(pair.Key) + " · " +
                (pair.Value.Members.Count(field => fields.TryGetValue(field, out var check) && check.IsChecked == true) + extraSelected) + "/" +
                (pair.Value.Members.Length + extraTotal);
        }
        SelectionChanged?.Invoke();
    }
}
