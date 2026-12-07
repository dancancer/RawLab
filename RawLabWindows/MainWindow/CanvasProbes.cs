namespace RawLab.Windows;

public partial class MainWindow
{
    private void ActivateCanvasProbe(CanvasProbeMode mode) =>
        canvasController.ActivateCanvasProbe(mode, CleanupDeactivatedProbe, EndHoldingBefore, RefreshInspection);

    private void CancelAllCanvasProbes(bool includeInspectionPin = false) =>
        canvasController.CancelAllCanvasProbes(includeInspectionPin, CleanupDeactivatedProbe, RefreshInspection);

    private void CancelCanvasProbeInputs() =>
        canvasController.CancelCanvasProbeInputs(CleanupDeactivatedProbe, CancelHslTarget, CancelCurveTarget);

    private void DeactivateCanvasProbeForTool(EditorAdjustmentTool tool) =>
        canvasController.DeactivateCanvasProbeForTool(tool, CleanupDeactivatedProbe);

    private bool TryHandleCanvasProbeEscape() =>
        canvasController.TryHandleCanvasProbeEscape(CleanupDeactivatedProbe);

    private void CleanupDeactivatedProbe(CanvasProbeMode mode)
    {
        switch (mode)
        {
            case CanvasProbeMode.HslTarget:
                CancelHslTarget();
                break;
            case CanvasProbeMode.CurveTarget:
                CancelCurveTarget();
                break;
            case CanvasProbeMode.WhiteBalance:
                canvasController.ResetWbProbeState();
                RefreshWbProbe();
                break;
            case CanvasProbeMode.PointColor:
                canvasController.PointColorProbeNotice = null;
                RefreshPointColorPanel();
                break;
            case CanvasProbeMode.MaskLuminanceRange:
            case CanvasProbeMode.MaskColorRange:
                RefreshMaskEyedropperState();
                break;
        }
    }
}
