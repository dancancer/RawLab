using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text.Json;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class CameraInputProfileModelTests
{
    private static readonly string ValidSha = new('a', 64);

    private static CameraInputProfileSettings SampleDcp(bool hueSatMap = true, bool lookTable = true, bool toneCurve = false) => new()
    {
        Source = CameraInputProfileSources.DcpFile,
        Sha256 = ValidSha,
        ProfileName = "Camera Standard",
        UniqueCameraModel = "Test Camera",
        HueSatMap = hueSatMap,
        LookTable = lookTable,
        ToneCurve = toneCurve,
    };

    private static CameraInputProfileSettings SampleDng(int index = 0) => new()
    {
        Source = CameraInputProfileSources.DngEmbedded,
        DngProfileIndex = index,
        ProfileName = "Embedded Vivid",
        UniqueCameraModel = "Test Camera",
        HueSatMap = true,
        LookTable = false,
        ToneCurve = true,
    };

    [Fact]
    public void SettingsValidationFlagBitmaskAndDisplayName()
    {
        var dcp = SampleDcp(hueSatMap: true, lookTable: false, toneCurve: true);
        Assert.True(dcp.IsValid);
        Assert.True(dcp.IsDcpFile);
        Assert.False(dcp.IsDngEmbedded);
        Assert.Equal(5u, dcp.FlagBitmask);
        Assert.Equal("Camera Standard", dcp.DisplayName);

        var dng = SampleDng(index: 2);
        Assert.True(dng.IsValid);
        Assert.True(dng.IsDngEmbedded);
        Assert.Equal(5u, dng.FlagBitmask);
        Assert.Equal("Embedded Vivid", dng.DisplayName);

        Assert.Equal("DCP (aaaaaaaa)", (dcp with { ProfileName = "  " }).DisplayName);
        Assert.Equal("#3", (dng with { ProfileName = null }).DisplayName);

        Assert.False((dcp with { Sha256 = null }).IsValid);
        Assert.False((dcp with { Sha256 = new string('A', 64) }).IsValid);
        Assert.False((dcp with { Sha256 = new string('a', 63) }).IsValid);
        Assert.False((dcp with { DngProfileIndex = 0 }).IsValid);
        Assert.False((dng with { DngProfileIndex = null }).IsValid);
        Assert.False((dng with { DngProfileIndex = -1 }).IsValid);
        Assert.False((dng with { DngProfileIndex = CameraInputProfileSettings.MaxDngProfileIndex + 1 }).IsValid);
        Assert.False((dng with { Sha256 = "not-hex" }).IsValid);
        Assert.Throws<InvalidDataException>(() => (dcp with { Sha256 = "bad" }).Validate());
    }

    [Fact]
    public void AdjustmentsPersistenceGatingAndResetSemantics()
    {
        var dcp = SampleDcp(toneCurve: true);
        var settings = new Adjustments { Processing = ProcessingIdentity.V4, InputProfile = dcp };
        Assert.Equal(dcp, settings.InputProfile);

        // Staying on v4 preserves InputProfile; leaving v4 clears it.
        settings.Processing = ProcessingIdentity.V4;
        Assert.Equal(dcp, settings.InputProfile);
        settings.Processing = ProcessingIdentity.V3;
        Assert.Null(settings.InputProfile);

        // Snapshot JSON round-trip with camelCase inner fields and PascalCase outer InputProfile key.
        var v4 = new Adjustments { Processing = ProcessingIdentity.V4, InputProfile = dcp };
        var snap = v4.Capture();
        var json = JsonSerializer.Serialize(snap);
        using (var doc = JsonDocument.Parse(json))
        {
            var ipEl = doc.RootElement.GetProperty("InputProfile");
            Assert.Equal("dcp_file", ipEl.GetProperty("source").GetString());
            Assert.Equal(ValidSha, ipEl.GetProperty("sha256").GetString());
            Assert.True(ipEl.GetProperty("toneCurve").GetBoolean());
        }
        var restored = JsonSerializer.Deserialize<AdjustmentSnapshot>(json)!.Restore();
        Assert.Equal(dcp, restored.InputProfile);
        Assert.True(snap.SameAs(restored.Capture()));
        Assert.False(snap.SameAs((v4.Clone().Capture()) with { InputProfile = null }));

        // Non-v4 snapshot silently drops InputProfile; invalid InputProfile throws InvalidDataException.
        var v3Snap = snap with { Processing = ProcessingIdentity.V3 };
        Assert.Null(v3Snap.Restore().InputProfile);
        var badSnap = snap with { InputProfile = new CameraInputProfileSettings { Source = CameraInputProfileSources.DcpFile, Sha256 = "bad" } };
        Assert.Throws<InvalidDataException>(() => badSnap.Restore());

        // Raster & X3F stripping
        Assert.Null(PhotoInput.PrepareInputSettings("photo.jpg", v4).InputProfile);
        Assert.Equal(dcp, PhotoInput.PrepareInputSettings("photo.dng", v4).InputProfile);
        Assert.Null(PhotoInput.PrepareBatchSettings("src.dng", "dst.jpg", v4).InputProfile);
        Assert.Null(PhotoInput.PrepareBatchSettings("src.dng", "dst.x3f", v4, _ => X3fMode.Legacy).InputProfile);

        var x3fClone = v4.Clone();
        x3fClone.SelectX3fMode(X3fMode.Normal);
        Assert.Null(x3fClone.InputProfile);

        // EditorAdjustmentRules gating
        Assert.True(EditorAdjustmentRules.ShowsCameraInputProfileSection(isRawSource: true, isX3fSource: false, v4));
        Assert.True(EditorAdjustmentRules.CanEditCameraInputProfile(isRawSource: true, isX3fSource: false, v4, locked: false));
        Assert.False(EditorAdjustmentRules.CanEditCameraInputProfile(isRawSource: true, isX3fSource: false, v4, locked: true));
        Assert.False(EditorAdjustmentRules.ShowsCameraInputProfileSection(isRawSource: false, isX3fSource: false, v4));
        Assert.False(EditorAdjustmentRules.ShowsCameraInputProfileSection(isRawSource: true, isX3fSource: true, v4));
        Assert.False(EditorAdjustmentRules.ShowsCameraInputProfileSection(isRawSource: true, isX3fSource: false, new Adjustments { Processing = ProcessingIdentity.V3 }));

        // Reset All preserves InputProfile on RAW
        var edit = new SavedEdit(new OriginalIdentity("photo.dng", 10, 100, 0), snap with { Values = [1, 1.5, 6500, 0, 1, 0, 0, 0, 1, 0] }, null);
        var resetPlan = EditorAdjustmentRules.PrepareReset(new(EditorResetKind.All), edit);
        Assert.Equal(EditorResetStatus.Ready, resetPlan.Status);
        Assert.Equal(dcp, resetPlan.Candidate!.Settings.InputProfile);

        // MasterRecipePreviewKey includes InputProfile
        var kNone = MasterRecipePreviewPlanner.MakeKey("src", new Adjustments { Processing = ProcessingIdentity.V4 }, isRaw: true);
        var kDcp = MasterRecipePreviewPlanner.MakeKey("src", v4, isRaw: true);
        Assert.NotEqual(kNone, kDcp);
        Assert.Equal(dcp, kDcp!.InputProfile);
    }

    private sealed class FakeGateway(Func<string, string?, CameraInputProfileProbeResult> probe) : ICameraInputProfileGateway
    {
        public CameraInputProfileProbeResult Probe(string dcpPath, string? rawPath) => probe(dcpPath, rawPath);
        public IReadOnlyList<DngEmbeddedProfileEntry> ListDngEmbeddedProfiles(string dngPath) => [];
    }

    [Fact]
    public void StoreInstallsVerifiesDetectsTamperMismatchAndMissing()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-win-dcp-store-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var storeDir = Path.Combine(root, "CameraInputProfiles");
            var payload = "synthetic-dcp-payload"u8.ToArray();
            var sha = Convert.ToHexString(SHA256.HashData(payload)).ToLowerInvariant();
            var srcDcp = Path.Combine(root, "CameraStandard.dcp");
            File.WriteAllBytes(srcDcp, payload);

            var okGateway = new FakeGateway((_, _) => new CameraInputProfileProbeResult(
                Status: Native.StatusOk,
                ErrorCode: (uint)Native.CameraInputProfileError.Ok,
                CalibrationCount: 2,
                Illuminant1: 17,
                Illuminant2: 21,
                Flags: Native.CameraInputProfileFlagForwardMatrix | Native.CameraInputProfileFlagHueSatMap,
                MatchesRaw: true,
                RawErrorCode: 0,
                DefaultBlackRender: 0,
                BaselineExposureOffset: 0.0,
                Sha256: sha,
                UniqueCameraModel: "Test Camera",
                ProfileName: "Camera Standard"));

            var installed = CameraInputProfileStore.InstallFromFile(srcDcp, "photo.dng", storeDir, okGateway);
            Assert.Equal(sha, installed.Settings.Sha256);
            Assert.Equal("Camera Standard", installed.Settings.ProfileName);
            Assert.True(File.Exists(installed.FilePath));
            Assert.Equal(installed.FilePath, CameraInputProfileStore.VerifiedPath(installed.Settings, storeDir));
            Assert.Equal(installed.FilePath, CameraInputProfileStore.ResolvePathIfValid(installed.Settings, storeDir));

            var listed = CameraInputProfileStore.ListImportedProfiles(storeDir);
            Assert.Single(listed);
            Assert.Equal(sha, listed[0].Sha256);

            // Non-.dcp extension rejected
            var badExt = Path.Combine(root, "look.cube");
            File.WriteAllBytes(badExt, payload);
            var extErr = Assert.Throws<CameraInputProfileStoreException>(() =>
                CameraInputProfileStore.InstallFromFile(badExt, "photo.dng", storeDir, okGateway));
            Assert.Equal(CameraInputProfileStoreErrorKind.NotDcpFile, extErr.Kind);

            // Mismatched camera model rejected
            var mismatchGateway = new FakeGateway((_, _) => new CameraInputProfileProbeResult(
                Status: Native.StatusOk,
                ErrorCode: (uint)Native.CameraInputProfileError.Ok,
                CalibrationCount: 1,
                Illuminant1: 21,
                Illuminant2: 0,
                Flags: 0,
                MatchesRaw: false,
                RawErrorCode: (uint)Native.CameraInputProfileError.CameraModelMismatch,
                DefaultBlackRender: 0,
                BaselineExposureOffset: 0.0,
                Sha256: sha,
                UniqueCameraModel: "Other Camera",
                ProfileName: "Wrong"));
            var mismatchErr = Assert.Throws<CameraInputProfileStoreException>(() =>
                CameraInputProfileStore.InstallFromFile(srcDcp, "photo.dng", storeDir, mismatchGateway));
            Assert.Equal(CameraInputProfileStoreErrorKind.Incompatible, mismatchErr.Kind);
            Assert.Equal((uint)Native.CameraInputProfileError.CameraModelMismatch, mismatchErr.NativeErrorCode);

            // Tampered DCP triggers HashMismatch and ResolvePathIfValid returns null
            using (var fs = new FileStream(installed.FilePath, FileMode.Append, FileAccess.Write)) fs.WriteByte(0x55);
            var tamperErr = Assert.Throws<CameraInputProfileStoreException>(() =>
                CameraInputProfileStore.VerifiedPath(installed.Settings, storeDir));
            Assert.Equal(CameraInputProfileStoreErrorKind.HashMismatch, tamperErr.Kind);
            Assert.Null(CameraInputProfileStore.ResolvePathIfValid(installed.Settings, storeDir));

            // Deleted DCP triggers MissingProfile
            File.Delete(installed.FilePath);
            var missingErr = Assert.Throws<CameraInputProfileStoreException>(() =>
                CameraInputProfileStore.VerifiedPath(installed.Settings, storeDir));
            Assert.Equal(CameraInputProfileStoreErrorKind.MissingProfile, missingErr.Kind);
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public void BatchSelectionExportValidatesInputProfileInPrepareAndFreezeToctou()
    {
        var root = Path.Combine(Path.GetTempPath(), "rawlab-win-batch-ip-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(root);
        try
        {
            var editsDir = Path.Combine(root, "edits");
            var batchDir = Path.Combine(root, "batch");
            var outDir = Path.Combine(root, "out");
            var profileDir = Path.Combine(root, "CameraInputProfiles");
            Directory.CreateDirectory(outDir);
            Directory.CreateDirectory(profileDir);

            var rawPath = Path.Combine(root, "sample.dng");
            File.WriteAllBytes(rawPath, new byte[64]);
            var payload = "batch-dcp-bytes"u8.ToArray();
            var sha = Convert.ToHexString(SHA256.HashData(payload)).ToLowerInvariant();
            var dcpPath = CameraInputProfileStore.AssetPath(sha, profileDir);
            var dcpProfile = new CameraInputProfileSettings
            {
                Source = CameraInputProfileSources.DcpFile,
                Sha256 = sha,
                ProfileName = "Batch DCP",
            };

            using var store = new EditStore(editsDir);
            store.Save(rawPath, new Adjustments { Processing = ProcessingIdentity.V4, InputProfile = dcpProfile }.Capture(), null);
            var journal = new BatchJournal(batchDir);
            var exporter = new BatchSelectionExport(store, journal, _ => null, cameraInputProfileDirectory: profileDir);
            var photo = CollectionPhoto.Read(rawPath);

            // Missing DCP blocks Prepare
            var missingReview = exporter.Prepare([photo], [], ExportFormat.Jpeg, null, outDir, _ => null);
            Assert.False(missingReview.Ready);
            Assert.Equal(CameraInputProfileStoreException.MissingProfile().Message, missingReview.Rows[0].Error);

            // Valid DCP passes Prepare
            File.WriteAllBytes(dcpPath, payload);
            var validReview = exporter.Prepare([photo], [], ExportFormat.Jpeg, null, outDir, _ => null);
            Assert.True(validReview.Ready);

            // Tampering between Prepare and FreezeCore fails TOCTOU
            using (var fs = new FileStream(dcpPath, FileMode.Append, FileAccess.Write)) fs.WriteByte(0x01);
            var toctouErr = Assert.Throws<CameraInputProfileStoreException>(() =>
                exporter.FreezeCore(validReview, [photo.ID], _ => null));
            Assert.Equal(CameraInputProfileStoreErrorKind.HashMismatch, toctouErr.Kind);

            // DNG embedded profile passes without external file
            var dngProfile = SampleDng(index: 0);
            store.Save(rawPath, new Adjustments { Processing = ProcessingIdentity.V4, InputProfile = dngProfile }.Capture(), null);
            var dngReview = exporter.Prepare([photo], [], ExportFormat.Jpeg, null, outDir, _ => null);
            Assert.True(dngReview.Ready);
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }
}
