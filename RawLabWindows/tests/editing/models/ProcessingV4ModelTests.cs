using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class ProcessingV4ModelTests
{
    [Fact]
    public void ProcessingIdentityAndRawDetailSemantics()
    {
        Assert.Equal(ProcessingIdentity.V4, ProcessingIdentity.Current);
        Assert.Equal(3, ProcessingIdentity.V3.Version);
        Assert.Equal(4, ProcessingIdentity.V4.Version);
        Assert.Equal(5, ProcessingIdentity.V5.Version);
        Assert.Equal(5, ProcessingIdentity.MaxSupportedVersion);
        Assert.Equal(ProcessingIdentity.V4, ProcessingIdentity.Require(ProcessingIdentity.V4));
        Assert.Equal(ProcessingIdentity.V5, ProcessingIdentity.Require(ProcessingIdentity.V5));
        Assert.Throws<InvalidDataException>(() => ProcessingIdentity.Require(new ProcessingIdentity("rawlab", 6, "standard")));

        var settings = new Adjustments();
        Assert.Equal(ProcessingIdentity.V4, settings.Processing);
        Assert.True(settings.RawDetail);

        settings.RawDetail = false;
        Assert.False(settings.RawDetail);
        settings.Processing = ProcessingIdentity.V4;
        Assert.False(settings.RawDetail);
        settings.Processing = ProcessingIdentity.V5;
        Assert.Equal(ProcessingIdentity.V5, settings.Processing);
        Assert.False(settings.RawDetail);
        settings.Processing = ProcessingIdentity.V3;
        Assert.Equal(ProcessingIdentity.V3, settings.Processing);
        Assert.True(settings.RawDetail);
    }

    [Fact]
    public void ProcessingV5CoreHeaderConsistencyRoundTripFrontEndAndTransfer()
    {
        var dir = new DirectoryInfo(AppContext.BaseDirectory);
        string? headerPath = null;
        while (dir != null)
        {
            var candidate = Path.Combine(dir.FullName, "lutools", "include", "sony2fuji", "ffi", "sony2fuji_c.h");
            if (File.Exists(candidate)) { headerPath = candidate; break; }
            dir = dir.Parent;
        }
        Assert.NotNull(headerPath);
        var header = File.ReadAllText(headerPath!);
        var maxHeaderVersion = System.Text.RegularExpressions.Regex
            .Matches(header, @"SONY2FUJI_PROCESSING_[A-Z0-9_]+\s*=\s*(\d+)")
            .Select(m => int.Parse(m.Groups[1].Value))
            .Max();
        Assert.Equal(ProcessingIdentity.MaxSupportedVersion, maxHeaderVersion);
        Assert.Equal(4, ProcessingIdentity.Current.Version);

        var customCs = CaptureSharpeningSettings.AutoDefault with
        {
            RadiusMode = CaptureSharpeningRadiusMode.Manual,
            Radius = 1.05,
            Iterations = 4
        };
        var dngProfile = new CameraInputProfileSettings
        {
            Source = CameraInputProfileSources.DngEmbedded,
            DngProfileIndex = 1,
            ProfileName = "Camera Standard",
        };
        var v5 = new Adjustments { Processing = ProcessingIdentity.V5, CaptureSharpening = customCs, InputProfile = dngProfile };
        v5.Set(Parameter.Exposure, 0.35);

        var snap = v5.Capture();
        var json = JsonSerializer.Serialize(snap);
        var restored = JsonSerializer.Deserialize<AdjustmentSnapshot>(json)!.Restore();
        Assert.Equal(ProcessingIdentity.V5, restored.Processing);
        Assert.Equal(customCs, restored.CaptureSharpening);
        Assert.Equal(dngProfile, restored.InputProfile);

        Assert.True(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, restored));
        Assert.True(EditorAdjustmentRules.ShowsCameraInputProfileSection(isRawSource: true, isX3fSource: false, restored));
        Assert.False(EditorAdjustmentRules.ShowsCaptureSharpeningSwitchToV4(isRawSource: true, isX3fSource: false, restored));

        var recipeJson = CanonicalEditRecipe.Encode(restored, isRaster: false);
        using (var doc = JsonDocument.Parse(recipeJson))
        {
            Assert.Equal(5, doc.RootElement.GetProperty("processing").GetProperty("version").GetInt32());
        }
        var tlvSnap = ParamsBinaryTlv.SdrSnapshot.FromSdr(restored, isRaster: false);
        Assert.Equal(5u, tlvSnap.ProcessingVersion);
        Assert.Equal(customCs, tlvSnap.EffectiveCaptureSharpening);

        var id = new OriginalIdentity("v5-src.arw", 1, 2, 3);
        var payload = AdjustmentTransfer.Capture(
            AdjustmentScope.Custom([AdjustmentField.Exposure], includeCaptureSharpening: true),
            new SavedEdit(id, snap, null),
            new AdjustmentTransferContext(id.Path, IsRaw: true));
        Assert.Equal(5, payload.Source.ProcessingVersion);
        Assert.Equal(customCs, payload.CaptureSharpening);
        var target = new SavedEdit(new OriginalIdentity("v5-dst.arw", 4, 5, 6), new Adjustments { Processing = ProcessingIdentity.V5 }.Capture(), null);
        var prepared = AdjustmentTransfer.Prepare(payload, target, new AdjustmentTransferContext(target.Identity.Path, IsRaw: true));
        Assert.Equal(ProcessingIdentity.V5, prepared.Settings.Processing);
        Assert.Equal(customCs, prepared.Settings.EffectiveCaptureSharpening);
    }

    [Fact]
    public void HdrCameraDevelopmentEditStateJsonSupportsV4AndV5Equally()
    {
        var customCs = CaptureSharpeningSettings.AutoDefault with
        {
            RadiusMode = CaptureSharpeningRadiusMode.Manual,
            Radius = 1.05,
            Iterations = 4
        };
        foreach (var version in new[] { 4, 5 })
        {
            var offJson = HDRSettings.ToCameraDevelopmentEditStateJson(
                version,
                new HDRCameraDevelopmentSettings(),
                useAi: false,
                rawDetail: false);
            using (var offDoc = JsonDocument.Parse(offJson))
            {
                var camEl = offDoc.RootElement.GetProperty("camera_development");
                Assert.Equal(version, camEl.GetProperty("processing_version").GetInt32());
                Assert.Equal("off", camEl.GetProperty("raw_detail").GetString());
                Assert.False(camEl.TryGetProperty("capture_sharpening", out _));
            }

            var customJson = HDRSettings.ToCameraDevelopmentEditStateJson(
                version,
                new HDRCameraDevelopmentSettings(),
                useAi: false,
                rawDetail: true,
                captureSharpening: customCs);
            using (var customDoc = JsonDocument.Parse(customJson))
            {
                var camEl = customDoc.RootElement.GetProperty("camera_development");
                Assert.Equal(version, camEl.GetProperty("processing_version").GetInt32());
                Assert.False(camEl.TryGetProperty("raw_detail", out _));
                var csEl = camEl.GetProperty("capture_sharpening");
                Assert.Equal("manual", csEl.GetProperty("radius_mode").GetString());
                Assert.Equal(1.05, csEl.GetProperty("radius").GetDouble(), 6);
                Assert.Equal(4, csEl.GetProperty("iterations").GetInt32());
            }
        }

        var v3Json = HDRSettings.ToCameraDevelopmentEditStateJson(
            3,
            new HDRCameraDevelopmentSettings(),
            useAi: false,
            rawDetail: false,
            captureSharpening: customCs);
        using (var v3Doc = JsonDocument.Parse(v3Json))
        {
            var camEl = v3Doc.RootElement.GetProperty("camera_development");
            Assert.Equal(3, camEl.GetProperty("processing_version").GetInt32());
            Assert.False(camEl.TryGetProperty("raw_detail", out _));
            Assert.False(camEl.TryGetProperty("capture_sharpening", out _));
        }
    }

    [Fact]
    public void SnapshotPersistenceRoundTripsRepairsStaleNonV4AndRejectsNonBool()
    {
        var v4Off = new Adjustments { Processing = ProcessingIdentity.V4, RawDetail = false };
        var snapOff = v4Off.Capture();
        var jsonOff = JsonSerializer.Serialize(snapOff);
        using (var doc = JsonDocument.Parse(jsonOff))
        {
            Assert.False(doc.RootElement.GetProperty("RawDetail").GetBoolean());
        }
        var restoredOff = JsonSerializer.Deserialize<AdjustmentSnapshot>(jsonOff)!.Restore();
        Assert.Equal(ProcessingIdentity.V4, restoredOff.Processing);
        Assert.False(restoredOff.RawDetail);

        var v4On = new Adjustments { Processing = ProcessingIdentity.V4, RawDetail = true };
        var snapOn = v4On.Capture();
        var jsonOn = JsonSerializer.Serialize(snapOn);
        using (var doc = JsonDocument.Parse(jsonOn))
        {
            Assert.False(doc.RootElement.TryGetProperty("RawDetail", out _));
        }
        Assert.False(snapOff.SameAs(snapOn));

        var v3Node = JsonSerializer.SerializeToNode(new Adjustments { Processing = ProcessingIdentity.V3 }.Capture())!.AsObject();
        v3Node["RawDetail"] = false;
        var staleSnap = v3Node.Deserialize<AdjustmentSnapshot>()!;
        Assert.True(staleSnap.EffectiveRawDetail);
        Assert.True(staleSnap.Restore().RawDetail);

        var badNode = JsonSerializer.SerializeToNode(snapOff)!.AsObject();
        badNode["RawDetail"] = "off";
        Assert.Throws<JsonException>(() => badNode.Deserialize<AdjustmentSnapshot>());
    }

    [Fact]
    public void EditorAdjustmentRulesVisibilityAiDenoiseDisableAndResetPreservation()
    {
        var v4Off = new Adjustments { Processing = ProcessingIdentity.V4, RawDetail = false };
        Assert.True(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, v4Off));
        Assert.False(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, v4Off, sourceSupportsRawDetail: false));
        Assert.False(EditorAdjustmentRules.CanToggleRawDetail(isRawSource: true, isX3fSource: false, v4Off, locked: false, sourceSupportsRawDetail: false));
        Assert.True(EditorAdjustmentRules.CanToggleRawDetail(isRawSource: true, isX3fSource: false, v4Off, locked: false));
        Assert.False(EditorAdjustmentRules.CanToggleRawDetail(isRawSource: true, isX3fSource: false, v4Off, locked: true));

        var v4Ai = v4Off.Clone();
        v4Ai.AIDenoiseEnabled = true;
        Assert.True(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, v4Ai));
        Assert.False(EditorAdjustmentRules.CanToggleRawDetail(isRawSource: true, isX3fSource: false, v4Ai, locked: false));

        Assert.False(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: false, isX3fSource: false, v4Off));
        Assert.False(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: true, v4Off));
        var hdr = v4Off.Clone();
        hdr.HDR = new HDRSettings { Mode = HDRMode.Hdr };
        Assert.False(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: true, isX3fSource: false, hdr));
        Assert.False(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, hdr));
        Assert.True(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: true, isX3fSource: false, hdr, isCameraRawHDR: true));
        Assert.True(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, hdr, sourceSupportsRawDetail: true, isCameraRawHDR: true));
        Assert.False(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, hdr, sourceSupportsRawDetail: false, isCameraRawHDR: true));
        Assert.True(EditorAdjustmentRules.CanToggleRawDetail(isRawSource: true, isX3fSource: false, hdr, locked: false, sourceSupportsRawDetail: true, isCameraRawHDR: true));
        var hdrAi = hdr.Clone();
        hdrAi.HDRCameraAIEnabled = true;
        Assert.True(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, hdrAi, sourceSupportsRawDetail: true, isCameraRawHDR: true));
        Assert.False(EditorAdjustmentRules.CanToggleRawDetail(isRawSource: true, isX3fSource: false, hdrAi, locked: false, sourceSupportsRawDetail: true, isCameraRawHDR: true));
        var v3 = new Adjustments { Processing = ProcessingIdentity.V3 };
        Assert.False(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, v3));
        var hdrV3 = v3.Clone();
        hdrV3.HDR = new HDRSettings { Mode = HDRMode.Hdr };
        Assert.True(EditorAdjustmentRules.ShowsProcessingVersionPicker(isRawSource: true, isX3fSource: false, hdrV3, isCameraRawHDR: true));
        Assert.False(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, hdrV3, sourceSupportsRawDetail: true, isCameraRawHDR: true));

        var id = new OriginalIdentity("detail.arw", 1, 2, 3);
        var all = new EditorResetScope(EditorResetKind.All);
        Assert.Equal(EditorResetStatus.NoChange, EditorAdjustmentRules.PrepareReset(all, new SavedEdit(id, v4Off.Capture(), null)).Status);

        var edited = v4Off.Clone();
        edited.Set(Parameter.Exposure, 1.0);
        var reset = EditorAdjustmentRules.PrepareReset(all, new SavedEdit(id, edited.Capture(), null));
        Assert.Equal(EditorResetStatus.Ready, reset.Status);
        var afterReset = reset.Candidate!.Settings.Restore();
        Assert.Equal(0.0, afterReset[Parameter.Exposure]);
        Assert.Equal(ProcessingIdentity.V4, afterReset.Processing);
        Assert.False(afterReset.RawDetail);
    }

    [Fact]
    public void CacheKeysAndTransferRespectV4AndRawDetail()
    {
        var v4On = new Adjustments { Processing = ProcessingIdentity.V4, RawDetail = true };
        var v4Off = new Adjustments { Processing = ProcessingIdentity.V4, RawDetail = false };

        var keyRawOn = MasterRecipePreviewPlanner.MakeKey("photo://1", v4On, isRaw: true);
        var keyRawOff = MasterRecipePreviewPlanner.MakeKey("photo://1", v4Off, isRaw: true);
        Assert.NotEqual(keyRawOn, keyRawOff);

        var keyRasterOn = MasterRecipePreviewPlanner.MakeKey("photo://1", v4On, isRaw: false);
        var keyRasterOff = MasterRecipePreviewPlanner.MakeKey("photo://1", v4Off, isRaw: false);
        Assert.Equal(keyRasterOn, keyRasterOff);

        var id = new OriginalIdentity("ref.arw", 1, 2, 3);
        var neutralSettings = NeutralReference.Settings("ref.arw", v4Off);
        Assert.Equal(ProcessingIdentity.V4, neutralSettings.Processing);
        Assert.False(neutralSettings.RawDetail);
        var refKey = new NeutralReferenceKey(id, Raster: false, ProcessingIdentity.V4, new GeometrySettings(), new LensSettings(), 640, RawDetail: false);
        Assert.True(NeutralReference.Matches(refKey, id, ProcessingIdentity.V4, new GeometrySettings(), new LensSettings(), 640, rawDetail: false));
        Assert.False(NeutralReference.Matches(refKey, id, ProcessingIdentity.V4, new GeometrySettings(), new LensSettings(), 640, rawDetail: true));

        var validV4 = """{"payload_version":1,"scope_version":1,"source":{"identifier":"a","is_raw":true,"processing_version":4},"values":{"light.exposure":0.75}}""";
        var parsedV4 = AdjustmentPayload.Parse(validV4);
        Assert.Equal(4, parsedV4.Source.ProcessingVersion);
        var validV5 = validV4.Replace("\"processing_version\":4", "\"processing_version\":5");
        Assert.Equal(5, AdjustmentPayload.Parse(validV5).Source.ProcessingVersion);
        var unknownVersion = validV4.Replace("\"processing_version\":4", "\"processing_version\":6");
        Assert.Throws<AdjustmentTransferException>(() => AdjustmentPayload.Parse(unknownVersion));

        var ctx = new AdjustmentTransferContext("ref.arw", IsRaw: true);
        Assert.Throws<AdjustmentTransferException>(() =>
            AdjustmentTransfer.PreviewCapture(AdjustmentScope.All, new SavedEdit(id, v4Off.Capture(), null), new SavedEdit(id, v4On.Capture(), null), ctx));

        var v3Target = new SavedEdit(id, new Adjustments { Processing = ProcessingIdentity.V3 }.Capture(), null);
        var notices = new List<AdjustmentTransferNotice>();
        var applied = AdjustmentTransfer.Prepare(parsedV4, v3Target, ctx with { OnTransferNotice = notices.Add });
        var restoredTarget = applied.Settings.Restore();
        Assert.Equal(0.75, restoredTarget[Parameter.Exposure], 6);
        Assert.Equal(ProcessingIdentity.V3, restoredTarget.Processing);
        Assert.True(restoredTarget.RawDetail);
        Assert.Contains(AdjustmentTransferNotice.RetainedTargetProcessingVersion, notices);
    }

    [Fact]
    public void CaptureSharpeningSettingsValidationLegacyParityAndBitmaskRoundTrip()
    {
        var legacy = CaptureSharpeningSettings.Default;
        Assert.True(legacy.IsValid);
        Assert.True(legacy.IsLegacyV4Default);
        Assert.False(legacy.IsLegacyV4SimpleOff);
        Assert.False(legacy.RequiresSchemaV27);

        var simpleOff = legacy with { Enabled = false };
        Assert.True(simpleOff.IsValid);
        Assert.True(simpleOff.IsLegacyV4SimpleOff);
        Assert.False(simpleOff.RequiresSchemaV27);

        var autoDefault = CaptureSharpeningSettings.AutoDefault;
        Assert.True(autoDefault.IsValid);
        Assert.True(autoDefault.IsNewRawAutoDefault);
        Assert.True(autoDefault.RequiresSchemaV27);

        Assert.False((legacy with { Radius = 0.39 }).IsValid);
        Assert.False((legacy with { Radius = 1.51 }).IsValid);
        Assert.False((legacy with { Threshold = -0.1 }).IsValid);
        Assert.False((legacy with { Threshold = 100.1 }).IsValid);
        Assert.False((legacy with { Iterations = 0 }).IsValid);
        Assert.False((legacy with { Iterations = 11 }).IsValid);
        Assert.False((legacy with { CornerBoost = -0.01 }).IsValid);
        Assert.False((legacy with { CornerBoost = 0.51 }).IsValid);
        Assert.False((legacy with { Radius = double.NaN }).IsValid);

        foreach (var sample in new[]
        {
            legacy,
            simpleOff,
            autoDefault,
            new CaptureSharpeningSettings(
                Enabled: true,
                RadiusMode: CaptureSharpeningRadiusMode.Manual,
                Radius: 1.15,
                ThresholdMode: CaptureSharpeningThresholdMode.Manual,
                Threshold: 32.0,
                Iterations: 6,
                AntiRinging: false,
                CornerBoost: 0.25)
        })
        {
            var flags = sample.EncodeFlags();
            Assert.True(CaptureSharpeningSettings.Default.TryApplyFlags(flags, out var decoded));
            Assert.Equal(sample.Enabled, decoded.Enabled);
            Assert.Equal(sample.RadiusMode, decoded.RadiusMode);
            Assert.Equal(sample.ThresholdMode, decoded.ThresholdMode);
            Assert.Equal(sample.AntiRinging, decoded.AntiRinging);
        }

        Assert.False(CaptureSharpeningSettings.Default.TryApplyFlags(0u, out _));
        Assert.False(CaptureSharpeningSettings.Default.TryApplyFlags(1u << 6, out _));
        Assert.False(CaptureSharpeningSettings.Default.TryApplyFlags(
            CaptureSharpeningSettings.FlagPresent | CaptureSharpeningSettings.FlagRadiusAuto | CaptureSharpeningSettings.FlagRadiusManual,
            out _));

        var adj = new Adjustments { Processing = ProcessingIdentity.V4 };
        var custom = new CaptureSharpeningSettings(
            Enabled: true,
            RadiusMode: CaptureSharpeningRadiusMode.Manual,
            Radius: 1.05,
            ThresholdMode: CaptureSharpeningThresholdMode.Manual,
            Threshold: 40.0,
            Iterations: 5,
            AntiRinging: false,
            CornerBoost: 0.20);
        adj.CaptureSharpening = custom;
        Assert.True(adj.RawDetail);
        Assert.Equal(custom, adj.CaptureSharpening);

        adj.RawDetail = false;
        Assert.False(adj.CaptureSharpening.Enabled);
        Assert.Equal(1.05, adj.CaptureSharpening.Radius, 6);

        var snapCustom = adj.Capture();
        var jsonCustom = JsonSerializer.Serialize(snapCustom);
        using (var doc = JsonDocument.Parse(jsonCustom))
        {
            Assert.True(doc.RootElement.TryGetProperty("CaptureSharpening", out var csEl));
            Assert.False(csEl.GetProperty("Enabled").GetBoolean());
            Assert.Equal("manual", csEl.GetProperty("RadiusMode").GetString());
            Assert.Equal(1.05, csEl.GetProperty("Radius").GetDouble(), 6);
            Assert.Equal("manual", csEl.GetProperty("ThresholdMode").GetString());
            Assert.Equal(40.0, csEl.GetProperty("Threshold").GetDouble(), 6);
            Assert.Equal(5, csEl.GetProperty("Iterations").GetInt32());
            Assert.False(csEl.GetProperty("AntiRinging").GetBoolean());
            Assert.Equal(0.20, csEl.GetProperty("CornerBoost").GetDouble(), 6);
            Assert.False(csEl.TryGetProperty("radius_mode", out _));
        }
        var restoredCustom = JsonSerializer.Deserialize<AdjustmentSnapshot>(jsonCustom)!.Restore();
        Assert.Equal(adj.CaptureSharpening, restoredCustom.CaptureSharpening);
        Assert.False(restoredCustom.RawDetail);

        var conflictNode = JsonSerializer.SerializeToNode(snapCustom)!.AsObject();
        conflictNode["RawDetail"] = true;
        var conflictSnap = conflictNode.Deserialize<AdjustmentSnapshot>()!;
        Assert.Throws<InvalidDataException>(() => conflictSnap.Restore());

        var enabledAdj = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = custom };
        var snapEnabled = enabledAdj.Capture();
        using (var enabledDoc = JsonDocument.Parse(JsonSerializer.Serialize(snapEnabled)))
        {
            Assert.False(enabledDoc.RootElement.TryGetProperty("RawDetail", out _));
        }
        var reverseConflictNode = JsonSerializer.SerializeToNode(snapEnabled)!.AsObject();
        reverseConflictNode["RawDetail"] = false;
        var reverseConflictSnap = reverseConflictNode.Deserialize<AdjustmentSnapshot>()!;
        Assert.Throws<InvalidDataException>(() => reverseConflictSnap.Restore());

        var explicitTrueSnap = snapEnabled with { RawDetail = true };
        using (var explicitTrueDoc = JsonDocument.Parse(JsonSerializer.Serialize(explicitTrueSnap)))
        {
            Assert.False(explicitTrueDoc.RootElement.TryGetProperty("RawDetail", out _));
        }

        adj.Processing = ProcessingIdentity.V3;
        Assert.Equal(CaptureSharpeningSettings.Default, adj.CaptureSharpening);
        Assert.True(adj.RawDetail);
    }

    [Fact]
    public void CaptureSharpeningDefaultsPersistenceAndNewRawApplication()
    {
        var defaults = new CaptureSharpeningDefaults();
        Assert.True(defaults.Enabled);
        Assert.Equal(CaptureSharpeningDefaults.RadiusModeAuto, defaults.RadiusMode);
        Assert.Equal(0.80, defaults.RadiusPx, 6);
        Assert.Equal(CaptureSharpeningSettings.AutoDefault, defaults.ToNewRawSettings());

        var fixedDefaults = new CaptureSharpeningDefaults
        {
            Enabled = true,
            RadiusMode = "fixed",
            RadiusPx = 2.50
        }.Normalized();
        Assert.Equal(1.50, fixedDefaults.RadiusPx, 6);
        var fixedSettings = fixedDefaults.ToNewRawSettings();
        Assert.True(fixedSettings.Enabled);
        Assert.Equal(CaptureSharpeningRadiusMode.Manual, fixedSettings.RadiusMode);
        Assert.Equal(1.50, fixedSettings.Radius, 6);

        var invalidMode = new CaptureSharpeningDefaults
        {
            Enabled = false,
            RadiusMode = "unknown",
            RadiusPx = 0.10
        }.Normalized();
        Assert.Equal(CaptureSharpeningDefaults.RadiusModeAuto, invalidMode.RadiusMode);
        Assert.Equal(0.40, invalidMode.RadiusPx, 6);
        Assert.False(invalidMode.ToNewRawSettings().Enabled);

        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-cs-prefs-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            var storePath = Path.Combine(tempDir, "capture-sharpening.json");
            var store = new CaptureSharpeningPreferenceStore(storePath);
            store.Save(fixedDefaults);
            using (var doc = JsonDocument.Parse(File.ReadAllText(storePath)))
            {
                Assert.True(doc.RootElement.GetProperty("rawlab.defaultCaptureSharpeningEnabled").GetBoolean());
                Assert.Equal("fixed", doc.RootElement.GetProperty("rawlab.defaultCaptureSharpeningRadiusMode").GetString());
                Assert.Equal(1.50, doc.RootElement.GetProperty("rawlab.defaultCaptureSharpeningRadiusPx").GetDouble(), 6);
            }
            Assert.Equal(fixedDefaults, store.Read());
        }
        finally
        {
            if (Directory.Exists(tempDir))
                Directory.Delete(tempDir, recursive: true);
        }

        var rawDefaults = PhotoInput.PrepareDefaultSettings("sample.arw", fixedDefaults);
        Assert.Equal(fixedSettings, rawDefaults.CaptureSharpening);
        var pngDefaults = PhotoInput.PrepareDefaultSettings("sample.png", fixedDefaults);
        Assert.Equal(CaptureSharpeningSettings.Default, pngDefaults.CaptureSharpening);
        var jpgInput = PhotoInput.PrepareInputSettings("sample.jpg", new Adjustments { CaptureSharpening = fixedSettings });
        Assert.Equal(CaptureSharpeningSettings.Default, jpgInput.CaptureSharpening);
        var x3fDefaults = PhotoInput.ApplyDefaultCaptureSharpening("sample.x3f", new Adjustments(), fixedDefaults);
        Assert.Equal(CaptureSharpeningSettings.Default, x3fDefaults.CaptureSharpening);
    }

    [Fact]
    public void CaptureSharpeningRulesCacheKeysAndTransfer()
    {
        var v4Auto = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = CaptureSharpeningSettings.AutoDefault };
        var v4Manual = new Adjustments
        {
            Processing = ProcessingIdentity.V4,
            CaptureSharpening = CaptureSharpeningSettings.AutoDefault with
            {
                RadiusMode = CaptureSharpeningRadiusMode.Manual,
                Radius = 1.20,
                Iterations = 6,
                CornerBoost = 0.15
            }
        };
        var v3 = new Adjustments { Processing = ProcessingIdentity.V3 };

        Assert.True(EditorAdjustmentRules.ShowsCaptureSharpeningCard(isRawSource: true, isX3fSource: false, v4Auto));
        Assert.True(EditorAdjustmentRules.ShowsCaptureSharpeningCard(isRawSource: true, isX3fSource: false, v3));
        Assert.True(EditorAdjustmentRules.ShowsCaptureSharpeningSwitchToV4(isRawSource: true, isX3fSource: false, v3));
        Assert.False(EditorAdjustmentRules.ShowsCaptureSharpeningSwitchToV4(isRawSource: true, isX3fSource: false, v4Auto));
        Assert.False(EditorAdjustmentRules.ShowsCaptureSharpeningCard(isRawSource: false, isX3fSource: false, v4Auto));
        Assert.False(EditorAdjustmentRules.ShowsCaptureSharpeningCard(isRawSource: true, isX3fSource: true, v4Auto));
        Assert.False(EditorAdjustmentRules.ShowsCaptureSharpeningCard(isRawSource: true, isX3fSource: false, v4Auto, sourceSupportsRawDetail: false));

        var id = new OriginalIdentity("detail-v2.arw", 1, 2, 3);
        var detailScope = new EditorResetScope(EditorResetKind.Group, EditorAdjustmentGroup.Detail);
        Assert.Equal(EditorResetStatus.NoChange, EditorAdjustmentRules.PrepareReset(detailScope, new SavedEdit(id, v4Auto.Capture(), null)).Status);
        var detailReset = EditorAdjustmentRules.PrepareReset(detailScope, new SavedEdit(id, v4Manual.Capture(), null));
        Assert.Equal(EditorResetStatus.Ready, detailReset.Status);
        Assert.Equal(CaptureSharpeningSettings.AutoDefault, detailReset.Candidate!.Settings.Restore().CaptureSharpening);

        Assert.NotEqual(
            MasterRecipePreviewPlanner.MakeKey("photo://cs", v4Auto, isRaw: true),
            MasterRecipePreviewPlanner.MakeKey("photo://cs", v4Manual, isRaw: true));
        Assert.Equal(
            MasterRecipePreviewPlanner.MakeKey("photo://cs", v4Auto, isRaw: false),
            MasterRecipePreviewPlanner.MakeKey("photo://cs", v4Manual, isRaw: false));

        var refKey = new NeutralReferenceKey(id, Raster: false, ProcessingIdentity.V4, new GeometrySettings(), new LensSettings(), 640, CaptureSharpening: v4Auto.CaptureSharpening);
        Assert.True(NeutralReference.Matches(refKey, id, ProcessingIdentity.V4, new GeometrySettings(), new LensSettings(), 640, captureSharpening: v4Auto.CaptureSharpening));
        Assert.False(NeutralReference.Matches(refKey, id, ProcessingIdentity.V4, new GeometrySettings(), new LensSettings(), 640, captureSharpening: v4Manual.CaptureSharpening));

        var payloadJson = """{"payload_version":1,"scope_version":1,"source":{"identifier":"src.arw","is_raw":true,"processing_version":4},"values":{},"capture_sharpening":{"enabled":true,"radius_mode":"manual","radius":1.2,"threshold_mode":"manual","threshold":35,"iterations":6,"anti_ringing":false,"corner_boost":0.15}}""";
        var parsed = AdjustmentPayload.Parse(payloadJson);
        Assert.NotNull(parsed.CaptureSharpening);
        Assert.Equal(CaptureSharpeningRadiusMode.Manual, parsed.CaptureSharpening!.RadiusMode);
        Assert.Equal(1.2, parsed.CaptureSharpening.Radius, 6);
        Assert.Equal(35.0, parsed.CaptureSharpening.Threshold, 6);
        Assert.Equal(6, parsed.CaptureSharpening.Iterations);
        Assert.False(parsed.CaptureSharpening.AntiRinging);
        Assert.Equal(0.15, parsed.CaptureSharpening.CornerBoost, 6);

        var roundTripped = AdjustmentPayload.Parse(parsed.ToJson());
        Assert.Equal(parsed.CaptureSharpening, roundTripped.CaptureSharpening);
        using (var nativeDoc = JsonDocument.Parse(parsed.ToNativeTransferJson()))
        {
            Assert.False(nativeDoc.RootElement.TryGetProperty("capture_sharpening", out _));
        }

        var ctx = new AdjustmentTransferContext("detail-v2.arw", IsRaw: true);
        var v4Target = new SavedEdit(id, v4Auto.Capture(), null);
        var appliedV4 = AdjustmentTransfer.Prepare(parsed, v4Target, ctx);
        Assert.Equal(parsed.CaptureSharpening, appliedV4.Settings.Restore().CaptureSharpening);

        var v3Target = new SavedEdit(id, v3.Capture(), null);
        var appliedV3 = AdjustmentTransfer.Prepare(parsed, v3Target, ctx);
        Assert.Equal(ProcessingIdentity.V3, appliedV3.Settings.Restore().Processing);
        Assert.Equal(CaptureSharpeningSettings.Default, appliedV3.Settings.Restore().CaptureSharpening);

        var rasterTarget = new SavedEdit(new OriginalIdentity("detail-v2.jpg", 1, 2, 3), new Adjustments().Capture(), null);
        var appliedRaster = AdjustmentTransfer.Prepare(parsed, rasterTarget, new AdjustmentTransferContext("detail-v2.jpg", IsRaw: false));
        Assert.Equal(CaptureSharpeningSettings.Default, appliedRaster.Settings.Restore().CaptureSharpening);

        var capturedCs = AdjustmentTransfer.Capture(
            AdjustmentScope.Custom(Array.Empty<AdjustmentField>(), includeCaptureSharpening: true),
            new SavedEdit(id, v4Manual.Capture(), null),
            ctx);
        Assert.Equal(v4Manual.CaptureSharpening, capturedCs.CaptureSharpening);
    }

    [Fact]
    public void StoreUpsertPayloadEmitsPascalCaseWhileTransferEmitsSnakeCaseAndAllCasingsDeserialize()
    {
        var custom = new CaptureSharpeningSettings(
            Enabled: true,
            RadiusMode: CaptureSharpeningRadiusMode.Manual,
            Radius: 1.18,
            ThresholdMode: CaptureSharpeningThresholdMode.Manual,
            Threshold: 28.0,
            Iterations: 6,
            AntiRinging: false,
            CornerBoost: 0.25);
        var id = new OriginalIdentity("store-casing.arw", 10, 20, 30);
        var saved = new SavedEdit(id, new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = custom }.Capture(), null);

        var upsertJson = EditStore.SerializeNativeUpsertPayload(saved, provenance: null);
        using (var doc = JsonDocument.Parse(upsertJson))
        {
            var cs = doc.RootElement.GetProperty("Settings").GetProperty("CaptureSharpening");
            Assert.True(cs.GetProperty("Enabled").GetBoolean());
            Assert.Equal("manual", cs.GetProperty("RadiusMode").GetString());
            Assert.Equal(1.18, cs.GetProperty("Radius").GetDouble(), 6);
            Assert.Equal("manual", cs.GetProperty("ThresholdMode").GetString());
            Assert.Equal(28.0, cs.GetProperty("Threshold").GetDouble(), 6);
            Assert.Equal(6, cs.GetProperty("Iterations").GetInt32());
            Assert.False(cs.GetProperty("AntiRinging").GetBoolean());
            Assert.Equal(0.25, cs.GetProperty("CornerBoost").GetDouble(), 6);
            Assert.False(cs.TryGetProperty("enabled", out _));
            Assert.False(cs.TryGetProperty("radius_mode", out _));
            Assert.False(cs.TryGetProperty("anti_ringing", out _));
        }

        var payload = AdjustmentTransfer.Capture(
            AdjustmentScope.Custom(Array.Empty<AdjustmentField>(), includeCaptureSharpening: true),
            saved,
            new AdjustmentTransferContext(id.Path, IsRaw: true));
        using (var transferDoc = JsonDocument.Parse(payload.ToJson()))
        {
            var cs = transferDoc.RootElement.GetProperty("capture_sharpening");
            Assert.True(cs.GetProperty("enabled").GetBoolean());
            Assert.Equal("manual", cs.GetProperty("radius_mode").GetString());
            Assert.Equal(1.18, cs.GetProperty("radius").GetDouble(), 6);
            Assert.Equal("manual", cs.GetProperty("threshold_mode").GetString());
            Assert.Equal(28.0, cs.GetProperty("threshold").GetDouble(), 6);
            Assert.Equal(6, cs.GetProperty("iterations").GetInt32());
            Assert.False(cs.GetProperty("anti_ringing").GetBoolean());
            Assert.Equal(0.25, cs.GetProperty("corner_boost").GetDouble(), 6);
            Assert.False(cs.TryGetProperty("Enabled", out _));
            Assert.False(cs.TryGetProperty("RadiusMode", out _));
        }

        foreach (var json in new[]
        {
            """{"Enabled":true,"RadiusMode":"manual","Radius":1.18,"ThresholdMode":"manual","Threshold":28,"Iterations":6,"AntiRinging":false,"CornerBoost":0.25}""",
            """{"enabled":true,"radiusMode":"manual","radius":1.18,"thresholdMode":"manual","threshold":28,"iterations":6,"antiRinging":false,"cornerBoost":0.25}""",
            """{"enabled":true,"radius_mode":"manual","radius":1.18,"threshold_mode":"manual","threshold":28,"iterations":6,"anti_ringing":false,"corner_boost":0.25}"""
        })
        {
            var parsed = JsonSerializer.Deserialize<CaptureSharpeningSettings>(json);
            Assert.Equal(custom, parsed);
        }
    }

    [Fact]
    public void HdrTransferSummaryAndCameraDevGeometryJsonSupportCaptureSharpening()
    {
        var customCs = new CaptureSharpeningSettings(
            Enabled: true,
            RadiusMode: CaptureSharpeningRadiusMode.Manual,
            Radius: 1.15,
            ThresholdMode: CaptureSharpeningThresholdMode.Manual,
            Threshold: 30.0,
            Iterations: 5,
            AntiRinging: true,
            CornerBoost: 0.0);
        var hdrRawId = new OriginalIdentity("cam-hdr.arw", 1, 2, 3);
        var hdrRawSettings = new Adjustments { Processing = ProcessingIdentity.V4, HDR = new HDRSettings { Mode = HDRMode.Hdr } };
        var hdrRawEdit = new SavedEdit(hdrRawId, hdrRawSettings.Capture(), null);
        var hdrCtx = new AdjustmentTransferContext(hdrRawId.Path, IsRaw: true, SupportsCameraHDR: true);

        var captureErr = Assert.Throws<AdjustmentTransferException>(() =>
            AdjustmentTransfer.Capture(
                AdjustmentScope.Custom([AdjustmentField.Exposure], includeCaptureSharpening: true),
                hdrRawEdit,
                hdrCtx));
        Assert.Equal(AdjustmentFailure.Incompatible, captureErr.Failure);
        Assert.Equal("capture_sharpening", captureErr.Detail);

        var sdrSrc = new SavedEdit(
            new OriginalIdentity("src.arw", 1, 2, 3),
            new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = customCs }.Capture(),
            null);
        sdrSrc = sdrSrc with { Settings = sdrSrc.Settings.Restore().Capture() };
        var csOnlyPayload = AdjustmentTransfer.Capture(
            AdjustmentScope.Custom(Array.Empty<AdjustmentField>(), includeCaptureSharpening: true),
            sdrSrc,
            new AdjustmentTransferContext("src.arw", IsRaw: true));
        var appliedHdrCamRaw = AdjustmentTransfer.Prepare(csOnlyPayload, hdrRawEdit, hdrCtx);
        Assert.Equal(customCs, appliedHdrCamRaw.Settings.Restore().CaptureSharpening);

        var gainMapEdit = new SavedEdit(
            new OriginalIdentity("gainmap.jpg", 1, 2, 3),
            new Adjustments { HDR = new HDRSettings { Mode = HDRMode.Hdr } }.Capture(),
            null);
        var gainMapErr = Assert.Throws<AdjustmentTransferException>(() =>
            AdjustmentTransfer.Prepare(csOnlyPayload, gainMapEdit, new AdjustmentTransferContext("gainmap.jpg", IsRaw: false)));
        Assert.Equal(AdjustmentFailure.Incompatible, gainMapErr.Failure);

        var sdrEdited = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = customCs };
        sdrEdited.Set(Parameter.Exposure, 0.5);
        var mixedPayload = AdjustmentTransfer.Capture(
            AdjustmentScope.Custom([AdjustmentField.Exposure], includeCaptureSharpening: true),
            new SavedEdit(new OriginalIdentity("src2.arw", 1, 2, 3), sdrEdited.Capture(), null),
            new AdjustmentTransferContext("src2.arw", IsRaw: true));
        var appliedMixedHdr = AdjustmentTransfer.Prepare(mixedPayload, gainMapEdit, new AdjustmentTransferContext("gainmap.jpg", IsRaw: false));
        Assert.Equal(0.5, appliedMixedHdr.Settings.HDR!.Exposure, 6);

        var summary = new AdjustmentSummary(mixedPayload, System.Globalization.CultureInfo.InvariantCulture, text => text);
        Assert.Equal(1, summary.FieldCount);
        Assert.Equal(2, summary.Count);
        Assert.True(summary.IncludesCaptureSharpening);
        Assert.Equal("1.15 px · 阈值 30 · 5×", summary.CaptureSharpeningText);

        var offPayload = csOnlyPayload.WithCaptureSharpening(customCs with { Enabled = false });
        var offSummary = new AdjustmentSummary(offPayload, System.Globalization.CultureInfo.InvariantCulture, text => text);
        Assert.Equal("停用", offSummary.CaptureSharpeningText);

        var geometry = new GeometrySettings(0.1, 0.2, 0.7, 0.6, QuarterTurns: 1, FlipHorizontal: true, FlipVertical: false, StraightenDegrees: 2.5, PerspectiveHorizontal: 0.15, PerspectiveVertical: -0.1);
        var withGeometryJson = HDRSettings.ToCameraDevelopmentEditStateJson(
            4,
            new HDRCameraDevelopmentSettings(FbddLevel: 1),
            useAi: false,
            captureSharpening: customCs,
            geometry: geometry);
        using (var geomDoc = JsonDocument.Parse(withGeometryJson))
        {
            Assert.True(geomDoc.RootElement.TryGetProperty("camera_development", out var camEl));
            Assert.Equal("manual", camEl.GetProperty("capture_sharpening").GetProperty("radius_mode").GetString());
            var geomEl = geomDoc.RootElement.GetProperty("edits").GetProperty("geometry");
            Assert.Equal(0.1, geomEl.GetProperty("crop").GetProperty("x").GetDouble(), 6);
            Assert.Equal(0.7, geomEl.GetProperty("crop").GetProperty("width").GetDouble(), 6);
            Assert.Equal(1, geomEl.GetProperty("quarter_turns").GetInt32());
            Assert.True(geomEl.GetProperty("flip_horizontal").GetBoolean());
            Assert.Equal(2.5, geomEl.GetProperty("straighten_degrees").GetDouble(), 6);
            Assert.Equal(0.15, geomEl.GetProperty("perspective").GetProperty("horizontal").GetDouble(), 6);
        }
        using (var withoutGeomDoc = JsonDocument.Parse(HDRSettings.ToCameraDevelopmentEditStateJson(4, new HDRCameraDevelopmentSettings(), useAi: false)))
        {
            Assert.False(withoutGeomDoc.RootElement.TryGetProperty("edits", out _));
        }
    }

    [Fact]
    public void OpenBaselineCaptureSharpeningDrivesNeutralModifiedResetCacheAndMaskKey()
    {
        var fixedBaseline = new CaptureSharpeningDefaults { Enabled = true, RadiusMode = "fixed", RadiusPx = 1.10 }.ToNewRawSettings();
        var disabledBaseline = new CaptureSharpeningDefaults { Enabled = false }.ToNewRawSettings();
        var editedCs = fixedBaseline with { Radius = 1.35, ThresholdMode = CaptureSharpeningThresholdMode.Manual, Threshold = 25.0 };

        var id = new OriginalIdentity("baseline.arw", 1, 2, 3);
        var newRaw = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = fixedBaseline };
        Assert.Equal(fixedBaseline, EditorDocumentController.ResolveOpenBaselineCaptureSharpening(id.Path, restored: null, newRaw, fixedBaseline));
        Assert.Equal(disabledBaseline, EditorDocumentController.ResolveOpenBaselineCaptureSharpening(id.Path, restored: null, newRaw.Clone(), disabledBaseline));
        var legacySaved = new SavedEdit(id, new Adjustments { Processing = ProcessingIdentity.V4 }.Capture(), null);
        Assert.Equal(CaptureSharpeningSettings.Default, EditorDocumentController.ResolveOpenBaselineCaptureSharpening(id.Path, legacySaved, legacySaved.Settings.Restore(), fixedBaseline));
        Assert.Equal(CaptureSharpeningSettings.Default, EditorDocumentController.ResolveOpenBaselineCaptureSharpening("photo.jpg", restored: null, newRaw, fixedBaseline));
        Assert.Equal(CaptureSharpeningSettings.Default, EditorDocumentController.ResolveOpenBaselineCaptureSharpening("photo.x3f", restored: null, newRaw, fixedBaseline));

        var editedAdj = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = editedCs };
        var neutralSettings = NeutralReference.Settings(id.Path, editedAdj, fixedBaseline);
        Assert.Equal(fixedBaseline, neutralSettings.CaptureSharpening);
        var refKeyBaseline = PreviewRenderCoordinator.CreateNeutralReferenceKey(id, id.Path, newRaw, 1200, fixedBaseline);
        var refKeyEdited = PreviewRenderCoordinator.CreateNeutralReferenceKey(id, id.Path, editedAdj, 1200, fixedBaseline);
        Assert.Equal(refKeyBaseline, refKeyEdited);

        var untouchedEdit = new SavedEdit(id, newRaw.Capture(), null);
        var detailScope = new EditorResetScope(EditorResetKind.Group, EditorAdjustmentGroup.Detail);
        var allScope = new EditorResetScope(EditorResetKind.All);
        Assert.False(EditorAdjustmentRules.IsModified(detailScope, untouchedEdit, baselineCaptureSharpening: fixedBaseline));
        Assert.False(EditorAdjustmentRules.IsModified(allScope, untouchedEdit, baselineCaptureSharpening: fixedBaseline));
        Assert.Equal(EditorResetStatus.NoChange, EditorAdjustmentRules.PrepareReset(detailScope, untouchedEdit, baselineCaptureSharpening: fixedBaseline).Status);
        Assert.Equal(EditorResetStatus.NoChange, EditorAdjustmentRules.PrepareReset(allScope, untouchedEdit, baselineCaptureSharpening: fixedBaseline).Status);

        var editedEdit = new SavedEdit(id, editedAdj.Capture(), null);
        Assert.True(EditorAdjustmentRules.IsModified(detailScope, editedEdit, baselineCaptureSharpening: fixedBaseline));
        var resetDetail = EditorAdjustmentRules.PrepareReset(detailScope, editedEdit, baselineCaptureSharpening: fixedBaseline);
        Assert.Equal(EditorResetStatus.Ready, resetDetail.Status);
        Assert.Equal(fixedBaseline, resetDetail.Candidate!.Settings.Restore().CaptureSharpening);
        var resetAll = EditorAdjustmentRules.PrepareReset(allScope, editedEdit, baselineCaptureSharpening: fixedBaseline);
        Assert.Equal(EditorResetStatus.Ready, resetAll.Status);
        Assert.Equal(fixedBaseline, resetAll.Candidate!.Settings.Restore().CaptureSharpening);

        var hdrEdited = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = editedCs, HDR = new HDRSettings { Mode = HDRMode.Hdr } };
        var hdrEditedEdit = new SavedEdit(id, hdrEdited.Capture(), null);
        Assert.True(EditorAdjustmentRules.IsModified(detailScope, hdrEditedEdit, baselineCaptureSharpening: fixedBaseline));
        var hdrResetDetail = EditorAdjustmentRules.PrepareReset(detailScope, hdrEditedEdit, baselineCaptureSharpening: fixedBaseline);
        Assert.Equal(EditorResetStatus.Ready, hdrResetDetail.Status);
        Assert.Equal(fixedBaseline, hdrResetDetail.Candidate!.Settings.Restore().CaptureSharpening);

        var cache = new InspectorModificationCache();
        cache.Update(untouchedEdit, isHdrEditing: false, interacting: false, EditorAdjustmentGroup.Detail, EditorAdjustmentTool.Sharpening,
            out var groupsAtBaseline, out _, baselineCaptureSharpening: fixedBaseline);
        Assert.False(groupsAtBaseline[EditorAdjustmentGroup.Detail]);
        cache.Update(untouchedEdit, isHdrEditing: false, interacting: false, EditorAdjustmentGroup.Detail, EditorAdjustmentTool.Sharpening,
            out var groupsDifferentBaseline, out _, baselineCaptureSharpening: CaptureSharpeningSettings.AutoDefault);
        Assert.True(groupsDifferentBaseline[EditorAdjustmentGroup.Detail]);

        var key1 = PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(openRevision: 1, editedAdj);
        var exposureChanged = editedAdj.Clone();
        exposureChanged.Set(Parameter.Exposure, 1.25);
        Assert.Equal(key1, PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(openRevision: 1, exposureChanged));
        Assert.NotEqual(key1, PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(openRevision: 2, editedAdj));
        var geomChanged = editedAdj.Clone();
        geomChanged.Geometry = new GeometrySettings(0.1, 0.1, 0.8, 0.8);
        Assert.NotEqual(key1, PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(openRevision: 1, geomChanged));
        var hdrFbdd0 = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = editedCs, HDR = new HDRSettings { Mode = HDRMode.Hdr, CameraDevelopment = new HDRCameraDevelopmentSettings(FbddLevel: 0) } };
        var hdrFbdd2 = new Adjustments { Processing = ProcessingIdentity.V4, CaptureSharpening = editedCs, HDR = new HDRSettings { Mode = HDRMode.Hdr, CameraDevelopment = new HDRCameraDevelopmentSettings(FbddLevel: 2) } };
        var hdrKey0 = PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(openRevision: 1, hdrFbdd0);
        var hdrKey2 = PreviewRenderCoordinator.CreateCaptureSharpeningMaskKey(openRevision: 1, hdrFbdd2);
        Assert.NotEqual(key1, hdrKey0);
        Assert.NotEqual(hdrKey0, hdrKey2);
    }

    [Fact]
    public void VersionGatedWaveletColorNoiseBaselineResetTransferAndDiskLegacyRoundtrip()
    {
        var legacyOff = DenoiseSettings.LegacyDefault;
        var expectedV5Raw = new DenoiseSettings(Enabled: true, Luma: 0, Chroma: 10, Coarse: 0);
        // Struct default remains legacy off for backward-compatible decoding.
        Assert.Equal(new DenoiseSettings(false, 0, 46, 50), legacyOff);
        Assert.Equal(expectedV5Raw, DenoiseSettings.NewRawDefault(waveletAvailable: true));
        Assert.Equal(legacyOff, DenoiseSettings.NewRawDefault(waveletAvailable: false));

        // Version 1..4 (including current default v4 new RAW) NEVER get default wavelet denoise.
        foreach (var v in new[] { 1, 2, 3, 4 })
            Assert.Equal(legacyOff, DenoiseSettings.Baseline(v, "photo.arw", isHdrEditing: false, waveletAvailable: true));

        // Version 5 ordinary SDR RAW gets (true, 0, 10, 0); JPG/TIFF/X3F/HDR/unavailable stay off.
        Assert.Equal(expectedV5Raw, DenoiseSettings.Baseline(5, "photo.arw", isHdrEditing: false, waveletAvailable: true));
        Assert.Equal(legacyOff, DenoiseSettings.Baseline(5, "photo.jpg", isHdrEditing: false, waveletAvailable: true));
        Assert.Equal(legacyOff, DenoiseSettings.Baseline(5, "photo.tif", isHdrEditing: false, waveletAvailable: true));
        Assert.Equal(legacyOff, DenoiseSettings.Baseline(5, "photo.x3f", isHdrEditing: false, waveletAvailable: true));
        Assert.Equal(legacyOff, DenoiseSettings.Baseline(5, "photo.arw", isHdrEditing: true, waveletAvailable: true));
        Assert.Equal(legacyOff, DenoiseSettings.Baseline(5, "photo.arw", isHdrEditing: false, waveletAvailable: false));

        // Non-probing input settings stay on current default processing version (v4) with legacyOff.
        var id = new OriginalIdentity("new-raw.arw", 1, 2, 3);
        var v4RawDefaults = PhotoInput.PrepareInputSettings(id.Path, new Adjustments());
        Assert.Equal(ProcessingIdentity.V4, v4RawDefaults.Processing);
        Assert.Equal(legacyOff, v4RawDefaults.Denoise);
        Assert.Equal(legacyOff, DenoiseSettings.Baseline(v4RawDefaults.Processing.Version, id.Path, v4RawDefaults.IsHDREditing, waveletAvailable: true));

        // Disk-JSON deserialization of v3 and v4 saved records omitting the Denoise key (Must-Fix-1 regression):
        // must decode Denoise == null -> Restore().Denoise == legacyOff, not marked edited, and reset to legacyOff.
        var denoiseTool = new EditorResetScope(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Denoise);
        var detailGroup = new EditorResetScope(EditorResetKind.Group, EditorAdjustmentGroup.Detail);
        var allScope = new EditorResetScope(EditorResetKind.All);
        var tempDir = Path.Combine(Path.GetTempPath(), "rawlab-win-09c-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(tempDir);
        try
        {
            foreach (var ver in new[] { ProcessingIdentity.V3, ProcessingIdentity.V4 })
            {
                var rawPath = Path.Combine(tempDir, $"legacy-v{ver.Version}.arw");
                File.WriteAllBytes(rawPath, Array.Empty<byte>());
                var rawId = OriginalIdentity.Read(rawPath);
                var legacyAdj = PhotoInput.PrepareInputSettings(rawPath, new Adjustments { Processing = ver });
                var savedNode = JsonNode.Parse(JsonSerializer.Serialize(new SavedEdit(rawId, legacyAdj.Capture(), null)))!.AsObject();
                savedNode["Settings"]!.AsObject().Remove("Denoise");
                var jsonPath = Path.Combine(tempDir, $"record-v{ver.Version}.json");
                File.WriteAllText(jsonPath, savedNode.ToJsonString());

                var restoredFromDisk = JsonSerializer.Deserialize<SavedEdit>(File.ReadAllText(jsonPath))!;
                Assert.Null(restoredFromDisk.Settings.Denoise);
                Assert.Equal(legacyOff, restoredFromDisk.Settings.Restore().Denoise);
                Assert.False(EditorAdjustmentRules.IsModified(denoiseTool, restoredFromDisk));
                Assert.False(EditorAdjustmentRules.IsModified(allScope, restoredFromDisk));
                Assert.False(EditedPhotoPreviewKey.IsEdited(new PhotoEditState(rawId, restoredFromDisk)));
                Assert.Equal(EditorResetStatus.NoChange, EditorAdjustmentRules.PrepareReset(denoiseTool, restoredFromDisk).Status);
            }
        }
        finally
        {
            if (Directory.Exists(tempDir)) Directory.Delete(tempDir, recursive: true);
        }

        // Untouched v5 RAW is NOT marked edited (no edit badge, no record written on open).
        var v5RawDefaults = v4RawDefaults.Clone();
        v5RawDefaults.Processing = ProcessingIdentity.V5;
        v5RawDefaults.Denoise = expectedV5Raw;
        var untouchedV5 = new SavedEdit(id, v5RawDefaults.Capture(), null);
        Assert.False(EditorAdjustmentRules.IsModified(allScope, untouchedV5));
        Assert.False(EditorAdjustmentRules.IsModified(detailGroup, untouchedV5));
        Assert.False(EditorAdjustmentRules.IsModified(denoiseTool, untouchedV5));
        Assert.False(EditedPhotoPreviewKey.IsEdited(new PhotoEditState(id, untouchedV5)));
        Assert.Equal(EditorResetStatus.NoChange, EditorAdjustmentRules.PrepareReset(allScope, untouchedV5).Status);

        // Select "detail" preset then turn OFF -> exact struct default (false, 0, 46, 50) on v5:
        // marked edited, writes all 4 fields, survives exposure->0, resets to (true, 0, 10, 0), and copies OFF in modified transfer.
        var v5DetailOffAdj = v5RawDefaults.Clone();
        v5DetailOffAdj.Denoise = DenoiseSettings.Detail with { Enabled = false };
        Assert.Equal(legacyOff, v5DetailOffAdj.Denoise);
        var v5DetailOff = new SavedEdit(id, v5DetailOffAdj.Capture(), null);
        Assert.True(EditorAdjustmentRules.IsModified(denoiseTool, v5DetailOff));
        Assert.True(EditorAdjustmentRules.IsModified(allScope, v5DetailOff));
        Assert.True(EditedPhotoPreviewKey.IsEdited(new PhotoEditState(id, v5DetailOff)));

        var expZeroAdj = v5DetailOffAdj.Clone();
        expZeroAdj.Set(Parameter.Exposure, 0.5);
        expZeroAdj.Set(Parameter.Exposure, 0.0);
        var expZeroEdit = new SavedEdit(id, expZeroAdj.Capture(), null);
        Assert.True(EditorAdjustmentRules.IsModified(allScope, expZeroEdit));
        Assert.True(EditedPhotoPreviewKey.IsEdited(new PhotoEditState(id, expZeroEdit)));

        // v5 serialization writes all 4 wavelet fields even when OFF; missing key on v5 still decodes OFF.
        var v5Json = JsonNode.Parse(JsonSerializer.Serialize(v5DetailOff))!.AsObject();
        var v5DenoiseObj = v5Json["Settings"]!["Denoise"]!.AsObject();
        Assert.False(v5DenoiseObj["Enabled"]!.GetValue<bool>());
        Assert.Equal(0.0, v5DenoiseObj["Luma"]!.GetValue<double>());
        Assert.Equal(46.0, v5DenoiseObj["Chroma"]!.GetValue<double>());
        Assert.Equal(50.0, v5DenoiseObj["Coarse"]!.GetValue<double>());
        Assert.Equal(legacyOff, JsonSerializer.Deserialize<SavedEdit>(v5Json.ToJsonString())!.Settings.Restore().Denoise);
        v5Json["Settings"]!.AsObject().Remove("Denoise");
        Assert.Equal(legacyOff, JsonSerializer.Deserialize<SavedEdit>(v5Json.ToJsonString())!.Settings.Restore().Denoise);

        // Reset (tool, detail group, all) on v5 restores (true, 0, 10, 0).
        var resetDenoise = EditorAdjustmentRules.PrepareReset(denoiseTool, v5DetailOff);
        Assert.Equal(EditorResetStatus.Ready, resetDenoise.Status);
        Assert.Equal(expectedV5Raw, resetDenoise.Candidate!.Settings.Restore().Denoise);
        var resetGroup = EditorAdjustmentRules.PrepareReset(detailGroup, v5DetailOff);
        Assert.Equal(EditorResetStatus.Ready, resetGroup.Status);
        Assert.Equal(expectedV5Raw, resetGroup.Candidate!.Settings.Restore().Denoise);
        var resetAll = EditorAdjustmentRules.PrepareReset(allScope, v5DetailOff);
        Assert.Equal(EditorResetStatus.Ready, resetAll.Status);
        Assert.Equal(expectedV5Raw, resetAll.Candidate!.Settings.Restore().Denoise);
        Assert.False(EditorAdjustmentRules.IsModified(allScope, resetAll.Candidate!));

        // v4 -> v5 upgrade keeps existing OFF value; subsequent reset goes to v5 baseline; switching back to v4 uses legacyOff.
        var upgradedAdj = v4RawDefaults.Clone();
        upgradedAdj.Processing = ProcessingIdentity.V5;
        Assert.Equal(legacyOff, upgradedAdj.Denoise);
        var upgradedEdit = new SavedEdit(id, upgradedAdj.Capture(), null);
        Assert.True(EditorAdjustmentRules.IsModified(denoiseTool, upgradedEdit));
        var afterUpgradeReset = EditorAdjustmentRules.PrepareReset(denoiseTool, upgradedEdit);
        Assert.Equal(EditorResetStatus.Ready, afterUpgradeReset.Status);
        Assert.Equal(expectedV5Raw, afterUpgradeReset.Candidate!.Settings.Restore().Denoise);
        var backToV4Adj = upgradedAdj.Clone();
        backToV4Adj.Processing = ProcessingIdentity.V4;
        Assert.False(EditorAdjustmentRules.IsModified(denoiseTool, new SavedEdit(id, backToV4Adj.Capture(), null)));

        // Transfer: modified capture from v5 exposure-only RAW omits baseline wavelet; modified capture from v5 OFF RAW includes OFF.
        var ctx = new AdjustmentTransferContext("new-raw", IsRaw: true);
        var expOnlyAdj = v5RawDefaults.Clone();
        expOnlyAdj.Set(Parameter.Exposure, 0.5);
        var expPayload = AdjustmentTransfer.Capture(AdjustmentScope.Modified, new SavedEdit(id, expOnlyAdj.Capture(), null), ctx);
        Assert.False(expPayload.Values.ContainsKey(AdjustmentField.WaveletDenoise));
        var pastedExp = AdjustmentTransfer.Prepare(expPayload, untouchedV5, ctx);
        Assert.Equal(expectedV5Raw, pastedExp.Settings.Restore().Denoise);

        var offPayload = AdjustmentTransfer.Capture(AdjustmentScope.Modified, v5DetailOff, ctx);
        Assert.True(offPayload.Values.ContainsKey(AdjustmentField.WaveletDenoise));
        var pastedOff = AdjustmentTransfer.Prepare(offPayload, untouchedV5, ctx);
        Assert.Equal(legacyOff, pastedOff.Settings.Restore().Denoise);
    }

    [Fact]
    public void LightDenoiseDisplayPresetWireCustomAndSummary()
    {
        var light = DenoiseSettings.Light;
        Assert.True(light.Enabled);
        Assert.Equal(AdjustmentFieldSpec.SubFields.WaveletDenoise.NewRawDefaultLuma, light.Luma);
        Assert.Equal(AdjustmentFieldSpec.SubFields.WaveletDenoise.NewRawDefaultChroma, light.Chroma);
        Assert.Equal(AdjustmentFieldSpec.SubFields.WaveletDenoise.NewRawDefaultCoarse, light.Coarse);
        Assert.Equal(0, light.DisplayPresetIndex);
        Assert.Equal(2, light.Preset); // wire preset stays "custom" (index 2)

        // Serialized edit record and transfer payload keep wire preset = "custom"; reopened still displays Light (0).
        var id = new OriginalIdentity("light.arw", 1, 2, 3);
        var adj = new Adjustments { Denoise = light };
        var saved = new SavedEdit(id, adj.Capture(), null);
        var reopened = JsonSerializer.Deserialize<SavedEdit>(JsonSerializer.Serialize(saved))!;
        Assert.Equal(0, reopened.Settings.Restore().Denoise.DisplayPresetIndex);
        Assert.Equal(2, reopened.Settings.Restore().Denoise.Preset);

        var ctx = new AdjustmentTransferContext("light.arw", IsRaw: true);
        var payload = AdjustmentTransfer.Capture(AdjustmentScope.Custom([AdjustmentField.WaveletDenoise]), saved, ctx);
        Assert.Equal("custom", payload.Values[AdjustmentField.WaveletDenoise].GetProperty("preset").GetString());
        var pasted = AdjustmentTransfer.Prepare(payload, new SavedEdit(id, new Adjustments().Capture(), null), ctx);
        Assert.Equal(0, pasted.Settings.Restore().Denoise.DisplayPresetIndex);

        var summary = new AdjustmentSummary(payload, System.Globalization.CultureInfo.GetCultureInfo("zh-Hans"), s => s);
        var wavText = summary.ValueText(AdjustmentField.WaveletDenoise);
        Assert.EndsWith("轻微", wavText);

        // Adjusting any slider turns displayPreset into Custom (3); Detail (1) and Clean (2) remain unchanged.
        Assert.Equal(3, (light with { Luma = 1 }).DisplayPresetIndex);
        Assert.Equal(3, (light with { Chroma = 11 }).DisplayPresetIndex);
        Assert.Equal(3, (light with { Coarse = 1 }).DisplayPresetIndex);
        Assert.Equal(1, DenoiseSettings.Detail.DisplayPresetIndex);
        Assert.Equal(0, DenoiseSettings.Detail.Preset);
        Assert.Equal(2, DenoiseSettings.Clean.DisplayPresetIndex);
        Assert.Equal(1, DenoiseSettings.Clean.Preset);
    }
}
