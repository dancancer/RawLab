using System.Windows;

namespace RawLab.Windows;

public partial class MainWindow
{
    private bool CanUsePointColorProbe =>
        canvasController.CanUsePointColorProbe(
            documentController.File,
            documentController.Settings,
            documentController.Closing,
            documentController.Exporting,
            previewController.Result);

    private void InitializePointColorProbe()
    {
        PointColorEditor.EyedropperToggled += SetPointColorProbeMode;
        ResultCanvas.PointColorProbeClicked += SamplePointColorAt;
        ResultCanvas.PointColorProbeCancelled += CancelPointColorProbe;
        ResultCanvas.PointColorProbeRejected += () =>
        {
            canvasController.PointColorProbeNotice = Loc.Text("请在调整后的照片区域取色。");
            RefreshPointColorPanel();
        };
    }

    private void SetPointColorProbeMode(bool enabled)
    {
        if (enabled && CanUsePointColorProbe)
        {
            ActivateCanvasProbe(CanvasProbeMode.PointColor);
            canvasController.PointColorProbeNotice = Loc.Text("吸管取样");
        }
        else
        {
            if (enabled) CancelCanvasProbeInputs();
            canvasController.CanvasProbes.Deactivate(CanvasProbeMode.PointColor);
            canvasController.PointColorProbeNotice = null;
        }
        RefreshPointColorPanel();
    }

    private void CancelPointColorProbe()
    {
        if (!canvasController.CanvasProbes.IsPointColor && canvasController.PointColorProbeNotice == null && !ResultCanvas.PointColorProbeEnabled) return;
        SetPointColorProbeMode(false);
    }

    private void RefreshPointColorPanel()
    {
        var active = canvasController.CanvasProbes.IsPointColor;
        var pointColorExpanded = inspectorController.IsToolExpanded(EditorAdjustmentTool.PointColor) &&
            !inspectorController.IsModalMode &&
            !canvasController.Transform.Active;
        ResultCanvas.PointColorProbeEnabled = ShowsInspector && active && pointColorExpanded && CanUsePointColorProbe && !IsAgentTakeoverLocked;
        if (pointColorExpanded)
        {
            PointColorEditor.Refresh(
                documentController.Settings.PointColor,
                (documentController.File, documentController.OpenRevision, documentController.Settings.IsHDREditing),
                eyedropperEnabled: active && CanUsePointColorProbe,
                eyedropperAvailable: CanUsePointColorProbe,
                notice: canvasController.PointColorProbeNotice);
        }
    }

    private void SamplePointColorAt(Point normPoint) =>
        canvasController.SamplePointColorAt(normPoint, CanvasHost, RefreshPointColorPanel, PointColorEditor.SelectSwatch);
}
