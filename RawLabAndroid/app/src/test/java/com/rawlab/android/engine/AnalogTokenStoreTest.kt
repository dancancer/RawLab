package com.rawlab.android.engine

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class AnalogTokenStoreTest {
    private class MemoryStorage(val values: MutableMap<String, String> = mutableMapOf(), val commitOk: Boolean = true) : AnalogTokenStorage {
        override fun get(key: String): String? = values[key]
        override fun commit(puts: Map<String, String>, removes: Set<String>): Boolean {
            if (!commitOk) return false
            removes.forEach(values::remove)
            values.putAll(puts)
            return true
        }
    }

    private class FakeCipher(val failEncrypt: Boolean = false, val failDecrypt: Boolean = false) : AnalogTokenCipher {
        override fun encrypt(plain: String): Pair<String, String>? = if (failEncrypt) null else "enc:$plain" to "iv"
        override fun decrypt(encrypted: String, iv: String): String? =
            if (failDecrypt || !encrypted.startsWith("enc:")) null else encrypted.removePrefix("enc:")
    }

    @Test fun roundTripsThroughCipherWithoutPlaintextKey() {
        val storage = MemoryStorage()
        val store = AnalogTokenStore(storage, FakeCipher())
        assertTrue(store.write("tok"))
        assertEquals("tok", store.read())
        assertFalse(storage.values.values.any { it == "tok" })
    }

    @Test fun credentialStoreFailureDoesNotWritePlaintext() {
        val storage = MemoryStorage()
        val store = AnalogTokenStore(storage, FakeCipher(failEncrypt = true))
        assertFalse(store.write("secret-token"))
        assertTrue("nothing may be persisted", storage.values.isEmpty())
    }

    @Test fun failedWriteAlsoRemovesLegacyPlaintext() {
        val storage = MemoryStorage(mutableMapOf(AnalogTokenStore.KEY_TOKEN_PLAIN to "old"))
        assertFalse(AnalogTokenStore(storage, FakeCipher(failEncrypt = true)).write("new"))
        assertTrue(storage.values.isEmpty())
    }

    @Test fun readNeverAcceptsAndDeletesLegacyPlaintext() {
        val storage = MemoryStorage(mutableMapOf(AnalogTokenStore.KEY_TOKEN_PLAIN to "legacy"))
        assertNull(AnalogTokenStore(storage, FakeCipher()).read())
        assertNull(storage.values[AnalogTokenStore.KEY_TOKEN_PLAIN])
    }

    @Test fun legacyPlaintextIsNotUsedWhenDecryptFails() {
        val storage = MemoryStorage(mutableMapOf(
            AnalogTokenStore.KEY_TOKEN_ENC to "enc:tok", AnalogTokenStore.KEY_TOKEN_IV to "iv",
            AnalogTokenStore.KEY_TOKEN_PLAIN to "legacy"))
        assertNull(AnalogTokenStore(storage, FakeCipher(failDecrypt = true)).read())
        assertNull(storage.values[AnalogTokenStore.KEY_TOKEN_PLAIN])
    }

    @Test fun clearRemovesEverything() {
        val storage = MemoryStorage()
        val store = AnalogTokenStore(storage, FakeCipher())
        store.write("tok")
        store.clear()
        assertTrue(storage.values.isEmpty())
    }

    @Test fun storageCommitFailureReportsFailure() {
        assertFalse(AnalogTokenStore(MemoryStorage(commitOk = false), FakeCipher()).write("tok"))
    }
}
