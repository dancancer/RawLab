using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace RawLab.Windows;

internal sealed partial class RenderEngine
{
    /// <summary>识别主体用的图。取消 <paramref name="token"/> 会中断出图。</summary>
    internal SubjectMaskPicture RenderSubjectPicture(string path, Adjustments settings, CancellationToken token)
    {
        var neutral = CanonicalEditRecipe.SubjectPictureSettings(PrepareRecipe(path, settings).Settings, PhotoInput.IsRaster(path));
        SetCancellation(token);
        // interactive 是拖动滑块时的快速出图：尺寸和位置相同，只是 RAW 按一半分辨率解码。
        BitmapSource image = Render(path, neutral, lut: null, SubjectMaskPicture.MaxLongEdge, interactive: true,
            statistics: false, clipping: false, viewportPreview: true, allowSurface: false)!.Image!;
        if (image.Format != PixelFormats.Bgra32 && image.Format != PixelFormats.Pbgra32 && image.Format != PixelFormats.Bgr32)
            image = new FormatConvertedBitmap(image, PixelFormats.Bgra32, null, 0);
        var stride = image.PixelWidth * 4;
        var pixels = new byte[stride * image.PixelHeight];
        image.CopyPixels(pixels, stride, 0);
        return new(pixels, image.PixelWidth, image.PixelHeight, stride);
    }
}
