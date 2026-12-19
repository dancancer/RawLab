using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;
using RawLab.Windows;
using Xunit;

namespace RawLab.Windows.Tests;

[Collection("Wpf")]
public sealed class SnapshotAndReferenceChecks
{
    private static void Check(bool condition, string message) => Assert.True(condition, message);

    private static string CreateTempDir(string prefix)
    {
        var dir = Path.Combine(Path.GetTempPath(), prefix + "-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(dir);
        return dir;
    }

    private static string WriteSolidPng(string path, int width, int height, byte r, byte g, byte b)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var stride = width * 4;
        var pixels = new byte[stride * height];
        for (var i = 0; i < pixels.Length; i += 4)
        {
            pixels[i] = b;
            pixels[i + 1] = g;
            pixels[i + 2] = r;
            pixels[i + 3] = 255;
        }
        var bmp = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        bmp.Freeze();
        var encoder = new PngBitmapEncoder();
        encoder.Frames.Add(BitmapFrame.Create(bmp));
        using var fs = File.Create(path);
        encoder.Save(fs);
        return path;
    }

    private static RenderedImage MakeRenderedFrame(byte r, byte g, byte b, int width = 16, int height = 16)
    {
        var stride = width * 4;
        var pixels = new byte[stride * height];
        for (var i = 0; i < pixels.Length; i += 4)
        {
            pixels[i] = b;
            pixels[i + 1] = g;
            pixels[i + 2] = r;
            pixels[i + 3] = 255;
        }
        var bmp = BitmapSource.Create(width, height, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        bmp.Freeze();
        var bins = new uint[768];
        bins[r] = (uint)(width * height);
        bins[256 + g] = (uint)(width * height);
        bins[512 + b] = (uint)(width * height);
        return new RenderedImage(bmp, null, bins, 0.0, 0.0, 0f, null, Backend: 0, NativeWidth: width, NativeHeight: height);
    }

    private static string RunPythonSqlite(string dbPath, string sql)
    {
        foreach (var exe in new[] { "python", "python3", "py" })
        {
            try
            {
                var psi = new ProcessStartInfo(exe)
                {
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    UseShellExecute = false,
                    CreateNoWindow = true,
                };
                psi.ArgumentList.Add("-c");
                psi.ArgumentList.Add(
                    "import sqlite3, sys; " +
                    "con = sqlite3.connect(sys.argv[1]); " +
                    "cur = con.execute(sys.argv[2]); " +
                    "rows = cur.fetchall(); " +
                    "con.commit(); " +
                    "con.close(); " +
                    "print('\\n'.join('|'.join(str(c) for c in r) for r in rows))");
                psi.ArgumentList.Add(dbPath);
                psi.ArgumentList.Add(sql);
                using var proc = Process.Start(psi);
                if (proc == null) continue;
                var stdout = proc.StandardOutput.ReadToEnd();
                var stderr = proc.StandardError.ReadToEnd();
                proc.WaitForExit(15000);
                if (proc.ExitCode != 0)
                    throw new InvalidOperationException($"sqlite via {exe} failed: {stderr}");
                return stdout.Trim();
            }
            catch (System.ComponentModel.Win32Exception)
            {
            }
        }
        throw new InvalidOperationException("No python executable available to run SQLite quarantine check.");
    }

    [Fact]
    [Trait("Category", "Model")]
    [Trait("Suite", "editing")]
    public void SnapshotModelsTransferHistoryAndReferenceLifecycleWork() => RunManaged();

    internal static void RunManaged()
    {
        var root = CreateTempDir("rawlab-snap-model");
        try
        {
            var photo = WriteSolidPng(Path.Combine(root, "photo.png"), 16, 16, 120, 140, 160);
            var identity = OriginalIdentity.Read(photo);

            // 1. Canonical V2 payload decoding preserves processing.version 1..4, RawDetail, Look, and Geometry
            var canonicalPayload = JsonSerializer.Serialize(new
            {
                filmID = "builtin:Provia.cube",
                masterRecipeID = (string?)null,
                settings = new
                {
                    settingsVersion = 2,
                    processing = new { family = "rawlab", version = 4, quality = "standard" },
                    rawDetail = false,
                    exposure = 0.65,
                    contrast = 1.12,
                    geometry = new
                    {
                        cropX = 0.1,
                        cropY = 0.2,
                        cropWidth = 0.7,
                        cropHeight = 0.6,
                        quarterTurns = 1,
                        flipHorizontal = false,
                        flipVertical = false,
                        straightenDegrees = 1.5,
                        perspectiveHorizontal = 0.0,
                        perspectiveVertical = 0.0
                    }
                }
            });
            var entry = new EditSnapshotEntry(
                SnapshotId: "11111111-1111-4111-8111-111111111111",
                PhotoKey: photo,
                Rendition: EditSnapshotRendition.Sdr,
                Name: "Test Canonical",
                SchemaVersion: 23,
                PayloadJson: canonicalPayload,
                CreatedAtMs: 1734110000000,
                UpdatedAtMs: 1734110000000);
            var decoded = entry.DecodeSavedEdit(identity);
            Check(decoded.Look == "builtin:Provia.cube", "DecodeSavedEdit preserves filmID as Look");
            Check(decoded.Settings.Processing == ProcessingIdentity.V4 && !decoded.Settings.EffectiveRawDetail,
                "DecodeSavedEdit preserves v4 processing and rawDetail=false");
            var restored = decoded.Settings.Restore();
            Check(Math.Abs(restored[Parameter.Exposure] - 0.65) < 1e-6, "DecodeSavedEdit restores exposure");
            Check(restored.Geometry.QuarterTurns == 1 && Math.Abs(restored.Geometry.CropX - 0.1) < 1e-6,
                "DecodeSavedEdit restores geometry");

            // 2. AdjustmentTransferSession.ApplySnapshotOperation: single-step Undo/Redo + dormant HDR preservation
            var storeDir = Path.Combine(root, "edits-managed");
            Directory.CreateDirectory(storeDir);
            using var store = new EditStore(storeDir);
            var session = new AdjustmentTransferSession(store);

            var initialAdj = new Adjustments
            {
                HDR = new HDRSettings { Mode = HDRMode.Sdr, Exposure = 1.375 }
            };
            initialAdj.Set(Parameter.Exposure, -0.25);
            var initialEdit = new SavedEdit(identity, initialAdj.Capture(), null);
            var seeded = store.SaveState(identity, initialEdit);

            var sdrTargetAdj = new Adjustments();
            sdrTargetAdj.Set(Parameter.Exposure, 0.9);
            sdrTargetAdj.Set(Parameter.Contrast, 1.25);
            var sdrTarget = new SavedEdit(identity, sdrTargetAdj.Capture(), "builtin:Velvia.cube");

            var txBefore = session.Transactions.Count;
            var outcome = session.ApplySnapshotOperation(seeded, sdrTarget, "Warm Look", preserveDormantHdr: true);
            Check(outcome.Status == AdjustmentStatus.Applied && outcome.Saved != null,
                "ApplySnapshotOperation applies snapshot");
            Check(session.Transactions.Count == txBefore + 1,
                "ApplySnapshotOperation creates exactly one undo transaction");
            var afterApply = outcome.Saved!.Edit!.Settings.Restore();
            Check(Math.Abs(afterApply[Parameter.Exposure] - 0.9) < 1e-6 &&
                  afterApply.HDR is { Mode: HDRMode.Sdr, Exposure: 1.375 },
                "SDR snapshot apply preserves dormant HDR exposure while updating SDR sliders");

            var undone = session.UndoPhoto(photo);
            Check(undone.Count == 1 && undone[0].Status == AdjustmentStatus.Applied,
                "Single-step UndoPhoto reverts snapshot");
            var afterUndo = undone[0].Saved!.Edit!.Settings.Restore();
            Check(Math.Abs(afterUndo[Parameter.Exposure] - (-0.25)) < 1e-6 &&
                  afterUndo.HDR is { Mode: HDRMode.Sdr, Exposure: 1.375 },
                "Single-step UndoPhoto restores exact pre-snapshot state and dormant HDR");

            var redone = session.RedoPhoto(photo);
            Check(redone.Count == 1 && redone[0].Status == AdjustmentStatus.Applied,
                "Single-step RedoPhoto reapplies snapshot");
            Check(Math.Abs(redone[0].Saved!.Edit!.Settings.Restore()[Parameter.Exposure] - 0.9) < 1e-6,
                "Single-step RedoPhoto restores snapshot exposure");

            // 3. EditorViewState & PreviewRenderCoordinator Reference View lifecycle & display resolution
            using var preview = new PreviewRenderCoordinator();
            var activeFrame = MakeRenderedFrame(200, 120, 80);
            var neutralFrame = MakeRenderedFrame(100, 100, 100);
            var refFrame = MakeRenderedFrame(30, 120, 230);
            preview.Result = activeFrame;
            preview.NeutralResult = neutralFrame;
            preview.ReferenceFrame = refFrame;
            preview.View.SelectReference(ReferenceSourceKind.ExternalImage(photo), ComparisonMode.SideBySide);
            Check(preview.IsReferenceViewActive && !preview.View.NeedsReference,
                "Reference View sets IsReferenceViewActive without requesting neutral re-render");

            var displays = preview.ResolveViewingFrameDisplays(
                hasFile: true,
                isClosing: false,
                isRenderFailed: false,
                isReferenceCurrent: false,
                isOverlayActive: false,
                isHdrEditing: false,
                sharpenRadius: 1.0,
                sharpenMasking: 0.0,
                getHdrPresentationBitmap: frame => frame?.Image,
                ensureInspectionOverlayBitmap: bmp => bmp);
            Check(ReferenceEquals(displays.NeutralDisplay, refFrame.DisplayImage) &&
                  ReferenceEquals(displays.ComparisonDisplay, refFrame.DisplayImage) &&
                  displays.NeutralClipping == null &&
                  ReferenceEquals(displays.ResultDisplay, activeFrame.DisplayImage),
                "ResolveViewingFrameDisplays routes ReferenceFrame to left/wipe panes without clipping overlay");

            var prevGen = preview.ReferenceRenderGeneration;
            preview.ClearReferenceView(evictCache: true);
            Check(!preview.IsReferenceViewActive &&
                  preview.ReferenceFrame == null &&
                  preview.ReferenceSource == null &&
                  preview.ReferenceRenderGeneration > prevGen,
                "ClearReferenceView immediately clears frame, source, and bumps generation");

            preview.ReferenceFrame = refFrame;
            preview.View.SelectReference(ReferenceSourceKind.FolderPhoto(photo));
            preview.ResetForNewSource(null);
            Check(!preview.IsReferenceViewActive && preview.ReferenceFrame == null && preview.ReferenceSource == null,
                "ResetForNewSource immediately releases Reference View state");
        }
        finally
        {
            try { Directory.Delete(root, recursive: true); } catch { }
        }
    }

    [StaFact]
    [Trait("Category", "WpfModel")]
    [Trait("Suite", "editing")]
    public void NativeSnapshotsQuarantineDormantHdrAndReferenceViewEndToEndWork() =>
        WpfTestHost.Run(() =>
        {
            var root = CreateTempDir("rawlab-snap-e2e");
            MainWindow? window = null;
            try
            {
                var dngFixture = TestInputs.AiWindowRaw();
                Check(File.Exists(dngFixture), "Expected bayer-demosaic.dng fixture at " + dngFixture);

                // 1. Native SQLite Snapshot CRUD + SDR/HDR independence + lazy quarantine + G2 self-write fence
                var nativeEditsDir = Path.Combine(root, "native-store", "Edits");
                Directory.CreateDirectory(nativeEditsDir);
                var dbPath = Path.Combine(nativeEditsDir, "edits.db");
                var nativePhoto = Path.Combine(root, "native-sample.dng");
                File.Copy(dngFixture, nativePhoto);
                var nativeId = OriginalIdentity.Read(nativePhoto);

                using (var store = new EditStore(nativeEditsDir))
                {
                    Check(store.IsNativeSqliteBacked, "EditStore under Edits/ uses native SQLite");

                    var sdrAdj = new Adjustments { Processing = ProcessingIdentity.V4, RawDetail = false };
                    sdrAdj.Set(Parameter.Exposure, 0.75);
                    var sdrSaved = new SavedEdit(nativeId, sdrAdj.Capture(), "builtin:Provia.cube");

                    var hdrAdj = new Adjustments
                    {
                        HDR = new HDRSettings { Mode = HDRMode.Hdr, Exposure = 1.4 }
                    };
                    var hdrSaved = new SavedEdit(nativeId, hdrAdj.Capture(), null);

                    var createdSdr = store.CreateSnapshot(nativePhoto, EditSnapshotRendition.Sdr, "Warm Look", sdrSaved);
                    var createdHdr = store.CreateSnapshot(nativePhoto, EditSnapshotRendition.Hdr, "Warm Look", hdrSaved);
                    Check(createdSdr.SnapshotId != createdHdr.SnapshotId,
                        "Native SQLite allows identical snapshot names across SDR and HDR");

                    var duplicate = Assert.Throws<EditSnapshotException>(() =>
                        store.CreateSnapshot(nativePhoto, EditSnapshotRendition.Sdr, "Warm Look", sdrSaved));
                    Check(duplicate.Reason == EditSnapshotFailure.DuplicateName,
                        "Duplicate name in same rendition fails with DuplicateName");

                    var sdrList = store.ListSnapshots(nativePhoto, EditSnapshotRendition.Sdr);
                    var hdrList = store.ListSnapshots(nativePhoto, EditSnapshotRendition.Hdr);
                    Check(sdrList.Snapshots.Count == 1 && sdrList.Snapshots[0].SnapshotId == createdSdr.SnapshotId,
                        "ListSnapshots(Sdr) isolates SDR snapshots");
                    Check(hdrList.Snapshots.Count == 1 && hdrList.Snapshots[0].SnapshotId == createdHdr.SnapshotId,
                        "ListSnapshots(Hdr) isolates HDR snapshots");

                    var renamed = store.RenameSnapshot(createdSdr.SnapshotId, "Warm Look v2");
                    Check(renamed.Name == "Warm Look v2", "RenameSnapshot updates name");

                    var fetched = store.GetSnapshot(createdSdr.SnapshotId);
                    Check(fetched != null && fetched.Name == "Warm Look v2", "GetSnapshot returns updated entry");
                    var decoded = fetched!.DecodeSavedEdit(nativeId);
                    Check(Math.Abs(decoded.Settings.Restore()[Parameter.Exposure] - 0.75) < 1e-6 &&
                          !decoded.Settings.EffectiveRawDetail,
                        "GetSnapshot decodes canonical V2 payload with RawDetail=false intact");

                    // Inject a corrupt snapshot row directly in SQLite to test lazy quarantine + G2 self-write fence
                    const string corruptId = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
                    var lookupKey = nativePhoto.ToLowerInvariant().Replace("'", "''");
                    var photoSql = nativePhoto.Replace("'", "''");
                    RunPythonSqlite(dbPath,
                        "INSERT INTO edit_snapshots (snapshot_id, photo_key, lookup_key, rendition, name, schema_version, payload_json, created_at, updated_at, is_unusable, raw_unusable_blob) " +
                        $"VALUES ('{corruptId}', '{photoSql}', '{lookupKey}', 'sdr', 'Broken Snap', 23, '{{bad-json', 1734110000000, 1734110000000, 0, NULL);");

                    var seqBefore = store.LastNotifySequence;
                    var afterQuarantine = store.ListSnapshots(nativePhoto, EditSnapshotRendition.Sdr);
                    Check(afterQuarantine.Snapshots.Count == 1 && afterQuarantine.Snapshots[0].SnapshotId == createdSdr.SnapshotId,
                        "Lazy quarantine keeps healthy snapshots intact");
                    Check(afterQuarantine.Quarantined.Count == 1 && afterQuarantine.Quarantined[0].SnapshotId == corruptId,
                        "Lazy quarantine isolates corrupt row into Quarantined");
                    Check(store.LastNotifySequence > seqBefore && !store.HasExternalChangeSinceLastWrite(out _),
                        "G2: Lazy quarantine updates EditStore write markers so ExternalStoreWatcher does not see self-write");

                    var qEx = Assert.Throws<EditSnapshotException>(() => store.GetSnapshot(corruptId));
                    Check(qEx.Reason == EditSnapshotFailure.Quarantined,
                        "GetSnapshot on quarantined row throws EditSnapshotFailure.Quarantined");

                    Check(store.DeleteSnapshot(corruptId), "DeleteSnapshot cleans up quarantined row");
                    Check(store.DeleteSnapshot(createdSdr.SnapshotId), "DeleteSnapshot removes SDR row");
                    Check(store.DeleteSnapshot(createdHdr.SnapshotId), "DeleteSnapshot removes HDR row");
                }

                // 2. Full MainWindow WPF workflow: dormant HDR preservation, 20-cycle single-step Undo/Redo,
                //    Reference View read-only, dual histograms, cross-image RGB+HSB probes, cache release
                var folder = Path.Combine(root, "folder");
                var externalDir = Path.Combine(root, "external");
                var winOut = Path.Combine(root, "win-ui");
                Directory.CreateDirectory(folder);
                Directory.CreateDirectory(externalDir);

                var activePhoto = Path.Combine(folder, "active.dng");
                File.Copy(dngFixture, activePhoto);
                var peerPhoto = WriteSolidPng(Path.Combine(folder, "peer_green.png"), 32, 24, 40, 210, 80);
                var secondPhoto = WriteSolidPng(Path.Combine(folder, "second_red.png"), 24, 24, 225, 60, 45);
                var externalPhoto = WriteSolidPng(Path.Combine(externalDir, "external_blue.png"), 40, 20, 35, 115, 235);

                window = TestWindowState.CreateIsolatedWindow(winOut, width: 1360, height: 860);
                window.GpuMode.SelectedIndex = 1; // CPU for deterministic headless test execution
                window.Show();

                // Seed a legacy v2 (C5) edit record on peerPhoto to verify Reference View never triggers migration/writes
                var peerIdentity = OriginalIdentity.Read(peerPhoto);
                var peerV2 = new Adjustments { Processing = ProcessingIdentity.C5 };
                peerV2.Set(Parameter.Exposure, 0.35);
                var peerSeeded = window.EditStoreInstance!.SaveState(peerIdentity, new SavedEdit(peerIdentity, peerV2.Capture(), null));

                window.OpenFile(activePhoto);
                WpfTestHost.PumpUntil(() => !window.SchedulerBusy && window.CurrentResult != null && !window.RenderFailed);

                // Seed dormant HDR exposure = 1.25 then return to SDR
                window.HDREditMenu.IsChecked = true;
                window.HDREditMenu.RaiseEvent(new RoutedEventArgs(System.Windows.Controls.MenuItem.ClickEvent));
                WpfTestHost.PumpUntil(() => window.HDREditMenu.IsEnabled && window.Settings.IsHDREditing && window.CurrentResult?.HDR != null && !window.SchedulerBusy);
                window.Settings.Set(Parameter.Exposure, 1.25);
                window.MarkEditedForTests();
                Check(window.SaveEditsForTests(), "Save HDR state before returning to SDR");
                var hdrSnap = window.CreateEditSnapshot("HDR Bright");
                Check(hdrSnap != null && hdrSnap.Rendition == EditSnapshotRendition.Hdr, "CreateEditSnapshot in HDR");

                window.HDREditMenu.IsChecked = false;
                window.HDREditMenu.RaiseEvent(new RoutedEventArgs(System.Windows.Controls.MenuItem.ClickEvent));
                WpfTestHost.PumpUntil(() => window.HDREditMenu.IsEnabled && !window.Settings.IsHDREditing && window.CurrentResult != null && window.CurrentResult.HDR == null && !window.SchedulerBusy);
                Check(window.EditSnapshotsForTests.Count == 0, "SDR snapshot list excludes HDR snapshots");

                // Create 20 SDR snapshots and run 20 apply + single-step Undo + Redo cycles
                var created = new List<EditSnapshotEntry>();
                for (var idx = 1; idx <= 20; idx++)
                {
                    window.Settings.Set(Parameter.Exposure, idx * 0.05);
                    window.Settings.Set(Parameter.Contrast, 1.0 + idx * 0.01);
                    window.MarkEditedForTests();
                    Check(window.SaveEditsForTests(), $"Cycle {idx}: save edits");
                    var snap = window.CreateEditSnapshot($"Cycle-{idx}");
                    Check(snap != null, $"Cycle {idx}: create snapshot");
                    created.Add(snap!);
                }
                WpfTestHost.PumpUntil(() => !window.SchedulerBusy && window.CurrentResult != null);

                for (var idx = 1; idx <= 20; idx++)
                {
                    var prevExp = window.Settings[Parameter.Exposure];
                    var prevCon = window.Settings[Parameter.Contrast];
                    var target = created[idx - 1];
                    var targetExp = idx * 0.05;
                    var priorTx = window.TransferSessionForTests.Transactions.Count;

                    Check(window.ApplyEditSnapshot(target), $"Cycle {idx}: ApplyEditSnapshot succeeds");
                    WpfTestHost.PumpUntil(() => !window.SchedulerBusy && Math.Abs(window.Settings[Parameter.Exposure] - targetExp) < 1e-6);
                    Check(window.TransferSessionForTests.Transactions.Count == priorTx + 1,
                        $"Cycle {idx}: ApplyEditSnapshot records 1 undo transaction");

                    var diskRecord = window.EditStoreInstance.ReadState(activePhoto);
                    Check(diskRecord.Edit?.Settings.HDR is { Mode: HDRMode.Sdr } dh && Math.Abs(dh.Exposure - 1.25) < 1e-6,
                        $"Cycle {idx}: SDR snapshot apply preserves dormant HDR exposure (1.25)");

                    window.RunPhotoHistoryForTests(undo: true);
                    WpfTestHost.PumpUntil(() => !window.SchedulerBusy &&
                                                Math.Abs(window.Settings[Parameter.Exposure] - prevExp) < 1e-6 &&
                                                Math.Abs(window.Settings[Parameter.Contrast] - prevCon) < 1e-6);

                    window.RunPhotoHistoryForTests(undo: false);
                    WpfTestHost.PumpUntil(() => !window.SchedulerBusy && Math.Abs(window.Settings[Parameter.Exposure] - targetExp) < 1e-6);
                }

                // Pin folder peer photo in Reference View -> read-only, dual histograms
                window.PinFolderReferencePhoto(peerPhoto, edge: 256);
                WpfTestHost.PumpUntil(() => !window.ReferenceLoadingForTests && window.ReferenceFrameForTests != null);
                Check(window.IsReferenceViewActive, "Reference View active for folder peer photo");
                Check(window.ReferenceHistogramContainer.Visibility == Visibility.Visible &&
                      window.ReferenceHistogram.Bins is { Length: 768 } &&
                      window.Histogram.Bins is { Length: 768 },
                    "Dual histograms populated for Reference and Active panes");
                var peerAfter = window.EditStoreInstance.ReadState(peerPhoto);
                Check(peerAfter.SameAs(peerSeeded) && window.EditStoreInstance.ReadProcessingMigration(peerPhoto) == null,
                    "Folder peer reference photo remains strictly read-only with v2 record untouched");

                // Pin external read-only image -> zero DB writes + cross-image RGB+HSB probes
                window.PinExternalReferenceImage(externalPhoto, edge: 256);
                WpfTestHost.PumpUntil(() => !window.ReferenceLoadingForTests && window.ReferenceFrameForTests != null);
                Check(window.EditStoreInstance.ReadState(externalPhoto).Edit == null &&
                      window.EditStoreInstance.ReadProcessingMigration(externalPhoto) == null,
                    "External reference image never writes to edit_records or processing_migrations");

                window.InspectionState.MonitorEnabled = true;
                window.NeutralCanvas.RaiseEvent(new RoutedEventArgs(FrameworkElement.LoadedEvent));
                window.UpdateInspectionHoverForTests(new Point(0.5, 0.5));
                Check(window.InspectionReferenceReadoutRow.Visibility == Visibility.Visible,
                    "Cross-image reference readout row visible");
                Check(window.InspectionReferenceLiveRgb.Text.Contains("RGB ", StringComparison.Ordinal) &&
                      window.InspectionReferenceLiveHsb.Text.Contains("HSB ", StringComparison.Ordinal),
                    "Reference probe displays RGB + HSB readout");
                var refSample = window.SampleInspectionReferenceLiveForTests();
                Check(refSample is { } rs && rs.B > rs.R && rs.HueDeg is > 190 and < 240,
                    "External blue reference probe computes blue RGB + HSB via native lutools");
                Check(window.ReferenceHistogram.LuminanceCursor != null && window.Histogram.LuminanceCursor != null,
                    "Dual histogram luminance cursors active in Reference View");

                // Snapshot reference with geometry vs cropped active photo
                window.Settings.Geometry = new GeometrySettings();
                window.Settings.Set(Parameter.Exposure, -0.4);
                window.MarkEditedForTests();
                Check(window.SaveEditsForTests(), "Save uncropped state");
                var uncroppedSnap = window.CreateEditSnapshot("Uncropped Ref");
                Check(uncroppedSnap != null, "Create uncropped snapshot");

                window.PinInspectionAnchorForTests(0.05, 0.05);
                Check(window.InspectionState.Anchors.Count == 1, "Pinned corner anchor");
                var cornerAnchor = window.InspectionState.Anchors[0];

                window.Settings.Geometry = new GeometrySettings(CropX: 0.4, CropY: 0.4, CropWidth: 0.2, CropHeight: 0.2);
                window.MarkEditedForTests();
                window.ScheduleForTests();
                WpfTestHost.PumpUntil(() => !window.SchedulerBusy && window.CurrentResult != null);

                window.PinSnapshotReference(uncroppedSnap!, edge: 256);
                WpfTestHost.PumpUntil(() => !window.ReferenceLoadingForTests && window.ReferenceFrameForTests != null);
                var snapAnchorPt = window.InspectionReferenceDisplayPointForTests(cornerAnchor);
                Check(snapAnchorPt is { } sp && Math.Abs(sp.X - 0.05) < 1e-2 && Math.Abs(sp.Y - 0.05) < 1e-2,
                    "Snapshot reference projects anchor through snapshot geometry even when cropped out on active");

                // Live hover on active pane (crop 0.4..0.6) projects through snapshot geometry to uncropped snapshot crosshair (0.42, 0.42)
                window.UpdateInspectionHoverForTests(new Point(0.1, 0.1));
                var liveRefOut = window.InspectionReferenceLiveOutputPointForTests();
                Check(liveRefOut is { } lr && Math.Abs(lr.X - 0.42) < 1e-2 && Math.Abs(lr.Y - 0.42) < 1e-2,
                    "Live probe projects active output through snapshot geometry onto uncropped snapshot");
                Check(window.NeutralCanvas.InspectionLivePointForTests is { } ncPt &&
                      Math.Abs(ncPt.X - 0.42) < 1e-2 && Math.Abs(ncPt.Y - 0.42) < 1e-2,
                    "NeutralCanvas companion crosshair renders at projected snapshot output coordinate");

                // Reference-pane hover on snapshot maps snapshot output -> source -> active output
                window.UpdateReferenceInspectionHoverForTests(new Point(0.5, 0.5));
                Check(window.InspectionState.LiveOutputPoint is { } actHover &&
                      Math.Abs(actHover.X - 0.5) < 1e-2 && Math.Abs(actHover.Y - 0.5) < 1e-2,
                    "Reference-pane hover maps snapshot output through source to active output");
                window.UpdateReferenceInspectionHoverForTests(new Point(0.05, 0.05));
                Check(window.InspectionState.LiveOutputPoint == null &&
                      window.NeutralCanvas.InspectionLivePointForTests is { } ncCropped &&
                      Math.Abs(ncCropped.X - 0.05) < 1e-2 && Math.Abs(ncCropped.Y - 0.05) < 1e-2,
                    "Reference-pane hover outside active crop clears active LiveOutputPoint while keeping reference crosshair");

                // Serialized Reference Worker + ClearReferenceView disposal safety under rapid Pin* / Dispose churn
                for (var cycle = 0; cycle < 8; cycle++)
                {
                    window.PinExternalReferenceImage(externalPhoto, edge: 256);
                    window.PinFolderReferencePhoto(peerPhoto, edge: 256);
                    window.PinSnapshotReference(uncroppedSnap!, edge: 256);
                    if (cycle % 2 == 0)
                        window.ClearReferenceView(evictCache: true);
                }
                window.ClearReferenceView(evictCache: true);
                WpfTestHost.PumpUntil(() => window.WaitForReferenceWorkerIdleForTestsAsync().IsCompleted);
                Check(!window.HasReferenceEngineForTests && !window.IsReferenceViewActive && window.ReferenceFrameForTests == null,
                    "Concurrent Pin*/ClearReferenceView churn serializes safely and disposes ReferenceEngine cleanly");

                window.PinSnapshotReference(uncroppedSnap!, edge: 256);
                WpfTestHost.PumpUntil(() => !window.ReferenceLoadingForTests && window.ReferenceFrameForTests != null);
                Check(window.ReferenceErrorForTests == null && window.ReferenceFrameForTests != null,
                    "PinSnapshotReference succeeds cleanly after engine eviction churn");

                // Cache release checks: ReclaimPreviewCaches, SetComparisonMode(false), HDR toggle, OpenFile
                window.ReclaimPreviewCaches();
                Check(!window.IsReferenceViewActive && window.ReferenceFrameForTests == null && window.ReferenceSourceForTests == null &&
                      window.ReferenceHistogramContainer.Visibility == Visibility.Collapsed,
                    "ReclaimPreviewCaches immediately releases reference frame, source, and hides reference histogram");

                window.PinExternalReferenceImage(externalPhoto, edge: 256);
                WpfTestHost.PumpUntil(() => !window.ReferenceLoadingForTests && window.ReferenceFrameForTests != null);
                window.SetComparisonMode(false, false);
                Check(!window.IsReferenceViewActive && window.ReferenceFrameForTests == null && window.ReferenceSourceForTests == null,
                    "Exiting comparison mode immediately releases reference frame and source");

                window.PinExternalReferenceImage(externalPhoto, edge: 256);
                WpfTestHost.PumpUntil(() => !window.ReferenceLoadingForTests && window.ReferenceFrameForTests != null);
                window.HDREditMenu.IsChecked = true;
                window.HDREditMenu.RaiseEvent(new RoutedEventArgs(System.Windows.Controls.MenuItem.ClickEvent));
                WpfTestHost.PumpUntil(() => window.HDREditMenu.IsEnabled && window.Settings.IsHDREditing && window.CurrentResult?.HDR != null && !window.SchedulerBusy);
                Check(!window.IsReferenceViewActive && window.ReferenceFrameForTests == null && window.ReferenceSourceForTests == null,
                    "SDR->HDR toggle immediately releases reference frame and source");

                window.PinExternalReferenceImage(externalPhoto, edge: 256);
                WpfTestHost.PumpUntil(() => !window.ReferenceLoadingForTests && window.ReferenceFrameForTests != null);
                window.OpenFile(secondPhoto);
                Check(!window.IsReferenceViewActive && window.ReferenceFrameForTests == null && window.ReferenceSourceForTests == null,
                    "OpenFile (photo switch) immediately releases reference frame and source");
                WpfTestHost.PumpUntil(() => !window.SchedulerBusy && window.CurrentFile == secondPhoto && window.CurrentResult != null);
            }
            finally
            {
                if (window != null)
                {
                    window.UpdateQuitApproved = true;
                    window.Close();
                }
                try { Directory.Delete(root, recursive: true); } catch { }
            }
        });
}
