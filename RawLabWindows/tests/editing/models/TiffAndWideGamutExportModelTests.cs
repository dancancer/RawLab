using System.Buffers.Binary;
using System.Text.Json;
using System.Text.Json.Nodes;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class TiffAndWideGamutExportModelTests
{
    [Fact]
    public void ExportFormatAndOptionsPreserveWireCodesAndHdrFiltering()
    {
        Assert.Equal(5, (int)ExportFormat.Tiff);
        Assert.Equal(5, ExportFormat.Tiff.NativeValue());
        Assert.Equal("tif", ExportFormat.Tiff.Suffix());
        Assert.Equal(ExportFormat.Png, JsonSerializer.Deserialize<ExportFormat>("1"));
        Assert.Equal(ExportFormat.RenderedDng, JsonSerializer.Deserialize<ExportFormat>("2"));
        Assert.Equal(ExportFormat.Tiff, JsonSerializer.Deserialize<ExportFormat>("5"));

        Assert.Equal(ExportFormat.Tiff, ExportFormatExtensions.FromPath("photo.tif"));
        Assert.Equal(ExportFormat.Tiff, ExportFormatExtensions.FromPath("PHOTO.TIFF"));
        Assert.True(ExportFormat.Tiff.AcceptsPath("out.tif"));
        Assert.True(ExportFormat.Tiff.AcceptsPath("out.TIFF"));
        Assert.False(ExportFormat.Tiff.AcceptsPath("out.png"));

        var sdrFormats = ExportFormatExtensions.Available(isHdr: false);
        Assert.Contains(ExportFormat.Tiff, sdrFormats);
        var hdrFormats = ExportFormatExtensions.Available(isHdr: true);
        Assert.DoesNotContain(ExportFormat.Tiff, hdrFormats);
        Assert.Contains(ExportFormat.HdrJpeg, hdrFormats);

        Assert.True(ExportFormat.Tiff.SupportsTiffCompression());
        Assert.False(ExportFormat.Png.SupportsTiffCompression());
        Assert.True(ExportFormat.Tiff.SupportsExportColorSpace());
        Assert.True(ExportFormat.Png.SupportsExportColorSpace());
        Assert.True(ExportFormat.Jpeg.SupportsExportColorSpace());
        Assert.True(ExportFormat.SdrJpeg.SupportsExportColorSpace());
        Assert.False(ExportFormat.RenderedDng.SupportsExportColorSpace());
        Assert.False(ExportFormat.HdrJpeg.SupportsExportColorSpace());

        Assert.Equal(0, TiffCompression.Deflate.NativeValue());
        Assert.Equal(1, TiffCompression.Lzw.NativeValue());
        Assert.Equal("deflate", TiffCompression.Deflate.WireValue());
        Assert.Equal("lzw", TiffCompression.Lzw.WireValue());
        Assert.Equal(Loc.Text("默认"), TiffCompression.Deflate.Title());
        Assert.Equal(Loc.Text("旧版"), TiffCompression.Lzw.Title());
        var previousLanguage = Loc.Language;
        try
        {
            Loc.Initialize("zh-Hans");
            Assert.Equal("默认", TiffCompression.Deflate.Title());
            Assert.Equal("旧版", TiffCompression.Lzw.Title());
            Loc.Initialize("en");
            Assert.Equal("Default", TiffCompression.Deflate.Title());
            Assert.Equal("Legacy", TiffCompression.Lzw.Title());
        }
        finally
        {
            Loc.Initialize(previousLanguage);
        }

        Assert.Equal(1, ExportColorSpace.Srgb.ExifColorSpaceTag());
        Assert.Equal(65535, ExportColorSpace.DisplayP3.ExifColorSpaceTag());
        Assert.Equal(65535, ExportColorSpace.AdobeRgb.ExifColorSpaceTag());
        Assert.Equal(65535, ExportColorSpace.ProPhotoRgb.ExifColorSpaceTag());
        Assert.Equal([ExportColorSpace.Srgb], ExportColorSpaceExtensions.Available(isHdr: true));
        Assert.Equal([ExportColorSpace.Srgb], ExportColorSpaceExtensions.Available(isHdr: false, ExportFormat.RenderedDng));
        Assert.Equal(4, ExportColorSpaceExtensions.Available(isHdr: false, ExportFormat.Tiff).Count);
    }

    [Fact]
    public void ParamsBinaryTlvEncodesTiffCompressionAndColorSpaceWithV24Schema()
    {
        var baseSettings = new Adjustments();
        var baseline = ParamsBinaryTlv.SdrSnapshot.FromSdr(baseSettings, isRaster: false);
        Assert.Equal(7u, baseline.SchemaVersion);

        var tiffLzwP3 = ParamsBinaryTlv.SdrSnapshot.FromSdr(
            baseSettings,
            isRaster: false,
            outputFormat: ExportFormat.Tiff,
            tiffCompression: TiffCompression.Lzw,
            exportColorSpace: ExportColorSpace.DisplayP3);
        Assert.Equal(24u, tiffLzwP3.SchemaVersion);
        Assert.Equal(5u, tiffLzwP3.OutputFormat);
        Assert.Equal(1u, tiffLzwP3.TiffCompression);
        Assert.Equal(1u, tiffLzwP3.ExportColorSpace);

        var fullTags = ReadTagValues(tiffLzwP3.EncodeFullSnapshot());
        Assert.Equal(5u, fullTags[(ushort)ParamsBinaryTlv.Tag.OutputFormat]);
        Assert.Equal(1u, fullTags[(ushort)ParamsBinaryTlv.Tag.TiffCompression]);
        Assert.Equal(1u, fullTags[(ushort)ParamsBinaryTlv.Tag.ExportColorSpace]);

        var jpegP3 = ParamsBinaryTlv.SdrSnapshot.FromSdr(
            baseSettings,
            isRaster: false,
            outputFormat: ExportFormat.Jpeg,
            tiffCompression: TiffCompression.Lzw,
            exportColorSpace: ExportColorSpace.ProPhotoRgb);
        var patchTags = ReadTagValues(jpegP3.EncodeIncrementalPatch(tiffLzwP3));
        Assert.Equal(0u, patchTags[(ushort)ParamsBinaryTlv.Tag.OutputFormat]);
        Assert.Equal(0u, patchTags[(ushort)ParamsBinaryTlv.Tag.TiffCompression]);
        Assert.Equal(3u, patchTags[(ushort)ParamsBinaryTlv.Tag.ExportColorSpace]);
        Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(ParamsBinaryTlv.Tag.TiffCompression));
        Assert.True(ParamsBinaryTlv.IsSdrOnlyTag(ParamsBinaryTlv.Tag.ExportColorSpace));
    }

    [Fact]
    public void CanonicalEditRecipeEncodesV24TiffAndColorSpaceOptions()
    {
        var settings = new Adjustments { ExposureMode = 1 };
        var defaultRecipe = JsonNode.Parse(CanonicalEditRecipe.Encode(settings, isRaster: false))!.AsObject();
        Assert.Equal(7, defaultRecipe["schema_version"]!.GetValue<int>());
        Assert.False(defaultRecipe.ContainsKey("output"));

        var tiffRecipe = JsonNode.Parse(CanonicalEditRecipe.Encode(
            settings,
            isRaster: false,
            outputPath: "out.tif",
            outputFormat: ExportFormat.Tiff,
            tiffCompression: TiffCompression.Lzw,
            exportColorSpace: ExportColorSpace.ProPhotoRgb))!.AsObject();
        Assert.Equal(24, tiffRecipe["schema_version"]!.GetValue<int>());
        Assert.Equal("tiff", tiffRecipe["output"]!["format"]!.GetValue<string>());
        Assert.Equal("lzw", tiffRecipe["output"]!["tiff_compression"]!.GetValue<string>());
        Assert.Equal("prophoto_rgb", tiffRecipe["output"]!["color_space"]!.GetValue<string>());

        var dngRecipe = JsonNode.Parse(CanonicalEditRecipe.Encode(
            settings,
            isRaster: false,
            outputPath: "out.dng",
            outputFormat: ExportFormat.RenderedDng,
            tiffCompression: TiffCompression.Lzw,
            exportColorSpace: ExportColorSpace.AdobeRgb))!.AsObject();
        Assert.Equal("dng", dngRecipe["output"]!["format"]!.GetValue<string>());
        Assert.Null(dngRecipe["output"]!["tiff_compression"]);
        Assert.Null(dngRecipe["output"]!["color_space"]);
    }

    [Fact]
    public void ExportMetadataSkipsTiffAndUsesNonHardcodedColorSpaceTag()
    {
        Assert.True(ExportMetadata.ShouldSkipPreserve("C:\\exports\\photo.tif"));
        Assert.True(ExportMetadata.ShouldSkipPreserve("C:\\exports\\photo.TIFF"));
        Assert.False(ExportMetadata.ShouldSkipPreserve("C:\\exports\\photo.jpg"));
        Assert.False(ExportMetadata.ShouldSkipPreserve("C:\\exports\\photo.png"));

        ExportMetadata.Preserve("C:\\src\\in.arw", "C:\\missing-dir\\does-not-open.tif", ExportColorSpace.DisplayP3);

        var srgbArgs = ExportMetadata.BuildPreserveArguments("in.arw", "out.jpg", 100, 80, ExportColorSpace.Srgb);
        Assert.Contains("-ExifIFD:ColorSpace#=1", srgbArgs);

        foreach (var wide in new[] { ExportColorSpace.DisplayP3, ExportColorSpace.AdobeRgb, ExportColorSpace.ProPhotoRgb })
        {
            var args = ExportMetadata.BuildPreserveArguments("in.arw", "out.png", 100, 80, wide);
            Assert.Contains("-ExifIFD:ColorSpace#=65535", args);
            Assert.DoesNotContain("-ExifIFD:ColorSpace#=1", args);
        }
    }

    [Fact]
    public void BatchAndCollectionExportPropagateOptionsAndRejectHdrTiff()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-tiff-model-" + Guid.NewGuid());
        Directory.CreateDirectory(root);
        try
        {
            var sdrInput = Path.Combine(root, "sdr.raw");
            var hdrInput = Path.Combine(root, "hdr.raw");
            File.WriteAllText(sdrInput, "sdr");
            File.WriteAllText(hdrInput, "hdr");

            var output = Path.Combine(root, "out");
            Directory.CreateDirectory(output);
            var store = new EditStore(Path.Combine(root, "edits"));
            var sdrSettings = new Adjustments();
            store.Save(sdrInput, sdrSettings.Capture(), null);

            var hdrSettings = new Adjustments
            {
                HDR = HDRSettings.Enabling(null, new HDRSettings(), sourceIsHDR: true)
            };
            store.Save(hdrInput, hdrSettings.Capture(), null);

            var job = BatchJob.Create(sdrInput, sdrSettings.Capture(), null, "Neutral");
            job.OutputDirectory = output;
            job.Format = ExportFormat.Tiff;
            job.TiffCompression = TiffCompression.Lzw;
            job.ExportColorSpace = ExportColorSpace.AdobeRgb;
            job.Items.Add(BatchItem.Create(sdrInput) with { Selected = true });
            Assert.Equal("tif", job.Suffix);
            Assert.EndsWith(".tif", job.TemporaryPath(job.Items[0]));
            var snap = job.SnapshotFor(job.Items[0]);
            Assert.Equal(ExportFormat.Tiff, snap.OutputFormat);
            Assert.Equal(TiffCompression.Lzw, snap.EffectiveTiffCompression);
            Assert.Equal(ExportColorSpace.AdobeRgb, snap.EffectiveExportColorSpace);

            var roundTripped = JsonSerializer.Deserialize<BatchJob>(JsonSerializer.Serialize(job))!;
            roundTripped.Validate();
            Assert.Equal(ExportFormat.Tiff, roundTripped.Format);
            Assert.Equal(TiffCompression.Lzw, roundTripped.TiffCompression);
            Assert.Equal(ExportColorSpace.AdobeRgb, roundTripped.ExportColorSpace);

            job.SourceSupportsCameraHDR = true;
            job.Settings = hdrSettings.Capture();
            var hdrError = Assert.Throws<InvalidDataException>(() => job.Validate());
            Assert.Equal(Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。"), hdrError.Message);

            var journal = new BatchJournal(Path.Combine(root, "batch"));
            var selection = new BatchSelectionSession();
            selection.Add([sdrInput]);
            var exporter = new BatchSelectionExport(store, journal, edit => edit.Look);
            var okReview = exporter.Prepare(
                selection,
                [],
                ExportFormat.Tiff,
                1024,
                output,
                _ => null,
                OutputSharpening.Standard,
                TiffCompression.Lzw,
                ExportColorSpace.DisplayP3);
            Assert.True(okReview.Ready);
            Assert.Equal(TiffCompression.Lzw, okReview.TiffCompression);
            Assert.Equal(ExportColorSpace.DisplayP3, okReview.ExportColorSpace);
            using var frozenTx = exporter.FreezeCore(okReview, selection.SelectedPhotos.Select(p => p.ID).ToList(), _ => null);
            Assert.Equal(TiffCompression.Lzw, frozenTx.Job.TiffCompression);
            Assert.Equal(ExportColorSpace.DisplayP3, frozenTx.Job.ExportColorSpace);
            Assert.Equal(TiffCompression.Lzw, frozenTx.Job.Items[0].Frozen!.TiffCompression);
            Assert.Equal(ExportColorSpace.DisplayP3, frozenTx.Job.Items[0].Frozen!.ExportColorSpace);

            var hdrSelection = new BatchSelectionSession();
            hdrSelection.Add([hdrInput]);
            var blockedReview = exporter.Prepare(
                hdrSelection,
                [],
                ExportFormat.Tiff,
                null,
                output,
                _ => null,
                OutputSharpening.Off,
                TiffCompression.Deflate,
                ExportColorSpace.Srgb);
            Assert.False(blockedReview.Ready);
            Assert.Equal(Loc.Text("HDR 模式暂不支持 16-bit TIFF 导出。"), blockedReview.Rows[0].Error);

            var prefStore = new ExportPreferenceStore(Path.Combine(root, "prefs", "export-preferences.json"));
            var initialPrefs = prefStore.Read();
            Assert.False(initialPrefs.IncludeLocation);
            Assert.False(initialPrefs.IncludeSerialNumbers);
            Assert.Equal(95, initialPrefs.JpegQuality);
            prefStore.Write(new ExportPrivacyPreferences(IncludeLocation: true, IncludeSerialNumbers: false, JpegQuality: 84));
            var savedPrefs = prefStore.Read();
            Assert.True(savedPrefs.IncludeLocation);
            Assert.False(savedPrefs.IncludeSerialNumbers);
            Assert.Equal(84, savedPrefs.JpegQuality);

            var legacyPrefsPath = Path.Combine(root, "prefs", "legacy-export-preferences.json");
            File.WriteAllText(legacyPrefsPath, """{"includeLocation":true,"includeSerialNumbers":true}""");
            var legacyPrefs = new ExportPreferenceStore(legacyPrefsPath).Read();
            Assert.True(legacyPrefs.IncludeLocation);
            Assert.True(legacyPrefs.IncludeSerialNumbers);
            Assert.Equal(95, legacyPrefs.JpegQuality);

            var defaultPreserveArgs = ExportMetadata.BuildPreserveArguments("in.arw", "out.jpg", 100, 80);
            Assert.DoesNotContain("-GPS:all", defaultPreserveArgs);
            Assert.DoesNotContain("-EXIF:SerialNumber", defaultPreserveArgs);
            Assert.DoesNotContain("-EXIF:BodySerialNumber", defaultPreserveArgs);
            Assert.DoesNotContain("-EXIF:OwnerName", defaultPreserveArgs);
            var optInPreserveArgs = ExportMetadata.BuildPreserveArguments("in.arw", "out.jpg", 100, 80, includeLocation: true, includeSerialNumbers: true);
            Assert.Contains("-GPS:all", optInPreserveArgs);
            Assert.Contains("-EXIF:SerialNumber", optInPreserveArgs);
            Assert.Contains("-EXIF:BodySerialNumber", optInPreserveArgs);
            Assert.Contains("-EXIF:LensSerialNumber", optInPreserveArgs);
            Assert.Contains("-EXIF:OwnerName", optInPreserveArgs);
            Assert.Contains("-EXIF:CameraOwnerName", optInPreserveArgs);
            Assert.Contains("-XMP-exifEX:BodySerialNumber", optInPreserveArgs);

            var privacyJob = BatchJob.Create(sdrInput, sdrSettings.Capture(), null, "Neutral");
            Assert.False(privacyJob.IncludeLocation);
            Assert.False(privacyJob.IncludeSerialNumbers);
            Assert.Equal(95, privacyJob.JpegQuality);
            privacyJob.OutputDirectory = output;
            privacyJob.Format = ExportFormat.Jpeg;
            privacyJob.JpegQuality = 88;
            privacyJob.IncludeLocation = true;
            privacyJob.IncludeSerialNumbers = true;
            privacyJob.Items.Add(BatchItem.Create(sdrInput) with { Selected = true });
            var privacySnap = privacyJob.SnapshotFor(privacyJob.Items[0]);
            Assert.True(privacySnap.EffectiveIncludeLocation);
            Assert.True(privacySnap.EffectiveIncludeSerialNumbers);
            Assert.Equal(88, privacySnap.EffectiveJpegQuality);

            var privacyJournal = new BatchJournal(Path.Combine(root, "privacy-batch"));
            privacyJournal.Save(privacyJob);
            var reloadedPrivacyJob = privacyJournal.Load()!;
            Assert.True(reloadedPrivacyJob.IncludeLocation);
            Assert.True(reloadedPrivacyJob.IncludeSerialNumbers);
            Assert.Equal(88, reloadedPrivacyJob.JpegQuality);

            var badQualityJob = BatchJob.Create(sdrInput, sdrSettings.Capture(), null, "Neutral");
            badQualityJob.JpegQuality = 0;
            Assert.Throws<InvalidDataException>(() => badQualityJob.Validate());
            badQualityJob.JpegQuality = 101;
            Assert.Throws<InvalidDataException>(() => badQualityJob.Validate());

            var dngReview = exporter.Prepare(
                selection,
                [],
                ExportFormat.RenderedDng,
                null,
                output,
                _ => null,
                includeLocation: true,
                includeSerialNumbers: true);
            Assert.False(dngReview.IncludeLocation);
            Assert.False(dngReview.IncludeSerialNumbers);
        }
        finally
        {
            try { Directory.Delete(root, true); } catch { }
        }
    }

    [Fact]
    public void HdrEditedSdrJpegUsesSdrEstimateCodecAndDistinctMenuTooltips()
    {
        var sdrFromHdr = ExportFormat.SdrJpeg.ResolveJpegSizeEstimateInput(
            isHdrEditing: true,
            selectedColorSpace: ExportColorSpace.DisplayP3);
        Assert.False(sdrFromHdr.IsHdr);
        Assert.Equal(ExportColorSpace.Srgb, sdrFromHdr.ColorSpace);

        var jpegFromHdr = ExportFormat.Jpeg.ResolveJpegSizeEstimateInput(
            isHdrEditing: true,
            selectedColorSpace: ExportColorSpace.DisplayP3);
        Assert.False(jpegFromHdr.IsHdr);
        Assert.Equal(ExportColorSpace.Srgb, jpegFromHdr.ColorSpace);

        var hdrFromHdr = ExportFormat.HdrJpeg.ResolveJpegSizeEstimateInput(
            isHdrEditing: true,
            selectedColorSpace: ExportColorSpace.DisplayP3);
        Assert.True(hdrFromHdr.IsHdr);
        Assert.Equal(ExportColorSpace.Srgb, hdrFromHdr.ColorSpace);

        var sdrP3 = ExportFormat.Jpeg.ResolveJpegSizeEstimateInput(
            isHdrEditing: false,
            selectedColorSpace: ExportColorSpace.DisplayP3);
        Assert.False(sdrP3.IsHdr);
        Assert.Equal(ExportColorSpace.DisplayP3, sdrP3.ColorSpace);

        var previousLanguage = Loc.Language;
        try
        {
            Loc.Initialize("en");
            var hdrLabels = MainWindow.FormatSingleExportMenuLabels(
                quality: 95,
                isHdrEditing: true,
                sdrEstimateSummary: "~4.2 MB",
                hdrEstimateSummary: "~5.8 MB");
            Assert.Contains("~5.8 MB", hdrLabels.QualityMenuHeader);
            Assert.Contains("~5.8 MB", hdrLabels.HdrJpegTooltip);
            Assert.Contains("~4.2 MB", hdrLabels.SdrJpegTooltip);
            Assert.Contains("~4.2 MB", hdrLabels.JpegTooltip);
            Assert.NotEqual(hdrLabels.HdrJpegTooltip, hdrLabels.SdrJpegTooltip);

            var sdrLabels = MainWindow.FormatSingleExportMenuLabels(
                quality: 90,
                isHdrEditing: false,
                sdrEstimateSummary: "~3.1 MB",
                hdrEstimateSummary: null);
            Assert.Contains("~3.1 MB", sdrLabels.QualityMenuHeader);
            Assert.Contains("~3.1 MB", sdrLabels.JpegTooltip);
            Assert.DoesNotContain("~3.1 MB", sdrLabels.HdrJpegTooltip);
        }
        finally
        {
            Loc.Initialize(previousLanguage);
        }
    }

    private static Dictionary<ushort, uint> ReadTagValues(byte[] frame)
    {
        var result = new Dictionary<ushort, uint>();
        var count = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(8, 4));
        var offset = ParamsBinaryTlv.FrameHeaderBytes;
        for (uint i = 0; i < count; i++)
        {
            var tag = BinaryPrimitives.ReadUInt16LittleEndian(frame.AsSpan(offset, 2));
            var type = BinaryPrimitives.ReadUInt16LittleEndian(frame.AsSpan(offset + 2, 2));
            var byteCount = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(offset + 4, 4));
            if (type == (ushort)ParamsBinaryTlv.ValueType.U32 && byteCount == 4)
                result[tag] = BinaryPrimitives.ReadUInt32LittleEndian(frame.AsSpan(offset + 8, 4));
            offset += 8 + (int)byteCount;
        }
        return result;
    }
}
