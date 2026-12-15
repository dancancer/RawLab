using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;

namespace RawLab.Windows;

internal sealed class SnapshotDialog : Window
{
    private readonly Func<IReadOnlyList<EditSnapshotEntry>> getSnapshots;
    private readonly Func<IReadOnlyList<QuarantinedSnapshot>> getQuarantined;
    private readonly Func<string?> getLoadError;
    private readonly Func<string?> getActionError;
    private readonly Func<EditSnapshotRendition> getRendition;
    private readonly Func<bool> getCanCreate;
    private readonly Func<bool> getCanApply;
    private readonly Func<bool> getCanCompare;
    private readonly Action reloadAction;
    private readonly Func<string, EditSnapshotEntry?> createAction;
    private readonly Func<EditSnapshotEntry, string, EditSnapshotEntry?> renameAction;
    private readonly Func<EditSnapshotEntry, bool> deleteAction;
    private readonly Func<QuarantinedSnapshot, bool> deleteQuarantinedAction;
    private readonly Func<EditSnapshotEntry, bool> applyAction;
    private readonly Action<EditSnapshotEntry> compareAction;

    private readonly TextBox createNameBox = new() { MinWidth = 200, VerticalContentAlignment = VerticalAlignment.Center };
    private readonly Button createButton;
    private readonly TextBlock renditionBadge;
    private readonly TextBlock errorText;
    private readonly Border quarantinedBanner;
    private readonly TextBlock quarantinedHeader;
    private readonly StackPanel quarantinedRows = new();
    private readonly StackPanel rows = new();
    private string? renamingSnapshotId;
    private string renameDraft = "";

    internal SnapshotDialog(
        Window owner,
        Func<IReadOnlyList<EditSnapshotEntry>> getSnapshots,
        Func<IReadOnlyList<QuarantinedSnapshot>> getQuarantined,
        Func<string?> getLoadError,
        Func<string?> getActionError,
        Func<EditSnapshotRendition> getRendition,
        Func<bool> getCanCreate,
        Func<bool> getCanApply,
        Func<bool> getCanCompare,
        Action reloadAction,
        Func<string, EditSnapshotEntry?> createAction,
        Func<EditSnapshotEntry, string, EditSnapshotEntry?> renameAction,
        Func<EditSnapshotEntry, bool> deleteAction,
        Func<QuarantinedSnapshot, bool> deleteQuarantinedAction,
        Func<EditSnapshotEntry, bool> applyAction,
        Action<EditSnapshotEntry> compareAction)
    {
        this.getSnapshots = getSnapshots;
        this.getQuarantined = getQuarantined;
        this.getLoadError = getLoadError;
        this.getActionError = getActionError;
        this.getRendition = getRendition;
        this.getCanCreate = getCanCreate;
        this.getCanApply = getCanApply;
        this.getCanCompare = getCanCompare;
        this.reloadAction = reloadAction;
        this.createAction = createAction;
        this.renameAction = renameAction;
        this.deleteAction = deleteAction;
        this.deleteQuarantinedAction = deleteQuarantinedAction;
        this.applyAction = applyAction;
        this.compareAction = compareAction;

        var root = AdjustmentDialogLayout.Configure(this, owner, "调色快照", "snapshots.dialog");
        Width = 540;
        Height = 560;
        MinWidth = 440;
        MinHeight = 360;

        var header = new StackPanel();
        var titleBar = new DockPanel { Margin = new Thickness(0, 0, 0, 10) };
        renditionBadge = new TextBlock
        {
            FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center,
            Margin = new Thickness(8, 0, 0, 0)
        };
        renditionBadge.SetResourceReference(TextBlock.ForegroundProperty, "Indicator");
        AutomationProperties.SetAutomationId(renditionBadge, "snapshots.renditionBadge");
        var titleText = new TextBlock
        {
            Text = Loc.Text("调色快照"),
            FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center
        };
        titleText.SetResourceReference(TextBlock.FontSizeProperty, "EditorHeadingSize");
        titleBar.Children.Add(titleText);
        titleBar.Children.Add(renditionBadge);
        header.Children.Add(titleBar);

        var createRow = new DockPanel { Margin = new Thickness(0, 0, 0, 10) };
        createButton = AdjustmentPresetPresentation.Button("保存快照", "snapshots.create.confirm", CreateSnapshot);
        createButton.SetResourceReference(StyleProperty, "AccentButton");
        createButton.Margin = new Thickness(8, 0, 0, 0);
        DockPanel.SetDock(createButton, Dock.Right);
        createRow.Children.Add(createButton);
        AutomationProperties.SetAutomationId(createNameBox, "snapshots.create.name");
        AutomationProperties.SetName(createNameBox, Loc.Text("快照名称"));
        createNameBox.ToolTip = Loc.Text("快照名称");
        createNameBox.KeyDown += (_, e) =>
        {
            if (e.Key == Key.Enter)
            {
                e.Handled = true;
                CreateSnapshot();
            }
        };
        createNameBox.TextChanged += (_, _) => UpdateCreateButtonState();
        createRow.Children.Add(createNameBox);
        header.Children.Add(createRow);

        errorText = AdjustmentDialogLayout.Text("");
        errorText.SetResourceReference(TextBlock.ForegroundProperty, "ErrorForeground");
        errorText.Visibility = Visibility.Collapsed;
        AutomationProperties.SetAutomationId(errorText, "snapshots.error");
        header.Children.Add(errorText);

        quarantinedHeader = new TextBlock { FontWeight = FontWeights.SemiBold, TextWrapping = TextWrapping.Wrap };
        var quarantinedStack = new StackPanel();
        quarantinedStack.Children.Add(quarantinedHeader);
        quarantinedStack.Children.Add(quarantinedRows);
        quarantinedBanner = new Border
        {
            CornerRadius = new CornerRadius(6),
            Padding = new Thickness(10, 8, 10, 8),
            Margin = new Thickness(0, 0, 0, 10),
            BorderThickness = new Thickness(1),
            Visibility = Visibility.Collapsed,
            Child = quarantinedStack
        };
        quarantinedBanner.SetResourceReference(Border.BackgroundProperty, "RaisedSurface");
        quarantinedBanner.SetResourceReference(Border.BorderBrushProperty, "Outline");
        AutomationProperties.SetAutomationId(quarantinedBanner, "snapshots.quarantined.banner");
        header.Children.Add(quarantinedBanner);
        header.Children.Add(new Separator { Margin = new Thickness(0, 0, 0, 8) });
        root.Children.Add(header);

        var scroll = new ScrollViewer
        {
            Content = rows,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto
        };
        Grid.SetRow(scroll, 1);
        root.Children.Add(scroll);

        var footer = new WrapPanel
        {
            HorizontalAlignment = HorizontalAlignment.Right,
            Margin = new Thickness(0, 12, 0, 0)
        };
        var close = AdjustmentPresetPresentation.Button("关闭", "snapshots.close", Close);
        close.IsCancel = true;
        footer.Children.Add(close);
        Grid.SetRow(footer, 2);
        root.Children.Add(footer);

        Loaded += (_, _) =>
        {
            reloadAction();
            RefreshView();
            createNameBox.Focus();
        };
    }

    internal void RefreshFromHost()
    {
        RefreshView();
    }

    private void UpdateCreateButtonState()
    {
        createButton.IsEnabled = getCanCreate() && !string.IsNullOrWhiteSpace(createNameBox.Text);
    }

    private void CreateSnapshot()
    {
        var trimmed = createNameBox.Text.Trim();
        if (string.IsNullOrEmpty(trimmed)) return;
        if (createAction(trimmed) != null)
            createNameBox.Text = "";
        RefreshView();
    }

    private void RefreshView()
    {
        renditionBadge.Text = getRendition() == EditSnapshotRendition.Hdr ? "HDR" : "SDR";
        UpdateCreateButtonState();

        var err = getActionError() ?? getLoadError();
        if (!string.IsNullOrWhiteSpace(err))
        {
            errorText.Text = err;
            errorText.Visibility = Visibility.Visible;
        }
        else
        {
            errorText.Text = "";
            errorText.Visibility = Visibility.Collapsed;
        }

        var quarantined = getQuarantined();
        quarantinedRows.Children.Clear();
        if (quarantined.Count > 0)
        {
            quarantinedBanner.Visibility = Visibility.Visible;
            quarantinedHeader.Text = Loc.Format("发现 {0} 个损坏快照，已隔离", quarantined.Count.ToString(CultureInfo.InvariantCulture));
            foreach (var item in quarantined)
            {
                var qRow = new DockPanel { Margin = new Thickness(0, 6, 0, 0) };
                var delBtn = AdjustmentPresetPresentation.Button("删除", "snapshots.quarantined.delete." + item.SnapshotId, () =>
                {
                    _ = deleteQuarantinedAction(item);
                    RefreshView();
                });
                delBtn.Padding = new Thickness(8, 3, 8, 3);
                delBtn.MinWidth = 64;
                DockPanel.SetDock(delBtn, Dock.Right);
                qRow.Children.Add(delBtn);

                var info = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
                info.Children.Add(new TextBlock
                {
                    Text = string.IsNullOrWhiteSpace(item.Name) ? Loc.Text("损坏的快照") : item.Name,
                    FontWeight = FontWeights.Medium,
                    TextTrimming = TextTrimming.CharacterEllipsis
                });
                var detail = new TextBlock
                {
                    Text = Loc.Text("无法读取此快照，已跳过应用"),
                    TextWrapping = TextWrapping.Wrap
                };
                detail.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
                detail.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
                info.Children.Add(detail);
                qRow.Children.Add(info);
                quarantinedRows.Children.Add(qRow);
            }
        }
        else
        {
            quarantinedBanner.Visibility = Visibility.Collapsed;
        }

        rows.Children.Clear();
        var snapshots = getSnapshots();
        if (snapshots.Count == 0)
        {
            var empty = new StackPanel { Margin = new Thickness(0, 12, 0, 12) };
            AutomationProperties.SetAutomationId(empty, "snapshots.empty");
            var heading = new TextBlock { Text = Loc.Text("暂无快照"), FontWeight = FontWeights.SemiBold };
            var caption = new TextBlock
            {
                Text = Loc.Text("将当前调整保存为快照，随时切换或对比。"),
                TextWrapping = TextWrapping.Wrap,
                Margin = new Thickness(0, 4, 0, 0)
            };
            caption.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
            caption.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
            empty.Children.Add(heading);
            empty.Children.Add(caption);
            rows.Children.Add(empty);
            return;
        }

        var canApply = getCanApply();
        var canCompare = getCanCompare();
        foreach (var entry in snapshots)
        {
            var rowContainer = new StackPanel { Margin = new Thickness(0, 6, 0, 6) };
            AutomationProperties.SetAutomationId(rowContainer, "snapshots.row." + entry.SnapshotId);

            if (renamingSnapshotId == entry.SnapshotId)
            {
                var renameRow = new DockPanel();
                var cancelBtn = AdjustmentPresetPresentation.Button("取消", "snapshots.rename.cancel." + entry.SnapshotId, () =>
                {
                    renamingSnapshotId = null;
                    renameDraft = "";
                    RefreshView();
                });
                cancelBtn.MinWidth = 64;
                DockPanel.SetDock(cancelBtn, Dock.Right);
                renameRow.Children.Add(cancelBtn);

                var saveBtn = AdjustmentPresetPresentation.Button("保存", "snapshots.rename.confirm." + entry.SnapshotId, () =>
                {
                    var trimmed = renameDraft.Trim();
                    if (string.IsNullOrEmpty(trimmed)) return;
                    if (renameAction(entry, trimmed) != null)
                    {
                        renamingSnapshotId = null;
                        renameDraft = "";
                    }
                    RefreshView();
                });
                saveBtn.MinWidth = 64;
                saveBtn.SetResourceReference(StyleProperty, "AccentButton");
                saveBtn.IsEnabled = !string.IsNullOrWhiteSpace(renameDraft);
                DockPanel.SetDock(saveBtn, Dock.Right);
                renameRow.Children.Add(saveBtn);

                var renameBox = new TextBox
                {
                    Text = renameDraft,
                    VerticalContentAlignment = VerticalAlignment.Center
                };
                AutomationProperties.SetAutomationId(renameBox, "snapshots.rename.field." + entry.SnapshotId);
                renameBox.TextChanged += (_, _) =>
                {
                    renameDraft = renameBox.Text;
                    saveBtn.IsEnabled = !string.IsNullOrWhiteSpace(renameDraft);
                };
                renameBox.KeyDown += (_, e) =>
                {
                    if (e.Key == Key.Enter)
                    {
                        e.Handled = true;
                        var trimmed = renameBox.Text.Trim();
                        if (!string.IsNullOrEmpty(trimmed) && renameAction(entry, trimmed) != null)
                        {
                            renamingSnapshotId = null;
                            renameDraft = "";
                            RefreshView();
                        }
                    }
                };
                renameRow.Children.Add(renameBox);
                rowContainer.Children.Add(renameRow);
            }
            else
            {
                var line = new DockPanel();
                var actions = new WrapPanel { VerticalAlignment = VerticalAlignment.Center };
                DockPanel.SetDock(actions, Dock.Right);

                var applyBtn = AdjustmentPresetPresentation.Button("应用", "snapshots.apply." + entry.SnapshotId, () =>
                {
                    if (applyAction(entry))
                        Close();
                    else
                        RefreshView();
                });
                applyBtn.IsEnabled = canApply;
                applyBtn.MinWidth = 60;
                applyBtn.SetResourceReference(StyleProperty, "AccentButton");
                actions.Children.Add(applyBtn);

                var compareBtn = AdjustmentPresetPresentation.Button("在参考视图中对比", "snapshots.compare." + entry.SnapshotId, () =>
                {
                    compareAction(entry);
                    Close();
                });
                compareBtn.IsEnabled = canCompare;
                compareBtn.MinWidth = 72;
                actions.Children.Add(compareBtn);

                var renameBtn = AdjustmentPresetPresentation.Button("重命名", "snapshots.rename." + entry.SnapshotId, () =>
                {
                    renamingSnapshotId = entry.SnapshotId;
                    renameDraft = entry.Name;
                    RefreshView();
                });
                renameBtn.MinWidth = 60;
                actions.Children.Add(renameBtn);

                var deleteBtn = AdjustmentPresetPresentation.Button("删除", "snapshots.delete." + entry.SnapshotId, () =>
                {
                    _ = deleteAction(entry);
                    RefreshView();
                });
                deleteBtn.MinWidth = 60;
                actions.Children.Add(deleteBtn);

                line.Children.Add(actions);

                var meta = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(0, 0, 8, 0) };
                meta.Children.Add(new TextBlock
                {
                    Text = entry.Name,
                    FontWeight = FontWeights.SemiBold,
                    TextTrimming = TextTrimming.CharacterEllipsis
                });
                var ts = DateTimeOffset.FromUnixTimeMilliseconds(entry.UpdatedAtMs).ToLocalTime().ToString("g", CultureInfo.CurrentCulture);
                var tsText = new TextBlock { Text = ts };
                tsText.SetResourceReference(TextBlock.FontSizeProperty, "EditorCaptionSize");
                tsText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
                meta.Children.Add(tsText);
                line.Children.Add(meta);
                rowContainer.Children.Add(line);
            }

            rows.Children.Add(rowContainer);
            rows.Children.Add(new Separator());
        }
    }
}
