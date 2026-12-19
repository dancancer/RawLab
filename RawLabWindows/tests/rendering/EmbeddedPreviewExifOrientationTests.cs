using System;
using System.IO;
using System.Text;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class EmbeddedPreviewExifOrientationTests
{
    private static byte[] BuildApp1ExifSegment(ushort orientation, bool littleEndian, ushort fieldType = 3)
    {
        using var tiff = new MemoryStream();
        void WriteU16(ushort v)
        {
            if (littleEndian)
            {
                tiff.WriteByte((byte)(v & 0xFF));
                tiff.WriteByte((byte)(v >> 8));
            }
            else
            {
                tiff.WriteByte((byte)(v >> 8));
                tiff.WriteByte((byte)(v & 0xFF));
            }
        }
        void WriteU32(uint v)
        {
            if (littleEndian)
            {
                tiff.WriteByte((byte)(v & 0xFF));
                tiff.WriteByte((byte)((v >> 8) & 0xFF));
                tiff.WriteByte((byte)((v >> 16) & 0xFF));
                tiff.WriteByte((byte)((v >> 24) & 0xFF));
            }
            else
            {
                tiff.WriteByte((byte)((v >> 24) & 0xFF));
                tiff.WriteByte((byte)((v >> 16) & 0xFF));
                tiff.WriteByte((byte)((v >> 8) & 0xFF));
                tiff.WriteByte((byte)(v & 0xFF));
            }
        }

        tiff.WriteByte(littleEndian ? (byte)'I' : (byte)'M');
        tiff.WriteByte(littleEndian ? (byte)'I' : (byte)'M');
        WriteU16(0x002A);
        WriteU32(8); // IFD0 offset
        WriteU16(2); // 2 directory entries

        // Unrelated tag 0x010F (Make) before 0x0112
        WriteU16(0x010F);
        WriteU16(2);
        WriteU32(2);
        WriteU32(0x00580000);

        // Tag 0x0112 (Orientation)
        WriteU16(0x0112);
        WriteU16(fieldType);
        WriteU32(1);
        if (fieldType == 1)
        {
            tiff.WriteByte((byte)orientation);
            tiff.WriteByte(0);
            tiff.WriteByte(0);
            tiff.WriteByte(0);
        }
        else if (fieldType == 3)
        {
            WriteU16(orientation);
            WriteU16(0);
        }
        else
        {
            WriteU32(orientation);
        }
        WriteU32(0); // Next IFD = 0

        var tiffBytes = tiff.ToArray();
        var payloadLen = 6 + tiffBytes.Length;
        var segLen = payloadLen + 2;
        using var seg = new MemoryStream();
        seg.WriteByte(0xFF);
        seg.WriteByte(0xE1);
        seg.WriteByte((byte)(segLen >> 8));
        seg.WriteByte((byte)(segLen & 0xFF));
        seg.Write("Exif\0\0"u8);
        seg.Write(tiffBytes, 0, tiffBytes.Length);
        return seg.ToArray();
    }

    private static byte[] InjectSegmentsAfterSoi(byte[] baseJpeg, params byte[][] segments)
    {
        Assert.True(baseJpeg.Length >= 4 && baseJpeg[0] == 0xFF && baseJpeg[1] == 0xD8);
        using var ms = new MemoryStream();
        ms.WriteByte(0xFF);
        ms.WriteByte(0xD8);
        foreach (var seg in segments)
            ms.Write(seg, 0, seg.Length);
        ms.Write(baseJpeg, 2, baseJpeg.Length - 2);
        return ms.ToArray();
    }

    private static byte[] CreateQuadrantJpeg(int width = 32, int height = 16)
    {
        // Top-Left: Red (255,0,0), Top-Right: Green (0,255,0),
        // Bottom-Left: Blue (0,0,255), Bottom-Right: Yellow (255,255,0).
        // Each quadrant is 16x8 (exact multiple of 8x8 JPEG MCU blocks) to avoid chroma bleed.
        var stride = width * 4;
        var pixels = new byte[stride * height];
        for (var y = 0; y < height; y++)
        {
            var bottom = y >= height / 2;
            for (var x = 0; x < width; x++)
            {
                var right = x >= width / 2;
                var idx = y * stride + x * 4;
                var (r, g, b) = (bottom, right) switch
                {
                    (false, false) => ((byte)240, (byte)20, (byte)20),   // Red
                    (false, true) => ((byte)20, (byte)230, (byte)20),    // Green
                    (true, false) => ((byte)20, (byte)30, (byte)240),    // Blue
                    (true, true) => ((byte)240, (byte)230, (byte)20),    // Yellow
                };
                pixels[idx] = b;
                pixels[idx + 1] = g;
                pixels[idx + 2] = r;
                pixels[idx + 3] = 255;
            }
        }
        var bmp = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        bmp.Freeze();
        var encoder = new JpegBitmapEncoder { QualityLevel = 100 };
        encoder.Frames.Add(BitmapFrame.Create(bmp));
        using var ms = new MemoryStream();
        encoder.Save(ms);
        return ms.ToArray();
    }

    private static string ClassifyPixel(BitmapSource image, int x, int y)
    {
        var converted = new FormatConvertedBitmap(image, PixelFormats.Bgra32, null, 0);
        var px = new byte[4];
        converted.CopyPixels(new Int32Rect(x, y, 1, 1), px, 4, 0);
        int b = px[0], g = px[1], r = px[2];
        if (r > 160 && g > 160 && b < 100) return "Yellow";
        if (r > 160 && g < 100 && b < 100) return "Red";
        if (g > 160 && r < 100 && b < 100) return "Green";
        if (b > 160 && r < 100 && g < 100) return "Blue";
        return $"Unknown({r},{g},{b})";
    }

    [Fact]
    [Trait("Category", "Model")]
    public void JpegApp1ExifOrientationParser_HandlesEndiannessXmpPrefixAndMalformedBuffers()
    {
        byte[] minimalJpeg = [0xFF, 0xD8, 0xFF, 0xD9];
        var xmpPayload = Encoding.ASCII.GetBytes("http://ns.adobe.com/xap/1.0/\0<xmp/>");
        var xmpLen = xmpPayload.Length + 2;
        var xmpApp1 = new byte[2 + 2 + xmpPayload.Length];
        xmpApp1[0] = 0xFF;
        xmpApp1[1] = 0xE1;
        xmpApp1[2] = (byte)(xmpLen >> 8);
        xmpApp1[3] = (byte)(xmpLen & 0xFF);
        Buffer.BlockCopy(xmpPayload, 0, xmpApp1, 4, xmpPayload.Length);

        for (ushort orientation = 1; orientation <= 8; orientation++)
        {
            foreach (var littleEndian in new[] { true, false })
            {
                foreach (ushort fieldType in new ushort[] { 1, 3, 4 })
                {
                    var exifSeg = BuildApp1ExifSegment(orientation, littleEndian, fieldType);
                    var withXmp = InjectSegmentsAfterSoi(minimalJpeg, xmpApp1, exifSeg);
                    Assert.Equal(orientation, RenderEngine.TryReadJpegExifOrientation(withXmp));
                }
            }
        }

        // Out-of-range EXIF values fall back to 1 safely.
        Assert.Equal(1, RenderEngine.TryReadJpegExifOrientation(InjectSegmentsAfterSoi(minimalJpeg, BuildApp1ExifSegment(0, true))));
        Assert.Equal(1, RenderEngine.TryReadJpegExifOrientation(InjectSegmentsAfterSoi(minimalJpeg, BuildApp1ExifSegment(9, false))));

        // Truncated, empty, and non-JPEG buffers never throw and return 1.
        Assert.Equal(1, RenderEngine.TryReadJpegExifOrientation(ReadOnlySpan<byte>.Empty));
        Assert.Equal(1, RenderEngine.TryReadJpegExifOrientation([0x89, 0x50, 0x4E, 0x47]));
        var validWithExif = InjectSegmentsAfterSoi(minimalJpeg, BuildApp1ExifSegment(6, false));
        for (var cut = 1; cut < validWithExif.Length; cut++)
        {
            var truncated = validWithExif.AsSpan(0, cut);
            var parsed = RenderEngine.TryReadJpegExifOrientation(truncated);
            Assert.InRange(parsed, 1, 8);
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void DecodeRawEmbeddedPreview_Kind1Flip0_AppliesExifOrientationAndSwapsTransposedDimensions() =>
        WpfTestHost.Run(() =>
        {
            var baseJpeg = CreateQuadrantJpeg(32, 16);

            // Expected corner colors (TopLeft, TopRight, BottomLeft, BottomRight) for source (TL=Red, TR=Green, BL=Blue, BR=Yellow)
            var cases = new (ushort Orientation, bool Transposed, string TL, string TR, string BL, string BR)[]
            {
                (1, false, "Red", "Green", "Blue", "Yellow"),
                (2, false, "Green", "Red", "Yellow", "Blue"),
                (3, false, "Yellow", "Blue", "Green", "Red"),
                (4, false, "Blue", "Yellow", "Red", "Green"),
                (5, true,  "Red", "Blue", "Green", "Yellow"),
                (6, true,  "Blue", "Red", "Yellow", "Green"),
                (7, true,  "Yellow", "Green", "Blue", "Red"),
                (8, true,  "Green", "Yellow", "Red", "Blue"),
            };

            foreach (var c in cases)
            {
                foreach (var littleEndian in new[] { true, false })
                {
                    var jpeg = InjectSegmentsAfterSoi(baseJpeg, BuildApp1ExifSegment(c.Orientation, littleEndian));
                    var preview = RenderEngine.DecodeRawEmbeddedPreview(
                        jpeg,
                        bufferWidth: 0,
                        bufferHeight: 0,
                        bufferStride: 0,
                        kind: 1,
                        flip: 0,
                        width: 5446,
                        height: 3624,
                        edge: 1600);

                    Assert.NotNull(preview.Image);
                    Assert.True(preview.Image!.IsFrozen);
                    if (c.Transposed)
                    {
                        Assert.Equal(3624, preview.Width);
                        Assert.Equal(5446, preview.Height);
                        Assert.Equal(16, preview.Image.PixelWidth);
                        Assert.Equal(32, preview.Image.PixelHeight);
                    }
                    else
                    {
                        Assert.Equal(5446, preview.Width);
                        Assert.Equal(3624, preview.Height);
                        Assert.Equal(32, preview.Image.PixelWidth);
                        Assert.Equal(16, preview.Image.PixelHeight);
                    }

                    var w = preview.Image.PixelWidth;
                    var h = preview.Image.PixelHeight;
                    Assert.Equal(c.TL, ClassifyPixel(preview.Image, w / 4, h / 4));
                    Assert.Equal(c.TR, ClassifyPixel(preview.Image, w * 3 / 4, h / 4));
                    Assert.Equal(c.BL, ClassifyPixel(preview.Image, w / 4, h * 3 / 4));
                    Assert.Equal(c.BR, ClassifyPixel(preview.Image, w * 3 / 4, h * 3 / 4));
                }
            }

            // Non-zero LibRaw flip (e.g. Sony ARW where LibRaw already populated flip=6 and swapped width/height) must NOT double-rotate.
            var alreadyFlippedJpeg = InjectSegmentsAfterSoi(baseJpeg, BuildApp1ExifSegment(6, littleEndian: true));
            var librawFlipped = RenderEngine.DecodeRawEmbeddedPreview(
                alreadyFlippedJpeg,
                bufferWidth: 0,
                bufferHeight: 0,
                bufferStride: 0,
                kind: 1,
                flip: 6,
                width: 3624,
                height: 5446,
                edge: 1600);
            Assert.NotNull(librawFlipped.Image);
            Assert.Equal(3624, librawFlipped.Width);
            Assert.Equal(5446, librawFlipped.Height);
            Assert.Equal(16, librawFlipped.Image!.PixelWidth);
            Assert.Equal(32, librawFlipped.Image.PixelHeight);
            Assert.Equal("Blue", ClassifyPixel(librawFlipped.Image, 4, 8));
            Assert.Equal("Red", ClassifyPixel(librawFlipped.Image, 12, 8));
        });
}
