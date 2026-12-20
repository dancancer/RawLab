package com.rawlab.android.editor.render

import com.rawlab.android.engine.NativeProcessingException
import com.rawlab.android.photo.BatchPublicationUncertain
import org.junit.Assert.*
import org.junit.Test
import java.util.concurrent.CancellationException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

class RenderQueueUncertainTest {
    @Test fun invalidatedPublicationUncertainFailureIsPublishedNotSwallowed() {
        val started = CountDownLatch(1)
        val resume = CountDownLatch(1)
        val drained = CountDownLatch(1)
        val publishedRevisions = java.util.Collections.synchronizedList(mutableListOf<Long>())
        val publishedResults = java.util.Collections.synchronizedList(mutableListOf<Result<Int>>())
        val queue = RenderQueue<Int, Int>(
            { _, _ ->
                started.countDown()
                resume.await(5, TimeUnit.SECONDS)
                throw BatchPublicationUncertain("publication uncertain")
            },
            { revision, result -> publishedRevisions += revision; publishedResults += result },
            {},
        )
        try {
            queue.submit(1)
            assertTrue(started.await(5, TimeUnit.SECONDS))
            queue.invalidate()
            resume.countDown()
            queue.performAfterPending { drained.countDown() }
            assertTrue(drained.await(5, TimeUnit.SECONDS))
            val result = publishedResults.single()
            val error = assertThrows(BatchPublicationUncertain::class.java) { result.getOrThrow() }
            assertEquals("publication uncertain", error.message)
            assertEquals(listOf(1L), publishedRevisions.toList())
        } finally { resume.countDown(); queue.close() }
    }

    @Test fun invalidatedCancellationFailuresRemainSwallowed() {
        val startedFirst = CountDownLatch(1); val resumeFirst = CountDownLatch(1)
        val startedSecond = CountDownLatch(1); val resumeSecond = CountDownLatch(1)
        val drainedFirst = CountDownLatch(1); val drainedSecond = CountDownLatch(1)
        val publishedResults = java.util.Collections.synchronizedList(mutableListOf<Result<Int>>())
        val queue = RenderQueue<Int, Int>(
            { value, _ ->
                if (value == 1) {
                    startedFirst.countDown(); resumeFirst.await(5, TimeUnit.SECONDS)
                    throw CancellationException("token cancelled")
                }
                startedSecond.countDown(); resumeSecond.await(5, TimeUnit.SECONDS)
                throw NativeProcessingException(NativeProcessingException.CANCELLED, "native cancelled")
            },
            { _, result -> publishedResults += result },
            {},
        )
        try {
            queue.submit(1)
            assertTrue(startedFirst.await(5, TimeUnit.SECONDS))
            queue.invalidate()
            resumeFirst.countDown()
            queue.performAfterPending { drainedFirst.countDown() }
            assertTrue(drainedFirst.await(5, TimeUnit.SECONDS))
            assertTrue("Stale CancellationException must not publish", publishedResults.isEmpty())

            queue.submit(2)
            assertTrue(startedSecond.await(5, TimeUnit.SECONDS))
            queue.invalidate()
            resumeSecond.countDown()
            queue.performAfterPending { drainedSecond.countDown() }
            assertTrue(drainedSecond.await(5, TimeUnit.SECONDS))
            assertTrue("Stale native CANCELLED must not publish", publishedResults.isEmpty())
        } finally { resumeFirst.countDown(); resumeSecond.countDown(); queue.close() }
    }
}
