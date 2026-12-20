package com.clipquicksend.app.update

import kotlinx.coroutines.runBlocking
import okhttp3.OkHttpClient
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.net.InetAddress

class UpdateManagerTest {

    private fun manifestJson(
        versionName: String = "1.6.0",
        versionCode: Int = 8,
        downloadUrl: String = "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk",
        sha256: String = "a".repeat(64),
        sizeBytes: Long = 1024L,
        notes: String = "Tối ưu tốc độ"
    ): String = """
        {
          "schemaVersion": 1,
          "minProtocolVersion": 1,
          "windows": {
            "version": "1.5.0",
            "downloadUrl": "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.5.0/ClipboardQuickSend-Setup-1.5.0-win64.exe",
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
        val valid = manifestJson(versionName = "1.6.0", versionCode = 8)
        val parsed = UpdateManager.parseManifest(valid)
        assertNotNull(parsed)
        assertEquals("1.6.0", parsed!!.versionName)
        assertEquals(8, parsed.versionCode)

        val newer = UpdateManager.evaluateManifestAgainstCurrent(valid, "1.5.0", 7)
        assertTrue(newer is UpdateCheckResult.UpdateAvailable)

        val same = UpdateManager.evaluateManifestAgainstCurrent(valid, "1.6.0", 8)
        assertTrue(same is UpdateCheckResult.UpToDate)

        val older = UpdateManager.evaluateManifestAgainstCurrent(valid, "1.7.0", 9)
        assertTrue(older is UpdateCheckResult.UpToDate)
    }

    @Test
    fun rejectsMalformedOversizedOrUntrustedManifest() {
        assertNull(UpdateManager.parseManifest("{bad json"))
        assertNull(UpdateManager.parseManifest("{\"schemaVersion\":2}"))
        assertNull(UpdateManager.parseManifest(manifestJson(downloadUrl = "https://evil.example/app.apk")))
        assertNull(UpdateManager.parseManifest(manifestJson(downloadUrl = "http://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk")))
        assertNull(UpdateManager.parseManifest(manifestJson(downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/../app.apk")))
        assertNull(UpdateManager.parseManifest(manifestJson(sha256 = "not-a-sha256")))
        assertNull(UpdateManager.parseManifest(manifestJson(sizeBytes = 0L)))
        assertNull(UpdateManager.parseManifest(manifestJson(sizeBytes = UpdateManager.MAX_APK_BYTES + 1L)))
        assertNull(UpdateManager.parseManifest(" ".repeat((UpdateManager.MAX_MANIFEST_BYTES + 16L).toInt())))
    }

    @Test
    fun browserUrlFallbackCooldownAndNotesSanitization() {
        val trusted = AndroidUpdateInfo(
            versionName = "1.6.0",
            versionCode = 8,
            downloadUrl = "https://github.com/codevcn/clipboard-quick-send/releases/download/v1.6.0/app-release.apk",
            sha256Hex = "a".repeat(64),
            sizeBytes = 1024L,
            notes = "",
            minProtocolVersion = 1
        )
        assertEquals(trusted.downloadUrl, UpdateManager.resolveBrowserUpdateUrl(trusted))
        val untrusted = trusted.copy(downloadUrl = "https://evil.example/app.apk")
        assertEquals(UpdateManager.RELEASES_LATEST_URL, UpdateManager.resolveBrowserUpdateUrl(untrusted))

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
    fun checkForUpdateWithMockWebServer() = runBlocking {
        val server = MockWebServer()
        server.start(InetAddress.getLoopbackAddress(), 0)
        try {
            val client = OkHttpClient.Builder().followRedirects(false).followSslRedirects(false).build()
            val baseUrl = "http://127.0.0.1:${server.port}"
            val dlUrl = "$baseUrl/releases/download/v1.6.0/app-release.apk"

            val manifestBody = manifestJson(
                versionName = "1.6.0",
                versionCode = 8,
                downloadUrl = dlUrl,
                sha256 = "c".repeat(64),
                sizeBytes = 4096L
            )
            server.enqueue(MockResponse().setResponseCode(200).setBody(manifestBody))
            val res = UpdateManager.checkForUpdate(
                currentVersionName = "1.5.0",
                currentVersionCode = 7,
                manifestUrl = "$baseUrl/update-manifest.json",
                client = client,
                allowLoopbackForTest = true
            )
            assertTrue("Expected UpdateAvailable, got: $res", res is UpdateCheckResult.UpdateAvailable)
            val info = (res as UpdateCheckResult.UpdateAvailable).info
            assertEquals("1.6.0", info.versionName)
            assertEquals(8, info.versionCode)

            // Reject non-200 HTTP responses cleanly
            server.enqueue(MockResponse().setResponseCode(500).setBody("server error"))
            val errRes = UpdateManager.checkForUpdate(
                currentVersionName = "1.5.0",
                currentVersionCode = 7,
                manifestUrl = "$baseUrl/update-manifest.json",
                client = client,
                allowLoopbackForTest = true
            )
            assertTrue(errRes is UpdateCheckResult.Error)
        } finally {
            server.shutdown()
        }
    }
}
