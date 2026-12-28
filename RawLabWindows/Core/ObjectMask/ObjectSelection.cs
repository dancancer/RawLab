namespace RawLab.Windows;

/// <summary>蒙版坐标 0..1 里的矩形：镜头校正之后、裁剪旋转透视之前，左上原点。</summary>
internal readonly record struct ObjectBox(double X0, double Y0, double X1, double Y1)
{
    internal ObjectBox? StandardizeAndClamp()
    {
        if (!double.IsFinite(X0) || !double.IsFinite(Y0) || !double.IsFinite(X1) || !double.IsFinite(Y1)) return null;
        var minX = Math.Clamp(Math.Min(X0, X1), 0.0, 1.0);
        var minY = Math.Clamp(Math.Min(Y0, Y1), 0.0, 1.0);
        var maxX = Math.Clamp(Math.Max(X0, X1), 0.0, 1.0);
        var maxY = Math.Clamp(Math.Max(Y0, Y1), 0.0, 1.0);
        return maxX > minX && maxY > minY ? new(minX, minY, maxX, maxY) : null;
    }
}

/// <summary>用户画的框和点的点。坐标是蒙版坐标 0..1：镜头校正之后、裁剪旋转透视之前，左上原点。</summary>
internal sealed class ObjectPrompt : IEquatable<ObjectPrompt>
{
    internal readonly record struct Point
    {
        internal double X { get; }
        internal double Y { get; }
        internal bool Add { get; }

        internal Point(double x, double y, bool add)
        {
            X = Math.Clamp(x, 0.0, 1.0);
            Y = Math.Clamp(y, 0.0, 1.0);
            Add = add;
        }
    }

    /// <summary>模型一次最多接受这么多点。</summary>
    internal const int MaxPoints = 30;
    internal static readonly ObjectPrompt Empty = new();

    internal ObjectBox? Box { get; }
    internal IReadOnlyList<Point> Points { get; }

    internal ObjectPrompt(ObjectBox? box = null, IReadOnlyList<Point>? points = null)
    {
        Box = box;
        Points = points is { Count: > 0 } ? [.. points] : [];
    }

    /// <summary>只有「去」点时模型会选到不相干的地方，当作还没有开始。</summary>
    internal bool IsEmpty => Box == null && !Points.Any(p => p.Add);

    public bool Equals(ObjectPrompt? other) =>
        other != null && Nullable.Equals(Box, other.Box) && Points.SequenceEqual(other.Points);

    public override bool Equals(object? obj) => Equals(obj as ObjectPrompt);

    public override int GetHashCode()
    {
        var hash = new HashCode();
        hash.Add(Box);
        foreach (var point in Points) hash.Add(point);
        return hash.ToHashCode();
    }
}

/// <summary>识别出来的一张蒙版。</summary>
internal sealed class ObjectSelection(LocalMaskRasterParams raster, byte[] coverage, bool hasFineEdge)
    : IEquatable<ObjectSelection>
{
    internal LocalMaskRasterParams Raster { get; } = raster;
    /// <summary>与 <see cref="Raster"/> 相同的蒙版，一个像素一个字节。</summary>
    internal byte[] Coverage { get; } = coverage;
    /// <summary>false 表示边缘没能修细，还是粗选区的边。</summary>
    internal bool HasFineEdge { get; } = hasFineEdge;

    /// <summary>蒙版坐标里的这一点选中了没有。界面按它决定下一次点是加还是去。</summary>
    internal bool Contains(double x, double y)
    {
        var rect = Raster.Rect;
        var u = (x - rect.X0) / (rect.X1 - rect.X0);
        var v = (y - rect.Y0) / (rect.Y1 - rect.Y0);
        if (u is < 0 or > 1 || v is < 0 or > 1) return false;
        var column = Math.Min((int)(u * Raster.Width), Raster.Width - 1);
        var row = Math.Min((int)(v * Raster.Height), Raster.Height - 1);
        var index = row * Raster.Width + column;
        return (uint)index < (uint)Coverage.Length && Coverage[index] >= 128;
    }

    public bool Equals(ObjectSelection? other) =>
        other != null &&
        Raster.Equals(other.Raster) &&
        HasFineEdge == other.HasFineEdge &&
        Coverage.AsSpan().SequenceEqual(other.Coverage);

    public override bool Equals(object? obj) => Equals(obj as ObjectSelection);

    public override int GetHashCode() => HashCode.Combine(Raster, HasFineEdge, Coverage.Length);
}

/// <summary>识别用的是哪张照片的哪种画面。其中一项变了，画面内容就会移动，旧的框、点和蒙版都对不上。</summary>
internal sealed record ObjectMaskPhoto(long OpenRevision, string Lens, X3fMode X3fMode);

internal enum ObjectMaskFailure
{
    ModelMissing,
    Unsupported,
    OutOfMemory,
    DeviceMissing,
    MaskTooLarge,
    Cancelled,
    Failed
}

internal readonly record struct ObjectSelectResult(ObjectSelection? Selection = null, ObjectMaskFailure? Failure = null)
{
    internal bool IsFailure => Failure != null;
    internal static ObjectSelectResult Ok(ObjectSelection? selection) => new(Selection: selection);
    internal static ObjectSelectResult Fail(ObjectMaskFailure failure) => new(Failure: failure);
}

internal static class ObjectMaskStackExtensions
{
    internal const long MinimumObjectMaskPixels = 512L * 512L;
    internal const long MinimumObjectMaskChars = 32_768L;

    /// <summary>蒙版栈里还剩多少栅格额度（像素和 base64 字符）。</summary>
    internal static (long Pixels, long Characters) FreeRasterBudget(this LocalMaskStackSettings stack)
    {
        long usedPixels = 0, usedChars = 0;
        foreach (var raster in stack.Layers.SelectMany(l => l.Components).Select(c => c.Raster))
        {
            if (raster == null) continue;
            usedPixels += (long)raster.Width * raster.Height;
            usedChars += raster.Data.Length;
        }
        return (Math.Max(0L, LocalMaskRasterParams.MaxStackPixels - usedPixels),
                Math.Max(0L, LocalMaskRasterParams.MaxStackDataChars - usedChars));
    }

    /// <summary>识别出来的蒙版都来自「选择物体」，没有一个是主体。</summary>
    internal static bool SelectsOnlyObjects(this LocalMaskStackSettings stack)
    {
        var hasObject = false;
        foreach (var source in stack.Layers.SelectMany(l => l.Components).Select(c => c.Raster?.Source))
        {
            if (source == null) continue;
            if (source.Contains("/subject/", StringComparison.Ordinal)) return false;
            if (source.Contains("/object/", StringComparison.Ordinal)) hasObject = true;
        }
        return hasObject;
    }

    /// <summary>还能不能再加一个物体：图层没满，剩下的额度放得下一张长边 512 的蒙版。</summary>
    internal static bool HasRoomForObjectMask(this LocalMaskStackSettings stack)
    {
        var (pixels, chars) = stack.FreeRasterBudget();
        return stack.Layers.Count < LocalMaskLimits.MaxLayers &&
               pixels >= MinimumObjectMaskPixels &&
               chars >= MinimumObjectMaskChars;
    }
}
