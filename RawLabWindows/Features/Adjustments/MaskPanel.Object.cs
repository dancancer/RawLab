using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;

namespace RawLab.Windows;

/// <summary>「选择物体」按钮与打开后原地替换「选择主体」块的一句提示、进度条与操作按钮。</summary>
public sealed partial class MaskPanel
{
    internal sealed record ObjectSelectActions(
        Action Select,
        Action StepBack,
        Action Cancel,
        Action Finish,
        Action Download);

    private readonly Button objectButton = SubjectButton("mask.object.select", new Thickness(0, 0, 0, 4));
    private readonly TextBlock objectHintText = new()
    {
        TextWrapping = TextWrapping.Wrap,
        MinHeight = 32,
        Margin = new Thickness(0, 0, 0, 4),
        Visibility = Visibility.Collapsed
    };
    private readonly WrapPanel objectButtonsPanel = new() { Margin = new Thickness(0, 0, 0, 4), Visibility = Visibility.Collapsed };
    private readonly Button objectStepBack = SubjectButton("mask.object.stepBack", new Thickness(0, 0, 6, 4));
    private readonly Button objectDownload = SubjectButton("mask.object.download", new Thickness(0, 0, 6, 4));
    private readonly Button objectCancel = SubjectButton("mask.object.cancel", new Thickness(0, 0, 6, 4));
    private readonly Button objectDone = SubjectButton("mask.object.done", new Thickness(0, 0, 0, 4));
    private readonly TextBlock objectNotice = Note("mask.object.notice");

    private ObjectSelectActions? objectActions;
    private ObjectSelectUiSnapshot? objectUi;

    private void BuildObjectControls(WrapPanel selectButtons)
    {
        AutomationProperties.SetAutomationId(objectHintText, "mask.object.hint");
        AutomationProperties.SetLiveSetting(objectHintText, AutomationLiveSetting.Polite);
        AutomationProperties.SetLiveSetting(objectNotice, AutomationLiveSetting.Polite);
        objectHintText.SetResourceReference(TextBlock.ForegroundProperty, "Muted");
        objectDownload.SetResourceReference(StyleProperty, "AccentButton");
        objectDone.SetResourceReference(StyleProperty, "AccentButton");

        objectButton.Click += (_, _) => objectActions?.Select();
        objectStepBack.Click += (_, _) => objectActions?.StepBack();
        objectDownload.Click += (_, _) => objectActions?.Download();
        objectCancel.Click += (_, _) => objectActions?.Cancel();
        objectDone.Click += (_, _) => objectActions?.Finish();

        selectButtons.Children.Add(objectButton);

        objectButtonsPanel.Children.Add(objectDownload);
        objectButtonsPanel.Children.Add(objectStepBack);
        objectButtonsPanel.Children.Add(objectCancel);
        objectButtonsPanel.Children.Add(objectDone);
    }

    internal void BindObject(ObjectSelectActions actions)
    {
        objectActions = actions;
        RefreshSubject();
    }

    internal void RefreshObject(ObjectSelectUiSnapshot ui)
    {
        objectUi = ui;
        RefreshSubject();
    }

    private void RefreshObjectControls()
    {
        var ui = objectUi;
        var open = ui?.IsOpen == true;
        objectHintText.Visibility = Shown(open);
        objectButtonsPanel.Visibility = Shown(open);

        if (open && ui != null)
        {
            var isModelMissing = ui.Hint == ObjectSelectState.Hint.ModelMissing;
            var downloading = ui.DownloadPhase == ObjectMaskDownloadPhase.Downloading;
            var installing = ui.DownloadPhase == ObjectMaskDownloadPhase.Installing;
            var working = isModelMissing
                ? downloading || installing
                : ui.Hint is { Kind: ObjectSelectState.HintKind.Preparing or ObjectSelectState.HintKind.Finding or ObjectSelectState.HintKind.Refining };

            objectHintText.Text = FormatObjectHint(ui);
            subjectProgressBar.Visibility = Shown(working);
            subjectProgressBar.IsIndeterminate = !downloading;
            subjectProgressBar.Maximum = Math.Max(1, ui.TotalMegabytes);
            subjectProgressBar.Value = ui.DoneMegabytes;

            objectDownload.Visibility = Shown(isModelMissing && !downloading && !installing);
            objectStepBack.Visibility = Shown(!isModelMissing);
            objectStepBack.IsEnabled = ui.CanStepBack;
            objectCancel.Visibility = Visibility.Visible;
            objectDone.Visibility = Shown(!isModelMissing);
            objectDone.IsEnabled = ui.CanFinish;
            objectNotice.Text = "";
            objectNotice.Visibility = Visibility.Collapsed;
            return;
        }

        objectButton.IsEnabled = ui?.CanSelect == true;
        var closedNotice = ui?.Hint is { Kind: ObjectSelectState.HintKind.Notice } ? FormatObjectHint(ui) : "";
        objectNotice.Text = closedNotice;
        objectNotice.Visibility = Shown(closedNotice.Length > 0);
    }

    private void LocalizeObject()
    {
        objectButton.Content = Loc.Text("选择物体");
        objectStepBack.Content = Loc.Text("退一步");
        objectDownload.Content = Loc.Text("下载模型");
        objectCancel.Content = Loc.Text("取消");
        objectDone.Content = Loc.Text("完成");
    }

    private static string FormatObjectHint(ObjectSelectUiSnapshot ui) => ui.Hint switch
    {
        null => "",
        { Kind: ObjectSelectState.HintKind.ModelMissing } => FormatObjectModelMissingText(ui),
        { Kind: ObjectSelectState.HintKind.Preparing } => Loc.Text("正在准备照片…可以先画框。"),
        { Kind: ObjectSelectState.HintKind.Draw } => Loc.Text("贴着物体拖一个框，把它整个圈进去。也可以直接点物体。"),
        { Kind: ObjectSelectState.HintKind.Finding } => Loc.Text("正在识别物体…"),
        { Kind: ObjectSelectState.HintKind.Correct } => Loc.Text("点没选上的地方会加上，点多选的地方会去掉。"),
        { Kind: ObjectSelectState.HintKind.StillWrong } => Loc.Text("还是不对？可以重新画框，或者退回到开头，直接点物体。"),
        { Kind: ObjectSelectState.HintKind.Refining } => Loc.Text("正在处理边缘…"),
        { Kind: ObjectSelectState.HintKind.Notice, Notice: { } notice } => FormatObjectNotice(notice),
        _ => ""
    };

    private static string FormatObjectNotice(ObjectSelectState.NoticeKind notice) => notice switch
    {
        ObjectSelectState.NoticeKind.NothingFound => Loc.Text("这里没有找到清楚的物体。换个地方点，或拖一个框把它圈进去。"),
        ObjectSelectState.NoticeKind.EdgesNotRefined => Loc.Text("这次的边缘没有修细，可以用画笔修整。"),
        ObjectSelectState.NoticeKind.PhotoChanged => Loc.Text("照片设置已变化，请重新选择物体。"),
        ObjectSelectState.NoticeKind.TooManyPoints => Loc.Text("点已经够多了。先按「完成」，再用画笔修改。"),
        ObjectSelectState.NoticeKind.Failed => Loc.Text("选择物体失败，请重试。"),
        ObjectSelectState.NoticeKind.Unsupported => Loc.Text("此设备不支持选择物体。"),
        ObjectSelectState.NoticeKind.MaskTooLarge => Loc.Text("物体轮廓太复杂，蒙版超出大小上限。"),
        ObjectSelectState.NoticeKind.OutOfMemory => Loc.Text("可用内存不够。请关掉一些应用后再试。"),
        ObjectSelectState.NoticeKind.DeviceMissing => Loc.Text("所选 AI 显卡不可用，请在设置中重新选择。"),
        ObjectSelectState.NoticeKind.StackFull => Loc.Text("蒙版数据已达上限，请先删除不用的蒙版。"),
        _ => ""
    };

    private static string FormatObjectModelMissingText(ObjectSelectUiSnapshot ui)
    {
        if (ui.DownloadPhase == ObjectMaskDownloadPhase.Downloading)
            return Loc.Format("正在下载识别模型… {0} / {1} MB", ui.DoneMegabytes, ui.TotalMegabytes);
        if (ui.DownloadPhase == ObjectMaskDownloadPhase.Installing)
            return Loc.Text("正在检查并安装识别模型…");
        if (ui.DownloadError is { } code)
            return FormatObjectDownloadError(code, ui.RequiredBytes);
        var mb = (int)((ui.ModelArchiveBytes + 500_000UL) / 1_000_000UL);
        return Loc.Format("使用「{0}」要先下载识别模型，约 {1} MB，只需下载一次。", Loc.Text("选择物体"), mb);
    }

    private static string FormatObjectDownloadError(AIModelPackageErrorCode code, ulong requiredBytes) => code switch
    {
        AIModelPackageErrorCode.NetworkUnavailable or AIModelPackageErrorCode.NetworkTimeout or
            AIModelPackageErrorCode.NetworkError => Loc.Text("下载没有完成。请检查网络后再试。"),
        AIModelPackageErrorCode.HttpNotFound or AIModelPackageErrorCode.HttpStatus or
            AIModelPackageErrorCode.InsecureUrl or AIModelPackageErrorCode.InvalidCatalog => Loc.Text("暂时下载不到识别模型。请稍后再试，或更新 RawLab。"),
        AIModelPackageErrorCode.ArchiveSizeMismatch or AIModelPackageErrorCode.ArchiveDigestMismatch or
            AIModelPackageErrorCode.MemberVerificationFailed or
            AIModelPackageErrorCode.ArchiveExtractionFailed => Loc.Text("下载的文件不完整，已删除。请重新下载。"),
        AIModelPackageErrorCode.InsufficientDiskSpace => Loc.Format("存储空间不够，需要约 {0} MB 可用空间。", (int)((requiredBytes + 500_000UL) / 1_000_000UL)),
        _ => Loc.Text("无法保存识别模型。请检查存储空间后再试。")
    };
}
