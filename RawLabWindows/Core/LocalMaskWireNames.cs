namespace RawLab.Windows;

internal static partial class LocalMaskValidation
{
    internal static string WireKind(LocalMaskComponentKind kind) => kind switch
    {
        LocalMaskComponentKind.LinearGradient => "linear_gradient",
        LocalMaskComponentKind.RadialGradient => "radial_gradient",
        LocalMaskComponentKind.Brush => "brush",
        LocalMaskComponentKind.LuminanceRange => "luminance_range",
        LocalMaskComponentKind.ColorRange => "color_range",
        LocalMaskComponentKind.LowSatProtect => "low_sat_protect",
        LocalMaskComponentKind.Raster => "raster",
        _ => throw new ArgumentOutOfRangeException(nameof(kind))
    };

    internal static LocalMaskComponentKind ParseKind(string value) => value switch
    {
        "linear_gradient" => LocalMaskComponentKind.LinearGradient,
        "radial_gradient" => LocalMaskComponentKind.RadialGradient,
        "brush" => LocalMaskComponentKind.Brush,
        "luminance_range" => LocalMaskComponentKind.LuminanceRange,
        "color_range" => LocalMaskComponentKind.ColorRange,
        "low_sat_protect" => LocalMaskComponentKind.LowSatProtect,
        "raster" => LocalMaskComponentKind.Raster,
        _ => throw new InvalidDataException($"Unknown local mask component kind: {value}")
    };

    internal static string WireOp(LocalMaskOp op) => op switch
    {
        LocalMaskOp.Add => "add",
        LocalMaskOp.Subtract => "subtract",
        LocalMaskOp.Intersect => "intersect",
        _ => throw new ArgumentOutOfRangeException(nameof(op))
    };

    internal static LocalMaskOp ParseOp(string value) => value switch
    {
        "add" => LocalMaskOp.Add,
        "subtract" => LocalMaskOp.Subtract,
        "intersect" => LocalMaskOp.Intersect,
        _ => throw new InvalidDataException($"Unknown local mask op: {value}")
    };
}
