using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Native")]
[Trait("Suite", "default")]
public sealed class NativeCutoverTests
{
    private static string CreateTempDir(string prefix)
    {
        var dir = Path.Combine(Path.GetTempPath(), $"rawlab-{prefix}-{Guid.NewGuid():N}");
        Directory.CreateDirectory(dir);
        return dir;
    }

    [Fact]
    public void F15UnifiedSqlitePersistenceAndMigrationWorkEndToEnd()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loaded in Native tests.");

        var root = CreateTempDir("f15-store");
        try
        {
            var editsDir = Path.Combine(root, "Edits");
            var presetsDir = Path.Combine(root, "Presets");
            Directory.CreateDirectory(editsDir);
            Directory.CreateDirectory(presetsDir);

            var samplePhoto = Path.Combine(root, "sample.jpg");
            File.WriteAllBytes(samplePhoto, [0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10]);
            var identity = OriginalIdentity.Read(samplePhoto);

            var legacyEditSettings = new Adjustments { Processing = ProcessingIdentity.Legacy };
            legacyEditSettings.Set(Parameter.Exposure, 0.75);
            legacyEditSettings.Set(Parameter.Contrast, 1.2);
            var legacySaved = new SavedEdit(identity, legacyEditSettings.Capture(), "builtin:velvia");
            var receipt = new ProcessingMigrationReceipt(
                identity,
                legacySaved,
                legacySaved,
                ProcessingMigrationReceipt.Kept);

            File.WriteAllText(Path.Combine(editsDir, "edits.json"), JsonSerializer.Serialize(new
            {
                Version = 1,
                Records = new Dictionary<string, object> { [identity.Path] = legacySaved },
                MigrationReceipts = new Dictionary<string, object> { [identity.Path] = receipt }
            }));

            var presetId = "11111111-1111-4111-8111-111111111111";
            var presetPayload = new AdjustmentPayload(
                new AdjustmentSource($"preset:{presetId}", true, 3),
                new Dictionary<AdjustmentField, JsonElement>
                {
                    [AdjustmentField.Exposure] = AdjustmentPayload.Value(0.5)
                });
            File.WriteAllText(Path.Combine(presetsDir, "presets.json"), JsonSerializer.Serialize(new
            {
                registry_version = 1,
                presets = new[]
                {
                    new
                    {
                        id = presetId,
                        name = "Migrated Look",
                        created_at = 100L,
                        updated_at = 100L,
                        payload = JsonSerializer.Deserialize<JsonElement>(presetPayload.ToJson())
                    }
                },
                retired_ids = Array.Empty<string>()
            }));

            using var editStore = new EditStore(editsDir);
            Assert.True(editStore.IsNativeSqliteBacked);
            Assert.True(File.Exists(Path.Combine(editsDir, "edits.db")));
            var migratedEdit = editStore.Find(samplePhoto);
            Assert.NotNull(migratedEdit);
            Assert.True(migratedEdit!.SameAs(legacySaved));
            Assert.NotNull(editStore.ReadProcessingMigration(samplePhoto));

            var changedEvents = 0;
            editStore.Changed += _ => changedEvents++;
            var updatedSettings = new Adjustments();
            updatedSettings.Set(Parameter.Exposure, -0.5);
            editStore.Save(samplePhoto, updatedSettings.Capture(), null);
            Assert.Equal(1, changedEvents);
            using var reopenedEditStore = new EditStore(editsDir);
            Assert.Equal(-0.5, reopenedEditStore.Find(samplePhoto)!.Settings.Restore()[Parameter.Exposure], 4);

            using var presetStore = new AdjustmentPresetStore(presetsDir);
            Assert.True(presetStore.IsNativeSqliteBacked);
            Assert.True(File.Exists(Path.Combine(presetsDir, "presets.db")));
            var listed = presetStore.List();
            Assert.Single(listed);
            Assert.Equal("Migrated Look", listed[0].Name);

            var created = presetStore.Create("Second Preset", presetPayload);
            var renamed = presetStore.Rename(created, "Renamed Preset");
            Assert.Equal(created.ID, renamed.ID);
            Assert.Equal("Renamed Preset", renamed.Name);
            presetStore.Delete(renamed);
            Assert.Single(presetStore.List());
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public void F16DomainConsolidationRoutesThroughNativeCAbi()
    {
        Assert.True(Native.IsNativeLibraryAvailable());

        var root = CreateTempDir("f16-domain");
        try
        {
            var photo = Path.Combine(root, "photo.arw");
            File.WriteAllBytes(photo, [1, 2, 3, 4]);
            var sourceEdit = new SavedEdit(OriginalIdentity.Read(photo), new Adjustments().Capture(), null);
            var targetEdit = new SavedEdit(OriginalIdentity.Read(photo), new Adjustments().Capture(), null);
            var sdrCtx = new AdjustmentTransferContext("photo.arw", IsRaw: true);
            var captured = AdjustmentTransfer.Capture(AdjustmentScope.All, sourceEdit, sdrCtx);
            var prepared = AdjustmentTransfer.Prepare(captured, targetEdit, sdrCtx);
            Assert.NotNull(prepared);
            // Revert-to-red anchor for HDR paste onto a neutral HDRSettings (ProcessingVersion == 1).
            var hdrChannels = new ToneCurveSettings(channels: new ToneCurveChannels(
                new ToneCurveShape(ToneCurveMode.Custom, [new(0, 0), new(0.5, 0.6), new(1, 1)]),
                new(), new()));
            var hdrIdentity = new OriginalIdentity("hdr.jpg", 1, 2, 3);
            var hdrSourceEdit = new SavedEdit(
                hdrIdentity,
                new Adjustments { HDR = new HDRSettings().WithTone(new HDRToneSettings { Curve = hdrChannels }) }.Capture(),
                null);
            var hdrTargetEdit = new SavedEdit(
                hdrIdentity,
                new Adjustments { HDR = new HDRSettings() }.Capture(),
                null);
            var hdrCtx = new AdjustmentTransferContext("hdr.jpg", IsRaw: false);
            var hdrCaptured = AdjustmentTransfer.Capture(AdjustmentScope.Modified, hdrSourceEdit, hdrCtx);
            var hdrPrepared = AdjustmentTransfer.Prepare(hdrCaptured, hdrTargetEdit, hdrCtx);
            Assert.Equal(hdrChannels, hdrPrepared.Settings.HDR!.ToneSettings.Curve);
            // Revert-to-red anchor for duplicate object keys inside native-validated payload JSON.
            Assert.Throws<AdjustmentTransferException>(() => AdjustmentPayload.Parse(
                """{"payload_version":1,"scope_version":1,"source":{"identifier":"dup.arw","is_raw":true,"processing_version":3},"values":{"light.exposure":1.25,"light.exposure":1.25}}"""));
            // Revert-to-red anchor for falling back to target snapshot AsShotTemperature/AsShotTint when context.CameraWhiteBalance is null.
            var recipe = MasterRecipe.All[0];
            var recipeSrc = new Adjustments();
            recipeSrc.ApplyMasterRecipe(recipe);
            var recipeDst = new Adjustments();
            recipeDst.ResolveWhiteBalance((5100, 11));
            var recipeCtx = new AdjustmentTransferContext("photo.arw", IsRaw: true, AvailableLookIDs: new HashSet<string> { "recipe:" + recipe.Id });
            var recipePayload = AdjustmentTransfer.Capture(AdjustmentScope.All, new SavedEdit(OriginalIdentity.Read(photo), recipeSrc.Capture(), null), recipeCtx);
            var recipePrepared = AdjustmentTransfer.Prepare(recipePayload, new SavedEdit(OriginalIdentity.Read(photo), recipeDst.Capture(), null), recipeCtx);
            Assert.Equal(recipe.Id, recipePrepared.Settings.MasterRecipeID);
            Assert.Equal(11, recipePrepared.Settings.AsShotTint);
            var summaryJson = AdjustmentTransferPresentation.SummarizePayloadJson(captured);
            Assert.Contains("groups", summaryJson, StringComparison.Ordinal);

            var recipeJson = CanonicalEditRecipe.Encode(new Adjustments(), isRaster: false, inputPath: photo, outputPath: Path.Combine(root, "out.jpg"));
            CanonicalEditRecipe.ValidateRecipeJson(recipeJson);
            var canonicalJson = CanonicalEditRecipe.CanonicalizeRecipeJson(recipeJson);
            Assert.Contains("exposure", canonicalJson, StringComparison.Ordinal);

            var batchDir = Path.Combine(root, "batch");
            var journal = new BatchJournal(batchDir);
            var job = BatchJob.Create(photo, new Adjustments().Capture(), null, "中性");
            job.OutputDirectory = root;
            job.Items.Add(BatchItem.Create(photo));
            journal.Save(job);
            var loadedJob = journal.Load();
            Assert.NotNull(loadedJob);
            Assert.Equal(job.Id, loadedJob!.Id);
            Assert.NotEqual(0u, BatchJournal.ComputeCrc32(Encoding.UTF8.GetBytes("rawlab")));
            journal.Discard(job);

            var diagDir = Path.Combine(root, "diag");
            var diagStore = new DiagnosticSessionStore(diagDir);
            _ = diagStore.SetRecordingEnabled(true);
            diagStore.RecordBreadcrumb("test", "stage", $"Reading {Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "secret.arw")}");
            var pkg = diagStore.BuildReportPackage("Note");
            Assert.True(SLSDiagnosticWebTracking.IsValidReportId(pkg.ReportId));
            Assert.Contains("<user>", pkg.BreadcrumbsJsonl, StringComparison.Ordinal);

            var desc = AIModelCatalog.BundledDescriptor(AIModelCatalog.WindowsX64Platform);
            if (desc != null)
            {
                var modelStore = new AIModelPackageStore(Path.Combine(root, "models"), desc);
                modelStore.CheckDiskSpace(desc);
            }
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public void F17BinaryTlvApplyAndCommittedRenderWorkWithRollbackSafety()
    {
        Assert.True(Native.IsNativeLibraryAvailable());

        using var session = new Native.Session();
        var tracker = new ParamsBinaryTlv.SessionCommitTracker();

        const uint width = 16;
        const uint height = 16;
        var rgba = new byte[width * height * 4];
        for (int i = 0; i < rgba.Length; i += 4)
        {
            rgba[i + 0] = 120;
            rgba[i + 1] = 140;
            rgba[i + 2] = 160;
            rgba[i + 3] = 255;
        }
        var pin = GCHandle.Alloc(rgba, GCHandleType.Pinned);
        try
        {
            var options = new Native.RenderOptions
            {
                Version = 1,
                StructSize = (uint)Marshal.SizeOf<Native.RenderOptions>(),
                InputType = 2, // DISPLAY_BUFFER
                InputPixels = pin.AddrOfPinnedObject(),
                InputWidth = width,
                InputHeight = height,
                InputPixelFormat = Native.PixelFormatRgba8,
                InputColorSpace = 0, // sRGB
                Intent = 0,
                SizeMode = 3,
                PreviewLongEdge = width,
                InteractivePreview = 1,
                ViewportPreview = 1,
                OutputTarget = 1,
                OutputFormat = 3, // RGBA8
                JpegQuality = 95
            };

            var settings = new Adjustments();
            tracker.CommitSdr(session, settings, isRaster: true, includeDenoise: true, OutputSharpening.Off, lutPath: null, interactive: false);
            Assert.Equal(1, tracker.JsonFramesSent);

            Native.Buffer outBuf = default;
            try
            {
                Native.Check(Native.sony2fuji_session_render_committed(session, ref options, out outBuf, IntPtr.Zero), session);
                Assert.True(outBuf.Width > 0 && outBuf.Height > 0);
            }
            finally
            {
                Native.sony2fuji_release_buffer(ref outBuf);
            }

            // Interactive drag emits RFB1 incremental patch.
            var dragged = settings.Clone();
            dragged.Set(Parameter.Exposure, 1.0);
            tracker.CommitSdr(session, dragged, isRaster: true, includeDenoise: true, OutputSharpening.Off, lutPath: null, interactive: true);
            Assert.Equal(1, tracker.BinaryPatchesSent);

            Native.Buffer draggedBuf = default;
            try
            {
                Native.Check(Native.sony2fuji_session_render_committed(session, ref options, out draggedBuf, IntPtr.Zero), session);
                Assert.True(draggedBuf.Width > 0 && draggedBuf.Height > 0);
            }
            finally
            {
                Native.sony2fuji_release_buffer(ref draggedBuf);
            }

            // Malformed RFB1 frame must fail and leave committed session state intact.
            byte[] badFrame = [(byte)'B', (byte)'A', (byte)'D', (byte)'!', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
            Assert.NotEqual(0, Native.sony2fuji_apply_params_binary(session, badFrame, (nuint)badFrame.Length));

            Native.Buffer afterRollback = default;
            try
            {
                Native.Check(Native.sony2fuji_session_render_committed(session, ref options, out afterRollback, IntPtr.Zero), session);
                Assert.True(afterRollback.Width > 0 && afterRollback.Height > 0);
            }
            finally
            {
                Native.sony2fuji_release_buffer(ref afterRollback);
            }

            // Verify HSL probe committed endpoint.
            Native.Check(Native.sony2fuji_session_create_hsl_probe_committed(session, ref options, 1, 1, out var probe), session);
            try { Assert.NotEqual(IntPtr.Zero, probe); }
            finally { if (probe != IntPtr.Zero) Native.sony2fuji_hsl_probe_destroy(probe); }

            // Verify HDR geometry size committed endpoint.
            var (gw, gh) = HDRNative.GeometrySize(100, 80, new GeometrySettings { QuarterTurns = 1 });
            Assert.Equal(80u, gw);
            Assert.Equal(100u, gh);
        }
        finally
        {
            pin.Free();
        }
    }

    [Fact]
    public void F17BinaryTlv33PointToneCurveAppliesAndRendersEndToEnd()
    {
        Assert.True(Native.IsNativeLibraryAvailable());

        var points = Enumerable.Range(0, 33)
            .Select(i =>
            {
                var x = i / 32.0;
                var y = Math.Clamp(x + 0.12 * Math.Sin(Math.PI * x), 0.0, 1.0);
                return new ToneCurvePoint(x, y);
            })
            .ToArray();

        using var session = new Native.Session();
        var tracker = new ParamsBinaryTlv.SessionCommitTracker();

        const uint width = 16;
        const uint height = 16;
        var rgba = new byte[width * height * 4];
        for (int i = 0; i < rgba.Length; i += 4)
        {
            rgba[i + 0] = 128;
            rgba[i + 1] = 128;
            rgba[i + 2] = 128;
            rgba[i + 3] = 255;
        }
        var pin = GCHandle.Alloc(rgba, GCHandleType.Pinned);
        try
        {
            var options = new Native.RenderOptions
            {
                Version = 1,
                StructSize = (uint)Marshal.SizeOf<Native.RenderOptions>(),
                InputType = 2, // DISPLAY_BUFFER
                InputPixels = pin.AddrOfPinnedObject(),
                InputWidth = width,
                InputHeight = height,
                InputPixelFormat = Native.PixelFormatRgba8,
                InputColorSpace = 0, // sRGB
                Intent = 0,
                SizeMode = 3,
                PreviewLongEdge = width,
                InteractivePreview = 1,
                ViewportPreview = 1,
                OutputTarget = 1,
                OutputFormat = 3, // RGBA8
                JpegQuality = 95
            };

            var neutral = new Adjustments();
            tracker.CommitSdr(session, neutral, isRaster: true, includeDenoise: true, OutputSharpening.Off, lutPath: null, interactive: true);
            byte baselineR;
            Native.Buffer baseBuf = default;
            try
            {
                Native.Check(Native.sony2fuji_session_render_committed(session, ref options, out baseBuf, IntPtr.Zero), session);
                baselineR = Marshal.ReadByte(baseBuf.Data);
            }
            finally
            {
                Native.sony2fuji_release_buffer(ref baseBuf);
            }

            // Schema 17 (ApplyToLuminosity=true) previously failed validation when 33-pt curve was truncated to 16 pts.
            var curved = neutral.Clone();
            curved.Curve = new ToneCurveSettings(ToneCurveMode.Custom, points, applyToLuminosity: true);
            tracker.CommitSdr(session, curved, isRaster: true, includeDenoise: true, OutputSharpening.Off, lutPath: null, interactive: true);
            Assert.Equal(1, tracker.BinaryPatchesSent);

            byte curvedR;
            Native.Buffer curvedBuf = default;
            try
            {
                Native.Check(Native.sony2fuji_session_render_committed(session, ref options, out curvedBuf, IntPtr.Zero), session);
                curvedR = Marshal.ReadByte(curvedBuf.Data);
            }
            finally
            {
                Native.sony2fuji_release_buffer(ref curvedBuf);
            }
            Assert.True(curvedR > baselineR + 10, $"Expected 33-pt lifted tone curve to brighten mid-gray (baseline={baselineR}, curved={curvedR}).");

            // FullSnapshot with 33-point curve at Schema 17 must also apply cleanly.
            var full33 = ParamsBinaryTlv.SdrSnapshot.FromSdr(curved, isRaster: true).EncodeFullSnapshot();
            Assert.Equal(0, Native.sony2fuji_apply_params_binary(session, full33, (nuint)full33.Length));
        }
        finally
        {
            pin.Free();
        }
    }

    [Fact]
    public void F17HdrDecodeCameraRawDoesNotDesyncCommitTracker()
    {
        Assert.True(Native.IsNativeLibraryAvailable());

        var rawPath = TestInputs.AiWindowRaw();
        Assert.True(File.Exists(rawPath), $"Missing camera RAW fixture: {rawPath}");
        Assert.Equal(HDRProbeState.Supported, PhotoInput.ProbeCameraRaw(rawPath, out var sourceInfo));
        Assert.NotNull(sourceInfo);

        var root = CreateTempDir("f17-hdr-desync");
        HDRSourceCache.Clear();
        try
        {
            var paths = AppPaths.CreateIsolated(root);

            static double MeanHdrLuminance(RenderedImage img)
            {
                var hdr = img.HDR!.HDR;
                var rgb = hdr.RGB;
                double sum = 0;
                int pixels = hdr.Width * hdr.Height;
                for (int i = 0; i < pixels; i++)
                {
                    int off = i * 3;
                    sum += 0.2126 * rgb[off] + 0.7152 * rgb[off + 1] + 0.0722 * rgb[off + 2];
                }
                return sum / pixels;
            }

            var exp175 = new Adjustments();
            exp175.SetHDRMode(true, sourceIsHDR: true, cameraRaw: true, proRAW: sourceInfo!.IsProRAW);
            exp175.HDR = exp175.HDR! with { Exposure = 1.75 };

            var exp175Contrast20 = exp175.Clone();
            exp175Contrast20.HDR = exp175Contrast20.HDR! with { Contrast = 20 };

            var exp175Contrast25 = exp175.Clone();
            exp175Contrast25.HDR = exp175Contrast25.HDR! with { Contrast = 25 };

            var exp0Contrast20 = new Adjustments();
            exp0Contrast20.SetHDRMode(true, sourceIsHDR: true, cameraRaw: true, proRAW: sourceInfo.IsProRAW);
            exp0Contrast20.HDR = exp0Contrast20.HDR! with { Exposure = 0.0, Contrast = 20 };

            double refExp175Lum;
            using (var refEngine = new RenderEngine(0, appPaths: paths))
            {
                var refImg = refEngine.Render(rawPath, exp175Contrast20, null, 128, interactive: false, statistics: false, clipping: false)!;
                refExp175Lum = MeanHdrLuminance(refImg);
            }

            double zeroExpLum;
            using (var zeroEngine = new RenderEngine(0, appPaths: paths))
            {
                var zeroImg = zeroEngine.Render(rawPath, exp0Contrast20, null, 128, interactive: false, statistics: false, clipping: false)!;
                zeroExpLum = MeanHdrLuminance(zeroImg);
            }

            using var engine = new RenderEngine(0, appPaths: paths);
            _ = engine.Render(rawPath, exp175, null, 128, interactive: false, statistics: false, clipping: false);

            // Force DecodeCameraRaw to run again on the same RenderEngine session.
            HDRSourceCache.Clear();

            // Interactive Contrast-only change must preserve ExposureEv = 1.75 after DecodeCameraRaw.
            var afterDecode = engine.Render(rawPath, exp175Contrast20, null, 128, interactive: true, statistics: false, clipping: false)!;
            var afterDecodeLum = MeanHdrLuminance(afterDecode);
            Assert.True(Math.Abs(afterDecodeLum - refExp175Lum) < 1e-3,
                $"Expected ExposureEv=1.75 preserved after DecodeCameraRaw (actual={afterDecodeLum}, ref={refExp175Lum}, zeroExp={zeroExpLum}).");
            Assert.True(afterDecodeLum > zeroExpLum * 2.5,
                $"Expected ExposureEv=1.75 luminance ({afterDecodeLum}) to remain well above ExposureEv=0.0 ({zeroExpLum}).");

            // Subsequent cached interactive drag emits IncrementalPatch and still preserves ExposureEv=1.75.
            var patchesBefore = engine.CommitTracker.BinaryPatchesSent;
            var afterPatch = engine.Render(rawPath, exp175Contrast25, null, 128, interactive: true, statistics: false, clipping: false)!;
            Assert.True(engine.CommitTracker.BinaryPatchesSent > patchesBefore);
            Assert.True(MeanHdrLuminance(afterPatch) > zeroExpLum * 2.5);
        }
        finally
        {
            HDRSourceCache.Clear();
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    [Trait("Suite", "editing")]
    public void NativeEditsDbWithOnlySnapshotsSurvivesUnmigratedEditsJsonReopen()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be loaded in Native tests.");

        var root = CreateTempDir("f15-snap-nonempty");
        try
        {
            var editsDir = Path.Combine(root, "Edits");
            Directory.CreateDirectory(editsDir);
            var photo = Path.Combine(root, "snap.arw");
            File.WriteAllBytes(photo, [1, 2, 3, 4]);

            // 1. Initialize edits.db with zero edit_records and one snapshot (legacy_migrated="1", no edits.json yet).
            string createdId;
            Assert.Equal(0, Native.sony2fuji_store_open(root, Native.StorePlatformWindows, out var nativeStore));
            try
            {
                var reqJson = JsonSerializer.Serialize(new
                {
                    photo_key = photo,
                    rendition = "sdr",
                    name = "Only Snapshot",
                    schema_version = 23,
                    payload = new
                    {
                        filmID = "builtin:provia",
                        settings = new { settingsVersion = 2, exposure = 0.35 }
                    }
                });
                Native.DcpBlob createBlob = default;
                Assert.Equal(0, Native.sony2fuji_edits_snapshots_create(nativeStore, reqJson, ref createBlob));
                var createdText = Native.ConsumeBlobUtf8(ref createBlob);
                using var createdDoc = JsonDocument.Parse(createdText);
                createdId = createdDoc.RootElement.GetProperty("snapshot_id").GetString()!;

                Native.DcpBlob exportBlob = default;
                Assert.Equal(0, Native.sony2fuji_edits_export_snapshot(nativeStore, ref exportBlob));
                var exportText = Native.ConsumeBlobUtf8(ref exportBlob);
                using var exportDoc = JsonDocument.Parse(exportText);
                Assert.Equal(1L, exportDoc.RootElement.GetProperty("snapshot_count").GetInt64());
                Assert.False(exportDoc.RootElement.GetProperty("records").EnumerateObject().MoveNext());
            }
            finally
            {
                Native.sony2fuji_store_close(nativeStore);
            }

            // 2. Place an unmigrated edits.json (without .migrated) so OpenNativeStoreWithRecovery checks IsNativeEditsDbEmpty.
            File.WriteAllText(Path.Combine(editsDir, "edits.json"), """{"Version":1,"Records":{}}""");

            // 3. Opening EditStore must preserve edits.db and its snapshot instead of wiping it as empty.
            using var editStore = new EditStore(editsDir);
            Assert.True(editStore.IsNativeSqliteBacked);

            Assert.Equal(0, Native.sony2fuji_store_open(root, Native.StorePlatformWindows, out var verifyStore));
            try
            {
                Native.DcpBlob getBlob = default;
                Assert.Equal(0, Native.sony2fuji_edits_snapshots_get(verifyStore, createdId, out var found, ref getBlob));
                var gotText = Native.ConsumeBlobUtf8(ref getBlob);
                Assert.Equal(1, found);
                using var gotDoc = JsonDocument.Parse(gotText);
                Assert.Equal("Only Snapshot", gotDoc.RootElement.GetProperty("name").GetString());
            }
            finally
            {
                Native.sony2fuji_store_close(verifyStore);
            }
        }
        finally
        {
            if (Directory.Exists(root)) Directory.Delete(root, recursive: true);
        }
    }
}
