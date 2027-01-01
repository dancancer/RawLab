using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;

namespace RawLab.Windows;

internal sealed record UnsavedDeparturePrompt(
    string Title,
    string Message,
    string ConfirmButtonText,
    string CancelButtonText,
    bool Closing);

public partial class MainWindow
{
    private bool unsavedDeparturePromptActive;
    private string? lastSaveFailureDetail;

    // 供测试拦截保存失败确认框，返回 true 表示选择“不保存并关闭/继续”
    internal Func<UnsavedDeparturePrompt, bool>? ConfirmUnsavedDepartureForTests { get; set; }

    private bool SaveEditsOrConfirmClose() => SaveEditsOrConfirmDeparture(closing: true);

    private bool SaveEditsOrConfirmSwitchPhoto() => SaveEditsOrConfirmDeparture(closing: false);

    private bool SaveEditsOrConfirmDeparture(bool closing) =>
        SaveEdits() || ConfirmAndDiscardUnsavedChanges(closing);

    private async Task<bool> FlushSaveEditsOrConfirmSwitchPhotoAsync()
    {
        if (await FlushSaveEditsAsync()) return true;
        if (documentController.Exporting || documentController.Closing || UpdateInstallationActive) return false;
        return ConfirmAndDiscardUnsavedChanges(closing: false);
    }

    private bool ConfirmAndDiscardUnsavedChanges(bool closing)
    {
        if (unsavedDeparturePromptActive) return false;
        unsavedDeparturePromptActive = true;
        try
        {
            var title = Loc.Text("调整没有保存");
            var hint = Loc.Text("照片可能被移走、删除，或所在的硬盘已断开。");
            var detail = string.IsNullOrWhiteSpace(lastSaveFailureDetail)
                ? SaveState.ToolTip as string
                : lastSaveFailureDetail;
            var message = string.IsNullOrWhiteSpace(detail)
                ? hint
                : detail + "\n\n" + hint;
            var confirmText = Loc.Text(closing ? "不保存并关闭" : "不保存并继续");
            var cancelText = Loc.Text("取消");
            var prompt = new UnsavedDeparturePrompt(title, message, confirmText, cancelText, closing);

            bool discard;
            if (ConfirmUnsavedDepartureForTests != null)
            {
                discard = ConfirmUnsavedDepartureForTests(prompt);
            }
            else if (IsLoaded && IsVisible)
            {
                discard = ShowUnsavedDepartureDialog(prompt);
            }
            else
            {
                discard = false;
            }
            if (!discard) return false;
            DiscardUnsavedChangesForDeparture(clearNotice: !closing);
            return true;
        }
        finally
        {
            unsavedDeparturePromptActive = false;
        }
    }

    private bool ShowUnsavedDepartureDialog(UnsavedDeparturePrompt prompt)
    {
        var dialog = new Window
        {
            Title = prompt.Title,
            Owner = this,
            Width = 520,
            MaxHeight = Math.Max(240, ActualHeight - 80),
            SizeToContent = SizeToContent.Height,
            ResizeMode = ResizeMode.NoResize,
            ShowInTaskbar = false,
            WindowStartupLocation = WindowStartupLocation.CenterOwner
        };
        AutomationProperties.SetAutomationId(dialog, prompt.Closing ? "editor.unsaved.close" : "editor.unsaved.switch");
        KeyboardNavigation.SetTabNavigation(dialog, KeyboardNavigationMode.Cycle);

        var grid = new Grid { Margin = new Thickness(24) };
        grid.RowDefinitions.Add(new() { Height = new GridLength(1, GridUnitType.Star) });
        grid.RowDefinitions.Add(new() { Height = GridLength.Auto });
        grid.Children.Add(new ScrollViewer
        {
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            Content = new TextBlock { Text = prompt.Message, TextWrapping = TextWrapping.Wrap }
        });

        var actions = new WrapPanel { HorizontalAlignment = HorizontalAlignment.Right, Margin = new Thickness(0, 16, 0, 0) };
        // 默认选中“取消”，回车和 Esc 都不会误丢未保存的调整
        var cancel = new Button { Content = prompt.CancelButtonText, IsCancel = true, IsDefault = true };
        cancel.Click += (_, _) => dialog.DialogResult = false;
        var discard = new Button { Content = prompt.ConfirmButtonText, Margin = new Thickness(8, 0, 0, 0) };
        discard.Click += (_, _) => dialog.DialogResult = true;
        actions.Children.Add(cancel);
        actions.Children.Add(discard);
        Grid.SetRow(actions, 1);
        grid.Children.Add(actions);

        dialog.Content = grid;
        var focus = Keyboard.FocusedElement;
        var confirmed = dialog.ShowDialog() == true;
        if (focus is UIElement control && control.IsVisible) control.Focus();
        return confirmed;
    }

    private void DiscardUnsavedChangesForDeparture(bool clearNotice)
    {
        // 只清掉内存中的未保存标记，不写盘、不动编辑库里原有调整
        editSaveTimer.Stop();
        documentController.EditGesture = null;
        documentController.Interacting = false;
        documentController.Persistence.DiscardDirtyState();
        if (clearNotice)
        {
            lastSaveFailureDetail = null;
            SaveState.Text = "";
            SaveState.ToolTip = null;
            documentController.SaveNoticeKey = null;
            RetrySave.Visibility = Visibility.Collapsed;
            editNoticeTimer.Stop();
        }
    }
}
