using System.Windows;
using System.Windows.Threading;

namespace RawLab.Windows;

// 画布顶部的进度条和状态栏里的“正在显影…”。只管提示，导出等判断始终使用真实忙碌状态。
public partial class MainWindow
{
    private readonly DispatcherTimer renderIndicatorDelay = new() { Interval = TimeSpan.FromMilliseconds(350) };
    private bool developingStatusPending;
    private long renderIndicatorRevision = -1;
    private long settledOpenRevision = -1;

    private bool LongTaskBusy => workspaceController.AiJob.State.IsRunning || documentController.ProcessingMigrationBusy || cloudOpenPending;

    private bool RenderBusy =>
        (previewController.Scheduler.Busy && previewController.Scheduler.Revision != previewController.QuietViewportRevision) ||
        previewResize.IsEnabled || LongTaskBusy;

    private void RenderIndicatorDelayElapsed()
    {
        renderIndicatorDelay.Stop();
        if (!documentController.Closing) RefreshRenderIndicator(atOnce: true);
    }

    // 连续操作期间不提示，普通重渲染满 350 毫秒才提示；打开照片、AI 降噪和处理迁移立即提示。
    private void RefreshRenderIndicator(bool atOnce = false)
    {
        var openRevision = documentController.OpenRevision;
        if (documentController.ExactReady) settledOpenRevision = openRevision;
        var interacting = documentController.Interacting;
        var longTask = LongTaskBusy || settledOpenRevision != openRevision;
        var busy = RenderBusy;
        var allowed = busy && (longTask || !interacting);
        var visible = allowed && (longTask || atOnce || BusyIndicator.Visibility == Visibility.Visible);
        var revision = previewController.Scheduler.Revision;
        if (!allowed || visible)
        {
            renderIndicatorDelay.Stop();
        }
        else if (!renderIndicatorDelay.IsEnabled || revision != renderIndicatorRevision)
        {
            renderIndicatorDelay.Stop();
            renderIndicatorDelay.Start();
        }
        renderIndicatorRevision = revision;
        BusyIndicator.Visibility = visible ? Visibility.Visible : Visibility.Collapsed;
        if (!busy) developingStatusPending = false;
        if (!visible || interacting || !developingStatusPending) return;
        developingStatusPending = false;
        SetStatus(() => Loc.Text("正在显影…"));
    }
}
