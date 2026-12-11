package com.rawlab.android.engine

import android.content.Context
import android.util.Base64
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

internal interface AnalogTokenStorage {
    fun get(key: String): String?
    /** 同步提交；返回 false 表示没有落盘。 */
    fun commit(puts: Map<String, String>, removes: Set<String>): Boolean
}

internal interface AnalogTokenCipher {
    /** 返回 (密文, iv)，系统凭据库不可用时返回 null。 */
    fun encrypt(plain: String): Pair<String, String>?
    fun decrypt(encrypted: String, iv: String): String?
}

/** 授权码只允许以系统凭据库加密后的形式保存；凭据库失败时不降级为明文。 */
internal class AnalogTokenStore(private val storage: AnalogTokenStorage, private val cipher: AnalogTokenCipher) {
    fun read(): String? {
        // 早期版本可能留下明文条目：不接受，直接删除。
        if (storage.get(KEY_TOKEN_PLAIN) != null) storage.commit(emptyMap(), setOf(KEY_TOKEN_PLAIN))
        val enc = storage.get(KEY_TOKEN_ENC)
        val iv = storage.get(KEY_TOKEN_IV)
        if (enc.isNullOrEmpty() || iv.isNullOrEmpty()) return null
        return cipher.decrypt(enc, iv)?.trim()
    }

    fun write(token: String): Boolean {
        val encrypted = cipher.encrypt(token)
        if (encrypted == null) {
            storage.commit(emptyMap(), setOf(KEY_TOKEN_PLAIN, KEY_TOKEN_ENC, KEY_TOKEN_IV))
            return false
        }
        return storage.commit(
            mapOf(KEY_TOKEN_ENC to encrypted.first, KEY_TOKEN_IV to encrypted.second),
            setOf(KEY_TOKEN_PLAIN),
        )
    }

    fun clear() {
        storage.commit(emptyMap(), setOf(KEY_TOKEN_PLAIN, KEY_TOKEN_ENC, KEY_TOKEN_IV))
    }

    companion object {
        const val KEY_TOKEN_ENC = "offline_token_enc"
        const val KEY_TOKEN_IV = "offline_token_iv"
        const val KEY_TOKEN_PLAIN = "offline_token_plain"

        fun forContext(context: Context, prefsName: String): AnalogTokenStore {
            val prefs = context.getSharedPreferences(prefsName, Context.MODE_PRIVATE)
            return AnalogTokenStore(object : AnalogTokenStorage {
                override fun get(key: String): String? = try { prefs.getString(key, null) } catch (_: Exception) { null }
                override fun commit(puts: Map<String, String>, removes: Set<String>): Boolean = try {
                    prefs.edit().apply {
                        removes.forEach(::remove)
                        puts.forEach { (k, v) -> putString(k, v) }
                    }.commit()
                } catch (_: Exception) { false }
            }, KeystoreTokenCipher)
        }
    }
}

private object KeystoreTokenCipher : AnalogTokenCipher {
    private const val KEYSTORE_ALIAS = "rawlab_analog_offline_license_v1"

    override fun encrypt(plain: String): Pair<String, String>? = try {
        val key = getOrCreateKey() ?: return null
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key)
        val encrypted = cipher.doFinal(plain.toByteArray(Charsets.UTF_8))
        Base64.encodeToString(encrypted, Base64.NO_WRAP) to Base64.encodeToString(cipher.iv, Base64.NO_WRAP)
    } catch (_: Exception) { null }

    override fun decrypt(encrypted: String, iv: String): String? = try {
        val key = getOrCreateKey() ?: return null
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, Base64.decode(iv, Base64.NO_WRAP)))
        String(cipher.doFinal(Base64.decode(encrypted, Base64.NO_WRAP)), Charsets.UTF_8)
    } catch (_: Exception) { null }

    private fun getOrCreateKey(): SecretKey? = try {
        val ks = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        (ks.getKey(KEYSTORE_ALIAS, null) as? SecretKey) ?: run {
            val gen = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
            gen.init(
                KeyGenParameterSpec.Builder(KEYSTORE_ALIAS, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                    .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                    .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                    .setKeySize(256)
                    .build(),
            )
            gen.generateKey()
        }
    } catch (_: Exception) { null }
}
