using System.IO;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class AIDenoiseModeTests : IDisposable
{
    private readonly string tempRoot;

    public AIDenoiseModeTests()
    {
        tempRoot = Path.Combine(Path.GetTempPath(), "rlaidm-" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(tempRoot);
    }

    public void Dispose()
    {
        try
        {
            if (Directory.Exists(tempRoot))
                Directory.Delete(tempRoot, recursive: true);
        }
        catch (Exception) { }
    }

    [Fact]
    public void SnapshotSameAsDistinguishesAIDenoiseMode()
    {
        var fast = new Adjustments { AIDenoiseEnabled = true, AIDenoiseMode = "fast" }.Capture();
        var quality = new Adjustments { AIDenoiseEnabled = true, AIDenoiseMode = "quality" }.Capture();

        Assert.False(fast.SameAs(quality));
        Assert.False(quality.SameAs(fast));
        Assert.True(quality.SameAs(new Adjustments { AIDenoiseEnabled = true, AIDenoiseMode = "quality" }.Capture()));
    }

    [Fact]
    public void EditStoreSavePersistsStandaloneAIDenoiseModeToggle()
    {
        var photoPath = Path.Combine(tempRoot, "sample.arw");
        File.WriteAllBytes(photoPath, [0x01, 0x02, 0x03, 0x04]);
        var storePath = Path.Combine(tempRoot, "edits.json");
        var store = new EditStore(storePath);

        var initial = new Adjustments { AIDenoiseEnabled = true, AIDenoiseMode = "fast" };
        store.Save(photoPath, initial.Capture(), null);
        Assert.Equal("fast", store.Find(photoPath)?.Settings.Restore().AIDenoiseMode);

        // Standalone mode toggle without changing any other adjustment must persist.
        var toggled = new Adjustments { AIDenoiseEnabled = true, AIDenoiseMode = "quality" };
        store.Save(photoPath, toggled.Capture(), null);
        Assert.Equal("quality", store.Find(photoPath)?.Settings.Restore().AIDenoiseMode);
    }

    [Fact]
    public void EditorAdjustmentRulesDetectsAndResetsAIDenoiseModeInSDRAndHDR()
    {
        var identity = new OriginalIdentity("sample.arw", 10, 20, 30);
        var denoiseToolScope = new EditorResetScope(EditorResetKind.Tool, Tool: EditorAdjustmentTool.Denoise);
        var detailGroupScope = new EditorResetScope(EditorResetKind.Group, Group: EditorAdjustmentGroup.Detail);
        var allScope = new EditorResetScope(EditorResetKind.All);

        // SDR: standalone mode change marks Denoise/Detail/All modified and resets back to fast.
        var sdr = new SavedEdit(identity, new Adjustments { AIDenoiseMode = "quality" }.Capture(), null);
        Assert.True(EditorAdjustmentRules.IsModified(denoiseToolScope, sdr));
        Assert.True(EditorAdjustmentRules.IsModified(detailGroupScope, sdr));
        Assert.True(EditorAdjustmentRules.IsModified(allScope, sdr));

        var sdrToolReset = EditorAdjustmentRules.PrepareReset(denoiseToolScope, sdr);
        Assert.Equal(EditorResetStatus.Ready, sdrToolReset.Status);
        Assert.Equal("fast", sdrToolReset.Candidate!.Settings.Restore().AIDenoiseMode);

        var sdrGroupReset = EditorAdjustmentRules.PrepareReset(detailGroupScope, sdr);
        Assert.Equal(EditorResetStatus.Ready, sdrGroupReset.Status);
        Assert.Equal("fast", sdrGroupReset.Candidate!.Settings.Restore().AIDenoiseMode);

        // HDR: Denoise / Detail / All reset clears HDRCameraAIEnabled and AIDenoiseMode.
        var hdrAdj = new Adjustments
        {
            HDR = new HDRSettings { Mode = HDRMode.Hdr },
            HDRCameraAIEnabled = true,
            AIDenoiseMode = "quality",
        };
        var hdr = new SavedEdit(identity, hdrAdj.Capture(), null);
        Assert.True(EditorAdjustmentRules.IsModified(denoiseToolScope, hdr));
        Assert.True(EditorAdjustmentRules.IsModified(allScope, hdr));

        var hdrToolReset = EditorAdjustmentRules.PrepareReset(denoiseToolScope, hdr);
        Assert.Equal(EditorResetStatus.Ready, hdrToolReset.Status);
        Assert.False(hdrToolReset.Candidate!.Settings.HDRCameraAIEnabled);
        Assert.Equal("fast", hdrToolReset.Candidate.Settings.Restore().AIDenoiseMode);

        var hdrAllReset = EditorAdjustmentRules.PrepareReset(allScope, hdr);
        Assert.Equal(EditorResetStatus.Ready, hdrAllReset.Status);
        Assert.False(hdrAllReset.Candidate!.Settings.HDRCameraAIEnabled);
        Assert.Equal("fast", hdrAllReset.Candidate.Settings.Restore().AIDenoiseMode);
    }

    [Fact]
    public void AdjustmentTransferPreviewCaptureRejectsUncommittedAIDenoiseModeDraft()
    {
        var identity = new OriginalIdentity("sample.arw", 10, 20, 30);
        var context = new AdjustmentTransferContext("sample.arw", IsRaw: true, AnalogAvailable: true);
        var committed = new SavedEdit(identity, new Adjustments().Capture(), null);
        var draft = new SavedEdit(identity, new Adjustments { AIDenoiseMode = "quality" }.Capture(), null);

        var ex = Assert.Throws<AdjustmentTransferException>(
            () => AdjustmentTransfer.PreviewCapture(AdjustmentScope.Standard, draft, committed, context));
        Assert.Equal(AdjustmentFailure.Draft, ex.Failure);
    }
}
