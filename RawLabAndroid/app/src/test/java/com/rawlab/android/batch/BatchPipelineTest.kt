package com.rawlab.android.batch

import com.rawlab.android.batch.journal.BatchJournal
import com.rawlab.android.batch.publish.BatchOutputPublisher
import com.rawlab.android.settings.EditSettings
import com.rawlab.android.settings.PhotoIdentity
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.File
import java.nio.file.Files
import java.util.Collections
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger

class BatchPipelineTest {
    @Test
    fun boundedThreeStagePipelineOverlapsStagesWhileSerializingStage2InOrder() {
        val root = Files.createTempDirectory("rawlab-f19-pipeline").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("src"), File(root, "src.raw"), EditSettings())
            val targets = (0 until 6).map { i ->
                val f = File(root, "$i.raw").apply { writeText("raw-$i") }
                BatchTarget(PhotoIdentity("row-$i"), f, "$i.jpg")
            }
            val job = BatchJob(source, targets)

            val activeS1 = AtomicInteger(0)
            val maxS1 = AtomicInteger(0)
            val activeS2 = AtomicInteger(0)
            val maxS2 = AtomicInteger(0)
            val activeS3 = AtomicInteger(0)
            val maxS3 = AtomicInteger(0)
            val s2Order = Collections.synchronizedList(mutableListOf<String>())
            val s1TwoInside = CountDownLatch(2)
            val s3TwoInside = CountDownLatch(2)
            val disposedPrepared = AtomicInteger(0)
            val disposedPayloads = AtomicInteger(0)

            val result = BatchRunner.run(
                job = job,
                render = { target, _ -> error("renderPrepared should be used") },
                write = { _, _, _ -> error("publish should be used") },
                stage1Concurrency = 2,
                stage2Concurrency = 1,
                stage3Concurrency = 2,
                prepare = { target, _ ->
                    val now = activeS1.incrementAndGet()
                    maxS1.accumulateAndGet(now, ::maxOf)
                    try {
                        if (target.id in setOf("row-0", "row-1")) {
                            s1TwoInside.countDown()
                            assertTrue("Stage 1 workers did not meet", s1TwoInside.await(30, TimeUnit.SECONDS))
                        }
                        "prepared-${target.id}"
                    } finally {
                        activeS1.decrementAndGet()
                    }
                },
                renderPrepared = { target, _, prepared ->
                    assertEquals("prepared-${target.id}", prepared)
                    val now = activeS2.incrementAndGet()
                    maxS2.accumulateAndGet(now, ::maxOf)
                    try {
                        s2Order += target.id
                        "rendered-${target.id}"
                    } finally {
                        activeS2.decrementAndGet()
                    }
                },
                disposePrepared = { disposedPrepared.incrementAndGet() },
                publish = { payload, _, target, checkpoint ->
                    assertEquals("rendered-${target.id}", payload)
                    val now = activeS3.incrementAndGet()
                    maxS3.accumulateAndGet(now, ::maxOf)
                    try {
                        checkpoint("content://out/${target.id}")
                        if (target.id in setOf("row-0", "row-1")) {
                            s3TwoInside.countDown()
                            assertTrue("Stage 3 workers did not meet", s3TwoInside.await(30, TimeUnit.SECONDS))
                        }
                    } finally {
                        activeS3.decrementAndGet()
                    }
                },
                dispose = { disposedPayloads.incrementAndGet() },
            )

            assertTrue(result.rows.all { it.status == BatchRowStatus.SUCCESS })
            assertEquals((0 until 6).map { "row-$it" }, s2Order)
            assertTrue("Expected Stage 1 concurrency == 2, got ${maxS1.get()}", maxS1.get() == 2)
            assertEquals("Stage 2 must remain serialized at 1 GPU session", 1, maxS2.get())
            assertTrue("Expected Stage 3 concurrency == 2, got ${maxS3.get()}", maxS3.get() == 2)
            assertEquals(6, disposedPrepared.get())
            assertEquals(6, disposedPayloads.get())
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun midQueueCancellationDrainsPublishingRowsAndDisposesPreparedPayloads() {
        val root = Files.createTempDirectory("rawlab-f19-cancel").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("src"), File(root, "src.raw"), EditSettings())
            val targets = (0 until 5).map { i ->
                val f = File(root, "$i.raw").apply { writeText("raw-$i") }
                BatchTarget(PhotoIdentity("row-$i"), f, "$i.jpg")
            }
            val job = BatchJob(source, targets)
            val journal = BatchJournal(File(root, "journal"))
            val cancelFlag = AtomicBoolean(false)
            val preparedCount = AtomicInteger(0)
            val disposedPrepared = AtomicInteger(0)
            val publishedCount = AtomicInteger(0)
            val disposedRendered = AtomicInteger(0)

            val result = BatchRunner.run(
                job = job,
                render = { target, _ -> error("renderPrepared expected") },
                write = { _, _, _ -> },
                shouldCancel = { cancelFlag.get() },
                journal = journal,
                stage1Concurrency = 2,
                stage2Concurrency = 1,
                stage3Concurrency = 2,
                prepare = { target, _ ->
                    preparedCount.incrementAndGet()
                    "prep-${target.id}"
                },
                renderPrepared = { target, _, _ ->
                    if (target.id == "row-1") {
                        cancelFlag.set(true)
                    }
                    "rend-${target.id}"
                },
                disposePrepared = { disposedPrepared.incrementAndGet() },
                publish = { _, _, target, checkpoint ->
                    checkpoint("content://saf/${target.id}")
                    publishedCount.incrementAndGet()
                },
                dispose = { disposedRendered.incrementAndGet() },
            )

            assertEquals(BatchRowStatus.SUCCESS, result.rows[0].status)
            assertEquals(BatchRowStatus.SUCCESS, result.rows[1].status)
            assertEquals(
                listOf(BatchRowStatus.CANCELLED, BatchRowStatus.CANCELLED, BatchRowStatus.CANCELLED),
                result.rows.drop(2).map { it.status },
            )
            assertEquals(2, publishedCount.get())
            assertEquals(2, disposedRendered.get())
            assertEquals("Every prepared payload must be disposed on cancellation", preparedCount.get(), disposedPrepared.get())
        } finally {
            root.deleteRecursively()
        }
    }

    @Test
    fun safDestinationNameLockSerializesUniqueReservationsUnderConcurrency() {
        val existing = mutableSetOf("photo.jpg")
        val pool = Executors.newFixedThreadPool(4)
        try {
            val gate = CountDownLatch(1)
            val futures = (0 until 8).map {
                pool.submit<String> {
                    gate.await(2, TimeUnit.SECONDS)
                    BatchOutputPublisher.reserveUniqueChildDocument(
                        readExistingNames = { existing.toSet() },
                        createDocument = { candidate ->
                            check(existing.add(candidate.lowercase())) { "Duplicate candidate reserved: $candidate" }
                            candidate
                        },
                        requestedName = "photo.jpg",
                    )
                }
            }
            gate.countDown()
            val reserved = futures.map { it.get(5, TimeUnit.SECONDS) }
            assertEquals(8, reserved.toSet().size)
            assertEquals(
                (2..9).map { "photo-$it.jpg" }.toSet(),
                reserved.toSet(),
            )
        } finally {
            pool.shutdownNow()
        }
    }

    @Test
    fun concurrentJournalRecordRowAndCrashRecoveryPreservesPublishingAsNeedsConfirmation() {
        val root = Files.createTempDirectory("rawlab-f19-journal").toFile()
        try {
            val source = BatchSourceSnapshot(PhotoIdentity("src"), File(root, "src.raw"), EditSettings())
            val targets = (0 until 4).map { i ->
                val f = File(root, "$i.raw").apply { writeText("raw-$i") }
                BatchTarget(PhotoIdentity("row-$i"), f, "$i.jpg")
            }
            val initial = BatchJob(source, targets)
            val journal = BatchJournal(root)
            journal.save(initial)

            val updated = initial.withRows(
                listOf(
                    initial.rows[0].copy(status = BatchRowStatus.SUCCESS, outputUri = "content://0", outputReady = true),
                    initial.rows[1].copy(status = BatchRowStatus.PUBLISHING, outputUri = "content://1", outputReady = false),
                    initial.rows[2].copy(status = BatchRowStatus.PROCESSING),
                    initial.rows[3].copy(status = BatchRowStatus.FAILED, error = "io"),
                ),
            )
            val pool = Executors.newFixedThreadPool(4)
            try {
                (0 until 4).map { idx ->
                    pool.submit { journal.recordRow(updated, idx, sync = true) }
                }.forEach { it.get(5, TimeUnit.SECONDS) }
            } finally {
                pool.shutdownNow()
                journal.close()
            }

            val recovered = requireNotNull(BatchJournal(root).load(initial.id))
            assertEquals(BatchRowStatus.SUCCESS, recovered.rows[0].status)
            assertEquals(BatchRowStatus.NEEDS_CONFIRMATION, recovered.rows[1].status)
            assertEquals("content://1", recovered.rows[1].outputUri)
            assertEquals(false, recovered.rows[1].outputReady)
            assertEquals(BatchRowStatus.PENDING, recovered.rows[2].status)
            assertEquals(BatchRowStatus.FAILED, recovered.rows[3].status)
        } finally {
            root.deleteRecursively()
        }
    }
}
