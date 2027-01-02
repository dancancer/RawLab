namespace RawLab.Windows;

internal sealed record ToneCurveInputConfiguration(
    Func<ToneCurveSettings> Read,
    Func<int?> Selected,
    object? Scope,
    bool Fine,
    bool Enabled,
    bool IsHdr,
    Func<double> ReadLegacyPercent,
    Action ClearLegacy,
    Func<ToneCurveSettings, double, double>? EvaluateY,
    Func<bool> IsCurrent,
    Func<bool> Prepare,
    Func<bool> Begin,
    Action<int?> Select,
    Action<ToneCurveSettings, bool> Change,
    Action End,
    Action Cancel);

/// <summary>点曲线交互状态机：曲线上无跳变插点、Alt/Shift 中途切慢速、拖出与双击删除、旧 S 曲线延迟 5 点换算、键盘方向键与 Ctrl+左右选点。</summary>
internal sealed class ToneCurveInputSession
{
    public const double DragOutDeleteMargin = 0.12;
    public const long DoubleClickDeleteWindowMs = 350;
    public const double SignificantMoveThreshold = 0.02;
    public const double NormalKeyStep = 1.0 / 255.0;
    public const double CoarseKeyStep = 10.0 / 255.0;

    public static bool IsOutsideDeleteBounds(double x, double y) =>
        x < -DragOutDeleteMargin || x > 1.0 + DragOutDeleteMargin ||
        y < -DragOutDeleteMargin || y > 1.0 + DragOutDeleteMargin;

    /// <summary>未注入原生样条求值器时的分段线性兜底求值（供纯模型单测使用）。</summary>
    public static double FallbackEvaluateY(ToneCurveSettings curve, double x)
    {
        var clampedX = Math.Clamp(x, 0.0, 1.0);
        var pts = curve.Mode == ToneCurveMode.Custom ? curve.Points : ToneCurveShape.Identity.Points;
        if (pts.Count < 2) return clampedX;
        if (clampedX <= pts[0].X) return pts[0].Y;
        if (clampedX >= pts[^1].X) return pts[^1].Y;
        for (var i = 0; i < pts.Count - 1; i++)
        {
            var a = pts[i];
            var b = pts[i + 1];
            if (clampedX <= b.X)
            {
                var span = b.X - a.X;
                return span <= 1e-12 ? a.Y : Math.Clamp(a.Y + (b.Y - a.Y) * ((clampedX - a.X) / span), a.Y, b.Y);
            }
        }
        return clampedX;
    }

    private sealed class DragState(
        ToneCurveInputConfiguration config,
        ToneCurveSettings rawOriginal,
        ToneCurveSettings initial,
        int index,
        double startX,
        double startY,
        ToneCurvePoint startPoint,
        bool isFine,
        bool hitExistingInterior,
        long startTickMs,
        bool pendingLegacyMaterialization,
        bool transactionBegun)
    {
        public ToneCurveInputConfiguration Config { get; } = config;
        public ToneCurveSettings RawOriginal { get; } = rawOriginal;
        public ToneCurveSettings Initial { get; } = initial;
        public int Index { get; } = index;
        public double StartX { get; } = startX;
        public double StartY { get; } = startY;
        public ToneCurvePoint AnchorPoint { get; set; } = startPoint;
        public double AnchorPointerX { get; set; } = startX;
        public double AnchorPointerY { get; set; } = startY;
        public double LastPointerX { get; set; } = startX;
        public double LastPointerY { get; set; } = startY;
        public bool IsFine { get; set; } = isFine;
        public double Scale => IsFine ? 0.25 : 1.0;
        public bool HitExistingInterior { get; } = hitExistingInterior;
        public long StartTickMs { get; } = startTickMs;
        public ToneCurvePoint LatestPoint { get; set; } = startPoint;
        public bool MovedSignificantly { get; set; }
        public bool RemovedByDragOut { get; set; }
        public bool PendingLegacyMaterialization { get; set; } = pendingLegacyMaterialization;
        public bool TransactionBegun { get; set; } = transactionBegun;
        public bool PublishedInteractive { get; set; }
        public ToneCurveSettings LatestCurve { get; set; } = initial;
    }

    private sealed record ArmedDelete(object? Scope, int Index, ToneCurvePoint Point, long TickMs);

    private readonly Func<long> nowMs;
    private DragState? active;
    private ArmedDelete? armedDelete;

    public ToneCurveInputConfiguration? Configuration { get; private set; }
    public bool IsActive => active != null;
    public bool IsFineActive => active?.IsFine == true;

    public ToneCurveInputSession(Func<long>? nowMs = null)
    {
        this.nowMs = nowMs ?? (() => Environment.TickCount64);
    }

    public void Configure(ToneCurveInputConfiguration next)
    {
        if (Configuration is { } old)
        {
            if (!Equals(old.Scope, next.Scope) || !next.Enabled)
            {
                armedDelete = null;
                Cancel();
            }
            else if (old.Fine != next.Fine && active != null)
            {
                SetFine(next.Fine);
            }
        }
        Configuration = next;
    }

    /// <summary>拖动中途按下或松开 Alt / Shift 时只重设锚点切换速度，绝不取消拖动也不跳变。</summary>
    public void SetFine(bool fine)
    {
        if (active is not { } drag) return;
        var effectiveFine = fine || drag.Config.Fine;
        if (drag.IsFine == effectiveFine) return;
        if (!drag.RemovedByDragOut)
        {
            drag.AnchorPoint = drag.LatestPoint;
            drag.AnchorPointerX = drag.LastPointerX;
            drag.AnchorPointerY = drag.LastPointerY;
        }
        drag.IsFine = effectiveFine;
    }

    public int? HitPointIndex(double x, double y, double toleranceX, double toleranceY)
    {
        if (Configuration is not { } config || !double.IsFinite(x) || !double.IsFinite(y) || toleranceX <= 0 || toleranceY <= 0)
            return null;
        var current = config.Read();
        var pts = current.Mode == ToneCurveMode.Custom
            ? current.Points
            : (Math.Abs(config.ReadLegacyPercent()) > 1e-6 ? [] : ToneCurveShape.Identity.Points);
        if (pts.Count == 0) return null;
        var bestIdx = -1;
        var bestDist = double.PositiveInfinity;
        for (var i = 0; i < pts.Count; i++)
        {
            var d = Distance(pts[i], x, y, toleranceX, toleranceY);
            if (d < bestDist)
            {
                bestDist = d;
                bestIdx = i;
            }
        }
        return bestIdx >= 0 && bestDist <= 1.0 ? bestIdx : null;
    }

    public int? HitInteriorPointIndex(double x, double y, double toleranceX, double toleranceY)
    {
        if (Configuration is not { } config ||
            HitPointIndex(x, y, toleranceX, toleranceY) is not { } idx)
            return null;
        var current = config.Read();
        return current.Mode == ToneCurveMode.Custom && current.IsInterior(idx) ? idx : null;
    }

    public bool Begin(double x, double y, double toleranceX, double toleranceY, bool fine = false, int clickCount = 1, long? nowMsOverride = null)
    {
        if (active != null || Configuration is not { } config || !config.Enabled || !config.IsCurrent() ||
            !double.IsFinite(x) || !double.IsFinite(y) || toleranceX <= 0 || toleranceY <= 0 || !config.Prepare())
            return false;

        var timestamp = nowMsOverride ?? nowMs();
        var armed = armedDelete;
        armedDelete = null;

        var rawOriginal = config.Read();
        bool convertedLegacy;
        ToneCurveSettings original;
        if (rawOriginal.Mode == ToneCurveMode.Legacy)
        {
            var legacyPct = config.ReadLegacyPercent();
            convertedLegacy = Math.Abs(legacyPct) > 1e-6;
            var shape = convertedLegacy
                ? ToneCurveShape.FromLegacySCurve(legacyPct, config.IsHdr)
                : ToneCurveShape.Identity;
            original = rawOriginal.Replacing(ToneCurveChannel.Rgb, shape);
        }
        else
        {
            original = rawOriginal;
            convertedLegacy = false;
        }

        if (!convertedLegacy &&
            armed is not null &&
            Equals(armed.Scope, config.Scope) &&
            (clickCount >= 2 || (timestamp >= armed.TickMs && timestamp - armed.TickMs <= DoubleClickDeleteWindowMs)) &&
            armed.Index >= 0 && armed.Index < original.Points.Count &&
            original.IsInterior(armed.Index) &&
            original.Points[armed.Index] == armed.Point &&
            Distance(armed.Point, x, y, toleranceX, toleranceY) <= 1.0)
        {
            var removed = original.Removing(armed.Index);
            if (removed == original || !config.Begin()) { config.Cancel(); return false; }
            config.Select(SelectionAfterRemoving(armed.Index, removed));
            config.Change(removed, false);
            config.End();
            return false;
        }

        var nearestIdx = -1;
        var nearestDist = double.PositiveInfinity;
        for (var i = 0; i < original.Points.Count; i++)
        {
            var d = Distance(original.Points[i], x, y, toleranceX, toleranceY);
            if (d < nearestDist) { nearestDist = d; nearestIdx = i; }
        }

        var initial = original;
        int index;
        bool hitExistingNode;
        bool hitExistingInterior;
        if (nearestIdx >= 0 && nearestDist <= 1.0)
        {
            index = nearestIdx;
            hitExistingNode = true;
            hitExistingInterior = !convertedLegacy && original.IsInterior(index);
        }
        else
        {
            var clampedX = Math.Clamp(x, 0.0, 1.0);
            double curveY;
            if (config.EvaluateY != null)
                curveY = config.EvaluateY(rawOriginal, clampedX);
            else if (convertedLegacy && !config.IsHdr)
                curveY = ToneCurveShape.EvaluateSdrLegacySCurve(clampedX, config.ReadLegacyPercent());
            else
                curveY = FallbackEvaluateY(original, clampedX);
            initial = original.Inserting(clampedX, curveY);
            if (initial == original) return false;
            index = -1;
            for (var i = 0; i < initial.Points.Count; i++)
            {
                if (initial.Points[i].X == clampedX) { index = i; break; }
            }
            if (index < 0) return false;
            hitExistingNode = false;
            hitExistingInterior = false;
        }

        var startPoint = initial.Points[index];
        var effectiveFine = fine || config.Fine;
        // 旧 S 曲线仅点在 5 个节点之一且尚未移动时，暂不换算也不开启撤销事务；一旦拖动才换算并合并为一步撤销。
        if (convertedLegacy && hitExistingNode)
        {
            active = new DragState(
                config, rawOriginal, initial, index, x, y, startPoint,
                effectiveFine, hitExistingInterior: false, timestamp,
                pendingLegacyMaterialization: true, transactionBegun: false);
            return true;
        }

        if (!config.Begin()) { config.Cancel(); return false; }
        if (convertedLegacy) config.ClearLegacy();
        config.Select(index);
        var state = new DragState(
            config, rawOriginal, initial, index, x, y, startPoint,
            effectiveFine, hitExistingInterior, timestamp,
            pendingLegacyMaterialization: false, transactionBegun: true);
        active = state;
        if (initial != rawOriginal)
        {
            state.PublishedInteractive = true;
            state.LatestCurve = initial;
            config.Change(initial, true);
        }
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

        if (drag.PendingLegacyMaterialization)
        {
            if (x == drag.StartX && y == drag.StartY) return;
            if (!drag.Config.Begin())
            {
                active = null;
                drag.Config.Cancel();
                return;
            }
            drag.Config.ClearLegacy();
            drag.Config.Select(drag.Index);
            drag.LatestCurve = drag.RawOriginal;
            drag.PendingLegacyMaterialization = false;
            drag.TransactionBegun = true;
        }

        if (drag.Initial.IsInterior(drag.Index) && IsOutsideDeleteBounds(x, y))
        {
            var removed = drag.Initial.Removing(drag.Index);
            drag.RemovedByDragOut = true;
            drag.Config.Select(SelectionAfterRemoving(drag.Index, removed));
            if (removed != drag.LatestCurve)
            {
                drag.PublishedInteractive = true;
                drag.LatestCurve = removed;
                drag.Config.Change(removed, true);
            }
            return;
        }

        var wasRemoved = drag.RemovedByDragOut;
        drag.RemovedByDragOut = false;
        var targetX = drag.AnchorPoint.X + (x - drag.AnchorPointerX) * drag.Scale;
        var targetY = drag.AnchorPoint.Y + (y - drag.AnchorPointerY) * drag.Scale;
        var moved = drag.Initial.Moving(drag.Index, targetX, targetY);
        drag.LatestPoint = moved.Points[drag.Index];
        if (wasRemoved) drag.Config.Select(drag.Index);
        if (moved != drag.LatestCurve)
        {
            drag.PublishedInteractive = true;
            drag.LatestCurve = moved;
            drag.Config.Change(moved, true);
        }
    }

    public void End()
    {
        if (active is not { } drag) return;
        active = null;
        if (!drag.TransactionBegun)
        {
            armedDelete = null;
            return;
        }
        armedDelete = drag.HitExistingInterior && !drag.MovedSignificantly && !drag.RemovedByDragOut
            ? new ArmedDelete(drag.Config.Scope, drag.Index, drag.LatestPoint, drag.StartTickMs)
            : null;
        if (drag.Config.IsCurrent())
        {
            if (drag.PublishedInteractive)
                drag.Config.Change(drag.LatestCurve, false);
            drag.Config.End();
        }
    }

    public void Cancel()
    {
        armedDelete = null;
        if (active is not { } drag) return;
        active = null;
        if (drag.TransactionBegun && drag.Config.IsCurrent())
            drag.Config.Cancel();
    }

    public bool RemovePoint(int index)
    {
        Cancel();
        armedDelete = null;
        if (Configuration is not { } config || !config.Enabled || !config.IsCurrent() || !config.Prepare())
            return false;
        var original = config.Read();
        if (original.Mode != ToneCurveMode.Custom || !original.IsInterior(index)) return false;
        var removed = original.Removing(index);
        if (removed == original || !config.Begin()) { config.Cancel(); return false; }
        config.Select(SelectionAfterRemoving(index, removed));
        config.Change(removed, false);
        config.End();
        return true;
    }

    /// <summary>Ctrl+左右方向键在现有控制点之间切换选中项（无鼠标选点）。</summary>
    public bool CycleSelection(int direction)
    {
        armedDelete = null;
        if (active != null || direction == 0 || Configuration is not { } config || !config.Enabled || !config.IsCurrent())
            return false;
        var raw = config.Read();
        if (raw.Mode == ToneCurveMode.Legacy && Math.Abs(config.ReadLegacyPercent()) > 1e-6)
            return false;
        var count = raw.Mode == ToneCurveMode.Custom ? raw.Points.Count : ToneCurveShape.Identity.Points.Count;
        if (count <= 0) return false;
        int next;
        if (config.Selected() is { } cur && cur >= 0 && cur < count)
            next = Math.Clamp(cur + (direction > 0 ? 1 : -1), 0, count - 1);
        else
            next = direction > 0 ? 0 : count - 1;
        config.Select(next);
        return true;
    }

    /// <summary>键盘方向键与 Delete：普通步长 1/255，按住 Shift 粗步长 10/255；未选中任何点时忽略。</summary>
    public bool Key(double horizontal = 0, double vertical = 0, bool coarse = false, bool remove = false)
    {
        armedDelete = null;
        if (active != null || Configuration is not { } config || !config.Enabled || !config.IsCurrent() ||
            config.Selected() is not { } selected || !config.Prepare())
            return false;

        var rawOriginal = config.Read();
        ToneCurveSettings original;
        if (rawOriginal.Mode == ToneCurveMode.Legacy)
        {
            if (Math.Abs(config.ReadLegacyPercent()) > 1e-6) return false;
            original = rawOriginal.Replacing(ToneCurveChannel.Rgb, ToneCurveShape.Identity);
        }
        else
        {
            original = rawOriginal;
        }
        if (original.Mode != ToneCurveMode.Custom || selected < 0 || selected >= original.Points.Count)
            return false;
        if (remove)
        {
            if (!original.IsInterior(selected)) return false;
        }
        else
        {
            if ((horizontal == 0 && vertical == 0) ||
                (horizontal != 0 && !original.CanMoveX(selected)) ||
                (vertical != 0 && !original.CanMoveY(selected)))
                return false;
        }

        var pt = original.Points[selected];
        var step = coarse ? CoarseKeyStep : NormalKeyStep;
        var next = remove
            ? original.Removing(selected)
            : original.Moving(selected, pt.X + horizontal * step, pt.Y + vertical * step);
        if (next == original || !config.Begin()) return false;
        if (remove)
            config.Select(SelectionAfterRemoving(selected, next));
        config.Change(next, false);
        config.End();
        return true;
    }

    private static int? SelectionAfterRemoving(int index, ToneCurveSettings curve) =>
        curve.Master.IsIdentity || curve.Points.Count == 0
            ? null
            : Math.Min(index, Math.Max(0, curve.Points.Count - 1));

    private static double Distance(ToneCurvePoint p, double x, double y, double tx, double ty)
    {
        var dx = (p.X - x) / tx;
        var dy = (p.Y - y) / ty;
        return dx * dx + dy * dy;
    }
}
