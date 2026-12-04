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
                    new { id = job.Items[1].Id.ToString("D"), status = "publishing", output_uri = Path.Combine(outputDir, "photo_1-Neutral.jpg"), error = (string?)null, awaiting_target_settings = false },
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
}
