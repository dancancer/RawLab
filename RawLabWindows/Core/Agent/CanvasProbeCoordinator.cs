namespace RawLab.Windows;

internal enum CanvasProbeMode
{
    None,
    HslTarget,
    CurveTarget,
    WhiteBalance,
    PointColor,
    MaskLuminanceRange,
    MaskColorRange
}

internal readonly record struct CanvasProbeTransition(
    CanvasProbeMode PreviousMode,
    CanvasProbeMode ActiveMode,
    bool Changed);

internal sealed class CanvasProbeCoordinator
{
    private CanvasProbeMode activeMode = CanvasProbeMode.None;

    internal CanvasProbeMode ActiveMode => activeMode;

    internal bool IsHslTarget => activeMode == CanvasProbeMode.HslTarget;
    internal bool IsCurveTarget => activeMode == CanvasProbeMode.CurveTarget;
    internal bool IsWhiteBalance => activeMode == CanvasProbeMode.WhiteBalance;
    internal bool IsPointColor => activeMode == CanvasProbeMode.PointColor;
    internal bool IsMaskLuminanceRange => activeMode == CanvasProbeMode.MaskLuminanceRange;
    internal bool IsMaskColorRange => activeMode == CanvasProbeMode.MaskColorRange;
    internal bool IsMaskRange => activeMode is CanvasProbeMode.MaskLuminanceRange or CanvasProbeMode.MaskColorRange;
    internal bool AnyActive => activeMode != CanvasProbeMode.None;

    internal bool BlocksBeforeHold => activeMode is
        CanvasProbeMode.HslTarget or
        CanvasProbeMode.CurveTarget or
        CanvasProbeMode.WhiteBalance or
        CanvasProbeMode.PointColor or
        CanvasProbeMode.MaskLuminanceRange or
        CanvasProbeMode.MaskColorRange;

    internal bool ExitsOnInputCancel => activeMode is
        CanvasProbeMode.WhiteBalance or
        CanvasProbeMode.PointColor or
        CanvasProbeMode.MaskLuminanceRange or
        CanvasProbeMode.MaskColorRange;

    internal static CanvasProbeMode ModeForTool(EditorAdjustmentTool tool) => tool switch
    {
        EditorAdjustmentTool.Hsl => CanvasProbeMode.HslTarget,
        EditorAdjustmentTool.ToneCurve => CanvasProbeMode.CurveTarget,
        EditorAdjustmentTool.WhiteBalance => CanvasProbeMode.WhiteBalance,
        EditorAdjustmentTool.PointColor => CanvasProbeMode.PointColor,
        _ => CanvasProbeMode.None
    };

    internal CanvasProbeTransition Activate(CanvasProbeMode mode)
    {
        if (!Enum.IsDefined(mode)) throw new ArgumentOutOfRangeException(nameof(mode));
        var previous = activeMode;
        if (previous == mode)
            return new(previous, activeMode, Changed: false);
        activeMode = mode;
        return new(previous, activeMode, Changed: true);
    }

    internal CanvasProbeTransition Deactivate(CanvasProbeMode mode)
    {
        if (!Enum.IsDefined(mode)) throw new ArgumentOutOfRangeException(nameof(mode));
        if (mode == CanvasProbeMode.None || activeMode != mode)
            return new(activeMode, activeMode, Changed: false);
        var previous = activeMode;
        activeMode = CanvasProbeMode.None;
        return new(previous, activeMode, Changed: true);
    }

    internal CanvasProbeTransition CancelAll() => Activate(CanvasProbeMode.None);

    internal CanvasProbeTransition CancelTransient() =>
        ExitsOnInputCancel
            ? Activate(CanvasProbeMode.None)
            : new(activeMode, activeMode, Changed: false);

    internal CanvasProbeTransition DeactivateForTool(EditorAdjustmentTool tool)
    {
        var allowed = ModeForTool(tool);
        return activeMode != CanvasProbeMode.None && activeMode != allowed
            ? Activate(CanvasProbeMode.None)
            : new(activeMode, activeMode, Changed: false);
    }

    internal bool TryConsumeEscape(out CanvasProbeTransition transition)
    {
        if (activeMode == CanvasProbeMode.None)
        {
            transition = new(CanvasProbeMode.None, CanvasProbeMode.None, Changed: false);
            return false;
        }
        transition = Activate(CanvasProbeMode.None);
        return true;
    }
}
