package com.rawlab.android.editor.storage

import com.rawlab.android.editor.EditSaveState
import com.rawlab.android.settings.EditStore
import com.rawlab.android.settings.PhotoIdentity
import java.io.File
import java.lang.reflect.Modifier
import java.nio.file.Files
import java.util.Collections
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import kotlin.concurrent.thread
import org.junit.Assert.*
import org.junit.Test

class EditorEditStoreVisibilityTest {

    private val handlesField = EditorEditStore::class.java.getDeclaredField("handles").apply { isAccessible = true }

    private fun snapshotMember(snapshot: Any, name: String): Any? =
        snapshot.javaClass.getDeclaredField(name).apply { isAccessible = true }.get(snapshot)

    private fun innerStore(session: Any): EditStore =
        session.javaClass.getDeclaredField("store").apply { isAccessible = true }.get(session) as EditStore

    private fun snapshot(store: EditorEditStore): Any {
        val reference = handlesField.get(store)
        assertTrue("handles must be an AtomicReference", reference is AtomicReference<*>)
        return (reference as AtomicReference<*>).get() ?: error("snapshot reference must never be null")
    }

    @Test fun bothReopenedReferencesTravelOnOneAtomicSnapshot() {
        val field = EditorEditStore::class.java.getDeclaredField("handles")
        assertEquals(AtomicReference::class.java, field.type)
        assertTrue("the snapshot holder must be final", Modifier.isFinal(field.modifiers))
        assertThrows(NoSuchFieldException::class.java) { EditorEditStore::class.java.getDeclaredField("store") }
        assertThrows(NoSuchFieldException::class.java) { EditorEditStore::class.java.getDeclaredField("adjustmentSession") }
    }

    @Test fun reopenOnAnotherThreadPublishesTheRebuiltPairAfterJoin() {
        val root = Files.createTempDirectory("rawlab-edit-visibility").toFile()
        try {
            val created = Collections.synchronizedList(mutableListOf<EditStore>())
            val store = EditorEditStore(File(root, "edits")) { EditStore(it).also(created::add) }
            assertEquals(EditSaveState.NONE, store.initialResult.state)
            val sessionBefore = requireNotNull(store.adjustmentSession)
            val storeBefore = snapshotMember(snapshot(store), "store")

            thread { store.reopen() }.join()

            val storeAfter = snapshotMember(snapshot(store), "store")
            assertNotSame(storeBefore, storeAfter)
            assertSame(created[1], storeAfter)
            val sessionAfter = requireNotNull(store.adjustmentSession)
            assertNotSame(sessionBefore, sessionAfter)
            assertSame(storeAfter, innerStore(sessionAfter))
        } finally { root.deleteRecursively() }
    }

    @Test fun repeatedReopenConcurrentWithReadsNeverBreaksThePair() {
        val root = Files.createTempDirectory("rawlab-edit-reopen").toFile()
        try {
            val store = EditorEditStore(File(root, "edits"))
            val identity = PhotoIdentity("visibility-probe")
            val stop = AtomicBoolean(false)
            val failures = CopyOnWriteArrayList<Throwable>()
            val reads = AtomicInteger()
            val reader = thread(isDaemon = true) {
                try {
                    while (!stop.get()) {
                        requireNotNull(store.adjustmentSession) { "adjustmentSession regressed to null" }
                        val current = snapshot(store)
                        val pairedStore = snapshotMember(current, "store")
                        val pairedSession = snapshotMember(current, "adjustmentSession")
                        if (pairedStore != null) {
                            requireNotNull(pairedSession) { "store available while session missing: torn pair" }
                            assertSame(innerStore(requireNotNull(pairedSession)), pairedStore)
                        }
                        store.load(identity)
                        reads.incrementAndGet()
                    }
                } catch (error: Throwable) { failures.add(error) }
            }
            // 机器忙时读线程可能很晚才轮到，要重开到它真的读过为止。
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(30)
            var attempt = 0
            while (attempt < 300 || (reads.get() == 0 && reader.isAlive && System.nanoTime() < deadline)) {
                assertEquals("reopen attempt $attempt failed", EditSaveState.NONE, store.reopen().state)
                assertTrue("store must stay available across reopen", store.available)
                attempt++
            }
            stop.set(true)
            reader.join(30_000)
            assertFalse(reader.isAlive)
            assertEquals("concurrent reads must not observe a torn pair: $failures", emptyList<Throwable>(), failures.toList())
            assertTrue("reader must actually run concurrently", reads.get() > 0)
        } finally { root.deleteRecursively() }
    }
}
