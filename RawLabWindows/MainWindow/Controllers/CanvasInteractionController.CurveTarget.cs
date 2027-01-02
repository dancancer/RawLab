using System.Windows;

namespace RawLab.Windows;

internal sealed partial class CanvasInteractionController
{
    internal void BeginCurveTarget(Point point, double? keyDelta, Host host, Action refreshCurveTarget)
    {
        CancelCurveTarget(false, host, refreshCurveTarget);
        if (!canvasProbes.IsCurveTarget || !host.GetResultCanvasHslTargetEnabled() || !ValidateProbeWorkReady(host, out var work, out var revision))
        {
            curveTargetNotice = HslTargetAvailability.Stale;
            refreshCurveTarget();
            return;
        }
        var settings = host.GetSettings();
        var before = settings.Capture();
        var curve = settings.EditingCurve;
        var isParametric = curveTargetIsParametric;
        var channel = isParametric ? ToneCurveChannel.Rgb : curveTargetChannel;
        var legacyPct = ParameterSpec.All[(int)Parameter.ToneCurve].ToDisplay(settings[Parameter.ToneCurve]);
        var sampledCurve = ToneCurveSampling.SampledDisplayPoints(
            curve,
            channel,
            includeParametric: channel == ToneCurveChannel.Rgb,
            legacyPercent: channel == ToneCurveChannel.Rgb ? legacyPct : 0,
            isHdr: settings.IsHDREditing);
        Func<double, double>? parametricEval = !isParametric && channel == ToneCurveChannel.Rgb && !curve.Parametric.IsIdentity
            ? x => ToneCurveSampling.SampleParametricValue(curve, x)
            : null;
        Func<ToneCurveShape, double, double> pointEval = (shape, x) =>
            ToneCurveSampling.SampledPointCurveValue(curve.Replacing(channel, shape), x, channel, legacyPercent: 0, isHdr: settings.IsHDREditing);
        var token = curveTarget.Begin(
            curve,
            channel,
            revision,
            sampledCurve,
            settings.IsHDREditing,
            isParametric,
            channel == ToneCurveChannel.Rgb ? legacyPct : 0,
            parametricEval,
            pointEval);
        curveTargetPoint = point;
        if (keyDelta is { } delta) { curveTarget.Move(delta); curveTarget.End(); }
        var probeAxis = isParametric ? 100 : (int)channel;
        host.SubmitWork(work with { Probe = new(token, probeAxis, revision, before, point) });
        refreshCurveTarget();
        host.UpdateBusy();
        host.Pump();
    }

    internal void AcceptCurveTarget(RenderWork work, HslTargetSample sample, bool current, Host host, Action refreshCurveTarget)
    {
        if (work.Probe is not { } probe || !curveTarget.Matches(probe.Token)) return;
        var expectedProbeAxis = curveTargetIsParametric ? 100 : (int)curveTargetChannel;
        if (!current || !canvasProbes.IsCurveTarget || probe.Axis != expectedProbeAxis ||
            !ValidateProbeAcceptance(work, probe.Revision, probe.Before, host))
        {
            CancelCurveTarget(true, host, refreshCurveTarget);
            curveTargetNotice = HslTargetAvailability.Stale;
            refreshCurveTarget();
            return;
        }
        var next = curveTarget.Accept(sample, probe.Token, hslAcceptedRevision);
        curveTargetNotice = next == null ? curveTarget.Selection?.Availability ?? HslTargetAvailability.Stale : null;
        if (next != null)
        {
            host.BeginEditGesture();
            curveHistoryActive = host.HasEditGesture();
            if (!curveHistoryActive)
            {
                CancelCurveTarget(true, host, refreshCurveTarget);
                curveTargetNotice = HslTargetAvailability.Failed;
            }
            else
            {
                host.SetInteracting(true);
                var settings = host.GetSettings();
                if (curveTarget.ActiveConvertedLegacy)
                    settings.Set(Parameter.ToneCurve, 0);
                settings.EditingCurve = next;
                host.MarkEdited();
                host.RefreshControls();
                host.Schedule();
                if (!curveTarget.Dragging) EndCurveTarget(host, refreshCurveTarget);
            }
        }
        refreshCurveTarget();
    }

    internal void MoveCurveTarget(double delta, Host host)
    {
        var next = curveTarget.Move(delta);
        if (next == null || !curveHistoryActive) return;
        var settings = host.GetSettings();
        if (curveTarget.ActiveConvertedLegacy)
            settings.Set(Parameter.ToneCurve, 0);
        settings.EditingCurve = next;
        host.SetInteracting(true);
        host.MarkEdited();
        host.RefreshControls();
        host.Schedule();
    }
}
