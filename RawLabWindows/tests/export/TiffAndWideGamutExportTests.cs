using System.Buffers.Binary;
using System.IO;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

public sealed class TiffAndWideGamutExportTests
{
    private static string FixtureRaw()
    {
        var configured = Environment.GetEnvironmentVariable("RAWLAB_TEST_RAW");
        if (!string.IsNullOrWhiteSpace(configured) && File.Exists(configured))
            return Path.GetFullPath(configured);
        return TestInputs.AiWindowRaw();
    }

    [StaFact]
    [Trait("Category", "Native")]
    [Trait("Suite", "editing")]
    public void NativeRenderEngineExports16BitCompressedTiffAndWideGamutOutputs()
    {
        var raw = FixtureRaw();
        var root = Path.Combine(TestInputs.Results("tiff-wide-gamut"), Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            using var engine = new RenderEngine(0);
            var settings = new Adjustments();

            var srgbDeflate = Path.Combine(root, "out-srgb-deflate.tif");
            engine.Render(
                raw,
                settings,
                null,
                0,
                output: srgbDeflate,
                longEdge: 128,
                formatOverride: ExportFormat.Tiff,
                tiffCompression: TiffCompression.Deflate,
                exportColorSpace: ExportColorSpace.Srgb);

            var p3Lzw = Path.Combine(root, "out-p3-lzw.tif");
            engine.Render(
                raw,
                settings,
                null,
                0,
                output: p3Lzw,
                longEdge: 128,
                formatOverride: ExportFormat.Tiff,
                tiffCompression: TiffCompression.Lzw,
                exportColorSpace: ExportColorSpace.DisplayP3);

            var deflateBytes = File.ReadAllBytes(srgbDeflate);
            var lzwBytes = File.ReadAllBytes(p3Lzw);
            Assert.True(deflateBytes.Length > 256);
            Assert.True(lzwBytes.Length > 256);
            Assert.NotEqual(deflateBytes, lzwBytes);
            AssertTiff16BitAndCompression(deflateBytes, expectedCompression: 8, requireIcc: true);
            AssertTiff16BitAndCompression(lzwBytes, expectedCompression: 5, requireIcc: true);

            using (var stream = File.OpenRead(srgbDeflate))
            {
                var frame = new TiffBitmapDecoder(stream, BitmapCreateOptions.PreservePixelFormat, BitmapCacheOption.OnLoad).Frames[0];
                Assert.Equal(PixelFormats.Rgb48, frame.Format);
                Assert.Equal(128, Math.Max(frame.PixelWidth, frame.PixelHeight));
            }

            // Wide-gamut JPEG & PNG exports (+ ExifTool ColorSpace=65535 verification)
            var srgbJpeg = Path.Combine(root, "out-srgb.jpg");
            var p3Jpeg = Path.Combine(root, "out-p3.jpg");
            var srgbPng = Path.Combine(root, "out-srgb.png");
            var proPhotoPng = Path.Combine(root, "out-prophoto.png");
            engine.Render(
                raw,
                settings,
                null,
                0,
                output: srgbJpeg,
                longEdge: 128,
                formatOverride: ExportFormat.Jpeg,
                exportColorSpace: ExportColorSpace.Srgb);
            engine.Render(
                raw,
                settings,
                null,
                0,
                output: p3Jpeg,
                longEdge: 128,
                formatOverride: ExportFormat.Jpeg,
                exportColorSpace: ExportColorSpace.DisplayP3);
            engine.Render(
                raw,
                settings,
                null,
                0,
                output: srgbPng,
                longEdge: 128,
                formatOverride: ExportFormat.Png,
                exportColorSpace: ExportColorSpace.Srgb);
            engine.Render(
                raw,
                settings,
                null,
                0,
                output: proPhotoPng,
                longEdge: 128,
                formatOverride: ExportFormat.Png,
                exportColorSpace: ExportColorSpace.ProPhotoRgb);
            Assert.NotEqual(File.ReadAllBytes(srgbPng), File.ReadAllBytes(proPhotoPng));
            Assert.Equal(1, ExportMetadataChecks.Read(srgbJpeg).GetProperty("ColorSpace").GetInt32());
            Assert.Equal(65535, ExportMetadataChecks.Read(p3Jpeg).GetProperty("ColorSpace").GetInt32());
            Assert.Equal(65535, ExportMetadataChecks.Read(proPhotoPng).GetProperty("ColorSpace").GetInt32());
            ExportMetadataChecks.Run(Path.Combine(root, "exif"), (ok, msg) => Assert.True(ok, msg));

            // Native BatchJournal RBJ3 + Collection Freeze persistence round-trip for TIFF + LZW + Wide-Gamut
            var journalDir = Path.Combine(root, "batch-journal");
            var journal = new BatchJournal(journalDir);
            var outDir = Path.Combine(root, "batch-out");
            Directory.CreateDirectory(outDir);
            var nativeJob = BatchJob.Create(raw, settings.Capture(), null, "Neutral");
            nativeJob.OutputDirectory = outDir;
            nativeJob.Format = ExportFormat.Tiff;
            nativeJob.TiffCompression = TiffCompression.Lzw;
            nativeJob.ExportColorSpace = ExportColorSpace.AdobeRgb;
            nativeJob.Items.Add(BatchItem.Create(raw) with { Selected = true });
            journal.Save(nativeJob);
            var reloaded = journal.Load()!;
            Assert.Equal(ExportFormat.Tiff, reloaded.Format);
            Assert.Equal(TiffCompression.Lzw, reloaded.TiffCompression);
            Assert.Equal(ExportColorSpace.AdobeRgb, reloaded.ExportColorSpace);
            journal.Discard(reloaded);

            var store = new EditStore(Path.Combine(root, "edits"));
            store.Save(raw, settings.Capture(), null);
            var selection = new BatchSelectionSession();
            selection.Add([raw]);
            var exporter = new BatchSelectionExport(store, journal, edit => edit.Look);
            var review = exporter.Prepare(selection, [], ExportFormat.Tiff, 128, outDir, _ => null, OutputSharpening.Standard, TiffCompression.Lzw, ExportColorSpace.DisplayP3);
            Assert.True(review.Ready);
            var frozenJob = exporter.Freeze(selection, review, _ => null);
            Assert.Equal(ExportFormat.Tiff, frozenJob.Format);
            Assert.Equal(TiffCompression.Lzw, frozenJob.TiffCompression);
            Assert.Equal(ExportColorSpace.DisplayP3, frozenJob.ExportColorSpace);
            journal.Discard(frozenJob);

            // HDR + TIFF explicit rejection
            var hdrSettings = new Adjustments
            {
                HDR = HDRSettings.Enabling(null, new HDRSettings(), sourceIsHDR: true)
            };
            var hdrTiff = Path.Combine(root, "blocked-hdr.tif");
            var ex = Assert.Throws<InvalidOperationException>(() => engine.Render(
                raw,
                hdrSettings,
                null,
                0,
                output: hdrTiff,
                longEdge: 128,
                formatOverride: ExportFormat.Tiff));
            Assert.Equal(Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。"), ex.Message);
            Assert.False(File.Exists(hdrTiff));
        }
        finally
        {
            try { Directory.Delete(root, true); } catch { }
        }
    }

    [Fact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void BatchAndCollectionDialogsExposeTiffCompressionAndColorSpaceByMode()
    {
        WpfTestHost.Run(() =>
        {
            var root = Path.Combine(Path.GetTempPath(), "rawlab-tiff-ui-" + Guid.NewGuid());
            Directory.CreateDirectory(root);
            try
            {
                var input = Path.Combine(root, "photo.dng");
                File.WriteAllBytes(input, [0]);
                var journal = new BatchJournal(Path.Combine(root, "batch"));
                var appPaths = AppPaths.Default;

                var sdrJob = BatchJob.Create(input, new Adjustments().Capture(), null, "Neutral");
                sdrJob.Format = ExportFormat.Tiff;
                var sdrWindow = new BatchExportWindow(sdrJob, journal, appPaths);
                try
                {
                    sdrWindow.Show();
                    Assert.Equal(Visibility.Visible, sdrWindow.Tiff.Visibility);
                    Assert.True(sdrWindow.Tiff.IsChecked == true);
                    Assert.Equal(Visibility.Visible, sdrWindow.TiffCompressionPanel.Visibility);
                    Assert.Equal(Visibility.Visible, sdrWindow.ColorSpacePanel.Visibility);
                    var deflateItem = (System.Windows.Controls.ComboBoxItem)sdrWindow.TiffCompressionSelection.Items[0];
                    var lzwItem = (System.Windows.Controls.ComboBoxItem)sdrWindow.TiffCompressionSelection.Items[1];
                    Assert.Equal(Loc.Text("默认"), deflateItem.Content);
                    Assert.Equal(Loc.Text("旧版"), lzwItem.Content);
                    Assert.Equal(Loc.Text("Deflate (ZIP)"), deflateItem.ToolTip);
                    Assert.Equal(Loc.Text("LZW"), lzwItem.ToolTip);

                    sdrWindow.Png.IsChecked = true;
                    WpfTestHost.PumpUntil(() => sdrWindow.TiffCompressionPanel.Visibility == Visibility.Collapsed);
                    Assert.Equal(Visibility.Visible, sdrWindow.ColorSpacePanel.Visibility);

                    sdrWindow.Dng.IsChecked = true;
                    WpfTestHost.PumpUntil(() => sdrWindow.ColorSpacePanel.Visibility == Visibility.Collapsed);
                }
                finally
                {
                    sdrWindow.Close();
                }

                var hdrSettings = new Adjustments
                {
                    HDR = HDRSettings.Enabling(null, new HDRSettings(), sourceIsHDR: true)
                };
                var hdrJob = BatchJob.Create(input, hdrSettings.Capture(), null, "HDR");
                hdrJob.Format = ExportFormat.HdrJpeg;
                var hdrWindow = new BatchExportWindow(hdrJob, journal, appPaths);
                try
                {
                    hdrWindow.Show();
                    Assert.Equal(Visibility.Collapsed, hdrWindow.Tiff.Visibility);
                    Assert.Equal(Visibility.Collapsed, hdrWindow.TiffCompressionPanel.Visibility);
                    Assert.Equal(Visibility.Collapsed, hdrWindow.ColorSpacePanel.Visibility);
                }
                finally
                {
                    hdrWindow.Close();
                }

                var window = TestWindowState.CreateIsolatedWindow(root, editDirectory: Path.Combine(root, "edits"));
                try
                {
                    window.Show();
                    Assert.Equal(Visibility.Visible, window.ExportTiff.Visibility);
                    Assert.Equal(Visibility.Visible, window.ExportTiffCompressionMenu.Visibility);
                    Assert.Equal(Visibility.Visible, window.ExportColorSpaceMenu.Visibility);
                    Assert.Equal(Loc.Text("默认"), window.ExportTiffCompressionDeflate.Header);
                    Assert.Equal(Loc.Text("旧版"), window.ExportTiffCompressionLzw.Header);
                    var collection = new BatchSelectionWindow(window);
                    collection.Show();
                    var dialog = new CollectionExportDialog(collection, window);
                    try
                    {
                        Assert.Equal(Visibility.Collapsed, dialog.TiffCompressionBox.Visibility);
                        Assert.Equal(Visibility.Visible, dialog.ColorSpaceBox.Visibility);

                        dialog.FormatsBox.SelectedItem = ExportFormat.Tiff;
                        Assert.Equal(Visibility.Visible, dialog.TiffCompressionBox.Visibility);
                        Assert.Equal(Visibility.Visible, dialog.ColorSpaceBox.Visibility);

                        dialog.FormatsBox.SelectedItem = ExportFormat.RenderedDng;
                        Assert.Equal(Visibility.Collapsed, dialog.TiffCompressionBox.Visibility);
                        Assert.Equal(Visibility.Collapsed, dialog.ColorSpaceBox.Visibility);
                    }
                    finally
                    {
                        dialog.Close();
                        collection.Close();
                    }
                }
                finally
                {
                    window.Close();
                }
            }
            finally
            {
                try { Directory.Delete(root, true); } catch { }
            }
        });
    }

    private static void AssertTiff16BitAndCompression(byte[] bytes, ushort expectedCompression, bool requireIcc)
    {
        bool littleEndian = bytes[0] == 'I' && bytes[1] == 'I';
        Assert.True(littleEndian || (bytes[0] == 'M' && bytes[1] == 'M'));
        ushort ReadU16(int off) => littleEndian
            ? BinaryPrimitives.ReadUInt16LittleEndian(bytes.AsSpan(off, 2))
            : BinaryPrimitives.ReadUInt16BigEndian(bytes.AsSpan(off, 2));
        uint ReadU32(int off) => littleEndian
            ? BinaryPrimitives.ReadUInt32LittleEndian(bytes.AsSpan(off, 4))
            : BinaryPrimitives.ReadUInt32BigEndian(bytes.AsSpan(off, 4));

        Assert.Equal((ushort)42, ReadU16(2));
        var ifdOffset = checked((int)ReadU32(4));
        var entryCount = ReadU16(ifdOffset);
        ushort? compression = null;
        ushort? bitsPerSampleFirst = null;
        bool hasIcc = false;
        for (int i = 0; i < entryCount; i++)
        {
            var entry = ifdOffset + 2 + i * 12;
            var tag = ReadU16(entry);
            var type = ReadU16(entry + 2);
            var count = ReadU32(entry + 4);
            if (tag == 259 && type == 3 && count == 1)
                compression = ReadU16(entry + 8);
            else if (tag == 258 && type == 3)
            {
                var bpsOffset = count <= 2 ? entry + 8 : checked((int)ReadU32(entry + 8));
                bitsPerSampleFirst = ReadU16(bpsOffset);
            }
            else if (tag == 34675 && count > 0)
                hasIcc = true;
        }
        Assert.Equal(expectedCompression, compression);
        Assert.Equal((ushort)16, bitsPerSampleFirst);
        if (requireIcc) Assert.True(hasIcc, "TIFF output must embed ICC profile (tag 34675)");
    }
}
