using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

public partial class SettingsWindow
{
    internal sealed record SubjectModelActions(Func<long> UsedBytes, Action Remove, Func<bool> InUse);
    internal sealed record ObjectModelActions(Func<long> UsedBytes, Func<Task> RemoveAsync, Func<bool> InUse);

    private readonly StackPanel subjectModelPanel = new() { Margin = new Thickness(0, 18, 0, 0), Visibility = Visibility.Collapsed };
    private readonly TextBlock subjectModelHeading = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 0, 0, 6) };
    private readonly TextBlock subjectModelStatus = new() { TextWrapping = TextWrapping.Wrap };
    private readonly Button subjectModelRemove = new() { Margin = new Thickness(0, 8, 0, 4), HorizontalAlignment = HorizontalAlignment.Left };
    private readonly SubjectModelActions? subjectModels;
    internal Func<string, bool>? ConfirmRemoveSubjectModels { get; set; }

    private readonly StackPanel objectModelPanel = new() { Margin = new Thickness(0, 18, 0, 0), Visibility = Visibility.Collapsed };
    private readonly TextBlock objectModelHeading = new() { FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 0, 0, 6) };
    private readonly TextBlock objectModelStatus = new() { TextWrapping = TextWrapping.Wrap };
    private readonly Button objectModelRemove = new() { Margin = new Thickness(0, 8, 0, 4), HorizontalAlignment = HorizontalAlignment.Left };
    private readonly ObjectModelActions? objectModels;
    private bool objectModelRemoving;
    internal Func<string, bool>? ConfirmRemoveObjectModels { get; set; }

    /// <summary>选择主体的识别模型在蒙版面板里按需下载，这里只显示占用的空间和删除按钮。</summary>
    internal SubjectModelActions? SubjectModels
    {
        get => subjectModels;
        init
        {
            subjectModels = value;
            AutomationProperties.SetAutomationId(subjectModelStatus, "settings.subjectModel.status");
            AutomationProperties.SetLiveSetting(subjectModelStatus, AutomationLiveSetting.Polite);
            AutomationProperties.SetAutomationId(subjectModelRemove, "settings.subjectModel.remove");
            subjectModelRemove.Click += (_, _) => RemoveSubjectModels();
            subjectModelPanel.Children.Add(subjectModelHeading);
            subjectModelPanel.Children.Add(subjectModelStatus);
            subjectModelPanel.Children.Add(subjectModelRemove);
            var aiModelActions = (FrameworkElement)aiModelRemove.Parent;
            var section = (Panel)aiModelActions.Parent;
            section.Children.Insert(section.Children.IndexOf(aiModelActions) + 1, subjectModelPanel);
            Activated += RefreshSubjectModels;
            Loc.Changed += RefreshSubjectModels;
            Closed += (_, _) => Loc.Changed -= RefreshSubjectModels;
            RefreshSubjectModels();
        }
    }

    /// <summary>选择物体的识别模型在蒙版面板里按需下载，这里显示占用的空间和删除按钮。</summary>
    internal ObjectModelActions? ObjectModels
    {
        get => objectModels;
        init
        {
            objectModels = value;
            AutomationProperties.SetAutomationId(objectModelStatus, "settings.objectModel.status");
            AutomationProperties.SetLiveSetting(objectModelStatus, AutomationLiveSetting.Polite);
            AutomationProperties.SetAutomationId(objectModelRemove, "settings.objectModel.remove");
            objectModelRemove.Click += async (_, _) => await RemoveObjectModelsAsync();
            objectModelPanel.Children.Add(objectModelHeading);
            objectModelPanel.Children.Add(objectModelStatus);
            objectModelPanel.Children.Add(objectModelRemove);
            var anchor = subjectModels != null ? (FrameworkElement)subjectModelPanel : (FrameworkElement)aiModelRemove.Parent;
            var section = (Panel)anchor.Parent;
            section.Children.Insert(section.Children.IndexOf(anchor) + 1, objectModelPanel);
            Activated += RefreshObjectModels;
            Loc.Changed += RefreshObjectModels;
            Closed += (_, _) => Loc.Changed -= RefreshObjectModels;
            RefreshObjectModels();
        }
    }

    private void RefreshObjectModels(object? sender, EventArgs e) => RefreshObjectModels();

    private void RefreshObjectModels() => ShowObjectModels(failed: false);

    private void ShowObjectModels(bool failed)
    {
        var used = objectModels?.UsedBytes() ?? 0;
        objectModelPanel.Visibility = used > 0 ? Visibility.Visible : Visibility.Collapsed;
        objectModelHeading.Text = Loc.Text("选择物体的识别模型");
        objectModelStatus.Text = failed ? Loc.Text("无法删除已下载的模型文件，请重试。") : Megabytes(used);
        objectModelStatus.SetResourceReference(TextBlock.ForegroundProperty, failed ? "ErrorForeground" : "Muted");
        objectModelRemove.Content = Loc.Text("删除已下载模型");
        objectModelRemove.IsEnabled = !objectModelRemoving && objectModels?.InUse() == false;
    }

    private async Task RemoveObjectModelsAsync()
    {
        if (objectModels == null || objectModelRemoving) return;
        var used = objectModels.UsedBytes();
        var message = Loc.Format("删除后将释放约 {0} MB 磁盘空间，需要时可重新下载。", AIModelPackageException.FormatMegabytes((ulong)used));
        var confirmed = ConfirmRemoveObjectModels?.Invoke(message) ?? MessageBox.Show(this, message, Loc.Text("选择物体的识别模型"),
            MessageBoxButton.OKCancel, MessageBoxImage.Warning, MessageBoxResult.Cancel) == MessageBoxResult.OK;
        var failed = false;
        if (confirmed && !objectModels.InUse())
        {
            objectModelRemoving = true;
            ShowObjectModels(failed: false);
            try { await objectModels.RemoveAsync(); }
            catch (AIModelPackageException) { failed = true; }
            finally { objectModelRemoving = false; }
        }
        ShowObjectModels(failed);
    }

    private void RefreshSubjectModels(object? sender, EventArgs e) => RefreshSubjectModels();

    private void RefreshSubjectModels() => ShowSubjectModels(failed: false);

    private void ShowSubjectModels(bool failed)
    {
        var used = subjectModels?.UsedBytes() ?? 0;
        subjectModelPanel.Visibility = used > 0 ? Visibility.Visible : Visibility.Collapsed;
        subjectModelHeading.Text = Loc.Text("选择主体的识别模型");
        subjectModelStatus.Text = failed ? Loc.Text("无法删除已下载的模型文件，请重试。") : Megabytes(used);
        subjectModelStatus.SetResourceReference(TextBlock.ForegroundProperty, failed ? "ErrorForeground" : "Muted");
        subjectModelRemove.Content = Loc.Text("删除已下载模型");
        subjectModelRemove.IsEnabled = subjectModels?.InUse() == false;
    }

    private void RemoveSubjectModels()
    {
        if (subjectModels == null) return;
        var message = Loc.Format("将释放约 {0}。下次选择主体时需要重新下载。", Megabytes(subjectModels.UsedBytes()));
        var confirmed = ConfirmRemoveSubjectModels?.Invoke(message) ?? MessageBox.Show(this, message, Loc.Text("选择主体的识别模型"),
            MessageBoxButton.OKCancel, MessageBoxImage.Warning, MessageBoxResult.Cancel) == MessageBoxResult.OK;
        var failed = false;
        // 确认框开着时识别或下载可能又开始了。
        if (confirmed && !subjectModels.InUse())
        {
            try { subjectModels.Remove(); }
            catch (AIModelPackageException) { failed = true; }
        }
        ShowSubjectModels(failed);
    }

    private static string Megabytes(long bytes) => AIModelPackageException.FormatMegabytes((ulong)bytes) + " MB";
}
