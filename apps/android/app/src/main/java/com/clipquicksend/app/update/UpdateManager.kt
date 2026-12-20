package com.clipquicksend.app.update

import com.clipquicksend.app.BuildConfig
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.OkHttpClient
import okhttp3.Request
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.util.Locale
import java.util.concurrent.TimeUnit

data class AndroidUpdateInfo(
    val versionName: String,
    val versionCode: Int,
    val downloadUrl: String,
    val sha256Hex: String,
    val sizeBytes: Long,
    val notes: String,
    val minProtocolVersion: Int
)

sealed class UpdateCheckResult {
    data class UpdateAvailable(val info: AndroidUpdateInfo) : UpdateCheckResult()
    data class UpToDate(val currentVersionName: String) : UpdateCheckResult()
    data class Error(val message: String) : UpdateCheckResult()
}

/**
 * Level 1 update checker: reads update-manifest.json over isolated HTTPS (system CAs)
 * and opens the browser to download the APK / GitHub Release.
 *
 * Intentionally avoids REQUEST_INSTALL_PACKAGES, FileProvider APK installs, and in-app
 * APK downloading so sideloaded builds stay clean under Google Play Protect.
 * NEVER uses LAN TlsPinning client; NEVER sends clipboard data, device IDs, or telemetry.
 */
object UpdateManager {

    const val MANIFEST_URL =
        "https://raw.githubusercontent.com/codevcn/clipboard-quick-send/main/update-manifest.json"
    const val RELEASES_LATEST_URL =
        "https://github.com/codevcn/clipboard-quick-send/releases/latest"
    const val AUTO_CHECK_COOLDOWN_MS = 12L * 60L * 60L * 1000L
    const val MAX_MANIFEST_BYTES = 64L * 1024L
    const val MAX_APK_BYTES = 50L * 1024L * 1024L
    private const val ALLOWED_DOWNLOAD_PREFIX =
        "https://github.com/codevcn/clipboard-quick-send/releases/download/"

    private val ALLOWED_MANIFEST_HOSTS = setOf("raw.githubusercontent.com", "github.com", "127.0.0.1", "localhost")
    private val SHA256_REGEX = Regex("^[0-9a-fA-F]{64}$")

    private val httpClient: OkHttpClient by lazy {
        OkHttpClient.Builder()
            .connectTimeout(8, TimeUnit.SECONDS)
            .readTimeout(15, TimeUnit.SECONDS)
            .writeTimeout(10, TimeUnit.SECONDS)
            .callTimeout(25, TimeUnit.SECONDS)
            .followRedirects(false)
            .followSslRedirects(false)
            .retryOnConnectionFailure(false)
            .build()
    }

    fun isCooldownElapsed(nowMs: Long, lastCheckMs: Long, cooldownMs: Long = AUTO_CHECK_COOLDOWN_MS): Boolean {
        if (lastCheckMs <= 0L) return true
        if (nowMs < lastCheckMs) return true
        return (nowMs - lastCheckMs) >= cooldownMs
    }

    fun isAllowedDownloadUrl(url: String, allowLoopbackForTest: Boolean = false): Boolean {
        val parsed = url.toHttpUrlOrNull() ?: return false
        if (allowLoopbackForTest && parsed.host in setOf("127.0.0.1", "localhost")) {
            return true
        }
        return parsed.isHttps && url.startsWith(ALLOWED_DOWNLOAD_PREFIX) && !url.contains("..")
    }

    fun isAllowedRedirectUrl(url: String, allowedHosts: Set<String>, allowHttpForLoopback: Boolean = false): Boolean {
        val parsed = url.toHttpUrlOrNull() ?: return false
        if (allowHttpForLoopback && parsed.host in setOf("127.0.0.1", "localhost")) {
            return true
        }
        return parsed.isHttps && parsed.host.lowercase(Locale.US) in allowedHosts
    }

    fun resolveBrowserUpdateUrl(info: AndroidUpdateInfo): String {
        return if (isAllowedDownloadUrl(info.downloadUrl)) info.downloadUrl else RELEASES_LATEST_URL
    }

    fun sanitizeNotes(raw: String): String {
        val trimmed = raw.trim()
        val cleaned = buildString(trimmed.length.coerceAtMost(600)) {
            for (ch in trimmed) {
                if (length >= 600) break
                if (ch == '\n' || ch == '\r' || ch == '\t' || ch.code >= 0x20) {
                    append(ch)
                }
            }
        }
        return cleaned.trim()
    }

    fun parseManifest(
        jsonText: String,
        allowLoopbackForTest: Boolean = false
    ): AndroidUpdateInfo? {
        if (jsonText.toByteArray(Charsets.UTF_8).size.toLong() > MAX_MANIFEST_BYTES) {
            return null
        }
        return runCatching {
            val root = JSONObject(jsonText)
            if (root.optInt("schemaVersion", -1) != 1) return@runCatching null
            val minProto = root.optInt("minProtocolVersion", 1)
            val androidObj = root.optJSONObject("android") ?: return@runCatching null

            val versionName = androidObj.optString("versionName", "").trim()
            val versionCode = androidObj.optInt("versionCode", 0)
            val downloadUrl = androidObj.optString("downloadUrl", "").trim()
            val sha256 = androidObj.optString("sha256", "").trim().lowercase(Locale.US)
            val sizeBytes = androidObj.optLong("sizeBytes", 0L)
            val notes = sanitizeNotes(androidObj.optString("notes", ""))

            if (versionName.isEmpty() || versionName.length > 32) return@runCatching null
            if (versionCode <= 0) return@runCatching null
            if (!isAllowedDownloadUrl(downloadUrl, allowLoopbackForTest)) return@runCatching null
            if (!SHA256_REGEX.matches(sha256)) return@runCatching null
            if (sizeBytes <= 0L || sizeBytes > MAX_APK_BYTES) return@runCatching null

            AndroidUpdateInfo(
                versionName = versionName,
                versionCode = versionCode,
                downloadUrl = downloadUrl,
                sha256Hex = sha256,
                sizeBytes = sizeBytes,
                notes = notes,
                minProtocolVersion = minProto
            )
        }.getOrNull()
    }

    fun evaluateManifestAgainstCurrent(
        jsonText: String,
        currentVersionName: String,
        currentVersionCode: Int,
        allowLoopbackForTest: Boolean = false
    ): UpdateCheckResult {
        val info = parseManifest(jsonText, allowLoopbackForTest)
            ?: return UpdateCheckResult.Error("Dữ liệu cập nhật không hợp lệ.")
        return if (info.versionCode > currentVersionCode) {
            UpdateCheckResult.UpdateAvailable(info)
        } else {
            UpdateCheckResult.UpToDate(currentVersionName)
        }
    }

    suspend fun checkForUpdate(
        currentVersionName: String = BuildConfig.VERSION_NAME,
        currentVersionCode: Int = BuildConfig.VERSION_CODE,
        manifestUrl: String = MANIFEST_URL,
        client: OkHttpClient = httpClient,
        allowLoopbackForTest: Boolean = false
    ): UpdateCheckResult = withContext(Dispatchers.IO) {
        val allowedHosts = if (allowLoopbackForTest) ALLOWED_MANIFEST_HOSTS else setOf("raw.githubusercontent.com")
        if (!isAllowedRedirectUrl(manifestUrl, allowedHosts, allowLoopbackForTest)) {
            return@withContext UpdateCheckResult.Error("Nguồn kiểm tra cập nhật không hợp lệ.")
        }
        try {
            val req = Request.Builder()
                .url(manifestUrl)
                .header("Accept", "application/json")
                .header("User-Agent", "ClipboardQuickSend-Android/$currentVersionName")
                .get()
                .build()
            client.newCall(req).execute().use { resp ->
                if (!resp.isSuccessful) {
                    return@withContext UpdateCheckResult.Error("Không thể kiểm tra cập nhật (HTTP ${resp.code}).")
                }
                val body = resp.body ?: return@withContext UpdateCheckResult.Error("Phản hồi cập nhật rỗng.")
                val declared = body.contentLength()
                if (declared > MAX_MANIFEST_BYTES) {
                    return@withContext UpdateCheckResult.Error("Tệp thông tin cập nhật quá lớn.")
                }
                val bytes = readBoundedBytes(body.byteStream(), MAX_MANIFEST_BYTES)
                    ?: return@withContext UpdateCheckResult.Error("Tệp thông tin cập nhật quá lớn.")
                val text = bytes.toString(Charsets.UTF_8)
                evaluateManifestAgainstCurrent(text, currentVersionName, currentVersionCode, allowLoopbackForTest)
            }
        } catch (_: Throwable) {
            UpdateCheckResult.Error("Không kiểm tra được cập nhật — hãy kiểm tra kết nối Internet.")
        }
    }

    private fun readBoundedBytes(input: InputStream, maxBytes: Long): ByteArray? {
        val out = ByteArrayOutputStream()
        val buf = ByteArray(8 * 1024)
        var total = 0L
        while (true) {
            val read = input.read(buf)
            if (read <= 0) break
            total += read
            if (total > maxBytes) return null
            out.write(buf, 0, read)
        }
        return out.toByteArray()
    }
}
