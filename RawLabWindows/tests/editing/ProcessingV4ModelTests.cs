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
        // Keeping v4 preserves RawDetail = false.
        settings.Processing = ProcessingIdentity.V4;
        Assert.False(settings.RawDetail);
        // Leaving v4 auto-resets RawDetail = true.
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

        // Stale RawDetail:false on v3 repairs to true.
        var v3Node = JsonSerializer.SerializeToNode(new Adjustments { Processing = ProcessingIdentity.V3 }.Capture())!.AsObject();
        v3Node["RawDetail"] = false;
        var staleSnap = v3Node.Deserialize<AdjustmentSnapshot>()!;
        Assert.True(staleSnap.EffectiveRawDetail);
        Assert.True(staleSnap.Restore().RawDetail);

        // Non-boolean RawDetail is rejected.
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

        // AI denoise keeps toggle visible but disables interaction.
        var v4Ai = v4Off.Clone();
        v4Ai.AIDenoiseEnabled = true;
        Assert.True(EditorAdjustmentRules.ShowsRawDetailToggle(isRawSource: true, isX3fSource: false, v4Ai));
        Assert.False(EditorAdjustmentRules.CanToggleRawDetail(isRawSource: true, isX3fSource: false, v4Ai, locked: false));

        // Raster, X3F, non-Camera-RAW HDR, and v3 hide the toggle.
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

        // RawDetail=false is identity, not counted as modified, and preserved across Reset All.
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

        // AdjustmentPayload accepts v4 and rejects v5.
        var validV4 = """{"payload_version":1,"scope_version":1,"source":{"identifier":"a","is_raw":true,"processing_version":4},"values":{"light.exposure":0.75}}""";
        var parsedV4 = AdjustmentPayload.Parse(validV4);
        Assert.Equal(4, parsedV4.Source.ProcessingVersion);
        var invalidV5 = validV4.Replace("\"processing_version\":4", "\"processing_version\":5");
        Assert.Throws<AdjustmentTransferException>(() => AdjustmentPayload.Parse(invalidV5));

        // PreviewCapture detects uncommitted RawDetail change as draft.
        var ctx = new AdjustmentTransferContext("ref.arw", IsRaw: true);
        Assert.Throws<AdjustmentTransferException>(() =>
            AdjustmentTransfer.PreviewCapture(AdjustmentScope.All, new SavedEdit(id, v4Off.Capture(), null), new SavedEdit(id, v4On.Capture(), null), ctx));

        // Prepare from v4+off onto v3 retains target v3 with RawDetail == true.
        var v3Target = new SavedEdit(id, new Adjustments { Processing = ProcessingIdentity.V3 }.Capture(), null);
        var notices = new List<AdjustmentTransferNotice>();
        var applied = AdjustmentTransfer.Prepare(parsedV4, v3Target, ctx with { OnTransferNotice = notices.Add });
        var restoredTarget = applied.Settings.Restore();
        Assert.Equal(0.75, restoredTarget[Parameter.Exposure], 6);
        Assert.Equal(ProcessingIdentity.V3, restoredTarget.Processing);
        Assert.True(restoredTarget.RawDetail);
        Assert.Contains(AdjustmentTransferNotice.RetainedTargetProcessingVersion, notices);
    }
}
