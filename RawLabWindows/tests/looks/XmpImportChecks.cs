using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
[Trait("Category", "Model")]
[Trait("Suite", "looks")]
public sealed class XmpImportChecks
{
    private static readonly string[] AllSkippedReasons =
    [
        "unsupported_adobe_camera_profile",
        "unsupported_local_or_ai_mask",
        "unsupported_point_color_encoding",
        "unsupported_adaptive_or_proprietary",
        "unsupported_legacy_process_version",
        "unsupported_geometry_or_denoise",
        "non_transferable_geometry",
        "unsupported_named_white_balance",
        "incomplete_xmp_white_balance",
        "unsupported_relative_wb",
        "unsupported_vignette_style",
        "unsupported_value",
        "unsupported_xmp_tag",
    ];

    internal static string SampleParametricReportJson(string? profileName = "暖调胶片预设", string? dcTitle = "DC Title 预设") => JsonSerializer.Serialize(new
    {
        schema = "rawlab.xmp_import.v1",
        kind = "parametric_preset",
        kind_code = 2,
        profile_name = profileName,
        dc_title = dcTitle,
        group = (string?)null,
        uuid = "12345678-1234-4123-8123-1234567890ab",
        copyright = "RawLab QA",
        preset_type = "Normal",
        process_version = "15.4",
        supports_amount = false,
        supports_monochrome = false,
        default_amount = 1.0,
        has_look_table = false,
        has_rgb_table = false,
        look_table = (object?)null,
        rgb_table = (object?)null,
        cube_contract_state = (int?)null,
        source_bytes = (ulong?)null,
        source_sha256 = (string?)null,
        preset_payload = new Dictionary<string, object?>
        {
            ["payload_version"] = 1,
            ["scope_version"] = 1,
            ["source"] = new Dictionary<string, object?>
            {
                ["identifier"] = "WarmFilm.xmp",
                ["is_raw"] = true,
                ["processing_version"] = 3,
            },
            ["values"] = new Dictionary<string, object?>
            {
                ["light.exposure"] = 0.45,
                ["light.contrast"] = 1.15,
                ["light.highlights"] = 0.8,
                ["light.shadows"] = 0.3,
                ["color.white_balance.mode"] = "temperature",
                ["color.white_balance.temperature_kelvin"] = 6200,
                ["color.white_balance.tint"] = -15,
            },
        },
        mapped_fields = new[]
        {
            "light.exposure",
            "light.contrast",
            "light.highlights",
            "light.shadows",
            "color.white_balance.mode",
            "color.white_balance.temperature_kelvin",
            "color.white_balance.tint",
        },
        skipped_items = new[]
        {
            new { key = "CameraProfile", reason = "unsupported_adobe_camera_profile", detail = "Adobe CameraProfile metadata is not mapped" },
            new { key = "MaskGroupBasedCorrections", reason = "unsupported_local_or_ai_mask", detail = "Local masks are not mapped" },
            new { key = "PointColors", reason = "unsupported_point_color_encoding", detail = "PointColors is not mapped" },
        },
        warnings = new[]
        {
            "RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target",
            "ToneCurvePV2012 adjusted (approximate: >33-point decimation or monotone overshoot clamping)",
        },
        warning_items = new[]
        {
            new { code = "raw_only_white_balance", detail = "RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target" },
            new { code = "tone_curve_adjusted_approximate", detail = "ToneCurvePV2012 adjusted (approximate: >33-point decimation or monotone overshoot clamping)" },
        },
        sidecar_written = false,
    });

    internal static string SampleEnhancedReportJson(string? profileName = "Kodak Ektar XMP") => JsonSerializer.Serialize(new
    {
        schema = "rawlab.xmp_import.v1",
        kind = "enhanced_profile",
        kind_code = 1,
        profile_name = profileName,
        group = "Film",
        uuid = "abcdefab-1234-4123-8123-1234567890ab",
        copyright = "RawLab QA",
        preset_type = "Look",
        process_version = "15.4",
        supports_amount = true,
        supports_monochrome = false,
        default_amount = 1.0,
        has_look_table = false,
        has_rgb_table = true,
        look_table = (object?)null,
        rgb_table = new
        {
            dimensions = 3,
            divisions = 2,
            primaries = 0,
            gamma = 1,
            gamut = 0,
            min_amount = 0.0,
            max_amount = 2.0,
        },
        cube_contract_state = 8,
        source_bytes = 512UL,
        source_sha256 = new string('a', 64),
        preset_payload = (object?)null,
        mapped_fields = Array.Empty<string>(),
        skipped_items = Array.Empty<object>(),
        warnings = new[]
        {
            "Enhanced Profile companion crs:Parameters adjustments are not baked into the standalone .cube LUT",
        },
        warning_items = new[]
        {
            new { code = "enhanced_profile_companion_parameters", detail = "Enhanced Profile companion crs:Parameters adjustments are not baked into the standalone .cube LUT" },
        },
        sidecar_written = false,
    });

    [Fact]
    public void AbiLayoutChecks_MatchesFixtureAndXmpBindings()
    {
        AbiLayoutChecks.Run();
        Assert.Equal(8, Native.LutColorApproximateBase);
        Assert.Equal(0, (int)Native.XmpKind.Unknown);
        Assert.Equal(1, (int)Native.XmpKind.EnhancedProfile);
        Assert.Equal(2, (int)Native.XmpKind.ParametricPreset);
    }

    [Fact]
    public void XmpImportReport_ParsesJsonPayloadWarningsSkippedItemsAndLocalizedErrors()
    {
        var previousLanguage = Loc.Preference;
        try
        {
            Loc.Initialize("zh-Hans");
            var report = XmpImporter.ParseReportJson(SampleParametricReportJson());
            Assert.Equal("rawlab.xmp_import.v1", report.Schema);
            Assert.Equal(XmpImportKind.ParametricPreset, report.Kind);
            Assert.False(report.SidecarWritten);
            Assert.True(report.HasRawOnlyWhiteBalance);
            Assert.NotNull(report.PresetPayload);
            Assert.True(report.PresetPayload!.Source.IsRaw);
            Assert.Equal(0.8, AdjustmentPayload.Number(report.PresetPayload[AdjustmentField.Highlights]));
            Assert.Equal(7, report.MappedFields.Count);
            Assert.Equal(3, report.SkippedItems.Count);
            Assert.Equal(2, report.LocalizedWarnings.Count);
            Assert.Contains("RAW", report.LocalizedWarnings[0], StringComparison.Ordinal);
            Assert.Contains("33", report.LocalizedWarnings[1], StringComparison.Ordinal);

            foreach (var reason in AllSkippedReasons)
            {
                var item = new XmpSkippedItem("crs:Test", reason, "");
                Assert.False(string.IsNullOrWhiteSpace(item.LocalizedReason));
                Assert.NotEqual(reason, item.LocalizedReason);
            }

            var enhanced = XmpImporter.ParseReportJson(SampleEnhancedReportJson());
            Assert.Equal(XmpImportKind.EnhancedProfile, enhanced.Kind);
            Assert.Equal(8, enhanced.CubeContractState);
            Assert.True(enhanced.HasRgbTable);
            Assert.NotNull(enhanced.RgbTable);
            Assert.Null(enhanced.PresetPayload);
            Assert.Single(enhanced.LocalizedWarnings);
            Assert.Contains("LUT", enhanced.LocalizedWarnings[0], StringComparison.Ordinal);

            var noProfile = XmpImporter.ParseReportJson(SampleParametricReportJson(profileName: null, dcTitle: "DC Title 预设"));
            Assert.Equal("DC Title 预设", noProfile.DcTitle);
            Assert.Equal("DC Title 预设", noProfile.ResolvedDisplayName(sourcePath: @"C:\tmp\Stem.xmp"));
            var noTitle = XmpImporter.ParseReportJson(SampleParametricReportJson(profileName: null, dcTitle: null));
            Assert.Equal("Stem", noTitle.ResolvedDisplayName(sourcePath: @"C:\tmp\Stem.xmp"));
            Assert.Equal("FromName", noTitle.ResolvedDisplayName(sourceName: "FromName.xmp"));
            Assert.Equal(Loc.Text("未命名 XMP"), noTitle.ResolvedDisplayName());

            Assert.Contains("DTD", new XmpImportException(XmpImportErrorKind.SecurityLimit, "xml_doctype_rejected").Message, StringComparison.Ordinal);
            Assert.Contains("DTD", new XmpImportException(XmpImportErrorKind.SecurityLimit, "xmp_forbidden_dtd").Message, StringComparison.Ordinal);
            Assert.Contains("16 MiB", new XmpImportException(XmpImportErrorKind.SecurityLimit, "xmp_too_large").Message, StringComparison.Ordinal);
            Assert.Contains("安全限制", new XmpImportException(XmpImportErrorKind.SecurityLimit, "xml_depth_exceeded").Message, StringComparison.Ordinal);
            Assert.Contains("安全限制", new XmpImportException(XmpImportErrorKind.SecurityLimit, "xmp_depth_limit").Message, StringComparison.Ordinal);
            Assert.Contains("RGBTable", new XmpImportException(XmpImportErrorKind.Unsupported, "not_enhanced_profile").Message, StringComparison.Ordinal);
            Assert.Equal(Loc.Text("此 XMP 文件没有可导入的调整参数。"), new XmpImportException(XmpImportErrorKind.NothingMappable).Message);

            Loc.Initialize("en");
            Assert.Equal("Untitled XMP", noTitle.ResolvedDisplayName());
            Assert.Contains("16 MiB", new XmpImportException(XmpImportErrorKind.SecurityLimit, "xmp_too_large").Message, StringComparison.Ordinal);
        }
        finally
        {
            Loc.Initialize(previousLanguage);
        }
    }

    [Fact]
    public void WarningItems_LocalizeByCodeAndFallbackGracefully()
    {
        var previousLanguage = Loc.Preference;
        try
        {
            Loc.Initialize("zh-Hans");
            Assert.Equal(
                Loc.Text("包含仅适用于 RAW 的白平衡（色温/色调），无法应用到 JPEG/PNG/TIFF 等栅格照片。"),
                new XmpWarningItem("raw_only_white_balance", "ignored English detail").LocalizedMessage);
            Assert.Equal(
                Loc.Text("色调曲线已近似调整（超过 33 点重采样或非单调过冲钳制）。"),
                new XmpWarningItem("tone_curve_adjusted_approximate", "ignored English detail").LocalizedMessage);
            Assert.Equal(
                Loc.Text("Enhanced Profile 附带的滑块参数（crs:Parameters）不会烘焙到独立 LUT 中。"),
                new XmpWarningItem("enhanced_profile_companion_parameters", "ignored English detail").LocalizedMessage);
            Assert.Equal("Fallback detail", new XmpWarningItem("future_warning", "Fallback detail").LocalizedMessage);
            Assert.Equal("future_warning", new XmpWarningItem("future_warning", "").LocalizedMessage);

            Loc.Initialize("en");
            Assert.Contains(
                "RAW-only white balance",
                new XmpWarningItem("raw_only_white_balance", "ignored").LocalizedMessage,
                StringComparison.Ordinal);
            Assert.Contains(
                "33 points",
                new XmpWarningItem("tone_curve_adjusted_approximate", "ignored").LocalizedMessage,
                StringComparison.Ordinal);
            Assert.Contains(
                "crs:Parameters",
                new XmpWarningItem("enhanced_profile_companion_parameters", "ignored").LocalizedMessage,
                StringComparison.Ordinal);

            var legacyJson = JsonSerializer.Serialize(new
            {
                schema = "rawlab.xmp_import.v1",
                kind = "parametric_preset",
                kind_code = 2,
                warnings = new[] { "RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target" },
                sidecar_written = false,
            });
            var legacy = XmpImporter.ParseReportJson(legacyJson);
            Assert.Null(legacy.DcTitle);
            Assert.Empty(legacy.WarningItems);
            Assert.Equal(
                ["RAW-only white balance (color.white_balance.mode=temperature) requires a RAW target"],
                legacy.LocalizedWarnings);
        }
        finally
        {
            Loc.Initialize(previousLanguage);
        }
    }

    [Fact]
    public void LookLibrary_ImportEnhancedProfileXmp_PersistsApproximateBaseAndPreservesCubeGuard()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-xmp-look-" + Guid.NewGuid().ToString("N"));
        var sourceDir = Path.Combine(root, "sources");
        var lookDir = Path.Combine(root, "looks");
        Directory.CreateDirectory(sourceDir);
        try
        {
            var compatCube = Path.Combine(sourceDir, "CompatGuard.cube");
            File.WriteAllText(compatCube, "TITLE \"Compat\"\nLUT_3D_SIZE 2\n#RawLabCompatibility:{}");

            var xmpPath = Path.Combine(sourceDir, "KodakEktar.xmp");
            var xmpBytes = Encoding.UTF8.GetBytes("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>");
            File.WriteAllBytes(xmpPath, xmpBytes);
            var sourceHashBefore = Convert.ToHexString(SHA256.HashData(xmpBytes));

            var library = new LookLibrary(
                lookDir,
                validateLook: _ => new LookValidation(LookFormat.Cube, 0, true, Native.LutColorApproximateBase));

            // .cube/.vlt guard against unconfirmed #RawLabCompatibility: remains enforced
            var guardEx = Assert.Throws<LookLibraryException>(() => library.ImportLook(compatCube));
            Assert.Equal(LookLibraryError.MissingReference, guardEx.Error);

            var conversion = new XmpEnhancedProfileConversion(
                Encoding.UTF8.GetBytes("TITLE \"Kodak Ektar XMP\"\nLUT_3D_SIZE 2\n"),
                XmpImporter.ParseReportJson(SampleEnhancedReportJson("Kodak Ektar XMP")),
                "Kodak Ektar XMP");

            // Unconfirmed XMP Enhanced Profile call rejects
            var unconfirmedEx = Assert.Throws<LookLibraryException>(() =>
                library.ImportEnhancedProfileXmp(xmpPath, conversion, confirmed: false));
            Assert.Equal(LookLibraryError.MissingReference, unconfirmedEx.Error);

            var imported = library.ImportEnhancedProfileXmp(xmpPath, conversion, confirmed: true);
            Assert.Equal("Kodak Ektar XMP", imported.Name);
            Assert.Equal(8, imported.CompatibilityMode);
            Assert.True(imported.AppearanceUnverified);
            Assert.Equal(LookFormat.Cube, imported.Format);
            Assert.True(File.Exists(imported.Path));

            var reloaded = new LookLibrary(
                lookDir,
                validateLook: _ => new LookValidation(LookFormat.Cube, 0, true, Native.LutColorApproximateBase));
            var persisted = Assert.Single(reloaded.Looks);
            Assert.Equal(imported.Id, persisted.Id);
            Assert.Equal("Kodak Ektar XMP", persisted.Name);
            Assert.Equal(8, persisted.CompatibilityMode);
            Assert.True(persisted.AppearanceUnverified);

            // Fallback to dc:title and stem
            var dcXmpPath = Path.Combine(sourceDir, "FallbackStem.xmp");
            File.WriteAllBytes(dcXmpPath, xmpBytes);
            var dcConversion = new XmpEnhancedProfileConversion(
                conversion.CubeData,
                XmpImporter.ParseReportJson(SampleEnhancedReportJson(profileName: null)),
                "DC Chrome",
                DcTitle: "DC Chrome");
            var dcImported = library.ImportEnhancedProfileXmp(dcXmpPath, dcConversion, confirmed: true);
            Assert.Equal("DC Chrome", dcImported.Name);

            var stemConversion = new XmpEnhancedProfileConversion(
                conversion.CubeData,
                XmpImporter.ParseReportJson(SampleEnhancedReportJson(profileName: null)),
                "FallbackStem",
                DcTitle: null);
            var stemImported = library.ImportEnhancedProfileXmp(dcXmpPath, stemConversion, confirmed: true);
            Assert.Equal("FallbackStem", stemImported.Name);

            // Zero-sidecar invariant in source directory
            var filesAfter = Directory.GetFiles(sourceDir).Select(p => Path.GetFileName(p)!).Order().ToArray();
            Assert.Equal(["CompatGuard.cube", "FallbackStem.xmp", "KodakEktar.xmp"], filesAfter);
            Assert.Equal(sourceHashBefore, Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(xmpPath))));
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [Fact]
    public void AdjustmentPresetStore_XmpPresetRoundTrip_DetachedAndZeroSidecars()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-xmp-preset-" + Guid.NewGuid().ToString("N"));
        var sourceDir = Path.Combine(root, "sources");
        var presetDir = Path.Combine(root, "presets");
        Directory.CreateDirectory(sourceDir);
        try
        {
            var xmpPath = Path.Combine(sourceDir, "WarmFilm.xmp");
            var xmpBytes = Encoding.UTF8.GetBytes("<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"/>");
            File.WriteAllBytes(xmpPath, xmpBytes);

            var report = XmpImporter.ParseReportJson(SampleParametricReportJson());
            var payload = report.PresetPayload!;
            var displayName = report.ResolvedDisplayName(sourcePath: xmpPath);

            using var store = new AdjustmentPresetStore(presetDir);
            var created = store.Create(displayName, payload);
            Assert.Equal("暖调胶片预设", created.Name);
            Assert.Equal("preset:" + created.ID, created.Payload.Source.Identifier);

            var dupEx = Assert.Throws<AdjustmentPresetException>(() => store.Create("暖调胶片预设", payload));
            Assert.Equal(PresetFailure.DuplicateName, dupEx.Reason);
            Assert.NotNull(dupEx.Existing);
            var overwritten = store.Overwrite(dupEx.Existing!, payload);
            Assert.Equal(created.ID, overwritten.ID);

            using var reloaded = new AdjustmentPresetStore(presetDir);
            var listed = Assert.Single(reloaded.List());
            Assert.Equal(created.ID, listed.ID);
            Assert.Equal(0.8, AdjustmentPayload.Number(listed.Payload[AdjustmentField.Highlights]));
            var summary = new AdjustmentSummary(listed.Payload);
            Assert.Equal(7, summary.FieldCount);

            Assert.Equal(["WarmFilm.xmp"], Directory.GetFiles(sourceDir).Select(p => Path.GetFileName(p)!).ToArray());
            Assert.True(xmpBytes.SequenceEqual(File.ReadAllBytes(xmpPath)));
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [StaFact]
    public void XmpDialogs_RenderPresetImportEnhancedProfileRoutingAndLibraryAction()
    {
        var previousLanguage = Loc.Preference;
        var root = Path.Combine(Path.GetTempPath(), "rawlab-xmp-ui-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            Loc.Initialize("zh-Hans");
            using var store = new AdjustmentPresetStore(Path.Combine(root, "presets"));
            var owner = new Window { ShowInTaskbar = false, Left = -20000, Top = -20000, Width = 100, Height = 100 };
            owner.Show();
            try
            {
                var libraryDialog = new AdjustmentPresetLibraryDialog(owner, store, canUsePhoto: true);
                try
                {
                    Assert.True(libraryDialog.CreateButtonForTests.IsEnabled);
                    Assert.True(libraryDialog.ImportXmpButtonForTests.IsEnabled);
                    Assert.Equal("preset.importXmp", AutomationProperties.GetAutomationId(libraryDialog.ImportXmpButtonForTests));
                }
                finally { libraryDialog.Close(); }

                var enhancedReport = XmpImporter.ParseReportJson(SampleEnhancedReportJson());
                var enhancedConv = new XmpEnhancedProfileConversion(
                    Encoding.UTF8.GetBytes("TITLE \"Kodak\"\nLUT_3D_SIZE 2\n"),
                    enhancedReport,
                    "Kodak Ektar XMP");
                var enhancedDialog = new XmpEnhancedProfileDialog(owner, Path.Combine(root, "KodakEktar.xmp"), enhancedConv);
                try
                {
                    var ids = Descendants(enhancedDialog)
                        .Select(AutomationProperties.GetAutomationId)
                        .Where(id => !string.IsNullOrEmpty(id))
                        .ToHashSet(StringComparer.Ordinal);
                    Assert.Contains("xmpLook.profileName", ids);
                    Assert.Contains("xmpLook.approximateBadge", ids);
                    Assert.Contains("xmpLook.confirm", ids);
                    Assert.Contains("xmpLook.cancel", ids);
                }
                finally { enhancedDialog.Close(); }

                var paramReport = XmpImporter.ParseReportJson(SampleParametricReportJson());
                var inspection = new XmpInspectionResult(paramReport, "暖调胶片预设");
                var routingDialog = new XmpParametricRoutingDialog(owner, Path.Combine(root, "WarmFilm.xmp"), inspection);
                try
                {
                    var ids = Descendants(routingDialog)
                        .Select(AutomationProperties.GetAutomationId)
                        .Where(id => !string.IsNullOrEmpty(id))
                        .ToHashSet(StringComparer.Ordinal);
                    Assert.Contains("xmpLookRouting.importPreset", ids);
                    Assert.Contains("xmpLookRouting.cancel", ids);
                }
                finally { routingDialog.Close(); }

                var draft = new XmpPresetImportDraft(Path.Combine(root, "WarmFilm.xmp"), inspection);
                var presetDialog = new XmpPresetImportDialog(owner, draft, store);
                try
                {
                    Assert.Equal("暖调胶片预设", presetDialog.NameBoxForTests.Text);
                    Assert.True(presetDialog.ConfirmButtonForTests.IsEnabled);
                    presetDialog.NameBoxForTests.Text = "   ";
                    Assert.False(presetDialog.ConfirmButtonForTests.IsEnabled);
                    var ids = Descendants(presetDialog)
                        .Select(AutomationProperties.GetAutomationId)
                        .Where(id => !string.IsNullOrEmpty(id))
                        .ToHashSet(StringComparer.Ordinal);
                    Assert.Contains("xmpPreset.name", ids);
                    Assert.Contains("xmpPreset.detachedNotice", ids);
                    Assert.Contains("xmpPreset.warnings", ids);
                    Assert.Contains("xmpPreset.mapped", ids);
                    Assert.Contains("xmpPreset.skipped", ids);
                    Assert.Contains("xmpPreset.confirm", ids);
                    Assert.Contains("xmpPreset.cancel", ids);
                }
                finally { presetDialog.Close(); }
            }
            finally { owner.Close(); }
        }
        finally
        {
            Loc.Initialize(previousLanguage);
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    private static IEnumerable<DependencyObject> Descendants(DependencyObject root)
    {
        foreach (var child in LogicalTreeHelper.GetChildren(root).OfType<DependencyObject>())
        {
            yield return child;
            foreach (var nested in Descendants(child)) yield return nested;
        }
    }
}

[Collection("Wpf")]
[Trait("Category", "Native")]
[Trait("Suite", "default")]
public sealed class XmpNativeChecks
{
    private static readonly char[] Z85Alphabet =
        "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-:+=^!/*?`'|()[]{}@%$#".ToCharArray();

    private static string EncodeAdobeZ85(byte[] bytes)
    {
        var sb = new StringBuilder(((bytes.Length + 3) / 4) * 5);
        var i = 0;
        while (i + 4 <= bytes.Length)
        {
            uint v = (uint)bytes[i]
                | ((uint)bytes[i + 1] << 8)
                | ((uint)bytes[i + 2] << 16)
                | ((uint)bytes[i + 3] << 24);
            for (var k = 0; k < 5; k++)
            {
                sb.Append(Z85Alphabet[v % 85]);
                v /= 85;
            }
            i += 4;
        }
        var rem = bytes.Length - i;
        if (rem > 0)
        {
            uint v = 0;
            for (var k = 0; k < rem; k++)
                v |= (uint)bytes[i + k] << (k * 8);
            for (var k = 0; k < rem + 1; k++)
            {
                sb.Append(Z85Alphabet[v % 85]);
                v /= 85;
            }
        }
        return sb.ToString();
    }

    private static string CompressBigTable(byte[] raw)
    {
        using var ms = new MemoryStream();
        Span<byte> lenBytes = stackalloc byte[4];
        System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(lenBytes, (uint)raw.Length);
        ms.Write(lenBytes);
        using (var zlib = new ZLibStream(ms, CompressionLevel.Fastest, leaveOpen: true))
        {
            zlib.Write(raw, 0, raw.Length);
        }
        return EncodeAdobeZ85(ms.ToArray());
    }

    private static byte[] BuildSyntheticRgbTable()
    {
        using var ms = new MemoryStream();
        using var bw = new BinaryWriter(ms);
        const uint divisions = 2;
        bw.Write(1u); // btt_RGBTable
        bw.Write(1u); // version
        bw.Write(3u); // 3D
        bw.Write(divisions);
        ushort[] nop = [0, 65535];
        for (var r = 0; r < 2; r++)
        {
            for (var g = 0; g < 2; g++)
            {
                for (var b = 0; b < 2; b++)
                {
                    var rv = (ushort)Math.Clamp((r + 0.05) * 65535.0, 0, 65535);
                    var gv = (ushort)Math.Clamp(g * 65535.0, 0, 65535);
                    var bv = (ushort)Math.Clamp((b - 0.05) * 65535.0, 0, 65535);
                    bw.Write(unchecked((ushort)(rv - nop[r])));
                    bw.Write(unchecked((ushort)(gv - nop[g])));
                    bw.Write(unchecked((ushort)(bv - nop[b])));
                }
            }
        }
        bw.Write(0u); // primaries_sRGB
        bw.Write(1u); // gamma_sRGB
        bw.Write(0u); // gamut_Clip
        bw.Write(0.0);
        bw.Write(2.0);
        bw.Write(0u);
        return ms.ToArray();
    }

    [Fact]
    public void XmpNativePipeline_InspectsConvertsAndPersistsZeroSidecars()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loaded in Native tests.");
        var previousLanguage = Loc.Preference;
        var root = Path.Combine(Path.GetTempPath(), "rawlab-xmp-native-" + Guid.NewGuid().ToString("N"));
        var sourceDir = Path.Combine(root, "sources");
        var lookDir = Path.Combine(root, "Looks");
        var presetDir = Path.Combine(root, "Presets");
        Directory.CreateDirectory(sourceDir);
        try
        {
            Loc.Initialize("zh-Hans");

            var xxePath = Path.Combine(sourceDir, "BadXXE.xmp");
            File.WriteAllText(xxePath, """
                <!DOCTYPE foo [<!ENTITY xxe SYSTEM "file:///etc/passwd">]>
                <x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#"><rdf:Description/></rdf:RDF></x:xmpmeta>
                """);
            var xxeEx = Assert.Throws<XmpImportException>(() => XmpImporter.InspectFile(xxePath));
            Assert.Equal(XmpImportErrorKind.SecurityLimit, xxeEx.Kind);

            var paramPath = Path.Combine(sourceDir, "WarmFilm.xmp");
            var paramXml = """
                <x:xmpmeta xmlns:x="adobe:ns:meta/">
                 <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
                  <rdf:Description rdf:about=""
                    xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
                    crs:ProcessVersion="15.4"
                    crs:Name="暖调胶片预设"
                    crs:Exposure2012="+0.45"
                    crs:Highlights2012="-80"
                    crs:WhiteBalance="Custom"
                    crs:Temperature="6200"
                    crs:Tint="-15"
                    crs:CameraProfile="Adobe Standard"/>
                 </rdf:RDF>
                </x:xmpmeta>
                """;
            File.WriteAllText(paramPath, paramXml);
            var paramHashBefore = Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(paramPath)));

            var inspected = XmpImporter.InspectFile(paramPath);
            Assert.Equal(XmpImportKind.ParametricPreset, inspected.Report.Kind);
            Assert.Equal("暖调胶片预设", inspected.DisplayName);
            Assert.True(inspected.Report.HasRawOnlyWhiteBalance);
            Assert.Equal(0.8, AdjustmentPayload.Number(inspected.Report.PresetPayload![AdjustmentField.Highlights]));
            Assert.Contains(inspected.Report.SkippedItems, s => s.Reason == "unsupported_adobe_camera_profile");
            Assert.Contains(inspected.Report.WarningItems, w => w.Code == "raw_only_white_balance");

            var dcPath = Path.Combine(sourceDir, "IgnoredStem.xmp");
            var dcXml = """
                <x:xmpmeta xmlns:x="adobe:ns:meta/">
                 <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
                  <rdf:Description rdf:about=""
                    xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
                    xmlns:dc="http://purl.org/dc/elements/1.1/"
                    crs:ProcessVersion="15.4"
                    crs:Exposure2012="0.25">
                   <dc:title><rdf:Alt><rdf:li xml:lang="x-default">DC Title 预设</rdf:li></rdf:Alt></dc:title>
                  </rdf:Description>
                 </rdf:RDF>
                </x:xmpmeta>
                """;
            File.WriteAllText(dcPath, dcXml);
            var dcInspected = XmpImporter.InspectFile(dcPath);
            Assert.Equal("DC Title 预设", dcInspected.Report.DcTitle);
            Assert.Equal("DC Title 预设", dcInspected.DcTitle);
            Assert.Equal("DC Title 预设", dcInspected.DisplayName);

            var inspectedBytes = XmpImporter.InspectBytes(Encoding.UTF8.GetBytes(paramXml), "WarmFilm.xmp");
            Assert.Equal(inspected.Report.MappedFields.Count, inspectedBytes.Report.MappedFields.Count);

            using var presetStore = new AdjustmentPresetStore(presetDir);
            Assert.True(presetStore.IsNativeSqliteBacked);
            var saved = presetStore.Create(inspected.DisplayName, inspected.Report.PresetPayload!);
            Assert.Equal("preset:" + saved.ID, saved.Payload.Source.Identifier);
            using var reloadedPresets = new AdjustmentPresetStore(presetDir);
            Assert.Contains(reloadedPresets.List(), p => p.ID == saved.ID);

            var hash = "A1B2C3D4E5F60718293A4B5C6D7E8F90";
            var encoded = CompressBigTable(BuildSyntheticRgbTable());
            var enhancedPath = Path.Combine(sourceDir, "KodakEktar.xmp");
            var enhancedXml = $$"""
                <x:xmpmeta xmlns:x="adobe:ns:meta/">
                 <rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
                  <rdf:Description rdf:about=""
                    xmlns:crs="http://ns.adobe.com/camera-raw-settings/1.0/"
                    crs:PresetType="Look"
                    crs:Name="Kodak Ektar XMP"
                    crs:Table_{{hash}}="{{encoded}}">
                   <crs:Look>
                    <rdf:Description crs:Name="Kodak Ektar XMP" crs:SupportsAmount="True" crs:Amount="1.0" crs:RGBTable="{{hash}}"/>
                   </crs:Look>
                  </rdf:Description>
                 </rdf:RDF>
                </x:xmpmeta>
                """;
            File.WriteAllText(enhancedPath, enhancedXml);

            var converted = XmpImporter.ConvertEnhancedProfileFile(enhancedPath);
            Assert.Equal(XmpImportKind.EnhancedProfile, converted.Report.Kind);
            Assert.Equal(8, converted.Report.CubeContractState);
            Assert.NotEmpty(converted.CubeData);

            var convertedBytes = XmpImporter.ConvertEnhancedProfileBytes(Encoding.UTF8.GetBytes(enhancedXml), "KodakEktar.xmp");
            Assert.Equal(converted.CubeData.Length, convertedBytes.CubeData.Length);

            var lookLib = new LookLibrary(lookDir);
            var look = lookLib.ImportEnhancedProfileXmp(enhancedPath, converted, confirmed: true);
            Assert.Equal("Kodak Ektar XMP", look.Name);
            Assert.Equal(8, look.CompatibilityMode);
            Assert.True(look.AppearanceUnverified);

            // Re-importing the managed .cube directly without compatibility must still reject
            var guardEx = Assert.Throws<LookLibraryException>(() => lookLib.ImportLook(look.Path));
            Assert.Equal(LookLibraryError.MissingReference, guardEx.Error);

            // Zero-sidecar assertion
            var filesAfter = Directory.GetFiles(sourceDir).Select(p => Path.GetFileName(p)!).Order().ToArray();
            Assert.Equal(["BadXXE.xmp", "IgnoredStem.xmp", "KodakEktar.xmp", "WarmFilm.xmp"], filesAfter);
            Assert.Equal(paramHashBefore, Convert.ToHexString(SHA256.HashData(File.ReadAllBytes(paramPath))));
        }
        finally
        {
            Loc.Initialize(previousLanguage);
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }
}
