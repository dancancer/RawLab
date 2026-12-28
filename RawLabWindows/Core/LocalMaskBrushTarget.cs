namespace RawLab.Windows;

/// <summary>
/// 选中图像蒙版时可以直接在画布上涂抹，识别出的蒙版数据不变。笔画存进图层末尾的“添加”和“减去”画笔组件，
/// 放在最后才能保证新的一笔总是生效；画笔满了就在后面再接一个。规则与 LocalMaskBrushTarget.swift 相同。
/// </summary>
internal static class LocalMaskBrushTarget
{
    /// <summary>写进的组件，和还要从中擦掉同一笔的“减去”组件：让先前去掉的区域重新可见。</summary>
    private sealed record Target(IReadOnlyList<LocalMaskComponent> Components, int Index, int? Restore)
    {
        /// <summary>每个写入位置至少要能放下 2 个点，否则一笔没法精简到剩余额度以内。</summary>
        internal int PointBudget(LocalMaskStackSettings stack) =>
            (LocalMaskLimits.MaxBrushPointsPerLayer - stack.Layers.Sum(l => l.TotalBrushPoints)) / (Restore == null ? 1 : 2);
    }

    /// <summary>图像蒙版已经不能再画时为 true，面板据此说明原因。</summary>
    internal static bool IsFull(LocalMaskStackSettings stack, int layerIndex, bool erase) =>
        Find(stack.Layers[layerIndex], erase) is not { } target || target.PointBudget(stack) < 2;

    /// <summary>把一笔写进蒙版栈，<see cref="LocalMaskBrushStroke.Erase"/> 是用户选的绘制或擦除；放不下时返回 null。</summary>
    internal static LocalMaskStackSettings? Paint(LocalMaskStackSettings stack, int layerIndex, LocalMaskBrushStroke stroke)
    {
        var layer = stack.Layers[layerIndex];
        if (Find(layer, stroke.Erase) is not { } target || target.PointBudget(stack) is var budget && budget < 2) return null;
        var points = LocalMaskCanvasMath.DecimateMaskStrokePoints(stroke.Points, Math.Min(LocalMaskLimits.MaxBrushPointsPerStroke, budget));
        var components = target.Components.ToList();
        Append(target.Index, erase: false);
        if (target.Restore is { } restore) Append(restore, erase: true);
        var layers = stack.Layers.ToList();
        layers[layerIndex] = layer.With(components: components);
        var next = new LocalMaskStackSettings(layers);
        return next.IsValid ? next : null;

        void Append(int index, bool erase)
        {
            var written = new LocalMaskBrushStroke(points, stroke.Radius, stroke.Feather, stroke.Flow, stroke.Density, stroke.AutoMask, erase);
            components[index] = components[index].With(brush: new([.. components[index].Brush!.Strokes, written]));
        }
    }

    private static Target? Find(LocalMaskLayer layer, bool erase)
    {
        var components = layer.Components;
        var last = components.Count - 1;
        var removal = IsPlainBrush(last, LocalMaskOp.Subtract) ? last : (int?)null;
        // 图层反转后，扩大选区要靠“减去”组件。
        if (erase != layer.Inverted)
            return removal is { } index && HasRoom(index) ? new(components, index, null) : Appended(LocalMaskOp.Subtract);
        var addition = removal is null ? last : last - 1;
        if (!IsPlainBrush(addition, LocalMaskOp.Add) || !HasRoom(addition) || removal is { } full && !HasRoom(full))
            return Appended(LocalMaskOp.Add);
        return new(components, addition, removal is { } erased && components[erased].Brush!.Strokes.Count > 0 ? erased : null);

        bool IsPlainBrush(int index, LocalMaskOp op) =>
            index >= 0 && components[index] is { Kind: LocalMaskComponentKind.Brush, Enabled: true, Inverted: false, Opacity: 100 } brush && brush.Op == op;
        bool HasRoom(int index) => components[index].Brush!.Strokes.Count < LocalMaskLimits.MaxBrushStrokesPerComponent;
        Target? Appended(LocalMaskOp op) => components.Count >= LocalMaskLimits.MaxComponentsPerLayer
            ? null
            : new([.. components, LocalMaskComponent.CreateDefault(LocalMaskComponentKind.Brush).With(op: op)], components.Count, null);
    }
}
