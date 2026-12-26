namespace RawLab.Windows;

public partial class MainWindow
{
    private void ActivateCanvasProbe(CanvasProbeMode mode)
    {
        CloseObjectSelect();
        canvasController.ActivateCanvasProbe(mode, CleanupDeactivatedProbe, EndHoldingBefore, RefreshInspection);
    }

    private void CancelAllCanvasProbes(bool includeInspectionPin = false) =>
        canvasController.CancelAllCanvasProbes(includeInspectionPin, CleanupDeactivatedProbe, RefreshInspection);

    private void CancelCanvasProbeInputs() =>
        canvasController.CancelCanvasProbeInputs(CleanupDeactivatedProbe, CancelHslTarget, CancelCurveTarget);

    private void DeactivateCanvasProbeForTool(EditorAdjustmentTool tool) =>
        canvasController.DeactivateCanvasProbeForTool(tool, CleanupDeactivatedProbe);

    private void DeactivateCanvasProbe(CanvasProbeMode mode)
    {
        var transition = canvasController.CanvasProbes.Deactivate(mode);
        if (transition.Changed)
            CleanupDeactivatedProbe(transition.PreviousMode);
    }

    private void SyncCanvasProbesWithExpandedTools()
    {
        var active = canvasController.CanvasProbes.ActiveMode;
        if (active == CanvasProbeMode.None) return;
        var keep = active switch
        {
            CanvasProbeMode.HslTarget => inspectorController.IsToolExpanded(EditorAdjustmentTool.Hsl),
            CanvasProbeMode.CurveTarget => inspectorController.IsToolExpanded(EditorAdjustmentTool.ToneCurve),
            CanvasProbeMode.WhiteBalance => inspectorController.IsToolExpanded(EditorAdjustmentTool.WhiteBalance),
            CanvasProbeMode.PointColor => inspectorController.IsToolExpanded(EditorAdjustmentTool.PointColor),
            CanvasProbeMode.MaskLuminanceRange or CanvasProbeMode.MaskColorRange =>
                inspectorController.ToolMode == EditorToolMode.LocalMasks && !inspectorController.QuickPresetsVisible,
            _ => false
        };
        if (!keep) DeactivateCanvasProbe(active);
    }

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
