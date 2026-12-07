using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Xunit;

namespace RawLab.Windows.Tests;

[Trait("Category", "Model")]
public sealed class BatchPipelineTests
{
    private static string CreateTempDirectory()
    {
        var path = Path.Combine(Path.GetTempPath(), "rawlab-batch-test-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(path);
        return path;
    }

    private static (BatchJob Job, string JournalDir, string OutputDir) CreateTestJob(
        string root, int count, bool sameBaseName = false)
    {
        var inputDir = Path.Combine(root, "in");
        var outputDir = Path.Combine(root, "out");
        var journalDir = Path.Combine(root, "journal");
        Directory.CreateDirectory(inputDir);
        Directory.CreateDirectory(outputDir);
        Directory.CreateDirectory(journalDir);

        var job = BatchJob.Create(Path.Combine(inputDir, "source.arw"), new Adjustments().Capture(), null, "Neutral");
        job.OutputDirectory = outputDir;
        job.OutputFormat = ExportFormat.Jpeg;

        for (var i = 0; i < count; i++)
        {
            var fileName = sameBaseName ? $"sub_{i}/photo.arw" : $"photo_{i}.arw";
            var fullPath = Path.Combine(inputDir, fileName);
            Directory.CreateDirectory(Path.GetDirectoryName(fullPath)!);
            File.WriteAllText(fullPath, $"raw-bytes-{i}");
            job.Items.Add(BatchItem.Create(fullPath) with { Selected = true });
        }

        return (job, journalDir, outputDir);
    }

    [Fact]
    public void BatchRunner_ThreeStagesOverlapConcurrentlyAndFinishCleanly()
    {
        var root = CreateTempDirectory();
        try
        {
            var (job, journalDir, outputDir) = CreateTestJob(root, 3);
            var journal = new BatchJournal(journalDir);

            using var stage2Item0Entered = new ManualResetEventSlim(false);
            using var stage1Item1Prefetched = new ManualResetEventSlim(false);
            using var releaseStage2Item0 = new ManualResetEventSlim(false);

            var stage1Calls = 0;
            var stage2Calls = 0;
            var stage1OverlappedWithStage2 = false;

            BatchRunner.Run(
                job,
                journal,
                failuresOnly: false,
                CancellationToken.None,
                (_, _) => { },
                (input, _, _, destination, _, _) =>
                {
                    var callIdx = Interlocked.Increment(ref stage2Calls);
                    File.WriteAllText(destination, "rendered:" + Path.GetFileName(input));
                    if (callIdx == 1)
                    {
                        stage2Item0Entered.Set();
                        // Wait briefly for Stage 1 to prefetch the second item concurrently while Stage 2 runs item 0.
                        stage1OverlappedWithStage2 = stage1Item1Prefetched.Wait(TimeSpan.FromSeconds(5));
                        releaseStage2Item0.Wait(TimeSpan.FromSeconds(5));
                    }
                },
                resolveX3fMode: null,
                prepareStage1: (input, _, _) =>
                {
                    var idx = Interlocked.Increment(ref stage1Calls);
                    if (idx >= 2)
                    {
                        stage2Item0Entered.Wait(TimeSpan.FromSeconds(5));
                        stage1Item1Prefetched.Set();
                        releaseStage2Item0.Set();
                    }
                },
                decodeConcurrencyOverride: 2,
                encodeConcurrencyOverride: 2);

            Assert.True(stage1OverlappedWithStage2);
            Assert.Equal(3, stage2Calls);
            Assert.All(job.Items, item =>
            {
                Assert.Equal(BatchStatus.Succeeded, item.Status);
                Assert.NotNull(item.Output);
                Assert.True(File.Exists(item.Output));
                Assert.False(File.Exists(job.TemporaryPath(item)));
            });
            Assert.Equal(3, Directory.GetFiles(outputDir, "*.jpg").Length);
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public async Task BatchRunner_UniqueOutput_ConcurrentReservationNeverCollides()
    {
        var dir = CreateTempDirectory();
        try
        {
            var reserved = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var outputs = new System.Collections.Concurrent.ConcurrentBag<string>();
            var startGate = new ManualResetEventSlim(false);

            var tasks = Enumerable.Range(0, 12).Select(_ => Task.Run(() =>
            {
                startGate.Wait();
                var dest = BatchRunner.ReserveUniqueOutput(dir, "photo-Neutral", "jpg", reserved);
                outputs.Add(dest);
            })).ToArray();

            startGate.Set();
            await Task.WhenAll(tasks);

            Assert.Equal(12, outputs.Count);
            Assert.Equal(12, outputs.Distinct(StringComparer.OrdinalIgnoreCase).Count());
        }
        finally
        {
            Directory.Delete(dir, recursive: true);
        }
    }

    [Fact]
    public void BatchRunner_SameBaseNameAcrossConcurrentPublishWorkers_ProducesDistinctFiles()
    {
        var root = CreateTempDirectory();
        try
        {
            var (job, journalDir, outputDir) = CreateTestJob(root, 4, sameBaseName: true);
            var journal = new BatchJournal(journalDir);

            BatchRunner.Run(
                job,
                journal,
                failuresOnly: false,
                CancellationToken.None,
                (_, _) => { },
                (input, _, _, destination, _, _) => File.WriteAllText(destination, "out:" + input),
                resolveX3fMode: null,
                prepareStage1: null,
                decodeConcurrencyOverride: 2,
                encodeConcurrencyOverride: 2);

            var actualOutputs = job.Items.Select(x => x.Output!).ToArray();
            Assert.Equal(4, actualOutputs.Distinct(StringComparer.OrdinalIgnoreCase).Count());
            Assert.All(actualOutputs, path => Assert.True(File.Exists(path)));
            Assert.Equal(4, Directory.GetFiles(outputDir, "*.jpg").Length);
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public void BatchRunner_MidQueueCancellation_DrainsPublishingItemAndLeavesRemainingWaiting()
    {
        var root = CreateTempDirectory();
        try
        {
            var (job, journalDir, _) = CreateTestJob(root, 4);
            var journal = new BatchJournal(journalDir);
            using var cts = new CancellationTokenSource();
            var renderCount = 0;

            BatchRunner.Run(
                job,
                journal,
                failuresOnly: false,
                cts.Token,
                (snapshot, _) =>
                {
                    if (snapshot.Items[1].Status == BatchStatus.Running)
                        cts.Cancel();
                },
                (input, _, _, destination, _, _) =>
                {
                    Interlocked.Increment(ref renderCount);
                    File.WriteAllText(destination, "ok:" + Path.GetFileName(input));
                });

            Assert.Equal(2, renderCount);
            Assert.True(job.Cancelled);
            Assert.False(job.Interrupted);
            Assert.Equal(BatchStatus.Succeeded, job.Items[0].Status);
            Assert.Equal(BatchStatus.Succeeded, job.Items[1].Status);
            Assert.Equal(BatchStatus.Waiting, job.Items[2].Status);
            Assert.Equal(BatchStatus.Waiting, job.Items[3].Status);
            Assert.True(File.Exists(job.Items[0].Output!));
            Assert.True(File.Exists(job.Items[1].Output!));
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public void BatchRunner_StorageFailureOnFirstItem_StopsRemainingItemsFromRendering()
    {
        var root = CreateTempDirectory();
        try
        {
            var (job, journalDir, _) = CreateTestJob(root, 3);
            var journal = new BatchJournal(journalDir);
            var renderCount = 0;

            Assert.Throws<OutputWriteException>(() => BatchRunner.Run(
                job,
                journal,
                failuresOnly: false,
                CancellationToken.None,
                (_, _) => { },
                (_, _, _, _, _, _) =>
                {
                    Interlocked.Increment(ref renderCount);
                    throw new OutputWriteException("disk full");
                }));

            Assert.Equal(1, renderCount);
            Assert.True(job.Interrupted);
            Assert.Equal(BatchStatus.Failed, job.Items[0].Status);
            Assert.Equal(BatchStatus.Waiting, job.Items[1].Status);
            Assert.Equal(BatchStatus.Waiting, job.Items[2].Status);
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public void BatchJournal_MergeNativeRowUpdates_RecoversStatusesOutputsAndErrors()
    {
        var root = CreateTempDirectory();
        try
        {
            var (job, _, outputDir) = CreateTestJob(root, 3);
            job.Items[1] = job.Items[1] with { Status = BatchStatus.Running };
            var publishedPath = Path.Combine(outputDir, "photo_0-Neutral.jpg");
            File.WriteAllText(publishedPath, "jpg-content");
            var completedIdentity = OriginalIdentity.Read(publishedPath);

            var nativePayload = JsonSerializer.Serialize(new
            {
                id = job.Id.ToString("D"),
                source = new
                {
                    started = true,
                    items_extra = new Dictionary<string, object>
                    {
                        [job.Items[0].Id.ToString("D")] = new { completed_identity = completedIdentity }
                    }
                },
                rows = new object[]
                {
                    new { id = job.Items[0].Id.ToString("D"), status = "succeeded", output_uri = publishedPath, error = (string?)null, awaiting_target_settings = false },
                    new { id = job.Items[1].Id.ToString("D"), status = "needs_confirmation", output_uri = Path.Combine(outputDir, "photo_1-Neutral.jpg"), error = (string?)null, awaiting_target_settings = false },
                    new { id = job.Items[2].Id.ToString("D"), status = "failed", output_uri = (string?)null, error = "decode failed", awaiting_target_settings = false }
                }
            });

            var merged = BatchJournal.MergeNativeRowUpdates(job, nativePayload);
            Assert.True(merged);
            Assert.True(job.Started);
            Assert.Equal(BatchStatus.Succeeded, job.Items[0].Status);
            Assert.Equal(publishedPath, job.Items[0].Output);
            Assert.Equal(completedIdentity, job.Items[0].CompletedIdentity);
            Assert.Equal(BatchStatus.Publishing, job.Items[1].Status);
            Assert.Equal(Path.Combine(outputDir, "photo_1-Neutral.jpg"), job.Items[1].Output);
            Assert.Equal(BatchStatus.Failed, job.Items[2].Status);
            Assert.Equal("decode failed", job.Items[2].Error);
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public async Task BatchJournal_ConcurrentSavesAndLoad_RemainSerializedAndReadable()
    {
        var root = CreateTempDirectory();
        try
        {
            var (job, journalDir, _) = CreateTestJob(root, 2);
            var journal = new BatchJournal(journalDir);
            journal.Save(job);

            var tasks = Enumerable.Range(0, 8).Select(i => Task.Run(() =>
            {
                var copy = job.Copy();
                copy.Started = true;
                copy.Items[0] = copy.Items[0] with { Status = i % 2 == 0 ? BatchStatus.Running : BatchStatus.Succeeded };
                journal.Save(copy);
                _ = journal.Load();
            })).ToArray();

            await Task.WhenAll(tasks);

            var loaded = journal.Load();
            Assert.NotNull(loaded);
            Assert.Equal(job.Id, loaded!.Id);
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public async Task BatchRunner_Stage2RunningSnapshot_CannotRegressStage3SucceededOnDisk()
    {
        static int StatusRank(BatchStatus status) => status switch
        {
            BatchStatus.Waiting => 0,
            BatchStatus.Running => 1,
            BatchStatus.Publishing => 2,
            BatchStatus.Failed => 3,
            BatchStatus.Succeeded => 3,
            _ => 0
        };

        var root = CreateTempDirectory();
        try
        {
            const int count = 12;
            var (job, journalDir, _) = CreateTestJob(root, count);
            var journal = new BatchJournal(journalDir);
            var jobJsonPath = Path.Combine(journalDir, "job.json");
            var sampleLock = new object();
            var maxDiskRanks = new int[count];
            var regressions = new List<string>();

            BatchJob? SampleDisk()
            {
                lock (sampleLock)
                {
                    if (!File.Exists(jobJsonPath)) return null;
                    var disk = AtomicJson.Read<BatchJob>(jobJsonPath);
                    for (var i = 0; i < count; i++)
                    {
                        var rank = StatusRank(disk.Items[i].Status);
                        if (rank < maxDiskRanks[i])
                        {
                            regressions.Add($"item[{i}] regressed from rank {maxDiskRanks[i]} to {rank} ({disk.Items[i].Status})");
                        }
                        if (rank > maxDiskRanks[i])
                        {
                            maxDiskRanks[i] = rank;
                        }
                    }
                    return disk;
                }
            }

            using var stopPoller = new CancellationTokenSource();
            var poller = Task.Run(() =>
            {
                while (!stopPoller.IsCancellationRequested)
                {
                    SampleDisk();
                    Thread.Sleep(5);
                }
            });

            try
            {
                await Task.Run(() => BatchRunner.Run(
                    job,
                    journal,
                    failuresOnly: false,
                    CancellationToken.None,
                    (snapshot, _) =>
                    {
                        var disk = SampleDisk();
                        if (disk is null) return;
                        lock (sampleLock)
                        {
                            for (var i = 0; i < count; i++)
                            {
                                if (snapshot.Items[i].Status == BatchStatus.Succeeded &&
                                    disk.Items[i].Status != BatchStatus.Succeeded)
                                {
                                    regressions.Add($"item[{i}] callback saw Succeeded but disk had {disk.Items[i].Status}");
                                }
                            }
                        }
                    },
                    (input, _, _, destination, _, _) =>
                    {
                        SampleDisk();
                        File.WriteAllText(destination, "rendered:" + Path.GetFileName(input));
                    },
                    resolveX3fMode: null,
                    prepareStage1: (_, _, _) => Thread.Sleep(1),
                    decodeConcurrencyOverride: 4,
                    encodeConcurrencyOverride: 4));
            }
            finally
            {
                stopPoller.Cancel();
                await poller;
            }

            Assert.Empty(regressions);
            var loaded = journal.Load();
            Assert.NotNull(loaded);
            Assert.All(loaded!.Items, item => Assert.Equal(BatchStatus.Succeeded, item.Status));
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }
}

[Trait("Category", "Native")]
[Trait("Suite", "default")]
public sealed class BatchJournalNativeTests
{
    private static string CreateTempDirectory()
    {
        var path = Path.Combine(Path.GetTempPath(), "rawlab-batch-native-test-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(path);
        return path;
    }

    [Fact]
    public void BatchJournal_NativeRoundTrip_AppendsRbj3AndRecoversNeedsConfirmation()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be available for BatchJournalNativeTests.");

        var root = CreateTempDirectory();
        try
        {
            var inputDir = Path.Combine(root, "in");
            var outputDir = Path.Combine(root, "out");
            var journalDir = Path.Combine(root, "journal");
            Directory.CreateDirectory(inputDir);
            Directory.CreateDirectory(outputDir);
            Directory.CreateDirectory(journalDir);

            var job = BatchJob.Create(Path.Combine(inputDir, "source.arw"), new Adjustments().Capture(), null, "Neutral");
            job.OutputDirectory = outputDir;
            job.OutputFormat = ExportFormat.Jpeg;
            job.Started = true;
            for (var i = 0; i < 3; i++)
            {
                var p = Path.Combine(inputDir, $"photo_{i}.arw");
                File.WriteAllText(p, $"raw-{i}");
                job.Items.Add(BatchItem.Create(p) with { Selected = true });
            }

            var out0 = Path.Combine(outputDir, "photo_0-Neutral.jpg");
            var out1 = Path.Combine(outputDir, "photo_1-Neutral.jpg");
            var out2 = Path.Combine(outputDir, "photo_2-Neutral.jpg"); // deliberately absent on disk
            File.WriteAllText(out0, "published-0");
            File.WriteAllText(out1, "published-1");
            var id0 = OriginalIdentity.Read(out0);
            var id1 = OriginalIdentity.Read(out1);
            // CompletedIdentity is stored in native source.items_extra during Save before row transitions.
            job.Items[1] = job.Items[1] with { CompletedIdentity = id1 };

            var journal = new BatchJournal(journalDir);
            journal.Save(job);

            var nativeSnapPath = Path.Combine(journalDir, $"{job.Id:D}.json");
            var nativeRowsPath = Path.Combine(journalDir, $"{job.Id:D}.rows");
            Assert.True(File.Exists(nativeSnapPath));
            Assert.True(File.Exists(nativeRowsPath));

            string ReadNativeGeneration()
            {
                using var doc = JsonDocument.Parse(File.ReadAllText(nativeSnapPath));
                return doc.RootElement.GetProperty("generation").GetString() ?? "";
            }

            var initialGeneration = ReadNativeGeneration();
            Assert.False(string.IsNullOrEmpty(initialGeneration));
            var len0 = new FileInfo(nativeRowsPath).Length;
            Assert.True(len0 >= 4);

            // Row 0 -> Succeeded; Row 1 -> Publishing (file already moved); Row 2 -> Publishing (file missing)
            job.Items[0] = job.Items[0] with { Status = BatchStatus.Succeeded, Output = out0, CompletedIdentity = id0 };
            journal.RecordRow(job, 0);
            var len1 = new FileInfo(nativeRowsPath).Length;
            Assert.True(len1 > len0, "RecordRow(0) must append an RBJ3 frame instead of resetting.");
            Assert.Equal(initialGeneration, ReadNativeGeneration());

            job.Items[1] = job.Items[1] with { Status = BatchStatus.Publishing, Output = out1, CompletedIdentity = id1 };
            journal.RecordRow(job, 1);
            var len2 = new FileInfo(nativeRowsPath).Length;
            Assert.True(len2 > len1, "RecordRow(1) must append an RBJ3 frame instead of resetting.");
            Assert.Equal(initialGeneration, ReadNativeGeneration());

            job.Items[2] = job.Items[2] with { Status = BatchStatus.Publishing, Output = out2, CompletedIdentity = id1 };
            journal.RecordRow(job, 2);
            var len3 = new FileInfo(nativeRowsPath).Length;
            Assert.True(len3 > len2, "RecordRow(2) must append an RBJ3 frame instead of resetting.");
            Assert.Equal(initialGeneration, ReadNativeGeneration());

            // Native snapshot JSON must still retain its original pending rows because updates live in RBJ3 .rows frames.
            using (var snapDoc = JsonDocument.Parse(File.ReadAllText(nativeSnapPath)))
            {
                var statuses = snapDoc.RootElement.GetProperty("rows").EnumerateArray()
                    .Select(r => r.GetProperty("status").GetString()).ToArray();
                Assert.Equal(new[] { "pending", "pending", "pending" }, statuses);
            }

            // Simulate job.json having stale Running status on rows 1 & 2 (rank 1 < Publishing rank 2)
            // so MergeNativeRowUpdates must map native "needs_confirmation" -> Publishing.
            var staleJob = job.Copy();
            staleJob.Items[0] = staleJob.Items[0] with { Status = BatchStatus.Running, Output = null, CompletedIdentity = null };
            staleJob.Items[1] = staleJob.Items[1] with { Status = BatchStatus.Running, Output = null, CompletedIdentity = null };
            staleJob.Items[2] = staleJob.Items[2] with { Status = BatchStatus.Running, Output = null, CompletedIdentity = null };
            AtomicJson.Write(Path.Combine(journalDir, "job.json"), staleJob);

            var recovered = new BatchJournal(journalDir).Load();
            Assert.NotNull(recovered);
            Assert.True(recovered!.Interrupted);
            Assert.Equal(BatchStatus.Succeeded, recovered.Items[0].Status);
            Assert.Equal(BatchStatus.Succeeded, recovered.Items[1].Status);
            Assert.Equal(BatchStatus.Waiting, recovered.Items[2].Status);

            // Also verify ReadNativePendingJobFallback -> ParseNativeJobJson when job.json is absent.
            File.Delete(Path.Combine(journalDir, "job.json"));
            var fallback = new BatchJournal(journalDir).Load();
            Assert.NotNull(fallback);
            Assert.True(fallback!.Interrupted);
            Assert.Equal(BatchStatus.Succeeded, fallback.Items[0].Status);
            Assert.Equal(BatchStatus.Succeeded, fallback.Items[1].Status);
            Assert.Equal(BatchStatus.Waiting, fallback.Items[2].Status);
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }

    [Fact]
    public void BatchJournal_SaveSupersedesPriorNativeJobAndDiscardClearsLoad()
    {
        Assert.True(Native.IsNativeLibraryAvailable(), "Native sony2fuji.dll must be available for BatchJournalNativeTests.");

        var root = CreateTempDirectory();
        try
        {
            var input = Path.Combine(root, "photo.arw");
            var outputDir = Path.Combine(root, "out");
            var journalDir = Path.Combine(root, "journal");
            Directory.CreateDirectory(outputDir);
            Directory.CreateDirectory(journalDir);
            File.WriteAllText(input, "raw");

            var journal = new BatchJournal(journalDir);

            var first = BatchJob.Create(input, new Adjustments().Capture(), null, "First");
            first.OutputDirectory = outputDir;
            first.Items.Add(BatchItem.Create(input) with { Selected = true });
            journal.Save(first);
            Assert.True(File.Exists(Path.Combine(journalDir, $"{first.Id:D}.json")));

            var second = BatchJob.Create(input, new Adjustments().Capture(), null, "Second");
            second.OutputDirectory = outputDir;
            second.Items.Add(BatchItem.Create(input) with { Selected = true });
            journal.Save(second);

            Assert.False(File.Exists(Path.Combine(journalDir, $"{first.Id:D}.json")));
            Assert.False(File.Exists(Path.Combine(journalDir, $"{first.Id:D}.rows")));
            Assert.True(File.Exists(Path.Combine(journalDir, $"{second.Id:D}.json")));
            Assert.Empty(Directory.GetFiles(journalDir, "job.json.corrupt-*"));

            // Failed job.json write must not create the new native snapshot or discard the existing one.
            var jobJsonPath = Path.Combine(journalDir, "job.json");
            var third = BatchJob.Create(input, new Adjustments().Capture(), null, "Third");
            third.OutputDirectory = outputDir;
            third.Items.Add(BatchItem.Create(input) with { Selected = true });
            File.SetAttributes(jobJsonPath, FileAttributes.ReadOnly);
            try
            {
                var ex = Record.Exception(() => journal.Save(third));
                Assert.True(ex is UnauthorizedAccessException or IOException, $"Expected write failure, got: {ex}");
            }
            finally
            {
                if (File.Exists(jobJsonPath)) File.SetAttributes(jobJsonPath, FileAttributes.Normal);
            }
            Assert.True(File.Exists(Path.Combine(journalDir, $"{second.Id:D}.json")));
            Assert.True(File.Exists(Path.Combine(journalDir, $"{second.Id:D}.rows")));
            Assert.False(File.Exists(Path.Combine(journalDir, $"{third.Id:D}.json")));
            Assert.False(File.Exists(Path.Combine(journalDir, $"{third.Id:D}.rows")));

            journal.Discard(second);
            Assert.Null(journal.Load());
            Assert.False(File.Exists(Path.Combine(journalDir, $"{second.Id:D}.json")));
            Assert.False(File.Exists(Path.Combine(journalDir, $"{second.Id:D}.rows")));
            Assert.Empty(Directory.GetFiles(journalDir, "job.json.corrupt-*"));
        }
        finally
        {
            Directory.Delete(root, recursive: true);
        }
    }
}
