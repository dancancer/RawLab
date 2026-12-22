using System.IO;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Documents;
using Microsoft.Win32;

namespace RawLab.Windows;

internal static class AdjustmentPresetPresentation
{
    internal static string Error(Exception error) => error is AdjustmentPresetException preset ? Loc.Text(preset.Reason switch {
        PresetFailure.EmptyName => "请输入预设名称。", PresetFailure.DuplicateName => "同名预设已存在，请使用其他名称。",
        PresetFailure.Changed => "预设已变化，请重新载入列表后重试。",
        PresetFailure.CorruptLibrary => "预设库无法读取，原文件保持不变。请从备份恢复后重试。",
        PresetFailure.UnsupportedVersion => "此预设库来自更新版本，请更新应用后重试。",
        _ => "无法创建新的预设标识，请重试。"
    }) : error is AdjustmentTransferException or PhotoChangedException or AdjustmentOperationExpiredException or AdjustmentHistoryOrderException ? AdjustmentTransferPresentation.Error(error)
        : Loc.Format("预设操作未完成：{0}", error.Message);

    internal static Button Button(string key, string id, Action action)
    {
        var button = AdjustmentDialogLayout.Button(key, id, action);
        button.Content = new TextBlock { Text = Loc.Text(key), TextWrapping = TextWrapping.Wrap, TextAlignment = TextAlignment.Center };
        AutomationProperties.SetName(button, Loc.Text(key)); button.MaxWidth = 540; return button;
    }
}

internal sealed class AdjustmentPresetNameDialog : Window
{
    private readonly TextBox name = new() { Margin = new Thickness(0, 4, 0, 12) };
    internal AdjustmentPresetNameDialog(Window owner, string title, string initialName, bool includeScope,
        Func<string, AdjustmentScope, string?> save,bool hdr=false, Func<AdjustmentScope, AdjustmentPayload>? preview=null,
        Func<string, string, string?>? lookName=null,bool cameraRaw=false,bool supportsCaptureSharpening=false)
    {
        var root = AdjustmentDialogLayout.Configure(this, owner, title, "preset.name-dialog");
        var heading = new StackPanel(); root.Children.Add(heading);
        heading.Children.Add(AdjustmentDialogLayout.Text(Loc.Text("预设名称")));
        name.Text = initialName; AutomationProperties.SetAutomationId(name, "preset.name");
        AutomationProperties.SetName(name, Loc.Text("预设名称")); heading.Children.Add(name);
        var scope = new AdjustmentScopeEditor("preset.save",hdr,preview,lookName,cameraRaw,supportsCaptureSharpening:supportsCaptureSharpening); Grid.SetRow(scope, 1); root.Children.Add(scope);
        scope.Visibility = includeScope ? Visibility.Visible : Visibility.Collapsed;
        var footer = new StackPanel { Margin = new Thickness(0, 12, 0, 0) }; Grid.SetRow(footer, 2); root.Children.Add(footer);
        var error = AdjustmentDialogLayout.Text(""); error.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
        AutomationProperties.SetAutomationId(error, "preset.error"); footer.Children.Add(error);
        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right }; footer.Children.Add(actions);
        var cancel = AdjustmentPresetPresentation.Button("取消", "preset.cancel", Close); cancel.IsCancel = true; actions.Children.Add(cancel);
        var confirm = AdjustmentPresetPresentation.Button(includeScope ? "保存预设" : "重命名", "preset.save.confirm", () => {
            try { error.Text = save(name.Text, scope.SelectedScope) ?? ""; }
            catch (Exception failure) { error.Text = AdjustmentPresetPresentation.Error(failure); }
            if (error.Text.Length == 0) DialogResult = true;
        });
        confirm.IsDefault = true; confirm.SetResourceReference(StyleProperty, "AccentButton"); actions.Children.Add(confirm);
        void Update() {
            confirm.IsEnabled = AdjustmentPreset.NormalizeName(name.Text).Length > 0 && (!includeScope || scope.HasSelection);
            Height = includeScope ? scope.IsCustom ? 720 : preview != null ? 600 : 420 : 300;
        }
        name.TextChanged += (_, _) => Update(); scope.SelectionChanged += Update; Update();
        Loaded += (_, _) => { name.Focus(); name.SelectAll(); };
    }
}

internal enum PresetConfirmationChoice { Cancel, Confirm, SaveAs }
internal sealed class AdjustmentPresetConfirmationDialog : Window
{
    internal PresetConfirmationChoice Choice { get; private set; }
    internal AdjustmentPresetConfirmationDialog(Window owner, string name, bool overwrite)
    {
        var root = AdjustmentDialogLayout.Configure(this, owner, overwrite ? "覆盖预设？" : "删除预设？", "preset.confirmation");
        Height = 300; MinHeight = 240;
        var text = AdjustmentDialogLayout.Text(name); text.FontWeight = FontWeights.SemiBold; root.Children.Add(text);
        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right }; Grid.SetRow(actions, 2); root.Children.Add(actions);
        var cancel = AdjustmentPresetPresentation.Button("取消", "preset.confirm.cancel", Close); cancel.IsCancel = true; actions.Children.Add(cancel);
        if (overwrite) actions.Children.Add(AdjustmentPresetPresentation.Button("另存", "preset.confirm.save-as", () => { Choice = PresetConfirmationChoice.SaveAs; DialogResult = false; }));
        var confirm = AdjustmentPresetPresentation.Button(overwrite ? "覆盖" : "删除", "preset.confirm.commit", () => { Choice = PresetConfirmationChoice.Confirm; DialogResult = true; });
        confirm.IsDefault = true;
        if (overwrite) confirm.SetResourceReference(StyleProperty, "AccentButton");
        actions.Children.Add(confirm);
    }
    internal AdjustmentPresetConfirmationDialog(Window owner, AdjustmentPreset preset, bool overwrite)
        : this(owner, preset.Name, overwrite) { }
}

internal sealed class AdjustmentPresetLibraryDialog : Window
{
    internal bool SaveRequested { get; private set; }
    internal AdjustmentPreset? ApplyRequested { get; private set; }
    internal AdjustmentPreset? ApplyMultipleRequested { get; private set; }
    private readonly AdjustmentPresetStore store;
    private readonly StackPanel rows = new();
    private readonly TextBlock error = AdjustmentDialogLayout.Text("");
    private readonly Button create;
    private readonly Button importXmp;
    private readonly bool canUsePhoto;
    private readonly bool canSavePhoto;
    private readonly Func<string, string, string?>? lookName;

    internal Button CreateButtonForTests => create;
    internal Button ImportXmpButtonForTests => importXmp;

    internal AdjustmentPresetLibraryDialog(Window owner, AdjustmentPresetStore store, bool canUsePhoto, Func<string, string, string?>? lookName=null, bool? canSavePhoto=null)
    {
        this.store = store; this.canUsePhoto = canUsePhoto; this.canSavePhoto = canSavePhoto ?? canUsePhoto; this.lookName = lookName;
        var root = AdjustmentDialogLayout.Configure(this, owner, "我的预设", "preset.library");
        var heading = new StackPanel(); root.Children.Add(heading);
        var topActions = new WrapPanel { Margin = new Thickness(0, 0, 0, 12) };
        create = AdjustmentPresetPresentation.Button("保存当前调整为预设…", "preset.create", () => { SaveRequested = true; DialogResult = true; });
        create.Margin = new Thickness(0, 0, 8, 4); topActions.Children.Add(create);
        importXmp = AdjustmentPresetPresentation.Button("导入 XMP 预设…", "preset.importXmp", ImportXmpPreset);
        importXmp.Margin = new Thickness(0, 0, 0, 4); topActions.Children.Add(importXmp);
        heading.Children.Add(topActions);
        error.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground"); AutomationProperties.SetAutomationId(error, "preset.error"); heading.Children.Add(error);
        var scroll = new ScrollViewer { Content = rows, VerticalScrollBarVisibility = ScrollBarVisibility.Auto }; Grid.SetRow(scroll, 1); root.Children.Add(scroll);
        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 12, 0, 0) };
        actions.Children.Add(AdjustmentPresetPresentation.Button("重新载入", "preset.reload", Reload));
        var close = AdjustmentPresetPresentation.Button("关闭", "preset.close", Close); close.IsCancel = true; actions.Children.Add(close);
        Grid.SetRow(actions, 2); root.Children.Add(actions); Reload();
    }
    internal void ReloadFromExternalChange() => Reload();

    private void ImportXmpPreset()
    {
        var picker = new OpenFileDialog
        {
            Title = Loc.Text("导入 XMP 预设"),
            Filter = "Adobe XMP (*.xmp)|*.xmp" + Loc.Text("|所有文件|*.*"),
            Multiselect = false,
        };
        if (picker.ShowDialog(this) != true) return;
        try
        {
            var inspection = XmpImporter.InspectFile(picker.FileName);
            if (inspection.Report.PresetPayload != null)
            {
                error.Text = "";
                var draft = new XmpPresetImportDraft(picker.FileName, inspection);
                var dialog = new XmpPresetImportDialog(this, draft, store, lookName);
                if (dialog.ShowDialog() == true)
                    Reload();
            }
            else if (inspection.Report.Kind == XmpImportKind.EnhancedProfile)
            {
                error.Text = Loc.Text("此 XMP 文件为 Enhanced Profile（含 LUT 查找表），请通过「外观 → 导入外观」导入。");
            }
            else
            {
                error.Text = Loc.Text("此 XMP 文件没有可导入的调整参数。");
            }
        }
        catch (Exception failure)
        {
            error.Text = failure.Message;
        }
    }

    private void Reload()
    {
        rows.Children.Clear(); error.Text = "";
        try {
            var items = PresetLibraryDataSource.Load(store); create.IsEnabled = canSavePhoto; importXmp.IsEnabled = true;
            if (items.Count == 0) {
                rows.Children.Add(AdjustmentDialogLayout.Text(Loc.Text("尚无用户预设")));
                rows.Children.Add(AdjustmentDialogLayout.Text(Loc.Text("保存所选调整，之后可应用到其他照片。")));
            }
            var corruptIndex = 0;
            var corruptRowIDs = new HashSet<string>(StringComparer.Ordinal);
            foreach (var item in items) {
                if (!item.IsCorrupt && item.Preset is { } preset) {
                    var row = new StackPanel { Margin = new Thickness(0, 8, 0, 14) }; rows.Children.Add(row);
                    var title = AdjustmentDialogLayout.Text(preset.Name); title.FontWeight = FontWeights.SemiBold; row.Children.Add(title);
                    AutomationProperties.SetAutomationId(row, "preset.row." + preset.ID);
                    var detail = new Expander { Header = AdjustmentDialogLayout.Text(Loc.Format("已选 {0} 项", new AdjustmentSummary(preset.Payload).Count)),
                        Content = AdjustmentSummaryView.Build(preset.Payload, lookName, "preset.summary." + preset.ID) };
                    AutomationProperties.SetAutomationId(detail, "preset.summary." + preset.ID); row.Children.Add(detail);
                    var actions = new WrapPanel(); row.Children.Add(actions);
                    var apply = AdjustmentPresetPresentation.Button("应用预设", "preset.apply." + preset.ID, () => { ApplyRequested = preset; DialogResult = true; });
                    apply.IsEnabled = canUsePhoto; actions.Children.Add(apply);
                    var multiple = AdjustmentPresetPresentation.Button("应用到多张照片", "preset.multiple." + preset.ID, () => { ApplyMultipleRequested = preset; DialogResult = true; });
                    multiple.IsEnabled = canUsePhoto; actions.Children.Add(multiple);
                    actions.Children.Add(AdjustmentPresetPresentation.Button("重命名", "preset.rename." + preset.ID, () => {
                        new AdjustmentPresetNameDialog(this, "重命名预设", preset.Name, false, (name, _) => { store.Rename(preset, name); return null; }).ShowDialog();
                        Reload();
                    }));
                    actions.Children.Add(AdjustmentPresetPresentation.Button("删除", "preset.delete." + preset.ID, () => {
                        if (new AdjustmentPresetConfirmationDialog(this, preset, false).ShowDialog() != true) return;
                        try { store.Delete(preset); Reload(); } catch (Exception failure) { error.Text = AdjustmentPresetPresentation.Error(failure); }
                    }));
                    rows.Children.Add(new Separator());
                } else if (item.IsCorrupt && item.Unreadable is { } bad) {
                    corruptIndex++;
                    var rowId = bad.ID is { } badID && AdjustmentPreset.CanonicalID(badID) && corruptRowIDs.Add(badID) ? badID : "unreadable." + corruptIndex;
                    var row = new StackPanel { Margin = new Thickness(0, 8, 0, 14), Opacity = 0.65 }; rows.Children.Add(row);
                    var title = AdjustmentDialogLayout.Text(item.DisplayName);
                    title.FontWeight = FontWeights.SemiBold;
                    title.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
                    row.Children.Add(title);
                    AutomationProperties.SetAutomationId(row, "preset.row." + rowId);
                    var warning = AdjustmentDialogLayout.Text(Loc.Text("此预设无法读取，可能已损坏或来自不兼容版本。"));
                    warning.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
                    warning.Margin = new Thickness(0, 2, 0, 4);
                    row.Children.Add(warning);
                    var actions = new WrapPanel(); row.Children.Add(actions);
                    actions.Children.Add(AdjustmentPresetPresentation.Button("删除", "preset.delete." + rowId, () => {
                        if (new AdjustmentPresetConfirmationDialog(this, item.DisplayName, false).ShowDialog() != true) return;
                        try { store.Delete(bad); Reload(); } catch (Exception failure) { error.Text = AdjustmentPresetPresentation.Error(failure); }
                    }));
                    rows.Children.Add(new Separator());
                }
            }
        } catch (Exception failure) { create.IsEnabled = false; importXmp.IsEnabled = false; error.Text = AdjustmentPresetPresentation.Error(failure); }
    }
}

internal sealed class XmpPresetImportDialog : Window
{
    private readonly XmpPresetImportDraft draft;
    private readonly AdjustmentPresetStore store;
    private readonly TextBox nameBox = new() { Margin = new Thickness(0, 4, 0, 6) };
    private readonly TextBlock errorText = AdjustmentDialogLayout.Text("");
    private readonly Button confirm;

    internal AdjustmentPreset? ImportedPreset { get; private set; }
    internal TextBox NameBoxForTests => nameBox;
    internal Button ConfirmButtonForTests => confirm;

    internal XmpPresetImportDialog(
        Window owner,
        XmpPresetImportDraft draft,
        AdjustmentPresetStore store,
        Func<string, string, string?>? lookName = null)
    {
        this.draft = draft;
        this.store = store;
        var report = draft.Inspection.Report;

        var root = AdjustmentDialogLayout.Configure(this, owner, "导入 XMP 预设", "xmp.preset.import");
        Width = 620; Height = 700; MinWidth = 500; MinHeight = 460;

        root.Children.Add(BuildHeading(draft, report));
        var scroll = new ScrollViewer { Content = BuildBody(report, lookName), VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        Grid.SetRow(scroll, 1);
        root.Children.Add(scroll);

        var footer = new StackPanel { Margin = new Thickness(0, 12, 0, 0) };
        Grid.SetRow(footer, 2);
        root.Children.Add(footer);

        errorText.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
        AutomationProperties.SetAutomationId(errorText, "xmpPreset.message");
        footer.Children.Add(errorText);

        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right };
        footer.Children.Add(actions);
        var cancel = AdjustmentPresetPresentation.Button("取消", "xmpPreset.cancel", Close);
        cancel.IsCancel = true;
        actions.Children.Add(cancel);
        confirm = AdjustmentPresetPresentation.Button("导入预设", "xmpPreset.confirm", ConfirmImport);
        confirm.IsDefault = true;
        confirm.SetResourceReference(StyleProperty, "AccentButton");
        actions.Children.Add(confirm);

        void UpdateState()
        {
            confirm.IsEnabled = AdjustmentPreset.NormalizeName(nameBox.Text).Length > 0 && report.PresetPayload != null;
        }
        nameBox.TextChanged += (_, _) => UpdateState();
        UpdateState();
        Loaded += (_, _) => { nameBox.Focus(); nameBox.SelectAll(); };
    }

    private StackPanel BuildHeading(XmpPresetImportDraft draft, XmpImportReport report)
    {
        var heading = new StackPanel();
        heading.Children.Add(AdjustmentDialogLayout.Text(Loc.Text("预设名称")));
        nameBox.Text = draft.Inspection.DisplayName;
        AutomationProperties.SetAutomationId(nameBox, "xmpPreset.name");
        AutomationProperties.SetName(nameBox, Loc.Text("预设名称"));
        heading.Children.Add(nameBox);

        var sourceLine = Path.GetFileName(draft.SourcePath);
        if (!string.IsNullOrWhiteSpace(report.Copyright))
            sourceLine += " · " + report.Copyright;
        var sourceLabel = AdjustmentDialogLayout.Text(sourceLine);
        sourceLabel.Opacity = 0.75;
        heading.Children.Add(sourceLabel);

        var noticeBox = new Border
        {
            CornerRadius = new CornerRadius(6),
            Padding = new Thickness(10),
            Margin = new Thickness(0, 0, 0, 10),
            BorderThickness = new Thickness(1),
        };
        noticeBox.SetResourceReference(Border.BorderBrushProperty, "Muted");
        noticeBox.Child = new TextBlock
        {
            Text = Loc.Text("导入后将保存至 RawLab 预设库，与原 XMP 文件完全脱离；不会向原文件或照片目录写入任何 sidecar 文件。"),
            TextWrapping = TextWrapping.Wrap,
            Opacity = 0.85,
        };
        AutomationProperties.SetAutomationId(noticeBox, "xmpPreset.detachedNotice");
        heading.Children.Add(noticeBox);

        var warnings = report.LocalizedWarnings;
        if (warnings.Count > 0)
        {
            var warningPanel = new StackPanel();
            foreach (var warning in warnings)
            {
                warningPanel.Children.Add(new TextBlock
                {
                    Text = warning,
                    TextWrapping = TextWrapping.Wrap,
                    Margin = new Thickness(0, 1, 0, 1),
                });
            }
            var warningBox = new Border
            {
                CornerRadius = new CornerRadius(6),
                Padding = new Thickness(10),
                Margin = new Thickness(0, 0, 0, 10),
                BorderThickness = new Thickness(1),
                Child = warningPanel,
            };
            warningBox.SetResourceReference(Border.BorderBrushProperty, "Accent");
            AutomationProperties.SetAutomationId(warningBox, "xmpPreset.warnings");
            heading.Children.Add(warningBox);
        }
        return heading;
    }

    private static StackPanel BuildBody(XmpImportReport report, Func<string, string, string?>? lookName)
    {
        var body = new StackPanel();
        var payload = report.PresetPayload;
        var summary = payload != null ? new AdjustmentSummary(payload) : null;
        var mappedFields = summary?.Groups.SelectMany(group => group.Fields).ToArray() ?? [];

        var mappedRows = new StackPanel { Margin = new Thickness(12, 4, 0, 8) };
        if (mappedFields.Length == 0 || summary == null)
        {
            var emptyMapped = AdjustmentDialogLayout.Text(Loc.Text("没有可映射的调整参数。"));
            emptyMapped.Opacity = 0.75;
            mappedRows.Children.Add(emptyMapped);
        }
        else
        {
            foreach (var field in mappedFields)
            {
                var row = new Grid { Margin = new Thickness(0, 3, 0, 3) };
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
                var titleBlock = new TextBlock
                {
                    Text = AdjustmentTransferPresentation.Title(field),
                    FontWeight = FontWeights.SemiBold,
                    TextWrapping = TextWrapping.Wrap,
                };
                var valueBlock = new TextBlock
                {
                    Text = summary.ValueText(field, lookName),
                    Opacity = 0.8,
                    Margin = new Thickness(12, 0, 0, 0),
                    HorizontalAlignment = HorizontalAlignment.Right,
                };
                Grid.SetColumn(valueBlock, 1);
                row.Children.Add(titleBlock);
                row.Children.Add(valueBlock);
                mappedRows.Children.Add(row);
            }
        }
        var mappedExpander = new Expander
        {
            Header = AdjustmentDialogLayout.Text(Loc.Format("已近似映射项（{0} 项）", mappedFields.Length)),
            Content = mappedRows,
            IsExpanded = true,
            Margin = new Thickness(0, 4, 0, 6),
        };
        AutomationProperties.SetAutomationId(mappedExpander, "xmpPreset.mapped");
        body.Children.Add(mappedExpander);
        body.Children.Add(new Separator { Margin = new Thickness(0, 4, 0, 4) });

        var skippedRows = new StackPanel { Margin = new Thickness(12, 4, 0, 8) };
        if (report.SkippedItems.Count == 0)
        {
            var emptySkipped = AdjustmentDialogLayout.Text(Loc.Text("没有被忽略或不支持的项。"));
            emptySkipped.Opacity = 0.75;
            skippedRows.Children.Add(emptySkipped);
        }
        else
        {
            foreach (var item in report.SkippedItems)
            {
                var itemPanel = new StackPanel { Margin = new Thickness(0, 3, 0, 5) };
                itemPanel.Children.Add(new TextBlock
                {
                    Text = item.Key,
                    FontWeight = FontWeights.SemiBold,
                    TextWrapping = TextWrapping.Wrap,
                });
                itemPanel.Children.Add(new TextBlock
                {
                    Text = item.LocalizedReason,
                    Opacity = 0.8,
                    TextWrapping = TextWrapping.Wrap,
                });
                skippedRows.Children.Add(itemPanel);
            }
        }
        var skippedExpander = new Expander
        {
            Header = AdjustmentDialogLayout.Text(Loc.Format("已忽略 / 不支持项（{0} 项）", report.SkippedItems.Count)),
            Content = skippedRows,
            IsExpanded = true,
            Margin = new Thickness(0, 4, 0, 6),
        };
        AutomationProperties.SetAutomationId(skippedExpander, "xmpPreset.skipped");
        body.Children.Add(skippedExpander);
        return body;
    }

    private void ConfirmImport()
    {
        if (draft.Inspection.Report.PresetPayload is not { } payload)
        {
            errorText.Text = Loc.Text("此 XMP 文件没有可导入的调整参数。");
            return;
        }
        try
        {
            ImportedPreset = store.Create(nameBox.Text, payload);
            DialogResult = true;
        }
        catch (AdjustmentPresetException duplicate) when (duplicate.Reason == PresetFailure.DuplicateName && duplicate.Existing != null)
        {
            var confirmation = new AdjustmentPresetConfirmationDialog(this, duplicate.Existing, true);
            confirmation.ShowDialog();
            if (confirmation.Choice == PresetConfirmationChoice.Confirm)
            {
                try
                {
                    ImportedPreset = store.Overwrite(duplicate.Existing, payload);
                    DialogResult = true;
                }
                catch (Exception failure)
                {
                    errorText.Text = AdjustmentPresetPresentation.Error(failure);
                }
                return;
            }
            if (confirmation.Choice == PresetConfirmationChoice.SaveAs)
            {
                errorText.Text = Loc.Text("请输入不同的预设名称。");
                nameBox.Focus();
                nameBox.SelectAll();
            }
            else
            {
                errorText.Text = Loc.Text("同名预设已存在，请使用其他名称。");
            }
        }
        catch (Exception failure)
        {
            errorText.Text = AdjustmentPresetPresentation.Error(failure);
        }
    }
}

internal sealed class XmpEnhancedProfileDialog : Window
{
    internal XmpEnhancedProfileDialog(Window owner, string sourcePath, XmpEnhancedProfileConversion conversion)
    {
        var report = conversion.Report;
        var root = AdjustmentDialogLayout.Configure(this, owner, "导入 Enhanced Profile 外观", "xmp.look.enhanced");
        Width = 560; Height = 520; MinWidth = 480; MinHeight = 360;

        var headerGrid = new Grid { Margin = new Thickness(0, 0, 0, 12) };
        headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        headerGrid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        root.Children.Add(headerGrid);

        var titleStack = new StackPanel();
        var profileTitle = new TextBlock
        {
            Text = conversion.DisplayName,
            FontWeight = FontWeights.SemiBold,
            FontSize = 16,
            TextWrapping = TextWrapping.Wrap,
            Margin = new Thickness(0, 0, 0, 4),
        };
        AutomationProperties.SetAutomationId(profileTitle, "xmpLook.profileName");
        titleStack.Children.Add(profileTitle);

        var fileLabel = AdjustmentDialogLayout.Text(Path.GetFileName(sourcePath));
        fileLabel.Opacity = 0.75;
        fileLabel.Margin = new Thickness(0, 0, 0, 2);
        titleStack.Children.Add(fileLabel);

        if (!string.IsNullOrWhiteSpace(report.Copyright))
        {
            var copyrightLabel = AdjustmentDialogLayout.Text(report.Copyright);
            copyrightLabel.Opacity = 0.75;
            copyrightLabel.Margin = new Thickness(0, 0, 0, 2);
            titleStack.Children.Add(copyrightLabel);
        }
        headerGrid.Children.Add(titleStack);

        var badgeText = new TextBlock
        {
            Text = Loc.Text("近似基础 · 未验证"),
            FontWeight = FontWeights.SemiBold,
        };
        badgeText.SetResourceReference(TextBlock.ForegroundProperty, "Accent");
        var badge = new Border
        {
            CornerRadius = new CornerRadius(6),
            Padding = new Thickness(10, 5, 10, 5),
            BorderThickness = new Thickness(1),
            VerticalAlignment = VerticalAlignment.Top,
            Margin = new Thickness(12, 0, 0, 0),
            Child = badgeText,
        };
        badge.SetResourceReference(Border.BorderBrushProperty, "Accent");
        AutomationProperties.SetAutomationId(badge, "xmpLook.approximateBadge");
        Grid.SetColumn(badge, 1);
        headerGrid.Children.Add(badge);

        var body = new StackPanel();
        var scroll = new ScrollViewer { Content = body, VerticalScrollBarVisibility = ScrollBarVisibility.Auto };
        Grid.SetRow(scroll, 1);
        root.Children.Add(scroll);

        var infoStack = new StackPanel();
        infoStack.Children.Add(AdjustmentDialogLayout.Text(Loc.Text("Adobe Enhanced Profile 将转换为基于 RawLab 中性显影（sRGB）的 LUT 外观，视觉效果可能与 Camera Raw / Lightroom 存在差异。")));
        var detachText = new TextBlock
        {
            Text = Loc.Text("导入后将保存至 RawLab 外观库，与原 XMP 文件完全脱离；不会向原文件或照片目录写入任何 sidecar 文件。"),
            TextWrapping = TextWrapping.Wrap,
            Opacity = 0.8,
        };
        infoStack.Children.Add(detachText);
        var infoBox = new Border
        {
            CornerRadius = new CornerRadius(6),
            Padding = new Thickness(12),
            Margin = new Thickness(0, 0, 0, 10),
            BorderThickness = new Thickness(1),
            Child = infoStack,
        };
        infoBox.SetResourceReference(Border.BorderBrushProperty, "Muted");
        body.Children.Add(infoBox);

        var warnings = report.LocalizedWarnings;
        if (warnings.Count > 0)
        {
            var warningStack = new StackPanel();
            foreach (var warning in warnings)
            {
                warningStack.Children.Add(new TextBlock
                {
                    Text = warning,
                    TextWrapping = TextWrapping.Wrap,
                    Margin = new Thickness(0, 2, 0, 2),
                });
            }
            var warningBox = new Border
            {
                CornerRadius = new CornerRadius(6),
                Padding = new Thickness(10),
                Margin = new Thickness(0, 0, 0, 10),
                BorderThickness = new Thickness(1),
                Child = warningStack,
            };
            warningBox.SetResourceReference(Border.BorderBrushProperty, "Accent");
            body.Children.Add(warningBox);
        }

        if (report.SkippedItems.Count > 0)
        {
            var skippedRows = new StackPanel { Margin = new Thickness(12, 4, 0, 8) };
            foreach (var item in report.SkippedItems)
            {
                var itemPanel = new StackPanel { Margin = new Thickness(0, 2, 0, 4) };
                itemPanel.Children.Add(new TextBlock
                {
                    Text = item.Key,
                    FontWeight = FontWeights.SemiBold,
                    TextWrapping = TextWrapping.Wrap,
                });
                itemPanel.Children.Add(new TextBlock
                {
                    Text = item.LocalizedReason,
                    Opacity = 0.8,
                    TextWrapping = TextWrapping.Wrap,
                });
                skippedRows.Children.Add(itemPanel);
            }
            var skippedExpander = new Expander
            {
                Header = AdjustmentDialogLayout.Text(Loc.Format("已忽略 / 不支持项（{0} 项）", report.SkippedItems.Count)),
                Content = skippedRows,
                IsExpanded = true,
                Margin = new Thickness(0, 4, 0, 6),
            };
            body.Children.Add(skippedExpander);
        }

        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 16, 0, 0) };
        Grid.SetRow(actions, 2);
        root.Children.Add(actions);

        var cancel = AdjustmentPresetPresentation.Button("取消", "xmpLook.cancel", Close);
        cancel.IsCancel = true;
        actions.Children.Add(cancel);

        var confirm = AdjustmentPresetPresentation.Button("导入外观", "xmpLook.confirm", () => DialogResult = true);
        confirm.IsDefault = true;
        confirm.SetResourceReference(StyleProperty, "AccentButton");
        actions.Children.Add(confirm);
    }
}

internal sealed class XmpParametricRoutingDialog : Window
{
    internal XmpParametricRoutingDialog(Window owner, string sourcePath, XmpInspectionResult inspection)
    {
        var root = AdjustmentDialogLayout.Configure(this, owner, "参数预设 XMP 文件", "xmp.look.parametric-routing");
        Width = 500; Height = 280; MinWidth = 440; MinHeight = 240;

        var heading = AdjustmentDialogLayout.Text(Loc.Text("此 XMP 文件为参数预设，不含 LUT 查找表"));
        heading.FontWeight = FontWeights.SemiBold;
        heading.FontSize = 15;
        root.Children.Add(heading);

        var bodyText = AdjustmentDialogLayout.Text(Loc.Format(
            "“{0}”包含 {1} 项可映射的调色参数（crs:*），但不含 RGBTable 或 LookTable。你可以将其导入「我的预设」，导入后与原文件完全脱离。",
            Path.GetFileName(sourcePath),
            inspection.Report.MappedFields.Count));
        bodyText.Opacity = 0.85;
        Grid.SetRow(bodyText, 1);
        root.Children.Add(bodyText);

        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 16, 0, 0) };
        Grid.SetRow(actions, 2);
        root.Children.Add(actions);

        var cancel = AdjustmentPresetPresentation.Button("取消", "xmpLookRouting.cancel", Close);
        cancel.IsCancel = true;
        actions.Children.Add(cancel);

        var route = AdjustmentPresetPresentation.Button("导入到我的预设…", "xmpLookRouting.importPreset", () => DialogResult = true);
        route.IsDefault = true;
        route.SetResourceReference(StyleProperty, "AccentButton");
        actions.Children.Add(route);
    }
}
