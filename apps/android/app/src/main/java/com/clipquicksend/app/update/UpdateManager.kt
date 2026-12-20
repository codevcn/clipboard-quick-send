package com.clipquicksend.app.update

import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import androidx.core.content.FileProvider
import com.clipquicksend.app.BuildConfig
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import okhttp3.Call
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.OkHttpClient
import okhttp3.Request
import org.json.JSONObject
import java.io.File
import java.io.IOException
import java.security.MessageDigest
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

sealed class UpdateDownloadResult {
    data class Verified(val apkFile: File) : UpdateDownloadResult()
    data class Cancelled(val message: String = "Đã hủy tải bản cập nhật.") : UpdateDownloadResult()
    data class Error(val message: String) : UpdateDownloadResult()
}

enum class InstallLaunchStatus {
    LAUNCHED,
    NEEDS_PERMISSION,
    FAILED
}

/**
 * Isolated HTTPS-only GitHub update checker & SHA-256-verified APK downloader.
 * NEVER uses LAN TlsPinning client; NEVER sends clipboard data, device IDs, or telemetry.
 */
object UpdateManager {

    const val MANIFEST_URL =
        "https://raw.githubusercontent.com/codevcn/clipboard-quick-send/main/update-manifest.json"
    const val AUTO_CHECK_COOLDOWN_MS = 12L * 60L * 60L * 1000L
    const val MAX_MANIFEST_BYTES = 64L * 1024L
    const val MAX_APK_BYTES = 50L * 1024L * 1024L
    private const val UPDATES_DIR = "updates"
    private const val FINAL_APK_NAME = "cqs-update.apk"
    private const val PART_APK_NAME = "cqs-update.apk.part"
    private const val ALLOWED_DOWNLOAD_PREFIX =
        "https://github.com/codevcn/clipboard-quick-send/releases/download/"
    private const val MAX_REDIRECTS = 5

    private val ALLOWED_MANIFEST_HOSTS = setOf("raw.githubusercontent.com", "github.com", "127.0.0.1", "localhost")
    private val ALLOWED_DOWNLOAD_HOSTS = setOf(
        "github.com",
        "objects.githubusercontent.com",
        "release-assets.githubusercontent.com"
    )
    private val SHA256_REGEX = Regex("^[0-9a-fA-F]{64}$")

    private val httpClient: OkHttpClient by lazy {
        OkHttpClient.Builder()
            .connectTimeout(8, TimeUnit.SECONDS)
            .readTimeout(30, TimeUnit.SECONDS)
            .writeTimeout(10, TimeUnit.SECONDS)
            .callTimeout(120, TimeUnit.SECONDS)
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

    fun updatesDir(context: Context): File = File(context.cacheDir, UPDATES_DIR).apply {
        if (!exists()) mkdirs()
    }

    fun cleanupStaleUpdates(context: Context) {
        runCatching {
            val dir = File(context.cacheDir, UPDATES_DIR)
            if (dir.exists()) {
                dir.deleteRecursively()
            }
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

    suspend fun downloadAndVerifyApk(
        context: Context,
        info: AndroidUpdateInfo,
        onProgressPercent: (Int) -> Unit,
        isCancelled: () -> Boolean,
        registerCall: (Call) -> Unit = {},
        unregisterCall: (Call) -> Unit = {},
        client: OkHttpClient = httpClient,
        allowLoopbackForTest: Boolean = false
    ): UpdateDownloadResult = downloadAndVerifyApkToDir(
        dir = updatesDir(context),
        info = info,
        onProgressPercent = onProgressPercent,
        isCancelled = isCancelled,
        registerCall = registerCall,
        unregisterCall = unregisterCall,
        client = client,
        allowLoopbackForTest = allowLoopbackForTest
    )

    internal suspend fun downloadAndVerifyApkToDir(
        dir: File,
        info: AndroidUpdateInfo,
        onProgressPercent: (Int) -> Unit,
        isCancelled: () -> Boolean,
        registerCall: (Call) -> Unit = {},
        unregisterCall: (Call) -> Unit = {},
        client: OkHttpClient = httpClient,
        allowLoopbackForTest: Boolean = false
    ): UpdateDownloadResult = withContext(Dispatchers.IO) {
        if (!isAllowedDownloadUrl(info.downloadUrl, allowLoopbackForTest)) {
            return@withContext UpdateDownloadResult.Error("Liên kết tải không thuộc kho chính thức.")
        }
        if (!dir.exists()) dir.mkdirs()
        val partFile = File(dir, PART_APK_NAME)
        val finalFile = File(dir, FINAL_APK_NAME)
        partFile.delete()
        finalFile.delete()

        var currentUrl = info.downloadUrl
        val allowedHosts = if (allowLoopbackForTest) {
            ALLOWED_DOWNLOAD_HOSTS + setOf("127.0.0.1", "localhost")
        } else {
            ALLOWED_DOWNLOAD_HOSTS
        }

        try {
            for (hop in 0..MAX_REDIRECTS) {
                if (isCancelled()) {
                    partFile.delete()
                    return@withContext UpdateDownloadResult.Cancelled()
                }
                val req = Request.Builder()
                    .url(currentUrl)
                    .header("User-Agent", "ClipboardQuickSend-Android/${BuildConfig.VERSION_NAME}")
                    .get()
                    .build()
                val call = client.newCall(req)
                registerCall(call)
                try {
                    call.execute().use { resp ->
                        if (resp.code in setOf(301, 302, 303, 307, 308)) {
                            if (hop == MAX_REDIRECTS) {
                                return@withContext UpdateDownloadResult.Error("Quá nhiều lượt chuyển hướng khi tải bản cập nhật.")
                            }
                            val loc = resp.header("Location")?.trim().orEmpty()
                            val resolved = resp.request.url.resolve(loc)?.toString().orEmpty()
                            if (!isAllowedRedirectUrl(resolved, allowedHosts, allowLoopbackForTest)) {
                                return@withContext UpdateDownloadResult.Error("Chuyển hướng tải bị chặn vì không thuộc máy chủ GitHub tin cậy.")
                            }
                            currentUrl = resolved
                            return@use
                        }
                        if (!resp.isSuccessful) {
                            return@withContext UpdateDownloadResult.Error("Tải bản cập nhật thất bại (HTTP ${resp.code}).")
                        }
                        val body = resp.body ?: return@withContext UpdateDownloadResult.Error("Nội dung tệp tải về rỗng.")
                        val declared = body.contentLength()
                        if (declared > MAX_APK_BYTES || (declared > 0L && declared != info.sizeBytes)) {
                            return@withContext UpdateDownloadResult.Error("Kích thước tệp cập nhật không khớp.")
                        }

                        val md = MessageDigest.getInstance("SHA-256")
                        val buf = ByteArray(64 * 1024)
                        var total = 0L
                        var lastPct = -1
                        body.byteStream().use { input ->
                            partFile.outputStream().use { output ->
                                while (true) {
                                    if (isCancelled()) {
                                        throw IOException("CANCELLED")
                                    }
                                    val read = input.read(buf)
                                    if (read <= 0) break
                                    total += read
                                    if (total > MAX_APK_BYTES || total > info.sizeBytes) {
                                        partFile.delete()
                                        return@withContext UpdateDownloadResult.Error("Tệp tải về vượt quá kích thước dự kiến.")
                                    }
                                    md.update(buf, 0, read)
                                    output.write(buf, 0, read)
                                    val pct = ((total * 100L) / info.sizeBytes.coerceAtLeast(1L)).toInt().coerceIn(0, 99)
                                    if (pct != lastPct) {
                                        lastPct = pct
                                        onProgressPercent(pct)
                                    }
                                }
                            }
                        }

                        if (total != info.sizeBytes) {
                            partFile.delete()
                            return@withContext UpdateDownloadResult.Error("Kích thước APK tải về không khớp ($total != ${info.sizeBytes}).")
                        }
                        val actualSha = md.digest().joinToString("") { "%02x".format(it) }
                        if (!actualSha.equals(info.sha256Hex, ignoreCase = true)) {
                            partFile.delete()
                            return@withContext UpdateDownloadResult.Error("Kiểm tra SHA-256 thất bại — đã xóa tệp cập nhật.")
                        }
                        if (!partFile.renameTo(finalFile)) {
                            partFile.copyTo(finalFile, overwrite = true)
                            partFile.delete()
                        }
                        onProgressPercent(100)
                        return@withContext UpdateDownloadResult.Verified(finalFile)
                    }
                } finally {
                    unregisterCall(call)
                }
            }
            partFile.delete()
            UpdateDownloadResult.Error("Không thể hoàn tất tải bản cập nhật.")
        } catch (_: Throwable) {
            partFile.delete()
            if (isCancelled()) {
                UpdateDownloadResult.Cancelled()
            } else {
                UpdateDownloadResult.Error("Tải bản cập nhật bị gián đoạn.")
            }
        }
    }

    fun launchApkInstaller(context: Context, apkFile: File): InstallLaunchStatus {
        if (!apkFile.isFile) return InstallLaunchStatus.FAILED
        if (!context.packageManager.canRequestPackageInstalls()) {
            return InstallLaunchStatus.NEEDS_PERMISSION
        }
        return try {
            val uri = FileProvider.getUriForFile(
                context,
                "${BuildConfig.APPLICATION_ID}.updates",
                apkFile
            )
            val intent = Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(uri, "application/vnd.android.package-archive")
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
            }
            context.startActivity(intent)
            InstallLaunchStatus.LAUNCHED
        } catch (_: ActivityNotFoundException) {
            InstallLaunchStatus.FAILED
        } catch (_: Throwable) {
            InstallLaunchStatus.FAILED
        }
    }

    private fun readBoundedBytes(input: java.io.InputStream, maxBytes: Long): ByteArray? {
        val out = java.io.ByteArrayOutputStream()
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
