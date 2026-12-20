package com.clipquicksend.app.update

import kotlinx.coroutines.runBlocking
import okhttp3.OkHttpClient
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import okio.Buffer
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.net.InetAddress
import java.nio.file.Files
import java.security.MessageDigest

class UpdateManagerTest {

    private fun sha256Hex(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    private fun manifestJson(
        versionName: String = "1.5.0",
        versionCode: Int = 7,
        downloadUrl: String = "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.0/app-release.apk",
        sha256: String = "a".repeat(64),
        sizeBytes: Long = 1024L,
        notes: String = "Tối ưu tốc độ"
    ): String = """
        {
          "schemaVersion": 1,
          "minProtocolVersion": 1,
          "windows": {
            "version": "1.4.0",
            "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.4.0/ClipboardQuickSend-Setup-1.4.0-win64.exe",
            "sha256": "${"b".repeat(64)}",
            "sizeBytes": 2048,
            "notes": "Win note"
          },
          "android": {
            "versionName": "$versionName",
            "versionCode": $versionCode,
            "downloadUrl": "$downloadUrl",
            "sha256": "$sha256",
            "sizeBytes": $sizeBytes,
            "notes": "$notes"
          }
        }
    """.trimIndent()

    @Test
    fun parseAndEvaluateVersionCode() {
        val valid = manifestJson(versionName = "1.5.0", versionCode = 7)
        val parsed = UpdateManager.parseManifest(valid)
        assertNotNull(parsed)
        assertEquals("1.5.0", parsed!!.versionName)
        assertEquals(7, parsed.versionCode)

        val newer = UpdateManager.evaluateManifestAgainstCurrent(valid, "1.4.0", 6)
        assertTrue(newer is UpdateCheckResult.UpdateAvailable)

        val same = UpdateManager.evaluateManifestAgainstCurrent(valid, "1.5.0", 7)
        assertTrue(same is UpdateCheckResult.UpToDate)

        val older = UpdateManager.evaluateManifestAgainstCurrent(valid, "1.6.0", 8)
        assertTrue(older is UpdateCheckResult.UpToDate)
    }

    @Test
    fun rejectsMalformedOversizedOrUntrustedManifest() {
        assertNull(UpdateManager.parseManifest("{bad json"))
        assertNull(UpdateManager.parseManifest("{\"schemaVersion\":2}"))
        assertNull(UpdateManager.parseManifest(manifestJson(downloadUrl = "https://evil.example/app.apk")))
        assertNull(UpdateManager.parseManifest(manifestJson(downloadUrl = "http://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.0/app-release.apk")))
        assertNull(UpdateManager.parseManifest(manifestJson(downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/../app.apk")))
        assertNull(UpdateManager.parseManifest(manifestJson(sha256 = "not-a-sha256")))
        assertNull(UpdateManager.parseManifest(manifestJson(sizeBytes = 0L)))
        assertNull(UpdateManager.parseManifest(manifestJson(sizeBytes = UpdateManager.MAX_APK_BYTES + 1L)))
        assertNull(UpdateManager.parseManifest(" ".repeat((UpdateManager.MAX_MANIFEST_BYTES + 16L).toInt())))
    }

    @Test
    fun redirectAllowlistAndCooldownAndNotesSanitization() {
        val allowedDl = setOf("github.com", "objects.githubusercontent.com", "release-assets.githubusercontent.com")
        assertTrue(UpdateManager.isAllowedRedirectUrl("https://objects.githubusercontent.com/file.apk", allowedDl))
        assertTrue(UpdateManager.isAllowedRedirectUrl("https://release-assets.githubusercontent.com/file.apk", allowedDl))
        assertFalse(UpdateManager.isAllowedRedirectUrl("http://objects.githubusercontent.com/file.apk", allowedDl))
        assertFalse(UpdateManager.isAllowedRedirectUrl("https://evil.com/file.apk", allowedDl))

        val now = 1_700_000_000_000L
        val twelveHours = 12L * 60L * 60L * 1000L
        assertTrue(UpdateManager.isCooldownElapsed(now, 0L))
        assertTrue(UpdateManager.isCooldownElapsed(now, now + 5_000L))
        assertFalse(UpdateManager.isCooldownElapsed(now, now - (twelveHours - 1_000L)))
        assertTrue(UpdateManager.isCooldownElapsed(now, now - twelveHours))

        val cleaned = UpdateManager.sanitizeNotes("  Dòng 1\u0000\u0007\n" + "A".repeat(800))
        assertFalse(cleaned.contains('\u0000'))
        assertFalse(cleaned.contains('\u0007'))
        assertEquals(600, cleaned.length)
    }

    @Test
    fun checkAndDownloadVerifySha256WithMockWebServer() = runBlocking {
        val server = MockWebServer()
        server.start(InetAddress.getLoopbackAddress(), 0)
        try {
            val client = OkHttpClient.Builder().followRedirects(false).followSslRedirects(false).build()
            val payload = "FAKE_APK_BINARY_CONTENT_FOR_UNIT_TEST".toByteArray(Charsets.UTF_8)
            val goodSha = sha256Hex(payload)
            val baseUrl = "http://127.0.0.1:${server.port}"
            val dlUrl = "$baseUrl/releases/download/v1.5.0/app-release.apk"

            // 1. Check manifest endpoint
            val manifestBody = manifestJson(
                versionName = "1.5.0",
                versionCode = 7,
                downloadUrl = dlUrl,
                sha256 = goodSha,
                sizeBytes = payload.size.toLong()
            )
            server.enqueue(MockResponse().setResponseCode(200).setBody(manifestBody))
            val checkRes = UpdateManager.checkForUpdate(
                currentVersionName = "1.4.0",
                currentVersionCode = 6,
                manifestUrl = "$baseUrl/update-manifest.json",
                client = client,
                allowLoopbackForTest = true
            )
            assertTrue("Expected UpdateAvailable, got: $checkRes (dlUrl=$dlUrl)", checkRes is UpdateCheckResult.UpdateAvailable)
            val info = (checkRes as UpdateCheckResult.UpdateAvailable).info

            // 2. Valid download & SHA-256 verification
            val tmpDir = Files.createTempDirectory("cqs_upd_test").toFile()
            try {
                server.enqueue(MockResponse().setResponseCode(200).setBody(Buffer().write(payload)))
                val progresses = mutableListOf<Int>()
                val okRes = UpdateManager.downloadAndVerifyApkToDir(
                    dir = tmpDir,
                    info = info,
                    onProgressPercent = { progresses.add(it) },
                    isCancelled = { false },
                    client = client,
                    allowLoopbackForTest = true
                )
                assertTrue(okRes is UpdateDownloadResult.Verified)
                val apkFile = (okRes as UpdateDownloadResult.Verified).apkFile
                assertTrue(apkFile.isFile)
                assertEquals(payload.size.toLong(), apkFile.length())
                assertEquals(100, progresses.lastOrNull())

                // 3. SHA-256 mismatch deletes file cleanly
                val badInfo = info.copy(sha256Hex = "f".repeat(64))
                server.enqueue(MockResponse().setResponseCode(200).setBody(Buffer().write(payload)))
                val badRes = UpdateManager.downloadAndVerifyApkToDir(
                    dir = tmpDir,
                    info = badInfo,
                    onProgressPercent = {},
                    isCancelled = { false },
                    client = client,
                    allowLoopbackForTest = true
                )
                assertTrue(badRes is UpdateDownloadResult.Error)
                assertFalse(apkFile.exists())
                assertFalse(java.io.File(tmpDir, "cqs-update.apk.part").exists())

                // 4. Untrusted redirect is blocked (allowLoopbackForTest=false on non-loopback host)
                server.enqueue(MockResponse().setResponseCode(302).addHeader("Location", "https://evil.example/app.apk"))
                val redirRes = UpdateManager.downloadAndVerifyApkToDir(
                    dir = tmpDir,
                    info = info,
                    onProgressPercent = {},
                    isCancelled = { false },
                    client = client,
                    allowLoopbackForTest = true
                )
                assertTrue(redirRes is UpdateDownloadResult.Error)
                assertFalse(java.io.File(tmpDir, "cqs-update.apk.part").exists())
            } finally {
                tmpDir.deleteRecursively()
            }
        } finally {
            server.shutdown()
        }
    }
}
