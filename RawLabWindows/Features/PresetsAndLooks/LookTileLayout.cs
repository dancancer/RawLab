using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;

namespace RawLab.Windows;

/// <summary>大师配方与胶片外观卡片的统一尺寸定义，避免两栏各自写死尺寸。</summary>
internal static class LookTileLayout
{
    internal const int Columns = 3;
    internal const double PreviewAspectRatio = 4.0 / 3.0;
    internal const double PreviewCornerRadius = 3.0;
    internal const double FallbackArtworkSize = 46.0;
    internal const double FallbackIconWidth = 28.0;
    internal const double DefaultPreviewWidth = 80.0;
    internal static readonly Thickness CardPadding = new(3, 5, 3, 5);
}

/// <summary>固定 4:3 宽高比并带圆角裁切的铺满容器：出图前后保持外框尺寸严格一致，不引起卡片跳动。</summary>
internal sealed class LookPreviewFrame : Decorator
{
    public double AspectRatio { get; set; } = LookTileLayout.PreviewAspectRatio;
    public double CornerRadius { get; set; } = LookTileLayout.PreviewCornerRadius;
    public double DefaultWidth { get; set; } = LookTileLayout.DefaultPreviewWidth;

    private Size lastClipSize;
    private double lastClipRadius = double.NaN;

    public LookPreviewFrame()
    {
        ClipToBounds = true;
        HorizontalAlignment = HorizontalAlignment.Stretch;
    }

    protected override Size MeasureOverride(Size constraint)
    {
        var ratio = AspectRatio > 0 ? AspectRatio : LookTileLayout.PreviewAspectRatio;
        var width = double.IsFinite(constraint.Width) && constraint.Width > 0
            ? constraint.Width
            : DefaultWidth;
        var height = width / ratio;
        if (double.IsFinite(constraint.Height) && constraint.Height > 0 && height > constraint.Height)
        {
            height = constraint.Height;
            width = height * ratio;
        }
        var box = new Size(width, height);
        Child?.Measure(box);
        return box;
    }

    protected override Size ArrangeOverride(Size arrangeSize)
    {
        var ratio = AspectRatio > 0 ? AspectRatio : LookTileLayout.PreviewAspectRatio;
        var width = Math.Max(0, arrangeSize.Width);
        var height = Math.Max(0, Math.Min(arrangeSize.Height, width / ratio));
        var finalSize = new Size(width, height);
        Child?.Arrange(new Rect(finalSize));
        UpdateClip(finalSize);
        return finalSize;
    }

    private void UpdateClip(Size size)
    {
        if (size.Width <= 0 || size.Height <= 0)
        {
            Clip = null;
            lastClipSize = default;
            return;
        }
        var radius = Math.Max(0, CornerRadius);
        if (lastClipSize == size && lastClipRadius.Equals(radius))
            return;
        lastClipSize = size;
        lastClipRadius = radius;
        var geometry = new RectangleGeometry(new Rect(size), radius, radius);
        geometry.Freeze();
        Clip = geometry;
    }
}
