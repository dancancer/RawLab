using System;
using System.Collections.Generic;
using System.IO;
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
        Assert.Equal(ProcessingIdentity.V4, ProcessingIdentity.Require(ProcessingIdentity.V4));
        Assert.Throws<InvalidDataException>(() => ProcessingIdentity.Require(new ProcessingIdentity("rawlab", 5, "standard")));

        var settings = new Adjustments();
        Assert.Equal(ProcessingIdentity.V4, settings.Processing);
        Assert.True(settings.RawDetail);

        settings.RawDetail = false;
        Assert.False(settings.RawDetail);
        settings.Processing = ProcessingIdentity.V4;
        Assert.False(settings.RawDetail);
        settings.Processing = ProcessingIdentity.V3;
        Assert.Equal(ProcessingIdentity.V3, settings.Processing);
        Assert.True(settings.RawDetail);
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
        var invalidV5 = validV4.Replace("\"processing_version\":4", "\"processing_version\":5");
        Assert.Throws<AdjustmentTransferException>(() => AdjustmentPayload.Parse(invalidV5));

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
            Assert.False(csEl.GetProperty("enabled").GetBoolean());
            Assert.Equal("manual", csEl.GetProperty("radius_mode").GetString());
            Assert.Equal(1.05, csEl.GetProperty("radius").GetDouble(), 6);
            Assert.Equal(5, csEl.GetProperty("iterations").GetInt32());
            Assert.False(csEl.GetProperty("anti_ringing").GetBoolean());
            Assert.Equal(0.20, csEl.GetProperty("corner_boost").GetDouble(), 6);
        }
        var restoredCustom = JsonSerializer.Deserialize<AdjustmentSnapshot>(jsonCustom)!.Restore();
        Assert.Equal(adj.CaptureSharpening, restoredCustom.CaptureSharpening);
        Assert.False(restoredCustom.RawDetail);

        var conflictNode = JsonSerializer.SerializeToNode(snapCustom)!.AsObject();
        conflictNode["RawDetail"] = true;
        var conflictSnap = conflictNode.Deserialize<AdjustmentSnapshot>()!;
        Assert.Throws<InvalidDataException>(() => conflictSnap.Restore());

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
        var jpgDefaults = PhotoInput.PrepareDefaultSettings("sample.jpg", fixedDefaults);
        Assert.Equal(CaptureSharpeningSettings.Default, jpgDefaults.CaptureSharpening);
        var x3fDefaults = PhotoInput.PrepareDefaultSettings("sample.x3f", fixedDefaults);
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
}
