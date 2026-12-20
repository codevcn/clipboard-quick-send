package com.clipquicksend.app.security

import android.content.Context
import android.os.Build
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import com.clipquicksend.app.protocol.PairedServerProfile
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.security.KeyStore
import java.util.UUID
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

data class AndroidAppSettings(
    val confirmBeforeApplyingClipboard: Boolean = false,
    val autoSaveReceivedImages: Boolean = false,
    val backgroundReceiveEnabled: Boolean = false,
    val autoCheckUpdates: Boolean = true,
    val lastUpdateCheckMs: Long = 0L
)

class KeystoreTrustStore(context: Context) {

    private val appContext = context.applicationContext
    private val vaultFile = File(appContext.filesDir, VAULT_FILE_NAME)
    private val lock = Any()

    fun getOrCreateClientDeviceId(): String = synchronized(lock) {
        val state = readVaultLocked()
        val existing = state.optString(KEY_CLIENT_ID, "")
        if (existing.isNotBlank()) return existing
        val created = UUID.randomUUID().toString()
        state.put(KEY_CLIENT_ID, created)
        writeVaultLocked(state)
        return created
    }

    fun getDefaultClientName(): String {
        val manufacturer = Build.MANUFACTURER.orEmpty().trim()
        val model = Build.MODEL.orEmpty().trim()
        return when {
            manufacturer.isEmpty() && model.isEmpty() -> "Android Device"
            model.lowercase().startsWith(manufacturer.lowercase()) -> model
            else -> "$manufacturer $model".trim()
        }
    }

    fun loadPairedServer(): PairedServerProfile? = synchronized(lock) {
        val state = readVaultLocked()
        val srv = state.optJSONObject(KEY_PAIRED_SERVER) ?: return null
        val epArr = srv.optJSONArray("endpoints") ?: JSONArray()
        val endpoints = (0 until epArr.length()).mapNotNull { i ->
            epArr.optString(i, "").takeIf { it.isNotBlank() }
        }
        val profile = PairedServerProfile(
            serverId = srv.optString("serverId", ""),
            serverName = srv.optString("serverName", ""),
            serverHost = srv.optString("serverHost", ""),
            endpoints = endpoints,
            port = srv.optInt("port", 48721),
            certSha256 = srv.optString("certSha256", ""),
            spkiSha256 = srv.optString("spkiSha256", ""),
            clientDeviceId = srv.optString("clientDeviceId", ""),
            clientDeviceName = srv.optString("clientDeviceName", ""),
            deviceSecretBase64Url = srv.optString("deviceSecret", ""),
            pairedAtMs = srv.optLong("pairedAtMs", 0L)
        )
        if (profile.serverId.isBlank() || profile.deviceSecretBase64Url.isBlank() ||
            profile.certSha256.isBlank() || profile.serverHost.isBlank()
        ) {
            return null
        }
        return profile
    }

    fun savePairedServer(profile: PairedServerProfile) = synchronized(lock) {
        val state = readVaultLocked()
        state.put(KEY_CLIENT_ID, profile.clientDeviceId)
        state.put(
            KEY_PAIRED_SERVER,
            JSONObject().apply {
                put("serverId", profile.serverId)
                put("serverName", profile.serverName)
                put("serverHost", profile.serverHost)
                put("endpoints", JSONArray(profile.endpoints))
                put("port", profile.port)
                put("certSha256", profile.certSha256)
                put("spkiSha256", profile.spkiSha256)
                put("clientDeviceId", profile.clientDeviceId)
                put("clientDeviceName", profile.clientDeviceName)
                put("deviceSecret", profile.deviceSecretBase64Url)
                put("pairedAtMs", profile.pairedAtMs)
            }
        )
        writeVaultLocked(state)
    }

    fun clearPairedServer() = synchronized(lock) {
        val state = readVaultLocked()
        state.remove(KEY_PAIRED_SERVER)
        writeVaultLocked(state)
    }

    fun loadSettings(): AndroidAppSettings = synchronized(lock) {
        val state = readVaultLocked()
        val obj = state.optJSONObject(KEY_SETTINGS)
        return AndroidAppSettings(
            confirmBeforeApplyingClipboard = obj?.optBoolean("confirmReceive", false) ?: false,
            autoSaveReceivedImages = obj?.optBoolean("autoSaveReceivedImages", false) ?: false,
            backgroundReceiveEnabled = obj?.optBoolean("backgroundReceiveEnabled", false) ?: false,
            autoCheckUpdates = obj?.optBoolean("autoCheckUpdates", true) ?: true,
            lastUpdateCheckMs = obj?.optLong("lastUpdateCheckMs", 0L) ?: 0L
        )
    }

    fun saveSettings(settings: AndroidAppSettings) = synchronized(lock) {
        val state = readVaultLocked()
        state.put(
            KEY_SETTINGS,
            JSONObject().apply {
                put("confirmReceive", settings.confirmBeforeApplyingClipboard)
                put("autoSaveReceivedImages", settings.autoSaveReceivedImages)
                put("backgroundReceiveEnabled", settings.backgroundReceiveEnabled)
                put("autoCheckUpdates", settings.autoCheckUpdates)
                put("lastUpdateCheckMs", settings.lastUpdateCheckMs)
            }
        )
        writeVaultLocked(state)
    }

    private fun getOrCreateMasterKey(): SecretKey {
        val ks = KeyStore.getInstance(ANDROID_KEYSTORE).apply { load(null) }
        val existing = ks.getEntry(KEY_ALIAS, null) as? KeyStore.SecretKeyEntry
        if (existing != null) return existing.secretKey

        val spec = KeyGenParameterSpec.Builder(
            KEY_ALIAS,
            KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
        )
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
            .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
            .setKeySize(256)
            .setRandomizedEncryptionRequired(true)
            .build()
        val gen = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, ANDROID_KEYSTORE)
        gen.init(spec)
        return gen.generateKey()
    }

    private fun readVaultLocked(): JSONObject {
        if (!vaultFile.isFile) return JSONObject()
        val raw = runCatching { vaultFile.readBytes() }.getOrNull() ?: return JSONObject()
        if (raw.size <= GCM_IV_LEN + 16) return JSONObject()
        return runCatching {
            val iv = raw.copyOfRange(0, GCM_IV_LEN)
            val cipherBytes = raw.copyOfRange(GCM_IV_LEN, raw.size)
            val cipher = Cipher.getInstance(AES_GCM_TRANSFORM)
            cipher.init(
                Cipher.DECRYPT_MODE,
                getOrCreateMasterKey(),
                GCMParameterSpec(128, iv)
            )
            val plain = cipher.doFinal(cipherBytes)
            JSONObject(String(plain, Charsets.UTF_8))
        }.getOrDefault(JSONObject())
    }

    private fun writeVaultLocked(json: JSONObject) {
        val plain = json.toString().toByteArray(Charsets.UTF_8)
        val cipher = Cipher.getInstance(AES_GCM_TRANSFORM)
        cipher.init(Cipher.ENCRYPT_MODE, getOrCreateMasterKey())
        val iv = cipher.iv
        val encrypted = cipher.doFinal(plain)
        val combined = ByteArray(iv.size + encrypted.size)
        System.arraycopy(iv, 0, combined, 0, iv.size)
        System.arraycopy(encrypted, 0, combined, iv.size, encrypted.size)
        plain.fill(0)

        val tmp = File(appContext.filesDir, "$VAULT_FILE_NAME.tmp")
        tmp.writeBytes(combined)
        if (!tmp.renameTo(vaultFile)) {
            tmp.copyTo(vaultFile, overwrite = true)
            tmp.delete()
        }
    }

    companion object {
        private const val ANDROID_KEYSTORE = "AndroidKeyStore"
        private const val KEY_ALIAS = "clipqs_vault_master_v1"
        private const val VAULT_FILE_NAME = "clipqs_trust_vault.bin"
        private const val AES_GCM_TRANSFORM = "AES/GCM/NoPadding"
        private const val GCM_IV_LEN = 12
        private const val KEY_CLIENT_ID = "clientDeviceId"
        private const val KEY_PAIRED_SERVER = "pairedServer"
        private const val KEY_SETTINGS = "settings"
    }
}
