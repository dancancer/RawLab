namespace RawLab.Windows;

internal sealed record ToneCurveParametricInputConfiguration(
    Func<ToneCurveParametric> Read,
    Func<ToneCurveParametricSplit?> SelectedSplit,
    object? Scope,
    bool Fine,
    bool Enabled,
    Func<bool> IsCurrent,
    Func<bool> Prepare,
    Func<bool> Begin,
    Action<ToneCurveParametricSplit?> SelectSplit,
    Action<ToneCurveParametricBand?> ActiveBandChanged,
    Action<ToneCurveParametric, bool> Change,
    Action End,
    Action Cancel);

/// <summary>参数曲线画布交互状态机：在四段内上下拖动调值、在底边三个小三角上左右拖动 / 双击复位 / 方向键微调。</summary>
internal sealed class ToneCurveParametricSession
{
    public const long DoubleClickResetWindowMs = 350;
    public const double SignificantMoveThreshold = 0.015;
    public const double NormalSplitKeyStep = 0.01;
    public const double CoarseSplitKeyStep = 0.05;

    private static readonly ToneCurveParametricSplit[] AllSplits =
        [ToneCurveParametricSplit.Shadow, ToneCurveParametricSplit.Midtone, ToneCurveParametricSplit.Highlight];

    private sealed class DragState(
        ToneCurveParametricInputConfiguration config,
        ToneCurveParametric initial,
        ToneCurveParametricBand? bandTarget,
        ToneCurveParametricSplit? splitTarget,
        double startX,
        double startY,
        double startValue,
        double anchorPointer,
        bool isFine,
        long startTickMs)
    {
        public ToneCurveParametricInputConfiguration Config { get; } = config;
        public ToneCurveParametric Initial { get; } = initial;
        public ToneCurveParametricBand? BandTarget { get; } = bandTarget;
        public ToneCurveParametricSplit? SplitTarget { get; } = splitTarget;
        public double StartX { get; } = startX;
        public double StartY { get; } = startY;
        public double AnchorValue { get; set; } = startValue;
        public double AnchorPointer { get; set; } = anchorPointer;
        public double LastPointerX { get; set; } = startX;
        public double LastPointerY { get; set; } = startY;
        public double LatestValue { get; set; } = startValue;
        public ToneCurveParametric LatestParametric { get; set; } = initial;
        public bool IsFine { get; set; } = isFine;
        public double Scale => IsFine ? 0.25 : 1.0;
        public long StartTickMs { get; } = startTickMs;
        public bool MovedSignificantly { get; set; }
        public bool PublishedInteractive { get; set; }
    }

    private sealed record ArmedSplitReset(object? Scope, ToneCurveParametricSplit Split, long TickMs);

    private readonly Func<long> nowMs;
    private DragState? active;
    private ArmedSplitReset? armedReset;

    public ToneCurveParametricInputConfiguration? Configuration { get; private set; }
    public bool IsActive => active != null;
    public bool IsFineActive => active?.IsFine == true;
    public ToneCurveParametricBand? DraggingBand => active?.BandTarget;
    public ToneCurveParametricSplit? DraggingSplit => active?.SplitTarget;

    public ToneCurveParametricSession(Func<long>? nowMs = null)
    {
        this.nowMs = nowMs ?? (() => Environment.TickCount64);
    }

    public void Configure(ToneCurveParametricInputConfiguration next)
    {
        if (Configuration is { } old)
        {
            if (!Equals(old.Scope, next.Scope) || !next.Enabled)
            {
                armedReset = null;
                Cancel();
            }
            else if (old.Fine != next.Fine && active != null)
            {
                SetFine(next.Fine);
            }
        }
        Configuration = next;
    }

    public void SetFine(bool fine)
    {
        if (active is not { } drag) return;
        var effectiveFine = fine || drag.Config.Fine;
        if (drag.IsFine == effectiveFine) return;
        drag.AnchorValue = drag.LatestValue;
        drag.AnchorPointer = drag.BandTarget.HasValue ? drag.LastPointerY : drag.LastPointerX;
        drag.IsFine = effectiveFine;
    }

    /// <summary>检测指针是否命中最接近的底边分割小三角（y &lt;= 12/H 且 |splitX - x| &lt;= 12/W）。</summary>
    public ToneCurveParametricSplit? HitSplit(double x, double y, double toleranceX, double splitHitMaxY)
    {
        if (Configuration is not { } config || !double.IsFinite(x) || !double.IsFinite(y) ||
            toleranceX <= 0 || y > splitHitMaxY)
            return null;
        var param = config.Read();
        ToneCurveParametricSplit? best = null;
        var bestDist = double.PositiveInfinity;
        foreach (var split in AllSplits)
        {
            var dist = Math.Abs(param.ValueFor(split) - x);
            if (dist < bestDist) { bestDist = dist; best = split; }
        }
        return best.HasValue && bestDist <= toleranceX ? best : null;
    }

    public bool Begin(double x, double y, double toleranceX, double splitHitMaxY, bool fine = false, int clickCount = 1, long? nowMsOverride = null)
    {
        if (active != null || Configuration is not { } config || !config.Enabled || !config.IsCurrent() ||
            !double.IsFinite(x) || !double.IsFinite(y) || toleranceX <= 0 || !config.Prepare())
            return false;

        var timestamp = nowMsOverride ?? nowMs();
        var armed = armedReset;
        armedReset = null;
        var original = config.Read();
        var effectiveFine = fine || config.Fine;

        if (HitSplit(x, y, toleranceX, splitHitMaxY) is { } split)
        {
            if (armed is not null &&
                Equals(armed.Scope, config.Scope) &&
                armed.Split == split &&
                (clickCount >= 2 || (timestamp >= armed.TickMs && timestamp - armed.TickMs <= DoubleClickResetWindowMs)))
            {
                var reset = original.ResettingSplit(split);
                config.SelectSplit(split);
                if (reset != original)
                {
                    if (!config.Begin()) { config.Cancel(); return false; }
                    config.Change(reset, false);
                    config.End();
                }
                return false;
            }
            if (!config.Begin()) { config.Cancel(); return false; }
            config.SelectSplit(split);
            config.ActiveBandChanged(null);
            var startVal = original.ValueFor(split);
            active = new DragState(config, original, null, split, x, y, startVal, x, effectiveFine, timestamp);
            return true;
        }

        var clampedX = Math.Clamp(x, 0.0, 1.0);
        var band = original.BandAt(clampedX);
        if (!config.Begin()) { config.Cancel(); return false; }
        config.SelectSplit(null);
        config.ActiveBandChanged(band);
        var bandVal = original.ValueFor(band);
        active = new DragState(config, original, band, null, x, y, bandVal, y, effectiveFine, timestamp);
        return true;
    }

    public void Move(double x, double y, bool? fine = null)
    {
        if (active is not { } drag) return;
        if (!drag.Config.IsCurrent()) { Cancel(); return; }
        if (fine is { } f) SetFine(f);

        drag.LastPointerX = x;
        drag.LastPointerY = y;
        var dx0 = x - drag.StartX;
        var dy0 = y - drag.StartY;
        if (Math.Sqrt(dx0 * dx0 + dy0 * dy0) > SignificantMoveThreshold)
            drag.MovedSignificantly = true;

        ToneCurveParametric next;
        if (drag.BandTarget is { } band)
        {
            var deltaBand = ((y - drag.AnchorPointer) / band.NominalAmplitude()) * 100.0 * drag.Scale;
            next = drag.Initial.SettingBand(band, drag.AnchorValue + deltaBand);
            drag.LatestValue = next.ValueFor(band);
        }
        else if (drag.SplitTarget is { } split)
        {
            var deltaSplit = (x - drag.AnchorPointer) * drag.Scale;
            next = drag.Initial.SettingSplit(split, drag.AnchorValue + deltaSplit);
            drag.LatestValue = next.ValueFor(split);
        }
        else
        {
            return;
        }

        if (next != drag.LatestParametric)
        {
            drag.PublishedInteractive = true;
            drag.LatestParametric = next;
            drag.Config.Change(next, true);
        }
    }

    public void End()
    {
        if (active is not { } drag) return;
        active = null;
        armedReset = drag.SplitTarget is { } split && !drag.MovedSignificantly
            ? new ArmedSplitReset(drag.Config.Scope, split, drag.StartTickMs)
            : null;
        drag.Config.ActiveBandChanged(null);
        if (drag.Config.IsCurrent())
        {
            if (drag.PublishedInteractive)
                drag.Config.Change(drag.LatestParametric, false);
            drag.Config.End();
        }
    }

    public void Cancel()
    {
        armedReset = null;
        if (active is not { } drag) return;
        active = null;
        drag.Config.ActiveBandChanged(null);
        if (drag.Config.IsCurrent())
            drag.Config.Cancel();
    }

    /// <summary>Ctrl+左右方向键在三个底边分割三角之间切换选中项。</summary>
    public bool CycleSplitSelection(int direction)
    {
        armedReset = null;
        if (active != null || direction == 0 || Configuration is not { } config || !config.Enabled || !config.IsCurrent())
            return false;
        ToneCurveParametricSplit next;
        if (config.SelectedSplit() is { } cur)
        {
            var idx = Array.IndexOf(AllSplits, cur);
            var nextIdx = Math.Clamp(idx + (direction > 0 ? 1 : -1), 0, AllSplits.Length - 1);
            next = AllSplits[nextIdx];
        }
        else
        {
            next = direction > 0 ? AllSplits[0] : AllSplits[^1];
        }
        config.SelectSplit(next);
        return true;
    }

    /// <summary>选中分割三角时可用左右方向键调节（默认 1%，按住 Shift 5%）。</summary>
    public bool Key(double horizontal, bool coarse = false)
    {
        armedReset = null;
        if (active != null || horizontal == 0 || Configuration is not { } config || !config.Enabled || !config.IsCurrent() ||
            config.SelectedSplit() is not { } split || !config.Prepare())
            return false;
        var original = config.Read();
        var step = coarse ? CoarseSplitKeyStep : NormalSplitKeyStep;
        var next = original.SettingSplit(split, original.ValueFor(split) + horizontal * step);
        if (next == original || !config.Begin()) return false;
        config.Change(next, false);
        config.End();
        return true;
    }
}
