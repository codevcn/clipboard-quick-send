package com.clipquicksend.app

import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Color
import android.os.Build
import android.os.Process
import android.os.SystemClock
import android.util.Log
import android.widget.EditText
import android.widget.ImageButton
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.clipquicksend.app.clipboard.ClipboardImageProvider
import com.clipquicksend.app.clipboard.ClipboardRepository
import com.clipquicksend.app.discovery.MdnsDiscoveryManager
import com.clipquicksend.app.protocol.ClipboardItemMeta
import com.clipquicksend.app.protocol.DiscoveredServer
import com.clipquicksend.app.protocol.ItemKind
import com.clipquicksend.app.protocol.PayloadTransport
import com.clipquicksend.app.protocol.ProtocolCodec
import com.clipquicksend.app.protocol.ProtocolConstants
import com.clipquicksend.app.protocol.ProtocolException
import com.clipquicksend.app.protocol.TransferState
import com.clipquicksend.app.security.PinSpec
import com.clipquicksend.app.security.TlsPinning
import com.clipquicksend.app.transfer.ConnectionStatus
import com.clipquicksend.app.ui.MainActivity
import com.google.android.material.button.MaterialButton
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okio.ByteString
import okio.ByteString.Companion.toByteString
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.BufferedReader
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.InputStreamReader
import java.io.PrintWriter
import java.net.Socket
import java.nio.ByteBuffer
import java.security.MessageDigest
import java.security.SecureRandom
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.zip.CRC32
import java.util.zip.Deflater

@RunWith(AndroidJUnit4::class)
class DeviceE2eAndReliabilityTest {

    private fun readAndroidVmHwmMb(): Double {
        return runCatching {
            val line = File("/proc/self/status").readLines()
                .firstOrNull { it.startsWith("VmHWM:") } ?: return 0.0
            val kb = line.replace(Regex("[^0-9]"), "").toLongOrNull() ?: 0L
            kb / 1024.0
        }.getOrDefault(0.0)
    }

    private fun readAndroidCurrentRssMb(): Double {
        return runCatching {
            val parts = File("/proc/self/statm").readText().trim().split(Regex("\\s+"))
            val residentPages = parts.getOrNull(1)?.toLongOrNull() ?: 0L
            (residentPages * 4096.0) / (1024.0 * 1024.0)
        }.getOrDefault(0.0)
    }

    private inner class AndroidTrialSampler {
        private val quit = java.util.concurrent.atomic.AtomicBoolean(false)
        private val sampling = java.util.concurrent.atomic.AtomicBoolean(false)
        private val lock = Any()
        @Volatile private var trialPeakMb: Double = 0.0
        private val worker = Thread {
            while (!quit.get()) {
                if (sampling.get()) {
                    val cur = readAndroidCurrentRssMb()
                    synchronized(lock) {
                        if (cur > trialPeakMb) trialPeakMb = cur
                    }
                    Thread.sleep(5)
                } else {
                    Thread.sleep(20)
                }
            }
        }.apply { isDaemon = true; start() }

        fun begin() {
            val cur = readAndroidCurrentRssMb()
            synchronized(lock) { trialPeakMb = cur }
            sampling.set(true)
        }

        fun endTrialPeakMb(): Double {
            val cur = readAndroidCurrentRssMb()
            sampling.set(false)
            return synchronized(lock) { maxOf(trialPeakMb, cur) }
        }

        fun shutdown() {
            quit.set(true)
            runCatching { worker.join(500) }
        }
    }

    private fun fmt2(v: Double): String = String.format(java.util.Locale.US, "%.2f", v)

    private fun harnessCall(cmd: JSONObject): JSONObject {
        Socket("127.0.0.1", 48722).use { sock ->
            sock.soTimeout = 45_000
            val writer = PrintWriter(sock.getOutputStream(), true)
            val reader = BufferedReader(InputStreamReader(sock.getInputStream(), Charsets.UTF_8))
            writer.println(cmd.toString())
            val line = reader.readLine() ?: error("Harness closed socket unexpectedly")
            return JSONObject(line)
        }
    }

    private fun waitUntil(timeoutMs: Long, detail: () -> String = { "" }, predicate: () -> Boolean) {
        val deadline = SystemClock.elapsedRealtime() + timeoutMs
        while (SystemClock.elapsedRealtime() < deadline) {
            if (predicate()) return
            Thread.sleep(60)
        }
        error("Timed out after ${timeoutMs}ms waiting for condition [${detail()}]")
    }

    private fun waitReadyAndClickSend(
        scenario: ActivityScenario<MainActivity>,
        ctrl: com.clipquicksend.app.transfer.TransferController,
        prepare: (MainActivity) -> Unit
    ) {
        waitUntil(10_000, { "waitReady state=${ctrl.uiState.value} focus=${ctrl.hasWindowFocus}" }) {
            var enabled = false
            scenario.onActivity { act ->
                enabled = act.findViewById<MaterialButton>(R.id.btnSendToPc).isEnabled
            }
            ctrl.hasWindowFocus && !ctrl.uiState.value.isTransferActive && enabled
        }
        var clicked = false
        scenario.onActivity { act ->
            prepare(act)
            val btn = act.findViewById<MaterialButton>(R.id.btnSendToPc)
            assertTrue("btnSendToPc disabled when expected enabled (state=${ctrl.uiState.value})", btn.isEnabled)
            clicked = btn.performClick()
        }
        assertTrue("btnSendToPc.performClick() returned false", clicked)
    }

    private fun waitTransferOutcome(
        ctrl: com.clipquicksend.app.transfer.TransferController,
        prevTid: String?,
        expectedState: TransferState,
        label: String
    ) {
        waitUntil(25_000, {
            val h = runCatching { harnessCall(JSONObject().put("cmd", "status")).toString() }.getOrElse { it.message }
            "label=$label state=${ctrl.uiState.value} harness=$h"
        }) {
            val st = ctrl.uiState.value
            if (expectedState == TransferState.AWAITING_SELECTION) {
                if (st.transferState == TransferState.FAILED ||
                    st.transferState == TransferState.INTEGRITY_FAILED ||
                    st.transferState == TransferState.REJECTED ||
                    st.transferState == TransferState.CANCELLED ||
                    st.transferState == TransferState.EXPIRED
                ) {
                    error("Transfer $label ended unexpectedly ${st.transferState}: ${st.transferMessage} | toast=${st.toastOrError}")
                }
                return@waitUntil st.transferState == TransferState.AWAITING_SELECTION
            }
            if (st.lastTransferId != prevTid && !st.isTransferActive && st.transferState != expectedState) {
                if (st.transferState == TransferState.FAILED ||
                    st.transferState == TransferState.INTEGRITY_FAILED ||
                    st.transferState == TransferState.REJECTED ||
                    st.transferState == TransferState.CANCELLED ||
                    st.transferState == TransferState.EXPIRED
                ) {
                    error("Transfer $label ended in unexpected state ${st.transferState}: ${st.transferMessage} | toast=${st.toastOrError}")
                }
            }
            st.lastTransferId != prevTid && st.transferState == expectedState && !st.isTransferActive
        }
        Log.i("ClipQS_E2E", "PASSED step=$label")
    }
    private fun makeTestBitmap(w: Int, h: Int, seed: Int = 0): Bitmap {
        val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        for (y in 0 until h) {
            for (x in 0 until w) {
                bmp.setPixel(
                    x,
                    y,
                    Color.argb(
                        255,
                        (x * 7 + seed * 13) and 255,
                        (y * 11 + seed * 17) and 255,
                        (136 + seed * 29) and 255
                    )
                )
            }
        }
        return bmp
    }

    private fun makeTestImageBytes(w: Int, h: Int, format: Bitmap.CompressFormat, seed: Int = 0): ByteArray {
        val bmp = makeTestBitmap(w, h, seed)
        val baos = ByteArrayOutputStream()
        val quality = if (format == Bitmap.CompressFormat.JPEG) 90 else 100
        bmp.compress(format, quality, baos)
        bmp.recycle()
        return baos.toByteArray()
    }

    private fun assertDecodedPixelFidelity(
        expectedBmp: Bitmap,
        actualBmp: Bitmap,
        lossless: Boolean,
        label: String
    ): String {
        assertEquals("$label width mismatch", expectedBmp.width, actualBmp.width)
        assertEquals("$label height mismatch", expectedBmp.height, actualBmp.height)
        var maxDiff = 0
        var sumDiff = 0L
        val pxCount = expectedBmp.width.toLong() * expectedBmp.height.toLong()
        for (py in 0 until expectedBmp.height) {
            for (px in 0 until expectedBmp.width) {
                val e = expectedBmp.getPixel(px, py)
                val a = actualBmp.getPixel(px, py)
                if (lossless) {
                    assertEquals("Exact pixel mismatch ($px,$py) for $label", e, a)
                } else {
                    val dr = kotlin.math.abs(Color.red(e) - Color.red(a))
                    val dg = kotlin.math.abs(Color.green(e) - Color.green(a))
                    val db = kotlin.math.abs(Color.blue(e) - Color.blue(a))
                    val m = maxOf(dr, dg, db)
                    if (m > maxDiff) maxDiff = m
                    sumDiff += (dr + dg + db)
                }
            }
        }
        if (lossless) return "exact_px_0_diff"
        val meanDiff = sumDiff.toDouble() / (pxCount * 3.0)
        assertTrue("$label JPEG maxChannelDiff=$maxDiff exceeded tolerance 16", maxDiff <= 16)
        assertTrue("$label JPEG meanChannelDiff=$meanDiff exceeded tolerance 3.0", meanDiff <= 3.0)
        return "jpeg_maxDiff=${maxDiff}_mean=${fmt2(meanDiff)}"
    }

    private fun sha256Hex(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    @Test
    fun realContentProviderQuotaAndSecurityChecks() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val cacheDir = ClipboardImageProvider.cacheDir(ctx)
        ClipboardImageProvider.cleanupCache(ctx)
        val samplePng = makeTestImageBytes(32, 32, Bitmap.CompressFormat.PNG)

        // 1. Write > 20 files (23): quota enforces <= 20 files, <= 100 MiB, while protecting latest active URI
        var latestUri = ClipboardImageProvider.storeStreamAsUri(
            ctx, ByteArrayInputStream(samplePng), "image/png", 50_000_000L
        )
        for (i in 1..22) {
            Thread.sleep(5)
            latestUri = ClipboardImageProvider.storeStreamAsUri(
                ctx, ByteArrayInputStream(samplePng), "image/png", 50_000_000L
            )
        }
        val files = cacheDir.listFiles()?.filter { it.isFile } ?: emptyList()
        assertTrue("C13 Cache file count ${files.size} must stay <= 20", files.size <= 20)
        val totalBytes = files.sumOf { it.length() }
        assertTrue("C13 Cache total bytes $totalBytes must stay <= 100 MiB", totalBytes <= 100L * 1024L * 1024L)
        ctx.contentResolver.openFileDescriptor(latestUri, "r")?.close()
            ?: error("Protected active clipboard URI must remain readable")

        // 2. Write mode rejected with SecurityException
        try {
            ctx.contentResolver.openFileDescriptor(latestUri, "w")?.close()
            error("Expected SecurityException for read-only ClipboardImageProvider write mode")
        } catch (_: SecurityException) {
        }

        // 3. TTL expiry enforced immediately on resolve/open
        val expiredName = latestUri.lastPathSegment!!
        val expiredFile = File(cacheDir, expiredName)
        expiredFile.setLastModified(System.currentTimeMillis() - 31L * 60L * 1000L)
        var expiredFailed = false
        try {
            ctx.contentResolver.openInputStream(latestUri)?.close()
        } catch (_: Exception) {
            expiredFailed = true
        }
        assertTrue("C13 Expired cache file must be rejected on openInputStream", expiredFailed)

        // 4. Repository path traversal, invalid UTF-8, and embedded NUL rejection
        val repo = ClipboardRepository(ctx)
        var traversalBlocked = false
        try {
            repo.incomingTempDir("../escape")
        } catch (e: ProtocolException) {
            traversalBlocked = e.errorCode == "ERR_MALFORMED_MESSAGE"
        }
        assertTrue("R1-A03 Traversal transferId rejected", traversalBlocked)

        val badUtf8File = File(ctx.cacheDir, "bad_utf8_test.bin")
        badUtf8File.writeBytes(byteArrayOf(0x41, 0xFF.toByte(), 0xFE.toByte(), 0x42))
        var utf8Rejected = false
        try {
            val bytes = badUtf8File.readBytes()
            repo.prepareIncomingFile(
                badUtf8File,
                ClipboardItemMeta("i1", 0, ItemKind.TEXT, "text/plain", bytes.size.toLong(), sha256Hex(bytes), "utf-8", PayloadTransport.HTTPS)
            )
        } catch (e: ProtocolException) {
            utf8Rejected = e.errorCode == "ERR_MALFORMED_MESSAGE"
        } finally {
            badUtf8File.delete()
        }
        assertTrue("R1-A09 Strict UTF-8 decoder rejects malformed byte sequences", utf8Rejected)

        var nulRejected = false
        try {
            val t = "abc\u0000def"
            val b = t.toByteArray(Charsets.UTF_8)
            repo.prepareIncomingText(t, b.size.toLong(), sha256Hex(b))
        } catch (e: ProtocolException) {
            nulRejected = e.errorCode == "ERR_MALFORMED_MESSAGE"
        }
        assertTrue("R1-A09 Embedded NUL byte rejected", nulRejected)

        // 5. R2-A03: Reject animated WebP & corrupt PNG
        val animWebpFile = File(ctx.cacheDir, "anim_test.webp")
        val animWebpBytes = byteArrayOf(
            'R'.code.toByte(),'I'.code.toByte(),'F'.code.toByte(),'F'.code.toByte(),
            0x20,0,0,0,'W'.code.toByte(),'E'.code.toByte(),'B'.code.toByte(),'P'.code.toByte(),
            'V'.code.toByte(),'P'.code.toByte(),'8'.code.toByte(),'X'.code.toByte(),
            0x0A,0,0,0, 0x02,0,0,0, 0x0F,0,0, 0x0F,0,0
        )
        animWebpFile.writeBytes(animWebpBytes)
        var animRejected = false
        try {
            repo.prepareIncomingFile(
                animWebpFile,
                ClipboardItemMeta("i-anim", 0, ItemKind.IMAGE, "image/webp", animWebpBytes.size.toLong(), sha256Hex(animWebpBytes), "utf-8", PayloadTransport.HTTPS)
            )
        } catch (_: ProtocolException) {
            animRejected = true
        } finally {
            animWebpFile.delete()
        }
        assertTrue("R2-A03 Animated WebP rejected cleanly", animRejected)

        // 6. R2-A05: Provider prepare/commit/discard transaction preserves protected URI on quota failure
        ClipboardImageProvider.cleanupCache(ctx)
        val tmpProtected = File(ctx.cacheDir, "prot_49m.bin")
        // Create 49 MiB protected committed file and confirm 52 MiB prepare fails WITHOUT deleting committed URI
        tmpProtected.outputStream().use { out ->
            val chunk = ByteArray(1024 * 1024) { 0x33 }
            repeat(49) { out.write(chunk) }
        }
        val protUri = ClipboardImageProvider.storeFileAsUri(ctx, tmpProtected, "image/png", 50L * 1024L * 1024L)
        val protName = ClipboardImageProvider.getProtectedActiveFileName()
        assertNotNull(protName)

        // 6a: Preparing a 1 MiB file must NOT overwrite activeProtectedFileName before commit, and discard leaves cache clean
        val tmp1m = File(ctx.cacheDir, "prep_1m.bin").apply { writeBytes(ByteArray(1024 * 1024) { 0x44 }) }
        val prep1m = ClipboardImageProvider.prepareFileForUri(ctx, tmp1m, "image/png", 50L * 1024L * 1024L)
        assertEquals("R2-A05 activeProtectedFileName unchanged during prepare", protName, ClipboardImageProvider.getProtectedActiveFileName())
        ClipboardImageProvider.discardPreparedUri(ctx, prep1m.fileName)
        assertEquals(false, prep1m.file.exists())

        // 6b: Preparing a 52 MiB image while 49 MiB is protected (>100 MiB combined) must reject cleanly & keep protected URI intact!
        val tmp52m = File(ctx.cacheDir, "prep_52m.bin")
        tmp52m.outputStream().use { out ->
            val chunk = ByteArray(1024 * 1024) { 0x55 }
            repeat(52) { out.write(chunk) }
        }
        var quotaRejected = false
        try {
            ClipboardImageProvider.prepareFileForUri(ctx, tmp52m, "image/png", 60L * 1024L * 1024L)
        } catch (_: IllegalStateException) {
            quotaRejected = true
        } finally {
            tmp52m.delete()
        }
        assertTrue("R2-A05 49+52 MiB must reject prepare instead of evicting protected URI", quotaRejected)
        ctx.contentResolver.openInputStream(protUri)?.use { it.read() }
            ?: error("Protected active clipboard URI must remain readable after failed quota reservation")
        ClipboardImageProvider.cleanupCache(ctx, ttlMs = 0L)
        File(cacheDir, protName!!).delete()
    }

    @Test
    fun realLanEndToEndUiAnd100TransfersReliability() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager

        // 1. Verify LAN mDNS NsdManager discovers Windows host (C24)
        val mdnsFound = mutableListOf<DiscoveredServer>()
        val mdnsLatch = CountDownLatch(1)
        val mdns = MdnsDiscoveryManager(ctx) { list ->
            if (list.isNotEmpty()) {
                mdnsFound.clear()
                mdnsFound.addAll(list)
                mdnsLatch.countDown()
            }
        }
        mdns.startForegroundDiscovery()
        val mdnsOk = mdnsLatch.await(10, TimeUnit.SECONDS)
        mdns.stopDiscovery()
        val mdnsSummary = "C24_MDNS_DISCOVERED=$mdnsOk count=${mdnsFound.size}"
        Log.i("DeviceE2e", mdnsSummary)
        println(mdnsSummary)

        // 2. Launch real MainActivity on SM-A505F and verify UI + X clear rule (C27)
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        try {
            lateinit var activityRef: MainActivity
            scenario.onActivity { act ->
                activityRef = act
                cm.setPrimaryClip(ClipData.newPlainText("Sentinel", "CLIP_SENTINEL_KEEP_ME"))
            }
            val ctrl = activityRef.getControllerForTesting()
            waitUntil(5000, { "focus state=${ctrl.uiState.value}" }) { ctrl.hasWindowFocus }
            ctrl.unpairServer()
            ctrl.saveSettings(com.clipquicksend.app.security.AndroidAppSettings(confirmBeforeApplyingClipboard = false))
            waitUntil(5000, { "unpair state=${ctrl.uiState.value}" }) {
                ctrl.uiState.value.connectionStatus == ConnectionStatus.NOT_PAIRED
            }
            ctrl.clearToast()

            // Test X clear button keeps system clipboard intact
            scenario.onActivity { act ->
                val et = act.findViewById<EditText>(R.id.etQuickText)
                val btnX = act.findViewById<ImageButton>(R.id.btnClearText)
                et.setText("Typed temporarily")
                assertEquals(android.view.View.VISIBLE, btnX.visibility)
                btnX.performClick()
                assertEquals("", et.text.toString())
            }
            scenario.onActivity {
                val clipText = cm.primaryClip?.getItemAt(0)?.text?.toString()
                assertEquals("CLIP_SENTINEL_KEEP_ME", clipText)
            }

            // 3a. Negative pairing UX checks: expired QR + invalid short 16-hex manual pin
            val qrObj = harnessCall(JSONObject().put("cmd", "get_qr")).getJSONObject("qr")
            val expiredQr = JSONObject(qrObj.toString()).put("expiresAtMs", 1000L)
            ctrl.pairWithQr(expiredQr.toString())
            waitUntil(5000, { "expiredQr state=${ctrl.uiState.value}" }) {
                ctrl.uiState.value.connectionStatus == ConnectionStatus.NOT_PAIRED &&
                    ctrl.uiState.value.connectionSubtitle.contains("hết hạn")
            }
            ctrl.clearToast()

            ctrl.pairManually(
                qrObj.getJSONArray("endpoints").getString(0),
                qrObj.getInt("port"),
                qrObj.getString("serverHost"),
                qrObj.getString("certSha256").substring(0, 16),
                qrObj.getString("pairingToken")
            )
            waitUntil(5000, { "shortPin state=${ctrl.uiState.value}" }) {
                ctrl.uiState.value.connectionStatus == ConnectionStatus.NOT_PAIRED &&
                    ctrl.uiState.value.connectionSubtitle.contains("64")
            }
            ctrl.clearToast()

            // Assert real LAN mDNS discovered the exact harness serverId (C24)!
            assertTrue("C24 mDNS NsdManager must discover Windows harness on Wi-Fi LAN", mdnsOk)
            assertTrue(
                "C24 mDNS TXT serverId must match harness identity",
                mdnsFound.any { it.serverId == qrObj.getString("serverId") }
            )

            // 3b. Manual Full-64-Hex pairing over real Wi-Fi LAN (verifies R1-A04 fallback end-to-end)
            val freshQrManual = harnessCall(JSONObject().put("cmd", "get_qr")).getJSONObject("qr")
            ctrl.pairManually(
                freshQrManual.getJSONArray("endpoints").getString(0),
                freshQrManual.getInt("port"),
                freshQrManual.getString("serverHost"),
                freshQrManual.getString("certSha256"),
                freshQrManual.getString("pairingToken")
            )
            waitUntil(15_000, { "manualPair state=${ctrl.uiState.value}" }) {
                ctrl.uiState.value.connectionStatus == ConnectionStatus.CONNECTED
            }

            // 4. Test C27 TextField non-empty copies to system clipboard first then sends Unicode+CRLF (C6)
            val prevTid1 = ctrl.uiState.value.lastTransferId
            val typedMsg = "Tiếng Việt 🚀 👨‍👩‍👧‍👦 Line1\r\nLine2FromInput"
            waitReadyAndClickSend(scenario, ctrl) { act ->
                act.findViewById<EditText>(R.id.etQuickText).setText(typedMsg)
            }
            waitTransferOutcome(ctrl, prevTid1, TransferState.COMPLETED, "text_input_crlf")
            // Verify Android system clipboard itself now holds typedMsg!
            scenario.onActivity {
                assertEquals(typedMsg, cm.primaryClip?.getItemAt(0)?.text?.toString())
            }
            // Verify Windows clipboard received exact UTF-8 bytes!
            val winClip1 = harnessCall(JSONObject().put("cmd", "get_clipboard"))
            assertTrue(winClip1.getBoolean("ok"))
            val winText1 = String(ProtocolCodec.base64UrlDecode(winClip1.getString("textBase64Url")), Charsets.UTF_8)
            assertEquals(typedMsg, winText1)

            // 4b. R2-A04 C12 Snapshot immutability: capture ClipData snapshot, mutate OS clipboard before staging, verify captured text wins
            val snapshotRepo = ClipboardRepository(ctx)
            lateinit var capSnapshot: android.content.ClipData
            scenario.onActivity {
                cm.setPrimaryClip(ClipData.newPlainText("SnapOrig", "SNAPSHOT_BEFORE_MUTATION_123"))
                capSnapshot = snapshotRepo.capturePrimaryClipSnapshotOnMain(ctrl.hasWindowFocus)
                cm.setPrimaryClip(ClipData.newPlainText("SnapMut", "MUTATED_AFTER_CAPTURE_999"))
            }
            val stagedBatch = snapshotRepo.stageClipDataOffMain(capSnapshot)
            try {
                val item0 = stagedBatch.items.first() as com.clipquicksend.app.clipboard.StagedOutgoingItem.InlineText
                assertEquals("C12 captured snapshot must remain immutable across OS mutation", "SNAPSHOT_BEFORE_MUTATION_123", item0.text)
            } finally {
                stagedBatch.cleanup()
            }

            // 5. Clear TextField with X and verify empty TextField reads Android clipboard (image PNG, JPEG, static WebP -> C7)
            val webpFmt = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                Bitmap.CompressFormat.WEBP_LOSSLESS
            } else {
                @Suppress("DEPRECATION")
                Bitmap.CompressFormat.WEBP
            }
            for ((idx, pair) in listOf(
                "image/png" to Bitmap.CompressFormat.PNG,
                "image/jpeg" to Bitmap.CompressFormat.JPEG,
                "image/webp" to webpFmt
            ).withIndex()) {
                val (mime, fmt) = pair
                val seed = 10 + idx
                val srcBmp = makeTestBitmap(64, 48, seed)
                val bytes = makeTestImageBytes(64, 48, fmt, seed)
                val refBmp = if (mime == "image/jpeg") {
                    BitmapFactory.decodeByteArray(bytes, 0, bytes.size) ?: error("Decode ref JPEG")
                } else {
                    srcBmp
                }
                val uri = ClipboardImageProvider.storeStreamAsUri(ctx, ByteArrayInputStream(bytes), mime, 50_000_000L)
                val prevTidImg = ctrl.uiState.value.lastTransferId
                waitReadyAndClickSend(scenario, ctrl) { act ->
                    act.findViewById<ImageButton>(R.id.btnClearText).performClick()
                    cm.setPrimaryClip(ClipData(ClipDescription("Img", arrayOf(mime)), ClipData.Item(uri)))
                }
                waitTransferOutcome(ctrl, prevTidImg, TransferState.COMPLETED, "img_$mime")
                val winImg = harnessCall(JSONObject().put("cmd", "get_clipboard").put("includeData", true))
                assertEquals("image", winImg.getString("kind"))
                assertEquals(64, winImg.getInt("width"))
                assertEquals(48, winImg.getInt("height"))
                val winBytes = ProtocolCodec.base64UrlDecode(winImg.getString("dataBase64Url"))
                val winBmp = BitmapFactory.decodeByteArray(winBytes, 0, winBytes.size)
                    ?: error("Failed decoding Windows received image for $mime")
                assertDecodedPixelFidelity(refBmp, winBmp, lossless = (mime != "image/jpeg"), label = "a2w_$mime")
                winBmp.recycle()
                if (refBmp !== srcBmp) refBmp.recycle()
                srcBmp.recycle()
            }

            // 6. Multi-item Android -> Windows (C10 AWAITING_SELECTION -> chooser -> COMPLETED)
            val multiPng = makeTestImageBytes(32, 32, Bitmap.CompressFormat.PNG)
            val multiUri = ClipboardImageProvider.storeStreamAsUri(ctx, ByteArrayInputStream(multiPng), "image/png", 50_000_000L)
            val prevTidMulti = ctrl.uiState.value.lastTransferId
            waitReadyAndClickSend(scenario, ctrl) { act ->
                val clip = ClipData(
                    ClipDescription("Multi", arrayOf("text/plain", "image/png")),
                    ClipData.Item("First multi text")
                )
                clip.addItem(ClipData.Item(multiUri))
                cm.setPrimaryClip(clip)
            }
            waitTransferOutcome(ctrl, prevTidMulti, TransferState.AWAITING_SELECTION, "multi_item")
            val selRes = harnessCall(JSONObject().put("cmd", "select_last").put("itemId", "item-1"))
            assertTrue(selRes.getBoolean("ok"))
            waitTransferOutcome(ctrl, prevTidMulti, TransferState.COMPLETED, "multi_item_done")
            val winChosen = harnessCall(JSONObject().put("cmd", "get_clipboard"))
            assertEquals("image", winChosen.getString("kind"))
            assertEquals(32, winChosen.getInt("width"))

            // 7. Windows -> Android Text (<=32KiB & >32KiB HTTPS GET) & PNG Image (C6, C7, C9)
            val bigWinText = "WinToAndroid_40K_" + "ÁÉÍÓÚ🚀".repeat(4500)
            val sendRes = harnessCall(
                JSONObject()
                    .put("cmd", "send_text")
                    .put("textBase64Url", ProtocolCodec.base64UrlEncodeNoPadding(bigWinText.toByteArray(Charsets.UTF_8)))
            )
            assertTrue(sendRes.getBoolean("ok"))
            waitUntil(20_000, {
                val h = runCatching { harnessCall(JSONObject().put("cmd", "status")).toString() }.getOrElse { it.message }
                "bigWinText state=${ctrl.uiState.value} harness=$h"
            }) {
                var textMatched = false
                scenario.onActivity {
                    textMatched = (cm.primaryClip?.itemCount == 1) &&
                        (cm.primaryClip?.getItemAt(0)?.text?.toString() == bigWinText)
                }
                textMatched &&
                    !ctrl.uiState.value.isTransferActive &&
                    harnessCall(JSONObject().put("cmd", "status")).optString("lastState") == "COMPLETED"
            }

            // 7b. Windows -> Android image fidelity matrix (PNG, JPEG, static WebP) checking BOTH JPEG reference pixels & lossless pixels!
            val winPngBytes = makeTestImageBytes(80, 60, Bitmap.CompressFormat.PNG, 21)
            val winJpgBytes = makeTestImageBytes(80, 60, Bitmap.CompressFormat.JPEG, 22)
            val winWebpBytes = makeTestImageBytes(80, 60, webpFmt, 23)
            val refJpgDecoded = BitmapFactory.decodeByteArray(winJpgBytes, 0, winJpgBytes.size) ?: error("Decode W2A ref JPEG")
            for ((mime, imgBytes, srcPixelsBmp) in listOf(
                Triple("image/png", winPngBytes, makeTestBitmap(80, 60, 21)),
                Triple("image/jpeg", winJpgBytes, refJpgDecoded),
                Triple("image/webp", winWebpBytes, makeTestBitmap(80, 60, 23))
            )) {
                val prevWinTidImg = harnessCall(JSONObject().put("cmd", "status")).optString("lastTransferId")
                val prevAndTidImg = ctrl.uiState.value.lastTransferId
                val sendResImg = harnessCall(
                    JSONObject()
                        .put("cmd", "send_image")
                        .put("mimeType", mime)
                        .put("dataBase64Url", ProtocolCodec.base64UrlEncodeNoPadding(imgBytes))
                )
                assertTrue("Windows send_image $mime failed: $sendResImg", sendResImg.getBoolean("ok"))
                val winSentTid = sendResImg.getString("transferId")
                assertNotEquals(prevWinTidImg, winSentTid)
                val winClipCanon = harnessCall(JSONObject().put("cmd", "get_clipboard"))
                val expectedWireSha = winClipCanon.getString("sha256")
                if (mime == "image/png") {
                    assertEquals("Windows must preserve raw PNG bytes on clipboard", sha256Hex(imgBytes), expectedWireSha)
                }
                waitUntil(20_000, { "w2a $mime state=${ctrl.uiState.value} harness=${harnessCall(JSONObject().put("cmd", "status"))}" }) {
                    var okMatch = false
                    scenario.onActivity {
                        val u = cm.primaryClip?.getItemAt(0)?.uri
                        if (u != null && ctrl.uiState.value.lastTransferId == winSentTid && ctrl.uiState.value.lastTransferId != prevAndTidImg) {
                            val rx = ctx.contentResolver.openInputStream(u)?.use { it.readBytes() }
                            if (rx != null && sha256Hex(rx) == expectedWireSha) {
                                val dec = BitmapFactory.decodeByteArray(rx, 0, rx.size)
                                if (dec != null) {
                                    assertDecodedPixelFidelity(srcPixelsBmp, dec, lossless = (mime != "image/jpeg"), label = "w2a_$mime")
                                    okMatch = true
                                    dec.recycle()
                                }
                            }
                        }
                    }
                    val hs = harnessCall(JSONObject().put("cmd", "status"))
                    okMatch && !ctrl.uiState.value.isTransferActive &&
                        hs.optString("lastTransferId") == winSentTid &&
                        hs.optString("lastState") == "COMPLETED"
                }
                srcPixelsBmp.recycle()
            }
            waitUntil(20_000, {
                val h = runCatching { harnessCall(JSONObject().put("cmd", "status")).toString() }.getOrElse { it.message }
                "w2a_imageUri state=${ctrl.uiState.value} harness=$h"
            }) {
                var uriOk = false
                scenario.onActivity {
                    val clip = cm.primaryClip
                    uriOk = (clip?.itemCount == 1) && (clip.getItemAt(0).uri != null)
                }
                uriOk &&
                    !ctrl.uiState.value.isTransferActive &&
                    harnessCall(JSONObject().put("cmd", "status")).optString("lastState") == "COMPLETED"
            }

            // 8. C35: 100 consecutive mixed BIDIRECTIONAL transfers (text + >32KiB HTTPS text + PNG/JPEG/WebP + multi-item chooser)
            // R3-A07: unique transferId & unique per-iteration payload/seed for ALL 100 transfers, W2A lastTransferId match,
            // decoded JPEG reference comparison & lossless pixel check, plus full per-transfer CSV audit log.
            val seenTids = mutableSetOf<String>()
            val c35Csv = StringBuilder("iter,direction,kind,mime_or_transport,transfer_id,peer_terminal_tid,expected_sha256,actual_sha256,pixel_check,temp_leftover_count,outcome\n")
            var a2wImgIdx = 0
            for (iter in 1..100) {
                val prevIterTid = ctrl.uiState.value.lastTransferId
                when {
                    iter % 25 == 0 -> {
                        val multiPngBytes = makeTestImageBytes(24, 24, Bitmap.CompressFormat.PNG, seed = 100 + iter)
                        val multiClipUri = ClipboardImageProvider.storeStreamAsUri(
                            ctx, ByteArrayInputStream(multiPngBytes), "image/png", 50_000_000L
                        )
                        val txtMulti = "C35-MultiTxt-$iter-${UUID.randomUUID()}"
                        waitReadyAndClickSend(scenario, ctrl) { act ->
                            act.findViewById<EditText>(R.id.etQuickText).setText("")
                            val clip = ClipData(
                                ClipDescription("C35Multi-$iter", arrayOf("text/plain", "image/png")),
                                ClipData.Item(txtMulti)
                            )
                            clip.addItem(ClipData.Item(multiClipUri))
                            cm.setPrimaryClip(clip)
                        }
                        waitTransferOutcome(ctrl, prevIterTid, TransferState.AWAITING_SELECTION, "c35_multi_$iter")
                        val selRes = harnessCall(JSONObject().put("cmd", "select_last").put("itemId", "item-0"))
                        assertTrue("select_last failed on $iter", selRes.getBoolean("ok"))
                        waitTransferOutcome(ctrl, prevIterTid, TransferState.COMPLETED, "c35_multi_done_$iter")
                        val newTid = ctrl.uiState.value.lastTransferId ?: error("Missing transferId on iter $iter")
                        assertTrue("Duplicate C35 tid $newTid on iter $iter", seenTids.add(newTid))
                        val wc = harnessCall(JSONObject().put("cmd", "get_clipboard"))
                        val gotBytes = ProtocolCodec.base64UrlDecode(wc.getString("textBase64Url"))
                        assertEquals(txtMulti, String(gotBytes, Charsets.UTF_8))
                        val hs = harnessCall(JSONObject().put("cmd", "status"))
                        val expSha = sha256Hex(txtMulti.toByteArray(Charsets.UTF_8))
                        val actSha = sha256Hex(gotBytes)
                        assertEquals(expSha, actSha)
                        c35Csv.append("$iter,android_to_windows,multi_text,chooser_item0,$newTid,${hs.optString("lastTransferId")},$expSha,$actSha,n/a,${hs.optInt("tempLeftoverCount", 0)},COMPLETED\n")
                    }
                    iter % 5 == 0 -> {
                        val winOutText = "C35-W2A-$iter-${UUID.randomUUID()}"
                        val sr = harnessCall(
                            JSONObject().put("cmd", "send_text")
                                .put("textBase64Url", ProtocolCodec.base64UrlEncodeNoPadding(winOutText.toByteArray(Charsets.UTF_8)))
                        )
                        assertTrue(sr.getBoolean("ok"))
                        val expectedWinTid = sr.getString("transferId")
                        assertTrue("Duplicate W2A tid $expectedWinTid on iter $iter", expectedWinTid.isNotBlank() && seenTids.add(expectedWinTid))
                        var peerLeftover = 0
                        waitUntil(20_000, { "c35_w2a_text_$iter expected=$expectedWinTid got=${ctrl.uiState.value.lastTransferId}" }) {
                            var matched = false
                            scenario.onActivity {
                                matched = cm.primaryClip?.getItemAt(0)?.text?.toString() == winOutText
                            }
                            val hs = harnessCall(JSONObject().put("cmd", "status"))
                            peerLeftover = hs.optInt("tempLeftoverCount", 0)
                            matched &&
                                ctrl.uiState.value.lastTransferId == expectedWinTid &&
                                ctrl.uiState.value.lastTransferId != prevIterTid &&
                                !ctrl.uiState.value.isTransferActive &&
                                ctrl.uiState.value.transferState == TransferState.COMPLETED &&
                                hs.optString("lastTransferId") == expectedWinTid &&
                                hs.optString("lastState") == "COMPLETED"
                        }
                        val sha = sha256Hex(winOutText.toByteArray(Charsets.UTF_8))
                        c35Csv.append("$iter,windows_to_android,text,wss_inline,$expectedWinTid,$expectedWinTid,$sha,$sha,n/a,$peerLeftover,COMPLETED\n")
                    }
                    iter % 6 == 0 -> {
                        val w2aTriple = when ((iter / 6) % 3) {
                            0 -> Triple("image/png", Bitmap.CompressFormat.PNG, true)
                            1 -> Triple("image/jpeg", Bitmap.CompressFormat.JPEG, false)
                            else -> Triple("image/webp", webpFmt, true)
                        }
                        val (mime, fmt, lossless) = w2aTriple
                        val seed = 300 + iter
                        val srcBmp = makeTestBitmap(24, 24, seed)
                        val w2aBytes = makeTestImageBytes(24, 24, fmt, seed)
                        val refBmp = if (lossless) srcBmp else BitmapFactory.decodeByteArray(w2aBytes, 0, w2aBytes.size)
                            ?: error("Decode W2A C35 JPEG ref $iter")
                        val sr = harnessCall(
                            JSONObject().put("cmd", "send_image")
                                .put("mimeType", mime)
                                .put("dataBase64Url", ProtocolCodec.base64UrlEncodeNoPadding(w2aBytes))
                        )
                        assertTrue("W2A C35 send_image $mime failed on $iter", sr.getBoolean("ok"))
                        val expectedWinTid = sr.getString("transferId")
                        assertTrue("Duplicate W2A img tid $expectedWinTid on iter $iter", expectedWinTid.isNotBlank() && seenTids.add(expectedWinTid))
                        val winClipCanon = harnessCall(JSONObject().put("cmd", "get_clipboard"))
                        val expectedWireSha = winClipCanon.getString("sha256")
                        if (mime == "image/png") {
                            assertEquals(sha256Hex(w2aBytes), expectedWireSha)
                        }
                        var pxCheck = ""
                        var actualRxSha = ""
                        var peerLeftover = 0
                        waitUntil(20_000, { "c35_w2a_img_${mime}_$iter expected=$expectedWinTid got=${ctrl.uiState.value.lastTransferId}" }) {
                            var okMatch = false
                            scenario.onActivity {
                                val u = cm.primaryClip?.getItemAt(0)?.uri
                                if (u != null && ctrl.uiState.value.lastTransferId == expectedWinTid && ctrl.uiState.value.lastTransferId != prevIterTid) {
                                    val bytes = ctx.contentResolver.openInputStream(u)?.use { it.readBytes() }
                                    val rxSha = if (bytes != null) sha256Hex(bytes) else ""
                                    if (bytes != null && rxSha == expectedWireSha) {
                                        val dec = BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
                                        if (dec != null) {
                                            pxCheck = assertDecodedPixelFidelity(refBmp, dec, lossless, "c35_w2a_${mime}_$iter")
                                            actualRxSha = rxSha
                                            okMatch = true
                                            dec.recycle()
                                        }
                                    }
                                }
                            }
                            val hs = harnessCall(JSONObject().put("cmd", "status"))
                            peerLeftover = hs.optInt("tempLeftoverCount", 0)
                            okMatch && !ctrl.uiState.value.isTransferActive &&
                                ctrl.uiState.value.transferState == TransferState.COMPLETED &&
                                hs.optString("lastTransferId") == expectedWinTid &&
                                hs.optString("lastState") == "COMPLETED"
                        }
                        if (refBmp !== srcBmp) refBmp.recycle()
                        srcBmp.recycle()
                        c35Csv.append("$iter,windows_to_android,image,$mime,$expectedWinTid,$expectedWinTid,$expectedWireSha,$actualRxSha,$pxCheck,$peerLeftover,COMPLETED\n")
                    }
                    iter % 4 == 0 -> {
                        val variantIdx = a2wImgIdx++ % 3
                        val (mime, fmt, lossless) = when (variantIdx) {
                            0 -> Triple("image/png", Bitmap.CompressFormat.PNG, true)
                            1 -> Triple("image/jpeg", Bitmap.CompressFormat.JPEG, false)
                            else -> Triple("image/webp", webpFmt, true)
                        }
                        val seed = 500 + iter
                        val srcBmp = makeTestBitmap(24, 24, seed)
                        val imgBytes = makeTestImageBytes(24, 24, fmt, seed)
                        val refBmp = if (lossless) srcBmp else BitmapFactory.decodeByteArray(imgBytes, 0, imgBytes.size)
                            ?: error("Decode A2W C35 JPEG ref $iter")
                        val uri = ClipboardImageProvider.storeStreamAsUri(ctx, ByteArrayInputStream(imgBytes), mime, 50_000_000L)
                        waitReadyAndClickSend(scenario, ctrl) { act ->
                            act.findViewById<EditText>(R.id.etQuickText).setText("")
                            cm.setPrimaryClip(ClipData(ClipDescription("Img-$iter", arrayOf(mime)), ClipData.Item(uri)))
                        }
                        waitTransferOutcome(ctrl, prevIterTid, TransferState.COMPLETED, "c35_img_${mime}_$iter")
                        val newTid = ctrl.uiState.value.lastTransferId ?: error("Missing transferId on iter $iter")
                        assertTrue("Duplicate A2W img tid $newTid on iter $iter", seenTids.add(newTid))
                        val winImg = harnessCall(JSONObject().put("cmd", "get_clipboard").put("includeData", true))
                        assertEquals("Expected Windows clipboard image on $iter ($mime)", "image", winImg.getString("kind"))
                        assertEquals(24, winImg.getInt("width"))
                        assertEquals(24, winImg.getInt("height"))
                        val winBytes = ProtocolCodec.base64UrlDecode(winImg.getString("dataBase64Url"))
                        val decBmp = BitmapFactory.decodeByteArray(winBytes, 0, winBytes.size)
                            ?: error("Failed decoding Windows received $mime on iter $iter")
                        val pxCheck = assertDecodedPixelFidelity(refBmp, decBmp, lossless, "c35_a2w_${mime}_$iter")
                        decBmp.recycle()
                        if (refBmp !== srcBmp) refBmp.recycle()
                        srcBmp.recycle()
                        val hs = harnessCall(JSONObject().put("cmd", "status"))
                        val expSha = sha256Hex(imgBytes)
                        val actClipSha = sha256Hex(winBytes)
                        if (mime == "image/png") {
                            assertEquals(expSha, actClipSha)
                        }
                        c35Csv.append("$iter,android_to_windows,image,$mime,$newTid,${hs.optString("lastTransferId")},$expSha,$actClipSha,$pxCheck,${hs.optInt("tempLeftoverCount", 0)},COMPLETED\n")
                    }
                    iter % 7 == 0 -> {
                        val bigTxt = "C35-36K-$iter-${UUID.randomUUID()}-" + "W".repeat(36_000)
                        waitReadyAndClickSend(scenario, ctrl) { act ->
                            act.findViewById<EditText>(R.id.etQuickText).setText(bigTxt)
                        }
                        waitTransferOutcome(ctrl, prevIterTid, TransferState.COMPLETED, "c35_https_txt_$iter")
                        val newTid = ctrl.uiState.value.lastTransferId ?: error("Missing transferId on iter $iter")
                        assertTrue("Duplicate A2W big text tid $newTid on iter $iter", seenTids.add(newTid))
                        val wc = harnessCall(JSONObject().put("cmd", "get_clipboard"))
                        val gotBytes = ProtocolCodec.base64UrlDecode(wc.getString("textBase64Url"))
                        assertEquals(bigTxt, String(gotBytes, Charsets.UTF_8))
                        val hs = harnessCall(JSONObject().put("cmd", "status"))
                        val expSha = sha256Hex(bigTxt.toByteArray(Charsets.UTF_8))
                        val actSha = sha256Hex(gotBytes)
                        c35Csv.append("$iter,android_to_windows,text,https_36k,$newTid,${hs.optString("lastTransferId")},$expSha,$actSha,n/a,${hs.optInt("tempLeftoverCount", 0)},COMPLETED\n")
                    }
                    else -> {
                        val payloadText = "C35-Iter-$iter-TiếngViệt-${UUID.randomUUID()}"
                        waitReadyAndClickSend(scenario, ctrl) { act ->
                            act.findViewById<EditText>(R.id.etQuickText).setText(payloadText)
                        }
                        waitTransferOutcome(ctrl, prevIterTid, TransferState.COMPLETED, "c35_txt_$iter")
                        val newTid = ctrl.uiState.value.lastTransferId ?: error("Missing transferId on iter $iter")
                        assertTrue("Duplicate A2W text tid $newTid on iter $iter", seenTids.add(newTid))
                        val wc = harnessCall(JSONObject().put("cmd", "get_clipboard"))
                        val gotBytes = ProtocolCodec.base64UrlDecode(wc.getString("textBase64Url"))
                        val got = String(gotBytes, Charsets.UTF_8)
                        assertEquals(payloadText, got)
                        val hs = harnessCall(JSONObject().put("cmd", "status"))
                        val expSha = sha256Hex(payloadText.toByteArray(Charsets.UTF_8))
                        val actSha = sha256Hex(gotBytes)
                        c35Csv.append("$iter,android_to_windows,text,wss_inline,$newTid,${hs.optString("lastTransferId")},$expSha,$actSha,n/a,${hs.optInt("tempLeftoverCount", 0)},COMPLETED\n")
                    }
                }
            }
            assertEquals("All 100 C35 transfers must have distinct transferIds", 100, seenTids.size)
            val extDir = ctx.getExternalFilesDir(null) ?: ctx.filesDir
            val c35LogFile = File(extDir, "clipqs_c35_transfers_r5.csv")
            c35LogFile.writeText(c35Csv.toString())

            val outCount = File(ctx.cacheDir, "outgoing_staging").listFiles()?.size ?: 0
            val inCount = File(ctx.cacheDir, "incoming_staging").listFiles()?.size ?: 0
            val cacheCount = ClipboardImageProvider.cacheDir(ctx).listFiles()?.size ?: 0
            assertEquals("R2-A15 outgoing_staging must be empty", 0, outCount)
            assertEquals("R2-A15 incoming_staging must be empty", 0, inCount)
            assertTrue("R2-A15 ClipboardImageProvider cache count <= 20 ($cacheCount)", cacheCount <= 20)
            val finalStatus = harnessCall(JSONObject().put("cmd", "status"))
            assertEquals(0, finalStatus.getInt("tempLeftoverCount"))
            assertEquals(0, finalStatus.getInt("auditLeakCount"))
            val c35Summary = "C35_100_BIDIR_TRANSFERS_PASS=true uniqueTids=${seenTids.size} tempLeftover=0 auditLeak=0 outgoingStaging=$outCount incomingStaging=$inCount providerCacheCount=$cacheCount c35Csv=${c35LogFile.absolutePath}"
            Log.i("DeviceE2e", c35Summary)
            println(c35Summary)

            // 8b. C37 30x Warm Text Latency E2E on SM-A505F <-> Windows (p50/p95 + all 30 raw samples)
            val textLatenciesMs = mutableListOf<Double>()
            for (t in 1..30) {
                val prevTid = ctrl.uiState.value.lastTransferId
                val msg = "WarmLatency-$t-${UUID.randomUUID()}"
                val t0 = SystemClock.elapsedRealtimeNanos()
                waitReadyAndClickSend(scenario, ctrl) { act ->
                    act.findViewById<EditText>(R.id.etQuickText).setText(msg)
                }
                waitTransferOutcome(ctrl, prevTid, TransferState.COMPLETED, "c37_warm_$t")
                val dt = (SystemClock.elapsedRealtimeNanos() - t0) / 1_000_000.0
                textLatenciesMs.add(dt)
            }
            val sortedLat = textLatenciesMs.sorted()
            val p50 = sortedLat[sortedLat.size / 2]
            val p95 = sortedLat[((sortedLat.size * 95) / 100).coerceAtMost(sortedLat.lastIndex)]
            val c37Raw = "C37_WARM_TEXT_RAW_MS=[${textLatenciesMs.joinToString(",") { fmt2(it) }}]"
            val c37Stats = "C37_ANDROID_WARM_TEXT_30_P50_MS=${fmt2(p50)} P95_MS=${fmt2(p95)}"
            Log.i("DeviceE2e", c37Raw)
            Log.i("DeviceE2e", c37Stats)
            println(c37Raw)
            println(c37Stats)
            val summaryFile = File(extDir, "clipqs_e2e_metrics_r5.txt")
            summaryFile.writeText("$mdnsSummary\n$c35Summary\n$c37Raw\n$c37Stats\n")

            // 9. C36 Real Wi-Fi LAN Benchmark: Disconnect Activity controller so only benchDevId session exists
            if (InstrumentationRegistry.getArguments().getString("skipBenchmark") != "true") {
                ctrl.unpairServer()
                waitUntil(5_000) { ctrl.uiState.value.connectionStatus == ConnectionStatus.NOT_PAIRED }
                runLanBenchmarkAgainstHarness(ctx, qrObj, scenario)
            }
        } finally {
            runCatching { scenario.onActivity { it.getControllerForTesting().unpairServer() } }
            scenario.close()
        }
    }

    private fun writePngChunk(out: java.io.OutputStream, type: String, data: ByteArray) {
        val lenBuf = ByteBuffer.allocate(4).putInt(data.size).array()
        val typeBytes = type.toByteArray(Charsets.US_ASCII)
        val crc = CRC32().apply {
            update(typeBytes)
            update(data)
        }
        val crcBuf = ByteBuffer.allocate(4).putInt(crc.value.toInt()).array()
        out.write(lenBuf)
        out.write(typeBytes)
        out.write(data)
        out.write(crcBuf)
    }

    private fun writeValidUncompressedPng(destFile: File, width: Int, height: Int): Pair<Long, String> {
        destFile.outputStream().buffered(131_072).use { out ->
            out.write(byteArrayOf(137.toByte(), 80, 78, 71, 13, 10, 26, 10))
            val ihdr = ByteBuffer.allocate(13)
                .putInt(width)
                .putInt(height)
                .put(8)   // bit depth
                .put(6)   // RGBA
                .put(0)   // compression
                .put(0)   // filter
                .put(0)   // interlace
                .array()
            writePngChunk(out, "IHDR", ihdr)

            val deflater = Deflater(Deflater.NO_COMPRESSION)
            val row = ByteArray(1 + width * 4)
            row[0] = 0
            for (x in 0 until width) {
                val off = 1 + x * 4
                row[off] = (x and 0xFF).toByte()
                row[off + 1] = 0x94.toByte()
                row[off + 2] = 0x88.toByte()
                row[off + 3] = 0xFF.toByte()
            }
            val compOut = ByteArray(131_072)
            val idatBaos = ByteArrayOutputStream(minOf(1024 * 1024, (height * row.size) / 2))
            for (y in 0 until height) {
                if (y == height - 1) {
                    deflater.setInput(row)
                    deflater.finish()
                } else {
                    deflater.setInput(row)
                }
                while (true) {
                    val n = deflater.deflate(compOut)
                    if (n > 0) {
                        idatBaos.write(compOut, 0, n)
                        if (idatBaos.size() >= 1_048_576) {
                            writePngChunk(out, "IDAT", idatBaos.toByteArray())
                            idatBaos.reset()
                        }
                    } else if (deflater.needsInput()) {
                        break
                    } else if (deflater.finished()) {
                        break
                    }
                }
            }
            if (idatBaos.size() > 0) {
                writePngChunk(out, "IDAT", idatBaos.toByteArray())
            }
            deflater.end()
            writePngChunk(out, "IEND", ByteArray(0))
        }

        val md = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(131_072)
        var size = 0L
        destFile.inputStream().use { inp ->
            while (true) {
                val n = inp.read(buf)
                if (n <= 0) break
                size += n
                md.update(buf, 0, n)
            }
        }
        return size to md.digest().joinToString("") { "%02x".format(it) }
    }

    private fun runLanBenchmarkAgainstHarness(
        ctx: Context,
        qrSample: JSONObject,
        scenario: ActivityScenario<MainActivity>
    ) {
        val serverHost = qrSample.getString("serverHost")
        val serverIp = qrSample.getJSONArray("endpoints").getString(0)
        val port = qrSample.getInt("port")
        val certSha = qrSample.getString("certSha256")

        // Pair dedicated benchmark device ID cleanly over real Wi-Fi LAN
        val freshQr = harnessCall(JSONObject().put("cmd", "get_qr")).getJSONObject("qr")
        val benchDevId = UUID.randomUUID().toString()
        val pairClient = TlsPinning.createPinnedClient(
            PinSpec(serverHost, listOf(serverIp), expectedCertSha256Hex = certSha),
            readTimeoutSeconds = 120,
            writeTimeoutSeconds = 120
        )
        val http = com.clipquicksend.app.network.ClipHttpClient()
        val prodRepo = ClipboardRepository(ctx)
        val cm = ctx.getSystemService(ClipboardManager::class.java)
        val pairRes = http.completePairing(
            PinSpec(serverHost, listOf(serverIp), expectedCertSha256Hex = certSha),
            serverIp,
            port,
            freshQr.getString("pairingToken"),
            benchDevId,
            "Bench-SM-A505F"
        )

        val csvOut = StringBuilder(
            "phase,mode,connection_state,direction,payload_bytes,payload_label,trial,elapsed_ms,throughput_mib_s,android_cpu_ms,android_trial_peak_rss_mb,android_proc_hwm_mb,server_cpu_ms,server_trial_peak_rss_mb,server_proc_hwm_mb,queue_hwm_bytes\n"
        )
        val pngSpecs = listOf(
            Triple("100KiB", 160, 160),
            Triple("1MiB", 512, 512),
            Triple("10MiB", 2048, 1280),
            Triple("49.8MiB", 4096, 3190)
        )
        val tmpDir = File(ctx.cacheDir, "bench_tmp").apply { mkdirs() }
        val androidSampler = AndroidTrialSampler()

        fun makeBenchHttpClient(connState: String): OkHttpClient = if (connState == "warm") {
            pairClient
        } else {
            TlsPinning.createPinnedClient(
                PinSpec(serverHost, listOf(serverIp), expectedCertSha256Hex = certSha),
                readTimeoutSeconds = 120,
                writeTimeoutSeconds = 120
            ).newBuilder().connectionPool(okhttp3.ConnectionPool(0, 1, TimeUnit.MILLISECONDS)).build()
        }

        fun connectBenchWs(wsHttpClient: OkHttpClient = pairClient): Quad<WebSocket, java.util.concurrent.BlockingQueue<String>, java.util.concurrent.BlockingQueue<ByteString>, () -> Long> {
            val textQueue = java.util.concurrent.LinkedBlockingQueue<String>()
            val binQueue = java.util.concurrent.LinkedBlockingQueue<ByteString>()
            val readyLatch = CountDownLatch(1)
            var nextSeq = 1L
            val clientNonce = ProtocolCodec.base64UrlEncodeNoPadding(ByteArray(16).apply { SecureRandom().nextBytes(this) })
            val ws = wsHttpClient.newWebSocket(
                Request.Builder().url("wss://$serverHost:$port/v1/ws").build(),
                object : WebSocketListener() {
                    override fun onOpen(webSocket: WebSocket, response: Response) {
                        webSocket.send(
                            ProtocolCodec.makeDeviceHello(UUID.randomUUID().toString(), nextSeq++, benchDevId, "Bench", clientNonce).toString()
                        )
                    }
                    override fun onMessage(webSocket: WebSocket, text: String) {
                        val obj = JSONObject(text)
                        when (obj.optString("type")) {
                            "device.challenge" -> {
                                val ch = ProtocolCodec.parseDeviceChallenge(obj)
                                val tr = ProtocolCodec.buildAuthTranscript(ch.sessionId, ch.serverNonce, clientNonce, benchDevId, pairRes.serverId)
                                val proof = ProtocolCodec.computeAuthProofBase64Url(ProtocolCodec.base64UrlDecode(pairRes.deviceSecretBase64Url), tr)
                                webSocket.send(ProtocolCodec.makeDeviceAuth(UUID.randomUUID().toString(), nextSeq++, ch.sessionId, proof).toString())
                            }
                            "device.ready" -> readyLatch.countDown()
                            else -> textQueue.offer(text)
                        }
                    }
                    override fun onMessage(webSocket: WebSocket, bytes: ByteString) {
                        binQueue.offer(bytes)
                    }
                }
            )
            assertTrue("Bench WS auth timeout", readyLatch.await(15, TimeUnit.SECONDS))
            return Quad(ws, textQueue, binQueue) { nextSeq++ }
        }

        var warmConn = connectBenchWs(pairClient)

        fun beginTrialMetrics(): Long {
            harnessCall(JSONObject().put("cmd", "begin_trial_sample"))
            androidSampler.begin()
            return Process.getElapsedCpuTime()
        }

        fun recordTrialRow(
            phase: String,
            mode: String,
            connState: String,
            direction: String,
            payloadBytes: Long,
            payloadLabel: String,
            trial: Int,
            dtMs: Double,
            aCpu0Ms: Long
        ) {
            val aCpuMs = (Process.getElapsedCpuTime() - aCpu0Ms).coerceAtLeast(0L).toDouble()
            val aPeakMb = androidSampler.endTrialPeakMb()
            val aHwmMb = readAndroidVmHwmMb()
            val srv = harnessCall(JSONObject().put("cmd", "end_trial_sample"))
            val mibs = (payloadBytes.toDouble() / (1024.0 * 1024.0)) / (dtMs / 1000.0).coerceAtLeast(1e-6)
            csvOut.append(
                "$phase,$mode,$connState,$direction,$payloadBytes,$payloadLabel,$trial,${fmt2(dtMs)},${fmt2(mibs)},${fmt2(aCpuMs)},${fmt2(aPeakMb)},${fmt2(aHwmMb)},${fmt2(srv.optDouble("serverCpuDeltaMs", 0.0))},${fmt2(srv.optDouble("serverTrialPeakRssMb", 0.0))},${fmt2(srv.optDouble("serverProcHwmMb", 0.0))},${srv.optLong("serverQueueHwmBytes", 0L)}\n"
            )
        }

        fun readFully(inp: java.io.InputStream, buf: ByteArray, len: Int) {
            var off = 0
            while (off < len) {
                val r = inp.read(buf, off, len - off)
                if (r <= 0) error("Unexpected EOF reading $len bytes (got $off)")
                off += r
            }
        }

        fun openBenchTcp(): Socket = Socket(serverIp, 48723).apply {
            tcpNoDelay = true
            soTimeout = 90_000
        }

        fun seedServerPayload(benchFile: File, expectedSize: Long, expectedSha: String) {
            val seedReqBody = object : okhttp3.RequestBody() {
                override fun contentType() = "application/octet-stream".toMediaType()
                override fun contentLength() = expectedSize
                override fun writeTo(sink: okio.BufferedSink) {
                    val buf = ByteArray(131_072)
                    benchFile.inputStream().use { inp ->
                        while (true) {
                            val r = inp.read(buf)
                            if (r <= 0) break
                            sink.write(buf, 0, r)
                        }
                    }
                }
            }
            val req = Request.Builder()
                .url("https://$serverHost:$port/v1/bench/seed")
                .post(seedReqBody)
                .header("X-ClipQS-Device-Id", benchDevId)
                .build()
            pairClient.newCall(req).execute().use { resp ->
                assertTrue("Seed failed HTTP ${resp.code}", resp.isSuccessful)
                val body = JSONObject(resp.body?.string().orEmpty())
                assertEquals(expectedSha, body.getString("sha256"))
            }
        }

        try {
            for ((label, w, h) in pngSpecs) {
                val benchFile = File(tmpDir, "payload_$label.png")
                val (size, shaHex) = writeValidUncompressedPng(benchFile, w, h)
                assertTrue("Benchmark PNG $label exceeded 50 MiB limit: $size", size <= ProtocolConstants.MAX_IMAGE_ENCODED_BYTES)
                seedServerPayload(benchFile, size, shaHex)
                val trials = 10  // R2-A16: Minimum n=10 for ALL main cells including 49.8MiB!

                for (connState in listOf("warm", "cold")) {
                    if (connState == "cold") {
                        runCatching { warmConn.first.close(1000, "switch to cold") }
                        Thread.sleep(60)
                    }
                    val httpClientForConn = makeBenchHttpClient(connState)
                    val coldWsClient = if (connState == "cold") makeBenchHttpClient("cold") else pairClient
                    val warmWs = warmConn.first
                    val warmQ = warmConn.second
                    val warmBinQ = warmConn.third
                    val nextWarmSeq = warmConn.fourth
                    val warmTcpSock: Socket? = if (connState == "warm") openBenchTcp() else null

                    try {
                        for (trial in 1..trials) {
                            // 1) Apples-to-apples Raw TCP Socket Baseline Upload & Download (exact seeded PNG + SHA-256 verification, warm persistent vs cold connect)
                            val buf = ByteArray(131_072)
                            run {
                                val aCpu0 = beginTrialMetrics()
                                val t0 = SystemClock.elapsedRealtimeNanos()
                                val activeTcp = warmTcpSock ?: openBenchTcp()
                                try {
                                    val hdr = ByteBuffer.allocate(9).order(java.nio.ByteOrder.LITTLE_ENDIAN).put(1).putLong(size).array()
                                    val os = activeTcp.getOutputStream()
                                    os.write(hdr)
                                    benchFile.inputStream().use { inp ->
                                        while (true) {
                                            val r = inp.read(buf)
                                            if (r <= 0) break
                                            os.write(buf, 0, r)
                                        }
                                    }
                                    os.flush()
                                    val shaBytes = ByteArray(64)
                                    readFully(activeTcp.getInputStream(), shaBytes, 64)
                                    assertEquals("raw_tcp upload SHA-256 mismatch at $label", shaHex, String(shaBytes, Charsets.US_ASCII))
                                } finally {
                                    if (warmTcpSock == null) runCatching { activeTcp.close() }
                                }
                                val dtMs = (SystemClock.elapsedRealtimeNanos() - t0) / 1_000_000.0
                                recordTrialRow("tcp_baseline", "raw_tcp", connState, "android_to_windows", size, label, trial, dtMs, aCpu0)

                                val dCpu0 = beginTrialMetrics()
                                val td0 = SystemClock.elapsedRealtimeNanos()
                                val activeDlTcp = warmTcpSock ?: openBenchTcp()
                                try {
                                    val hdr = ByteBuffer.allocate(9).order(java.nio.ByteOrder.LITTLE_ENDIAN).put(2).putLong(size).array()
                                    activeDlTcp.getOutputStream().write(hdr)
                                    activeDlTcp.getOutputStream().flush()
                                    val dlDigest = MessageDigest.getInstance("SHA-256")
                                    var rem = size
                                    val inp = activeDlTcp.getInputStream()
                                    while (rem > 0) {
                                        val got = inp.read(buf, 0, minOf(rem, buf.size.toLong()).toInt())
                                        if (got <= 0) break
                                        dlDigest.update(buf, 0, got)
                                        rem -= got
                                    }
                                    assertEquals(0L, rem)
                                    assertEquals("raw_tcp download SHA-256 mismatch at $label", shaHex, dlDigest.digest().joinToString("") { "%02x".format(it) })
                                } finally {
                                    if (warmTcpSock == null) runCatching { activeDlTcp.close() }
                                }
                                val dtDMs = (SystemClock.elapsedRealtimeNanos() - td0) / 1_000_000.0
                                recordTrialRow("tcp_baseline", "raw_tcp", connState, "windows_to_android", size, label, trial, dtDMs, dCpu0)
                            }

                            // 2A) Hybrid HTTPS Transport-Only Upload & Download (identical TLS + 128KiB SHA-256 scope, zero clipboard I/O)
                            run {
                                val upHttp = if (connState == "cold") makeBenchHttpClient("cold") else httpClientForConn
                                try {
                                    val aCpu0 = beginTrialMetrics()
                                    val t0 = SystemClock.elapsedRealtimeNanos()
                                    val putBody = object : okhttp3.RequestBody() {
                                        override fun contentType() = "application/octet-stream".toMediaType()
                                        override fun contentLength() = size
                                        override fun writeTo(sink: okio.BufferedSink) {
                                            val b = ByteArray(131_072)
                                            benchFile.inputStream().use { inp ->
                                                while (true) {
                                                    val r = inp.read(b)
                                                    if (r <= 0) break
                                                    sink.write(b, 0, r)
                                                }
                                            }
                                        }
                                    }
                                    val req = Request.Builder()
                                        .url("https://$serverHost:$port/v1/bench/upload")
                                        .put(putBody)
                                        .header("X-ClipQS-Device-Id", benchDevId)
                                        .header("X-Expected-SHA256", shaHex)
                                        .build()
                                    upHttp.newCall(req).execute().use { resp ->
                                        assertTrue("Bench PUT HTTP ${resp.code}", resp.isSuccessful)
                                        val obj = JSONObject(resp.body?.string().orEmpty())
                                        assertEquals(size, obj.getLong("bytes"))
                                        assertEquals(shaHex, obj.getString("sha256"))
                                    }
                                    val dtMs = (SystemClock.elapsedRealtimeNanos() - t0) / 1_000_000.0
                                    recordTrialRow("transport_only", "hybrid_https", connState, "android_to_windows", size, label, trial, dtMs, aCpu0)
                                } finally {
                                    if (connState == "cold") {
                                        upHttp.dispatcher.executorService.shutdown()
                                        upHttp.connectionPool.evictAll()
                                    }
                                }

                                val dlHttp = if (connState == "cold") makeBenchHttpClient("cold") else httpClientForConn
                                try {
                                    val dCpu0 = beginTrialMetrics()
                                    val td0 = SystemClock.elapsedRealtimeNanos()
                                    val getReq = Request.Builder()
                                        .url("https://$serverHost:$port/v1/bench/download?bytes=$size")
                                        .get()
                                        .header("X-ClipQS-Device-Id", benchDevId)
                                        .build()
                                    dlHttp.newCall(getReq).execute().use { resp ->
                                        assertTrue("Bench GET HTTP ${resp.code}", resp.isSuccessful)
                                        val md = MessageDigest.getInstance("SHA-256")
                                        val rbuf = ByteArray(131_072)
                                        var rxBytes = 0L
                                        resp.body!!.byteStream().use { inp ->
                                            while (true) {
                                                val r = inp.read(rbuf)
                                                if (r <= 0) break
                                                md.update(rbuf, 0, r)
                                                rxBytes += r
                                            }
                                        }
                                        assertEquals("Hybrid bench GET byte count", size, rxBytes)
                                        assertEquals("Hybrid bench GET SHA-256", shaHex, md.digest().joinToString("") { "%02x".format(it) })
                                    }
                                    val dtDMs = (SystemClock.elapsedRealtimeNanos() - td0) / 1_000_000.0
                                    recordTrialRow("transport_only", "hybrid_https", connState, "windows_to_android", size, label, trial, dtDMs, dCpu0)
                                } finally {
                                    if (connState == "cold") {
                                        dlHttp.dispatcher.executorService.shutdown()
                                        dlHttp.connectionPool.evictAll()
                                    }
                                }
                            }

                            // 2B) Pure WSS Binary Frame Upload & Download (transport_only, IDENTICAL PNG + receiver SHA-256 assert!)
                            run {
                                var coldPair: Quad<WebSocket, java.util.concurrent.BlockingQueue<String>, java.util.concurrent.BlockingQueue<ByteString>, () -> Long>? = null
                                val aCpu0 = beginTrialMetrics()
                                val w0 = SystemClock.elapsedRealtimeNanos()
                                val ws = if (connState == "cold") {
                                    connectBenchWs(coldWsClient).also { coldPair = it }.first
                                } else {
                                    warmWs
                                }
                                val wQ = coldPair?.second ?: warmQ
                                val wBinQ = coldPair?.third ?: warmBinQ
                                wQ.clear()
                                wBinQ.clear()

                                val upBuf = ByteArray(8 + 131_072)
                                upBuf[0] = 'C'.code.toByte(); upBuf[1] = 'Q'.code.toByte(); upBuf[2] = 'W'.code.toByte(); upBuf[3] = 'B'.code.toByte()
                                benchFile.inputStream().use { inp ->
                                    var sentTotal = 0L
                                    while (true) {
                                        val n = inp.read(upBuf, 8, 131_072)
                                        if (n <= 0) break
                                        sentTotal += n
                                        upBuf[4] = if (sentTotal >= size) 1 else 0
                                        while (ws.queueSize() > 2L * 1024L * 1024L) Thread.sleep(5)
                                        assertTrue("WSS frame enqueue failed at $label", ws.send(upBuf.toByteString(0, 8 + n)))
                                    }
                                }
                                while (true) {
                                    val rawMsg = wQ.poll(90, TimeUnit.SECONDS)
                                        ?: error("Timed out waiting bench.ack for $label trial=$trial")
                                    val m = JSONObject(rawMsg)
                                    if (m.optString("type") == "bench.ack") {
                                        assertEquals(size, m.getLong("bytes"))
                                        assertEquals(shaHex, m.getString("sha256"))
                                        break
                                    }
                                }
                                val wDtMs = (SystemClock.elapsedRealtimeNanos() - w0) / 1_000_000.0
                                recordTrialRow("transport_only", "pure_wss_chunk", connState, "android_to_windows", size, label, trial, wDtMs, aCpu0)
                                coldPair?.first?.close(1000, "cold done")

                                var coldDlPair: Quad<WebSocket, java.util.concurrent.BlockingQueue<String>, java.util.concurrent.BlockingQueue<ByteString>, () -> Long>? = null
                                val dCpu0 = beginTrialMetrics()
                                val wd0 = SystemClock.elapsedRealtimeNanos()
                                val wsDl = if (connState == "cold") {
                                    connectBenchWs(coldWsClient).also { coldDlPair = it }.first
                                } else {
                                    warmWs
                                }
                                val dQ = coldDlPair?.second ?: warmQ
                                val dBinQ = coldDlPair?.third ?: warmBinQ
                                dQ.clear()
                                dBinQ.clear()

                                val reqFrame = ByteBuffer.allocate(16).order(java.nio.ByteOrder.LITTLE_ENDIAN)
                                    .put('C'.code.toByte()).put('Q'.code.toByte()).put('W'.code.toByte()).put('B'.code.toByte())
                                    .put(2).put(0).put(0).put(0)
                                    .putLong(size).array()
                                assertTrue(wsDl.send(reqFrame.toByteString()))

                                val rxDigest = MessageDigest.getInstance("SHA-256")
                                var rxBinBytes = 0L
                                var sawAck = false
                                val dlDeadline = SystemClock.elapsedRealtime() + 120_000L
                                while (SystemClock.elapsedRealtime() < dlDeadline) {
                                    val chunk = dBinQ.poll()
                                    if (chunk != null) {
                                        val arr = chunk.toByteArray()
                                        assertTrue("CQWB download header invalid", arr.size >= 8 && arr[0] == 'C'.code.toByte() && arr[1] == 'Q'.code.toByte())
                                        rxDigest.update(arr, 8, arr.size - 8)
                                        rxBinBytes += (arr.size - 8)
                                        continue
                                    }
                                    val txt = dQ.poll(20, TimeUnit.MILLISECONDS)
                                    if (txt != null) {
                                        val m = JSONObject(txt)
                                        if (m.optString("type") == "bench.ack") {
                                            while (true) {
                                                val remChunk = dBinQ.poll() ?: break
                                                val arr = remChunk.toByteArray()
                                                rxDigest.update(arr, 8, arr.size - 8)
                                                rxBinBytes += (arr.size - 8)
                                            }
                                            assertEquals("Pure WSS download byte count mismatch", size, rxBinBytes)
                                            assertEquals("Pure WSS download receiver SHA-256 mismatch", shaHex, rxDigest.digest().joinToString("") { "%02x".format(it) })
                                            assertEquals("Pure WSS server ack SHA-256 mismatch", shaHex, m.optString("sha256"))
                                            sawAck = true
                                            break
                                        }
                                    }
                                }
                                assertTrue("Timed out waiting verified CQWB download ack at $label trial=$trial", sawAck)
                                val wdMs = (SystemClock.elapsedRealtimeNanos() - wd0) / 1_000_000.0
                                recordTrialRow("transport_only", "pure_wss_chunk", connState, "windows_to_android", size, label, trial, wdMs, dCpu0)
                                coldDlPair?.first?.close(1000, "cold dl done")
                            }

                            // 3) Hybrid HTTPS End-to-End Upload & Download (isolated cold connections, production prepareIncomingFile + commitPreparedClipboard)
                            run {
                                val upHttpE = if (connState == "cold") makeBenchHttpClient("cold") else httpClientForConn
                                var coldUpE2e: Quad<WebSocket, java.util.concurrent.BlockingQueue<String>, java.util.concurrent.BlockingQueue<ByteString>, () -> Long>? = null
                                try {
                                    val aCpu0 = beginTrialMetrics()
                                    val t0 = SystemClock.elapsedRealtimeNanos()
                                    val wsE = if (connState == "cold") {
                                        connectBenchWs(coldWsClient).also { coldUpE2e = it }.first
                                    } else {
                                        warmWs
                                    }
                                    val eQ = coldUpE2e?.second ?: warmQ
                                    val eSeq = coldUpE2e?.fourth ?: nextWarmSeq
                                    eQ.clear()

                                    val tid = UUID.randomUUID().toString()
                                    val offer = com.clipquicksend.app.protocol.TransferOffer(
                                        messageId = UUID.randomUUID().toString(),
                                        seq = eSeq(),
                                        transferId = tid,
                                        senderDeviceId = benchDevId,
                                        direction = com.clipquicksend.app.protocol.TransferDirection.ANDROID_TO_WINDOWS,
                                        createdAtMs = System.currentTimeMillis(),
                                        items = listOf(
                                            ClipboardItemMeta("b1", 0, ItemKind.IMAGE, "image/png", size, shaHex, "utf-8", PayloadTransport.HTTPS)
                                        )
                                    )
                                    wsE.send(ProtocolCodec.makeTransferOffer(offer).toString())
                                    var tok = ""
                                    while (true) {
                                        val rawMsg = eQ.poll(90, TimeUnit.SECONDS) ?: error("Timed out accept $label")
                                        val m = JSONObject(rawMsg)
                                        if (m.optString("type") == "transfer.accept") {
                                            tok = m.getString("transferToken")
                                            break
                                        }
                                    }
                                    http.uploadItemStreaming(
                                        upHttpE, serverHost, port, tid, "b1", benchDevId, tok,
                                        "image/png", benchFile, size, {}, { false }
                                    )
                                    while (true) {
                                        val rawMsg = eQ.poll(90, TimeUnit.SECONDS) ?: error("Timed out COMPLETED $label")
                                        val m = JSONObject(rawMsg)
                                        if (m.optString("type") == "transfer.status" && m.optString("state") == "COMPLETED") break
                                    }
                                    val dtMs = (SystemClock.elapsedRealtimeNanos() - t0) / 1_000_000.0
                                    recordTrialRow("end_to_end", "hybrid_https", connState, "android_to_windows", size, label, trial, dtMs, aCpu0)
                                } finally {
                                    coldUpE2e?.first?.close(1000, "cold e2e up done")
                                    if (connState == "cold") {
                                        upHttpE.dispatcher.executorService.shutdown()
                                        upHttpE.connectionPool.evictAll()
                                        coldWsClient.connectionPool.evictAll()
                                    }
                                }

                                // Windows -> Android End-to-End Download using FRESH cold WSS+HTTPS for cold trials + production clipboard apply!
                                val dlHttpE = if (connState == "cold") makeBenchHttpClient("cold") else httpClientForConn
                                val dlWsClient = if (connState == "cold") makeBenchHttpClient("cold") else pairClient
                                var coldDlE2e: Quad<WebSocket, java.util.concurrent.BlockingQueue<String>, java.util.concurrent.BlockingQueue<ByteString>, () -> Long>? = null
                                try {
                                    val dCpu0 = beginTrialMetrics()
                                    val td0 = SystemClock.elapsedRealtimeNanos()
                                    val wsDlE = if (connState == "cold") {
                                        connectBenchWs(dlWsClient).also { coldDlE2e = it }.first
                                    } else {
                                        warmWs
                                    }
                                    val eQDl = coldDlE2e?.second ?: warmQ
                                    val eSeqDl = coldDlE2e?.fourth ?: nextWarmSeq
                                    eQDl.clear()
                                    val sendCmd = harnessCall(JSONObject().put("cmd", "send_current_clipboard"))
                                    assertTrue("send_current_clipboard failed: $sendCmd", sendCmd.getBoolean("ok"))
                                    lateinit var wOffer: JSONObject
                                    while (true) {
                                        val rawMsg = eQDl.poll(90, TimeUnit.SECONDS) ?: error("Timed out offer W2A $label")
                                        val m = JSONObject(rawMsg)
                                        if (m.optString("type") == "transfer.offer") {
                                            wOffer = m
                                            break
                                        }
                                    }
                                    val wTid = wOffer.getString("transferId")
                                    val wTok = wOffer.getString("transferToken")
                                    val wExp = wOffer.getLong("expiresAtMs")
                                    val wItem = wOffer.getJSONArray("items").getJSONObject(0)
                                    wsDlE.send(
                                        ProtocolCodec.makeTransferAccept(
                                            UUID.randomUUID().toString(), eSeqDl(), wTid, "ack", wExp
                                        ).toString()
                                    )
                                    val dlOutFile = File(tmpDir, "e2e_dl_${label}_$trial.png")
                                    val wSize = wItem.getLong("sizeBytes")
                                    val wSha = wItem.getString("sha256")
                                    val wMime = wItem.optString("mimeType", "image/png")
                                    http.downloadItemStreaming(
                                        dlHttpE, serverHost, port, wTid, wItem.getString("itemId"),
                                        benchDevId, wTok, dlOutFile, wSize, wSha, {}, { false }
                                    )
                                    val itemMeta = ClipboardItemMeta(
                                        wItem.getString("itemId"),
                                        0,
                                        ItemKind.IMAGE,
                                        wMime,
                                        wSize,
                                        wSha,
                                        wItem.optString("encoding", "utf-8"),
                                        PayloadTransport.HTTPS
                                    )
                                    val prepared = prodRepo.prepareIncomingFile(dlOutFile, itemMeta)
                                    val expectedUri = (prepared as com.clipquicksend.app.clipboard.PreparedIncomingClip.ImageUri).contentUri
                                    var appliedOk = false
                                    scenario.onActivity { act ->
                                        prodRepo.commitPreparedClipboard(prepared, act.hasWindowFocus())
                                        appliedOk = (cm.primaryClip?.getItemAt(0)?.uri == expectedUri)
                                    }
                                    assertTrue("Production clipboard commit did not set expected URI on $label trial=$trial", appliedOk)
                                    dlOutFile.delete()
                                    wsDlE.send(
                                        ProtocolCodec.makeTransferStatus(
                                            UUID.randomUUID().toString(), eSeqDl(), wTid,
                                            TransferState.COMPLETED, appliedItemId = wItem.getString("itemId")
                                        ).toString()
                                    )
                                    waitUntil(10_000) {
                                        val st = harnessCall(JSONObject().put("cmd", "status"))
                                        st.optString("lastTransferId") == wTid && st.optString("lastState") == "COMPLETED"
                                    }
                                    val dtDMs = (SystemClock.elapsedRealtimeNanos() - td0) / 1_000_000.0
                                    recordTrialRow("end_to_end", "hybrid_https", connState, "windows_to_android", size, label, trial, dtDMs, dCpu0)
                                } finally {
                                    coldDlE2e?.first?.close(1000, "cold e2e dl done")
                                    if (connState == "cold") {
                                        dlHttpE.dispatcher.executorService.shutdown()
                                        dlHttpE.connectionPool.evictAll()
                                        dlWsClient.dispatcher.executorService.shutdown()
                                        dlWsClient.connectionPool.evictAll()
                                    }
                                }
                            }
                        }
                    } finally {
                        warmTcpSock?.let { runCatching { it.close() } }
                    }
                    if (connState == "cold") {
                        coldWsClient.dispatcher.executorService.shutdown()
                        coldWsClient.connectionPool.evictAll()
                        warmConn = connectBenchWs(pairClient)
                    }
                }
                benchFile.delete()
            }

            // 4) R3-A10 Control-Channel Warm Wi-Fi LAN WSS Ping Latency Baseline (n=10)
            for (pingTrial in 1..10) {
                warmConn.second.clear()
                val pCpu0 = beginTrialMetrics()
                val t0 = SystemClock.elapsedRealtimeNanos()
                val ts = System.currentTimeMillis()
                assertTrue(
                    "Warm WSS ping send failed",
                    warmConn.first.send(
                        ProtocolCodec.makePing(UUID.randomUUID().toString(), warmConn.fourth(), ts).toString()
                    )
                )
                var gotPong = false
                while (true) {
                    val rawMsg = warmConn.second.poll(10, TimeUnit.SECONDS)
                        ?: error("Timed out waiting pong trial=$pingTrial")
                    val m = JSONObject(rawMsg)
                    if (m.optString("type") == "pong") {
                        assertEquals(ts, m.optLong("timestampMs"))
                        gotPong = true
                        break
                    }
                }
                assertTrue(gotPong)
                val dtMs = (SystemClock.elapsedRealtimeNanos() - t0) / 1_000_000.0
                recordTrialRow("control_ping", "wss_ping", "warm", "roundtrip", 64L, "ping64", pingTrial, dtMs, pCpu0)
            }
        } finally {
            androidSampler.shutdown()
            runCatching { warmConn.first.close(1000, "bench done") }
            tmpDir.deleteRecursively()
        }
        val csvFile = File(ctx.getExternalFilesDir(null) ?: ctx.filesDir, "clipqs_lan_bench.csv")
        csvFile.writeText(csvOut.toString())
        println("LAN_BENCH_CSV_PATH=${csvFile.absolutePath}")
        println(csvOut.toString())
    }

    private data class Quad<A, B, C, D>(val first: A, val second: B, val third: C, val fourth: D)
}
