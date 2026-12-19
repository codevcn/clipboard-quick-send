package com.clipquicksend.app

import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.content.Context
import android.graphics.Bitmap
import android.os.SystemClock
import android.util.Log
import androidx.lifecycle.Lifecycle
import kotlinx.coroutines.launch
import androidx.test.core.app.ActivityScenario
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import com.clipquicksend.app.network.WsEventListener
import com.clipquicksend.app.network.WsTransport
import com.clipquicksend.app.protocol.PairedServerProfile
import com.clipquicksend.app.protocol.ProtocolCodec
import com.clipquicksend.app.protocol.ProtocolConstants
import com.clipquicksend.app.protocol.TransferAccept
import com.clipquicksend.app.protocol.TransferDirection
import com.clipquicksend.app.protocol.TransferOffer
import com.clipquicksend.app.protocol.TransferState
import com.clipquicksend.app.protocol.TransferStatusMessage
import com.clipquicksend.app.security.AndroidAppSettings
import com.clipquicksend.app.security.PinSpec
import com.clipquicksend.app.security.TlsPinning
import com.clipquicksend.app.transfer.ConnectionStatus
import com.clipquicksend.app.ui.MainActivity
import okhttp3.mockwebserver.Dispatcher
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import okhttp3.mockwebserver.RecordedRequest
import okhttp3.tls.HandshakeCertificates
import okhttp3.tls.HeldCertificate
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.security.MessageDigest
import java.util.UUID
import java.util.concurrent.CompletableFuture
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference

@RunWith(AndroidJUnit4::class)
class LifecycleAndSnapshotRegressionTest {

    private class FakeWsTransport(
        private val onOfferSent: ((TransferOffer, FakeWsTransport) -> Unit)? = null,
        private val onAsyncText: ((String, String, String, CompletableFuture<Boolean>) -> Unit)? = null,
        private val blockCloseMs: Long = 0L
    ) : WsTransport {
        val sentOffers = CopyOnWriteArrayList<TransferOffer>()
        val sentCancels = CopyOnWriteArrayList<Pair<String, String>>()
        val sentStatuses = CopyOnWriteArrayList<TransferStatusMessage>()
        val closedFlag = AtomicBoolean(false)
        @Volatile var authed = true
        @Volatile var listener: WsEventListener? = null

        override fun connect() {}
        override fun isAuthenticated(): Boolean = authed && !closedFlag.get()
        override fun sendOffer(offer: TransferOffer): Boolean {
            if (closedFlag.get()) return false
            sentOffers.add(offer)
            onOfferSent?.invoke(offer, this)
            return true
        }
        override fun sendAccept(transferId: String, transferToken: String, expiresAtMs: Long) = !closedFlag.get()
        override fun sendTextPayload(transferId: String, itemId: String, text: String) = !closedFlag.get()
        override fun sendTextPayloadAsync(transferId: String, itemId: String, text: String): CompletableFuture<Boolean> {
            val f = CompletableFuture<Boolean>()
            if (closedFlag.get()) {
                f.complete(false)
                return f
            }
            if (onAsyncText != null) {
                onAsyncText.invoke(transferId, itemId, text, f)
            } else {
                f.complete(true)
            }
            return f
        }
        override fun sendStatus(transferId: String, state: TransferState, errorCode: String?, errorMessage: String?, appliedItemId: String?): Boolean {
            if (closedFlag.get()) return false
            sentStatuses.add(TransferStatusMessage(transferId, state, errorCode, errorMessage, appliedItemId))
            return true
        }
        override fun sendCancel(transferId: String, reason: String): Boolean {
            sentCancels.add(transferId to reason)
            return !closedFlag.get()
        }
        override fun close() {
            closedFlag.set(true)
            authed = false
            if (blockCloseMs > 0L) Thread.sleep(blockCloseMs)
        }
    }

    private fun makeSolidPng(width: Int, height: Int, rgbColor: Int): ByteArray {
        val bmp = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
        bmp.eraseColor(rgbColor)
        val baos = ByteArrayOutputStream()
        bmp.compress(Bitmap.CompressFormat.PNG, 100, baos)
        bmp.recycle()
        return baos.toByteArray()
    }

    private fun padPngBeforeIend(png: ByteArray, extraTextLen: Int): ByteArray {
        if (extraTextLen <= 0) return png
        val iendOffset = png.size - 12
        val dataLen = extraTextLen
        val data = ByteArray(dataLen) { idx -> if (idx == 0) 'k'.code.toByte() else if (idx == 1) 0 else 'P'.code.toByte() }
        val chunkType = "tEXt".toByteArray(Charsets.US_ASCII)
        val crc = java.util.zip.CRC32().apply {
            update(chunkType)
            update(data)
        }.value.toInt()
        val out = ByteArrayOutputStream(png.size + 12 + dataLen)
        out.write(png, 0, iendOffset)
        out.write(ByteBuffer.allocate(4).putInt(dataLen).array())
        out.write(chunkType)
        out.write(data)
        out.write(ByteBuffer.allocate(4).putInt(crc).array())
        out.write(png, iendOffset, 12)
        return out.toByteArray()
    }

    private fun makeEqualSizePngPair(): Pair<ByteArray, ByteArray> {
        var a = makeSolidPng(24, 24, android.graphics.Color.rgb(0x20, 0x40, 0x80))
        var b = makeSolidPng(24, 24, android.graphics.Color.rgb(0x80, 0x40, 0x20))
        if (a.size < b.size) {
            val diff = b.size - a.size
            if (diff >= 14) {
                a = padPngBeforeIend(a, diff - 12)
            } else {
                a = padPngBeforeIend(a, 14)
                b = padPngBeforeIend(b, 14 - diff)
            }
        } else if (b.size < a.size) {
            val diff = a.size - b.size
            if (diff >= 14) {
                b = padPngBeforeIend(b, diff - 12)
            } else {
                b = padPngBeforeIend(b, 14)
                a = padPngBeforeIend(a, 14 - diff)
            }
        }
        return a to b
    }

    private fun sha256(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    private fun makeTestEnv(server: MockWebServer): Triple<HeldCertificate, PairedServerProfile, okhttp3.OkHttpClient> {
        val held = HeldCertificate.Builder().addSubjectAlternativeName("clipqs-reg.local").build()
        val certs = HandshakeCertificates.Builder().heldCertificate(held).build()
        server.useHttps(certs.sslSocketFactory(), false)
        val certSha = TlsPinning.certSha256Hex(held.certificate)
        val spkiSha = TlsPinning.spkiSha256Base64(held.certificate)
        val http = TlsPinning.createPinnedClient(PinSpec("clipqs-reg.local", listOf("127.0.0.1"), certSha, spkiSha))
        val profile = PairedServerProfile(
            serverId = "srv-reg",
            serverName = "RegressionPC",
            serverHost = "clipqs-reg.local",
            endpoints = listOf("127.0.0.1"),
            port = server.port,
            certSha256 = certSha,
            spkiSha256 = spkiSha,
            clientDeviceId = "dev-reg",
            clientDeviceName = "SM-A505F",
            deviceSecretBase64Url = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
            pairedAtMs = System.currentTimeMillis()
        )
        return Triple(held, profile, http)
    }

    private fun waitUntil(timeoutMs: Long, msg: () -> String = { "" }, pred: () -> Boolean) {
        val deadline = SystemClock.elapsedRealtime() + timeoutMs
        while (SystemClock.elapsedRealtime() < deadline) {
            if (pred()) return
            Thread.sleep(15)
        }
        assertTrue("Timeout (${msg()})", pred())
    }

    @Test
    fun testR3A01AndA02ConnectionGenerationOwnershipAndBoundedStatusFlood() {
        val uploadDoneLatch = CountDownLatch(1)
        val uploadedBodyRef = AtomicReference<ByteArray>(ByteArray(0))
        val delayPutAck = AtomicBoolean(false)

        val server = MockWebServer()
        val (_, profile, http) = makeTestEnv(server)
        server.dispatcher = object : Dispatcher() {
            override fun dispatch(request: RecordedRequest): MockResponse {
                if (request.method == "PUT") {
                    uploadedBodyRef.set(request.body.readByteArray())
                    if (delayPutAck.get()) {
                        Thread.sleep(450)
                    }
                    uploadDoneLatch.countDown()
                    return MockResponse().setResponseCode(200).setBody("{}")
                }
                return MockResponse().setResponseCode(404)
            }
        }

        val scenario = ActivityScenario.launch(MainActivity::class.java)
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity { ctrl = it.getControllerForTesting() }
            waitUntil(5_000) { ctrl.hasWindowFocus }
            ctrl.unpairServer()

            // R3-A01: Connection A replaced by B; delayed A disconnect/error/status/offer must NOT affect B!
            val transportA = FakeWsTransport()
            val listenerA = ctrl.installTransportForTesting(profile, server.port, http, transportA)
            val bOfferAcceptedLatch = CountDownLatch(1)
            val transportB = FakeWsTransport(onOfferSent = { offer, self ->
                self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-B", System.currentTimeMillis() + 60_000))
                bOfferAcceptedLatch.countDown()
            })
            val listenerB = ctrl.installTransportForTesting(profile, server.port, http, transportB)
            transportB.listener = listenerB

            delayPutAck.set(true)
            val bigTextB = "R3-A01-A02-B-" + "X".repeat(38_000)
            scenario.onActivity { ctrl.sendFromUi(bigTextB) }
            assertTrue("B sent offer & accepted", bOfferAcceptedLatch.await(3, TimeUnit.SECONDS))

            // Give HTTPS PUT worker a brief moment to flush bytes and block awaiting slow HTTP 200 ACK
            Thread.sleep(150)

            val bTid = transportB.sentOffers.first().transferId
            // Stale connection A fires delayed disconnect + error + failed status on B's tid + fake offer
            listenerA.onStatusReceived(TransferStatusMessage(bTid, TransferState.FAILED, "ERR_INTERNAL", "stale A fail"))
            listenerA.onProtocolError("ERR_UNAUTHORIZED", "stale A unauth")
            listenerA.onDisconnected("stale A tcp reset")

            assertEquals(ConnectionStatus.CONNECTED, ctrl.uiState.value.connectionStatus)
            assertTrue("B's active transfer must survive stale A events", ctrl.uiState.value.isTransferActive)

            // R3-A02: Status flood (600 statuses) while HTTPS 200 ACK is still delayed
            for (i in 1..300) {
                listenerB.onStatusReceived(TransferStatusMessage(bTid, TransferState.RECEIVED))
            }
            for (i in 1..150) {
                listenerB.onStatusReceived(TransferStatusMessage(bTid, TransferState.APPLYING))
            }
            listenerB.onStatusReceived(TransferStatusMessage(bTid, TransferState.COMPLETED, appliedItemId = "item-0"))
            // Attempt retrograde status after COMPLETED while deferred -> must be ignored!
            for (i in 1..150) {
                listenerB.onStatusReceived(TransferStatusMessage(bTid, TransferState.RECEIVED))
            }
            assertTrue("Deferred status structure must stay bounded <= 4 states", ctrl.activeDeferredStatusCountForTesting() <= 4)
            assertTrue("Transfer must NOT complete before HTTP PUT 200 ACK returns", ctrl.uiState.value.isTransferActive)

            assertTrue("HTTP PUT completed cleanly", uploadDoneLatch.await(5, TimeUnit.SECONDS))
            waitUntil(5_000, { "active=${ctrl.uiState.value.isTransferActive} st=${ctrl.uiState.value.transferState} lastTid=${ctrl.uiState.value.lastTransferId} bTid=$bTid deferred=${ctrl.activeDeferredStatusCountForTesting()}" }) {
                !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.lastTransferId == bTid
            }
            assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
            assertEquals(bigTextB, String(uploadedBodyRef.get(), Charsets.UTF_8))

            // R3-A02 part 2: Unsolicited COMPLETED from OFFERED (before allBytesSent) rejects immediately!
            val offeredOnlyLatch = CountDownLatch(1)
            val transportC = FakeWsTransport(onOfferSent = { _, _ -> offeredOnlyLatch.countDown() })
            val listenerC = ctrl.installTransportForTesting(profile, server.port, http, transportC)
            transportC.listener = listenerC
            scenario.onActivity { ctrl.sendFromUi("UnsolicitedTest") }
            assertTrue(offeredOnlyLatch.await(3, TimeUnit.SECONDS))
            val cTid = transportC.sentOffers.first().transferId
            listenerC.onStatusReceived(TransferStatusMessage(cTid, TransferState.COMPLETED, appliedItemId = "item-0"))
            waitUntil(3_000) { !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.lastTransferId == cTid }
            assertEquals(TransferState.FAILED, ctrl.uiState.value.transferState)
        } finally {
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }

    @Test
    fun testR3A03NonBlockingCancelAndForegroundStopOnUiThread() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val server = MockWebServer()
        val (_, profile, http) = makeTestEnv(server)
        // Never reply to PUT so cancel/stop hits live in-flight HTTPS call + slow close transport!
        server.dispatcher = object : Dispatcher() {
            override fun dispatch(request: RecordedRequest): MockResponse {
                Thread.sleep(4000)
                return MockResponse().setResponseCode(200)
            }
        }
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity { ctrl = it.getControllerForTesting() }
            waitUntil(5_000) { ctrl.hasWindowFocus }

            val fastTransport = FakeWsTransport(onOfferSent = { offer, self ->
                self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-fast", System.currentTimeMillis() + 60_000))
            })
            val listener = ctrl.installTransportForTesting(profile, server.port, http, fastTransport)
            fastTransport.listener = listener

            scenario.onActivity {
                ctrl.sendFromUi("Z".repeat(40_000))
            }
            waitUntil(2_000) { fastTransport.sentOffers.isNotEmpty() }

            var uiBlockMs = 0.0
            scenario.onActivity {
                val t0 = System.nanoTime()
                ctrl.cancelActiveTransfer("Slow peer test cancel")
                ctrl.onForegroundStop()
                uiBlockMs = (System.nanoTime() - t0) / 1_000_000.0
            }
            assertTrue("Cancel + foreground stop on Main thread must remain non-blocking ($uiBlockMs ms)", uiBlockMs < 100.0)
            assertFalse(ctrl.uiState.value.isTransferActive)
            assertTrue("Cancel message enqueued cleanly", fastTransport.sentCancels.isNotEmpty())
        } finally {
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }

    @Test
    fun testR3A04ProductionSendFromUiSnapshotAndMutableProviderSemantics() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val uploadedMap = ConcurrentHashMap<String, ByteArray>()
        val server = MockWebServer()
        val (_, profile, http) = makeTestEnv(server)
        server.dispatcher = object : Dispatcher() {
            override fun dispatch(request: RecordedRequest): MockResponse {
                if (request.method == "PUT") {
                    uploadedMap[request.path!!] = request.body.readByteArray()
                    return MockResponse().setResponseCode(200).setBody("{}")
                }
                return MockResponse().setResponseCode(404)
            }
        }

        val testDir = File(ctx.cacheDir, "r3_a04_tmp").apply { mkdirs() }
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity { ctrl = it.getControllerForTesting() }
            waitUntil(5_000) { ctrl.hasWindowFocus }

            val transport = FakeWsTransport(onOfferSent = { offer, self ->
                self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-snap", System.currentTimeMillis() + 60_000))
                if (offer.items.firstOrNull()?.payloadTransport?.wireValue == "wss_inline") {
                    self.listener?.onStatusReceived(TransferStatusMessage(offer.transferId, TransferState.COMPLETED, appliedItemId = "item-0"))
                }
            })
            val listener = ctrl.installTransportForTesting(profile, server.port, http, transport)
            transport.listener = listener

            // Case A: OS clipboard text overwritten immediately AFTER sendFromUi(null) on UI thread!
            val prevTidA = ctrl.uiState.value.lastTransferId
            var tidA = ""
            scenario.onActivity {
                cm.setPrimaryClip(ClipData.newPlainText("OrigText", "SNAP_CASE_A_ORIGINAL"))
                ctrl.sendFromUi(null)
                // Immediately overwrite system clipboard right after UI Send callback returns
                cm.setPrimaryClip(ClipData.newPlainText("MutText", "SNAP_CASE_A_MUTATED"))
            }
            waitUntil(4_000) {
                transport.sentOffers.any { it.items.firstOrNull()?.sha256 == ProtocolCodec.sha256Hex("SNAP_CASE_A_ORIGINAL".toByteArray()) } &&
                    ctrl.uiState.value.lastTransferId != prevTidA && !ctrl.uiState.value.isTransferActive
            }
            assertEquals(1, transport.sentOffers.size)

            // Case B: Under off-main bounded staging contract (R4-A03), ContentResolver IPC runs off UI thread;
            // once staging completes before transfer.offer (including slow HTTPS upload), replacing/unlinking
            // the backing provider file preserves exact PNG1 bytes & SHA-256 across the entire upload.
            val png1 = makeSolidPng(32, 32, android.graphics.Color.RED)
            val png2 = makeSolidPng(32, 32, android.graphics.Color.BLUE)
            val sha1 = sha256(png1)
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "writeBytes",
                null,
                android.os.Bundle().apply {
                    putByteArray("bytes", png1)
                    putBoolean("deny", false)
                    putBoolean("truncate", false)
                }
            )

            val offerSentMutateDone = AtomicBoolean(false)
            val transportImg = FakeWsTransport(onOfferSent = { offer, self ->
                // Unlink & replace with PNG2 right when offer goes out (after private immutable staging froze PNG1!)
                if (offerSentMutateDone.compareAndSet(false, true)) {
                    ctx.contentResolver.call(
                        TestMutableImageProvider.CONTENT_URI,
                        "writeBytes",
                        null,
                        android.os.Bundle().apply {
                            putByteArray("bytes", png2)
                            putBoolean("deny", false)
                            putBoolean("truncate", false)
                        }
                    )
                }
                self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-img", System.currentTimeMillis() + 60_000))
                Thread {
                    waitUntil(3_000) { uploadedMap.keys.any { it.contains(offer.transferId) } }
                    self.listener?.onStatusReceived(TransferStatusMessage(offer.transferId, TransferState.COMPLETED, appliedItemId = "item-0"))
                }.start()
            })
            val listenerImg = ctrl.installTransportForTesting(profile, server.port, http, transportImg)
            transportImg.listener = listenerImg

            val prevTidB = ctrl.uiState.value.lastTransferId
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("MutImg", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(5_000) {
                ctrl.uiState.value.lastTransferId != prevTidB && !ctrl.uiState.value.isTransferActive
            }
            assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
            val tidB = transportImg.sentOffers.first().transferId
            val uploadedBytes = uploadedMap.entries.first { it.key.contains(tidB) }.value
            assertEquals("Pre-offer staged immutable file must preserve PNG1 across path unlink/replace", sha1, sha256(uploadedBytes))

            // Case C: Revoked URI grant (SecurityException off-main) rejects cleanly without sending offer!
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "setFlags",
                null,
                android.os.Bundle().apply { putBoolean("deny", true) }
            )
            ctrl.lastErrorMessageForTesting = null
            val prevTidC = ctrl.uiState.value.lastTransferId
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("Revoked", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(4_000) {
                !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.lastTransferId != prevTidC
            }
            assertEquals(TransferState.FAILED, ctrl.uiState.value.transferState)
            val errMsg = ctrl.lastErrorMessageForTesting ?: ctrl.uiState.value.toastOrError
            assertTrue("Toast/error emitted cleanly on revoked URI (err=$errMsg)", !errMsg.isNullOrBlank())
            assertEquals(1, transportImg.sentOffers.size)

            // Case D: Source mutation during off-main stream read (size diverges from AssetFileDescriptor.length) -> fails cleanly!
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "setFlags",
                null,
                android.os.Bundle().apply {
                    putBoolean("deny", false)
                    putBoolean("truncate", true)
                }
            )
            val prevTidD = ctrl.uiState.value.lastTransferId
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("MutMidRead", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(5_000) {
                !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.lastTransferId != prevTidD
            }
            assertEquals(TransferState.FAILED, ctrl.uiState.value.transferState)
            assertEquals(1, transportImg.sentOffers.size) // Offer was NEVER sent for mutated/truncated source!
        } finally {
            runCatching { ctx.contentResolver.call(TestMutableImageProvider.CONTENT_URI, "cleanup", null, null) }
            testDir.deleteRecursively()
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }

    @Test
    fun testR4A01RoleAwareIncomingCompletedRejectedBeforeClipboardCommit() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val server = MockWebServer()
        val (_, profile, http) = makeTestEnv(server)
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        var ctrlRef: com.clipquicksend.app.transfer.TransferController? = null
        var prevSettings: AndroidAppSettings? = null
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity { ctrl = it.getControllerForTesting() }
            ctrlRef = ctrl
            waitUntil(5_000) { ctrl.hasWindowFocus }
            prevSettings = ctrl.getSettings()
            ctrl.saveSettings(AndroidAppSettings(confirmBeforeApplyingClipboard = true))
            scenario.onActivity { cm.setPrimaryClip(ClipData.newPlainText("Sentinel", "SENTINEL_KEEP_ME")) }

            val transport = FakeWsTransport()
            val listener = ctrl.installTransportForTesting(profile, server.port, http, transport)
            transport.listener = listener

            val tid = UUID.randomUUID().toString()
            val payloadText = "R4A01_UNAUTHORIZED_PEER_COMPLETE"
            val utf8 = payloadText.toByteArray(Charsets.UTF_8)
            val sha = sha256(utf8)
            listener.onOfferReceived(
                TransferOffer(
                    messageId = UUID.randomUUID().toString(),
                    seq = 1L,
                    transferId = tid,
                    senderDeviceId = "win-pc",
                    direction = TransferDirection.WINDOWS_TO_ANDROID,
                    createdAtMs = System.currentTimeMillis(),
                    items = listOf(
                        com.clipquicksend.app.protocol.ClipboardItemMeta(
                            itemId = "item-0",
                            order = 0,
                            kind = com.clipquicksend.app.protocol.ItemKind.TEXT,
                            mimeType = "text/plain",
                            sizeBytes = utf8.size.toLong(),
                            sha256 = sha,
                            payloadTransport = com.clipquicksend.app.protocol.PayloadTransport.WSS_INLINE
                        )
                    )
                )
            )
            listener.onTextReceived(
                com.clipquicksend.app.protocol.TransferTextPayload(
                    transferId = tid,
                    itemId = "item-0",
                    text = payloadText
                )
            )
            waitUntil(3_000) { ctrl.uiState.value.transferState == TransferState.AWAITING_SELECTION }
            assertNull(
                "Clipboard must NOT contain incoming text while AWAITING_SELECTION",
                cm.primaryClip?.getItemAt(0)?.text?.toString()?.takeIf { it == payloadText }
            )

            // Malicious/buggy Windows sender tries to finalize incoming transfer with COMPLETED
            listener.onStatusReceived(TransferStatusMessage(tid, TransferState.COMPLETED, appliedItemId = "item-0"))
            waitUntil(3_000) {
                ctrl.uiState.value.lastTransferId == tid &&
                    ctrl.uiState.value.transferState == TransferState.FAILED &&
                    ctrl.uiState.value.pendingConfirmation == null
            }
            var clipTextAfter = ""
            scenario.onActivity { clipTextAfter = cm.primaryClip?.getItemAt(0)?.text?.toString().orEmpty() }
            assertEquals("SENTINEL_KEEP_ME", clipTextAfter)
            assertTrue("Must emit FAILED protocol error status to sender", transport.sentStatuses.any { it.transferId == tid && it.state == TransferState.FAILED })
            assertEquals(0, ctrl.activeWorkerCountForTesting())
            val incDir = File(ctx.cacheDir, "incoming_staging/$tid")
            assertFalse("Incoming temp dir cleaned up after protocol rejection", incDir.exists())
        } finally {
            prevSettings?.let { saved -> runCatching { ctrlRef?.saveSettings(saved) } }
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }

    @Test
    fun testR4A02AsyncWriterDeliverySyncedBeforePrematureCompletedGuard() {
        val server = MockWebServer()
        val (_, profile, http) = makeTestEnv(server)
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        var ctrlRef: com.clipquicksend.app.transfer.TransferController? = null
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity { ctrl = it.getControllerForTesting() }
            ctrlRef = ctrl
            waitUntil(5_000) { ctrl.hasWindowFocus }

            // Case 1: Inline text frame is enqueued ONLY (writeFuture still stalled!), peer sends COMPLETED -> REJECTED as FAILED!
            val writeStartedLatch = CountDownLatch(1)
            val heldFutureRef = AtomicReference<CompletableFuture<Boolean>?>(null)
            val transport1 = FakeWsTransport(
                onOfferSent = { offer, self ->
                    self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-1", System.currentTimeMillis() + 60_000))
                },
                onAsyncText = { _, _, _, f ->
                    heldFutureRef.set(f)
                    writeStartedLatch.countDown()
                }
            )
            val listener1 = ctrl.installTransportForTesting(profile, server.port, http, transport1)
            transport1.listener = listener1

            scenario.onActivity { ctrl.sendFromUi("R4A02_STALLED_WRITER") }
            assertTrue("Inline text async write invoked", writeStartedLatch.await(3, TimeUnit.SECONDS))
            val tid1 = transport1.sentOffers.first().transferId
            // Peer sends COMPLETED while physical writeFuture has NOT yet flushed!
            listener1.onStatusReceived(TransferStatusMessage(tid1, TransferState.COMPLETED, appliedItemId = "item-0"))
            waitUntil(3_000) {
                ctrl.uiState.value.lastTransferId == tid1 && !ctrl.uiState.value.isTransferActive
            }
            assertEquals("Premature COMPLETED before physical write flush must FAIL", TransferState.FAILED, ctrl.uiState.value.transferState)

            // Case 2: Subsequent flush FAILS (complete(false)) with continuation held -> peer COMPLETED MUST still FAIL!
            val writeStarted2 = CountDownLatch(1)
            val futRef2 = AtomicReference<CompletableFuture<Boolean>?>(null)
            val resumeCallback2 = AtomicReference<(() -> Unit)?>(null)
            val resumeCaptured2 = CountDownLatch(1)
            ctrl.deferFutureResumeHookForTesting = { fn ->
                resumeCallback2.set(fn)
                resumeCaptured2.countDown()
            }
            val transport2 = FakeWsTransport(
                onOfferSent = { offer, self ->
                    self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-2", System.currentTimeMillis() + 60_000))
                },
                onAsyncText = { _, _, _, f ->
                    futRef2.set(f)
                    writeStarted2.countDown()
                }
            )
            val listener2 = ctrl.installTransportForTesting(profile, server.port, http, transport2)
            transport2.listener = listener2
            waitUntil(2_000) { ctrl.activeWorkerCountForTesting() == 0 && !ctrl.retiringTransferActiveForTesting() }

            scenario.onActivity { ctrl.sendFromUi("R5A01_FLUSH_FAILED_HELD_CONT") }
            assertTrue(writeStarted2.await(3, TimeUnit.SECONDS))
            val tid2 = transport2.sentOffers.first().transferId
            futRef2.get()!!.complete(false)
            assertTrue("Continuation resume hook captured on failed flush", resumeCaptured2.await(3, TimeUnit.SECONDS))
            listener2.onStatusReceived(TransferStatusMessage(tid2, TransferState.COMPLETED, appliedItemId = "item-0"))
            resumeCallback2.get()!!.invoke()
            waitUntil(3_000) {
                ctrl.uiState.value.lastTransferId == tid2 && !ctrl.uiState.value.isTransferActive
            }
            assertEquals("Failed flush must reject peer COMPLETED", TransferState.FAILED, ctrl.uiState.value.transferState)

            // Case 3 (R5-A01 deterministic): lock continuation BEFORE resume, complete writeFuture(true),
            // inject valid peer COMPLETED BEFORE releasing continuation -> MUST succeed as COMPLETED without Thread.sleep!
            val writeStarted3 = CountDownLatch(1)
            val futRef3 = AtomicReference<CompletableFuture<Boolean>?>(null)
            val resumeCallback3 = AtomicReference<(() -> Unit)?>(null)
            val resumeCaptured3 = CountDownLatch(1)
            ctrl.deferFutureResumeHookForTesting = { fn ->
                resumeCallback3.set(fn)
                resumeCaptured3.countDown()
            }
            val transport3 = FakeWsTransport(
                onOfferSent = { offer, self ->
                    self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-3", System.currentTimeMillis() + 60_000))
                },
                onAsyncText = { _, _, _, f ->
                    futRef3.set(f)
                    writeStarted3.countDown()
                }
            )
            val listener3 = ctrl.installTransportForTesting(profile, server.port, http, transport3)
            transport3.listener = listener3
            waitUntil(2_000) { ctrl.activeWorkerCountForTesting() == 0 && !ctrl.retiringTransferActiveForTesting() }

            scenario.onActivity { ctrl.sendFromUi("R5A01_FLUSH_SYNCED_BEFORE_CONT") }
            assertTrue(writeStarted3.await(3, TimeUnit.SECONDS))
            val tid3 = transport3.sentOffers.first().transferId
            futRef3.get()!!.complete(true)
            assertTrue("Continuation resume hook captured BEFORE coroutine resumed", resumeCaptured3.await(3, TimeUnit.SECONDS))
            // Peer COMPLETED arrives BEFORE coroutine continuation runs!
            listener3.onStatusReceived(TransferStatusMessage(tid3, TransferState.COMPLETED, appliedItemId = "item-0"))
            assertEquals("Valid COMPLETED arriving after flush before resume must defer, not abort as FAILED", TransferState.TRANSFERRING, ctrl.uiState.value.transferState)
            assertEquals("Deferred COMPLETED must be buffered until coroutine finishes delivery loop", 1, ctrl.activeDeferredStatusCountForTesting())

            // Now release the locked coroutine continuation -> completes cleanly!
            ctrl.deferFutureResumeHookForTesting = null
            resumeCallback3.get()!!.invoke()
            waitUntil(3_000) {
                ctrl.uiState.value.lastTransferId == tid3 && !ctrl.uiState.value.isTransferActive
            }
            assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
            assertEquals(0, ctrl.activeWorkerCountForTesting())
            assertEquals(0, ctrl.openResourceCountForTesting())
        } finally {
            ctrlRef?.deferFutureResumeHookForTesting = null
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }

    @Test
    fun testR5A02ConfirmationHandoffDuringAwaitingSelectionRetirement() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val commitCount = AtomicInteger(0)
        val clipListener = ClipboardManager.OnPrimaryClipChangedListener {
            commitCount.incrementAndGet()
        }
        val imageBytes = makeSolidPng(20, 20, android.graphics.Color.CYAN)
        val imageSha = sha256(imageBytes)
        val server = MockWebServer()
        server.dispatcher = object : Dispatcher() {
            override fun dispatch(request: RecordedRequest): MockResponse {
                if (request.method == "GET" && request.path?.contains("/items/item-0") == true) {
                    return MockResponse().setResponseCode(200).setBody(okio.Buffer().write(imageBytes))
                }
                return MockResponse().setResponseCode(404)
            }
        }
        val (_, profile, http) = makeTestEnv(server)
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        var ctrlRef: com.clipquicksend.app.transfer.TransferController? = null
        var prevSettings: AndroidAppSettings? = null
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity {
                ctrl = it.getControllerForTesting()
                cm.addPrimaryClipChangedListener(clipListener)
            }
            ctrlRef = ctrl
            waitUntil(5_000) { ctrl.hasWindowFocus }
            prevSettings = ctrl.getSettings()
            ctrl.saveSettings(AndroidAppSettings(confirmBeforeApplyingClipboard = true))

            // 1) Text incoming: hold receive worker right after publishing AWAITING_SELECTION, Apply immediately, THEN release receive worker
            run {
                scenario.onActivity { cm.setPrimaryClip(ClipData.newPlainText("Sentinel", "SENTINEL_R5A02_TEXT")) }
                scenario.onActivity { commitCount.set(0) }
                val awaitingLatch = CountDownLatch(1)
                val releaseOldWorker = CountDownLatch(1)
                val oldWorkerExited = CountDownLatch(1)
                ctrl.onAfterAwaitingSelectionPublishedForTesting = { _ ->
                    awaitingLatch.countDown()
                    releaseOldWorker.await(5, TimeUnit.SECONDS)
                    oldWorkerExited.countDown()
                }
                val transport = FakeWsTransport()
                val listener = ctrl.installTransportForTesting(profile, server.port, http, transport)
                transport.listener = listener

                val tidText = UUID.randomUUID().toString()
                val payloadText = "R5A02_ATOMIC_TEXT_HANDOFF"
                val utf8 = payloadText.toByteArray(Charsets.UTF_8)
                listener.onOfferReceived(
                    TransferOffer(
                        messageId = UUID.randomUUID().toString(),
                        seq = 1L,
                        transferId = tidText,
                        senderDeviceId = "win-pc",
                        direction = TransferDirection.WINDOWS_TO_ANDROID,
                        createdAtMs = System.currentTimeMillis(),
                        items = listOf(
                            com.clipquicksend.app.protocol.ClipboardItemMeta(
                                itemId = "item-0",
                                order = 0,
                                kind = com.clipquicksend.app.protocol.ItemKind.TEXT,
                                mimeType = "text/plain",
                                sizeBytes = utf8.size.toLong(),
                                sha256 = sha256(utf8),
                                payloadTransport = com.clipquicksend.app.protocol.PayloadTransport.WSS_INLINE
                            )
                        )
                    )
                )
                listener.onTextReceived(com.clipquicksend.app.protocol.TransferTextPayload(tidText, "item-0", payloadText))
                assertTrue("Receive worker paused right after AWAITING_SELECTION", awaitingLatch.await(3, TimeUnit.SECONDS))
                assertEquals(TransferState.AWAITING_SELECTION, ctrl.uiState.value.transferState)
                assertEquals("Receive worker must have released worker count before AWAITING_SELECTION UI action", 0, ctrl.activeWorkerCountForTesting())

                // Apply IMMEDIATELY before old receive worker releases hook!
                scenario.onActivity { ctrl.resolveIncomingConfirmation(true) }
                waitUntil(3_000) {
                    ctrl.uiState.value.lastTransferId == tidText &&
                        !ctrl.uiState.value.isTransferActive &&
                        ctrl.uiState.value.transferState.isTerminal &&
                        ctrl.activeWorkerCountForTesting() == 0
                }
                assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
                assertEquals("Exactly 1 clipboard commit during Apply", 1, commitCount.get())

                // Now release old receive worker and verify it does NOT clobber state/resources/clipboard
                releaseOldWorker.countDown()
                assertTrue(oldWorkerExited.await(3, TimeUnit.SECONDS))
                var observedClip = ""
                scenario.onActivity { observedClip = cm.primaryClip?.getItemAt(0)?.text?.toString().orEmpty() }
                assertEquals(payloadText, observedClip)
                assertEquals(1, commitCount.get())
                assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
                assertNull(ctrl.uiState.value.pendingConfirmation)
                assertEquals(0, ctrl.activeWorkerCountForTesting())
                assertEquals(0, ctrl.openResourceCountForTesting())
                assertFalse(ctrl.retiringTransferActiveForTesting())
                assertFalse(File(ctx.cacheDir, "incoming_staging/$tidText").exists())
                ctrl.onAfterAwaitingSelectionPublishedForTesting = null
            }

            // 2) Image (HTTPS) incoming: hold receive worker right after publishing AWAITING_SELECTION, Apply immediately, THEN release receive worker
            run {
                scenario.onActivity { cm.setPrimaryClip(ClipData.newPlainText("Sentinel", "SENTINEL_R5A02_IMG")) }
                scenario.onActivity { commitCount.set(0) }
                val awaitingLatch = CountDownLatch(1)
                val releaseOldWorker = CountDownLatch(1)
                val oldWorkerExited = CountDownLatch(1)
                ctrl.onAfterAwaitingSelectionPublishedForTesting = { _ ->
                    awaitingLatch.countDown()
                    releaseOldWorker.await(5, TimeUnit.SECONDS)
                    oldWorkerExited.countDown()
                }
                val transport = FakeWsTransport()
                val listener = ctrl.installTransportForTesting(profile, server.port, http, transport)
                transport.listener = listener

                val tidImg = UUID.randomUUID().toString()
                listener.onOfferReceived(
                    TransferOffer(
                        messageId = UUID.randomUUID().toString(),
                        seq = 2L,
                        transferId = tidImg,
                        senderDeviceId = "win-pc",
                        direction = TransferDirection.WINDOWS_TO_ANDROID,
                        createdAtMs = System.currentTimeMillis(),
                        items = listOf(
                            com.clipquicksend.app.protocol.ClipboardItemMeta(
                                itemId = "item-0",
                                order = 0,
                                kind = com.clipquicksend.app.protocol.ItemKind.IMAGE,
                                mimeType = "image/png",
                                sizeBytes = imageBytes.size.toLong(),
                                sha256 = imageSha,
                                payloadTransport = com.clipquicksend.app.protocol.PayloadTransport.HTTPS
                            )
                        ),
                        transferToken = "tok-img",
                        expiresAtMs = System.currentTimeMillis() + 60_000
                    )
                )
                assertTrue("Image receive worker paused right after AWAITING_SELECTION", awaitingLatch.await(3, TimeUnit.SECONDS))
                assertEquals(TransferState.AWAITING_SELECTION, ctrl.uiState.value.transferState)
                assertEquals(0, ctrl.activeWorkerCountForTesting())

                scenario.onActivity { ctrl.resolveIncomingConfirmation(true) }
                waitUntil(3_000) {
                    ctrl.uiState.value.lastTransferId == tidImg &&
                        !ctrl.uiState.value.isTransferActive &&
                        ctrl.uiState.value.transferState.isTerminal &&
                        ctrl.activeWorkerCountForTesting() == 0
                }
                assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
                assertEquals(1, commitCount.get())

                releaseOldWorker.countDown()
                assertTrue(oldWorkerExited.await(3, TimeUnit.SECONDS))
                var hasImageUri = false
                scenario.onActivity {
                    val clip = cm.primaryClip
                    hasImageUri = clip != null && clip.description.hasMimeType("image/png") && clip.getItemAt(0).uri != null
                }
                assertTrue("Committed clipboard must contain PNG URI", hasImageUri)
                assertEquals(1, commitCount.get())
                assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
                assertEquals(0, ctrl.activeWorkerCountForTesting())
                assertEquals(0, ctrl.openResourceCountForTesting())
                assertFalse(File(ctx.cacheDir, "incoming_staging/$tidImg").exists())
                ctrl.onAfterAwaitingSelectionPublishedForTesting = null
            }

            // 3) Apply combined with CANCEL / HOME / DISCONNECT while receive worker is paused right after AWAITING_SELECTION
            for (interruptKind in listOf("CANCEL", "HOME", "DISCONNECT")) {
                val sentinel = "SENTINEL_INT_$interruptKind"
                scenario.onActivity { cm.setPrimaryClip(ClipData.newPlainText("Sentinel", sentinel)) }
                val awaitingLatch = CountDownLatch(1)
                val releaseOldWorker = CountDownLatch(1)
                val oldWorkerExited = CountDownLatch(1)
                val applyPausedLatch = CountDownLatch(1)
                val applyReleaseLatch = CountDownLatch(1)
                ctrl.onAfterAwaitingSelectionPublishedForTesting = { _ ->
                    awaitingLatch.countDown()
                    releaseOldWorker.await(5, TimeUnit.SECONDS)
                    oldWorkerExited.countDown()
                }
                ctrl.onBeforeApplyCommitForTesting = { _ ->
                    applyPausedLatch.countDown()
                    applyReleaseLatch.await(5, TimeUnit.SECONDS)
                }
                val transport = FakeWsTransport()
                val listener = ctrl.installTransportForTesting(profile, server.port, http, transport)
                transport.listener = listener
                val tidAbort = UUID.randomUUID().toString()
                val txt = "ABORT_BEFORE_COMMIT_$interruptKind"
                val txtBytes = txt.toByteArray(Charsets.UTF_8)
                listener.onOfferReceived(
                    TransferOffer(
                        messageId = UUID.randomUUID().toString(),
                        seq = 10L,
                        transferId = tidAbort,
                        senderDeviceId = "win-pc",
                        direction = TransferDirection.WINDOWS_TO_ANDROID,
                        createdAtMs = System.currentTimeMillis(),
                        items = listOf(
                            com.clipquicksend.app.protocol.ClipboardItemMeta(
                                itemId = "item-0",
                                order = 0,
                                kind = com.clipquicksend.app.protocol.ItemKind.TEXT,
                                mimeType = "text/plain",
                                sizeBytes = txtBytes.size.toLong(),
                                sha256 = sha256(txtBytes),
                                payloadTransport = com.clipquicksend.app.protocol.PayloadTransport.WSS_INLINE
                            )
                        )
                    )
                )
                listener.onTextReceived(com.clipquicksend.app.protocol.TransferTextPayload(tidAbort, "item-0", txt))
                assertTrue(awaitingLatch.await(3, TimeUnit.SECONDS))

                scenario.onActivity { ctrl.resolveIncomingConfirmation(true) }
                assertTrue("Apply worker paused right before clipboard commit ($interruptKind)", applyPausedLatch.await(3, TimeUnit.SECONDS))

                when (interruptKind) {
                    "CANCEL" -> scenario.onActivity { ctrl.cancelActiveTransfer("Cancelled during Apply") }
                    "HOME" -> scenario.onActivity { ctrl.onForegroundStop() }
                    "DISCONNECT" -> listener.onDisconnected("Disconnected during Apply")
                }

                applyReleaseLatch.countDown()
                releaseOldWorker.countDown()
                assertTrue(oldWorkerExited.await(3, TimeUnit.SECONDS))
                waitUntil(3_000) {
                    ctrl.activeWorkerCountForTesting() == 0 &&
                        ctrl.openResourceCountForTesting() == 0 &&
                        !ctrl.retiringTransferActiveForTesting() &&
                        ctrl.uiState.value.pendingConfirmation == null
                }
                val expectedState = if (interruptKind == "DISCONNECT") TransferState.FAILED else TransferState.CANCELLED
                assertEquals(expectedState, ctrl.uiState.value.transferState)
                assertFalse("Incoming dir cleaned on $interruptKind", File(ctx.cacheDir, "incoming_staging/$tidAbort").exists())
                var observedSentinel = ""
                scenario.onActivity { observedSentinel = cm.primaryClip?.getItemAt(0)?.text?.toString().orEmpty() }
                assertEquals("Clipboard must stay untouched on $interruptKind before commit", sentinel, observedSentinel)
                ctrl.onAfterAwaitingSelectionPublishedForTesting = null
                ctrl.onBeforeApplyCommitForTesting = null
            }
        } finally {
            ctrlRef?.onAfterAwaitingSelectionPublishedForTesting = null
            ctrlRef?.onBeforeApplyCommitForTesting = null
            prevSettings?.let { saved -> runCatching { ctrlRef?.saveSettings(saved) } }
            runCatching { scenario.onActivity { cm.removePrimaryClipChangedListener(clipListener) } }
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }

    @Test
    fun testR5A03StagingOwnershipWindowCleanup() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val outgoingRoot = File(ctx.cacheDir, "outgoing_staging").apply {
            if (exists()) deleteRecursively()
            mkdirs()
        }
        val server = MockWebServer()
        val (_, profile, http) = makeTestEnv(server)
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        var ctrlRef: com.clipquicksend.app.transfer.TransferController? = null
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity { ctrl = it.getControllerForTesting() }
            ctrlRef = ctrl
            waitUntil(5_000) { ctrl.hasWindowFocus }

            val png = makeSolidPng(16, 16, android.graphics.Color.MAGENTA)
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "writeBytes",
                null,
                android.os.Bundle().apply { putByteArray("bytes", png) }
            )

            val payloadKinds = listOf("URI_IMAGE", "SMALL_TEXT", "LARGE_HTTPS_TEXT")
            val interruptKinds = listOf("CANCEL", "HOME", "DISCONNECT")
            val largeText = "L".repeat(48_000) // > INLINE_TEXT_THRESHOLD_BYTES (32768) => HTTPS FileBacked

            for (payloadKind in payloadKinds) {
                for (interruptKind in interruptKinds) {
                    val stagedLatch = CountDownLatch(1)
                    val releaseLatch = CountDownLatch(1)
                    ctrl.onAfterStagingBeforeContextAssignForTesting = { _ ->
                        stagedLatch.countDown()
                        releaseLatch.await(5, TimeUnit.SECONDS)
                    }
                    val transport = FakeWsTransport()
                    val listener = ctrl.installTransportForTesting(profile, server.port, http, transport)
                    transport.listener = listener
                    ctrl.hasWindowFocus = true

                    scenario.onActivity {
                        when (payloadKind) {
                            "URI_IMAGE" -> {
                                cm.setPrimaryClip(
                                    ClipData(
                                        ClipDescription("Img", arrayOf("image/png")),
                                        ClipData.Item(TestMutableImageProvider.CONTENT_URI)
                                    )
                                )
                                ctrl.sendFromUi(null)
                            }
                            "SMALL_TEXT" -> ctrl.sendFromUi("SMALL_TEXT_R5A03_$interruptKind")
                            "LARGE_HTTPS_TEXT" -> ctrl.sendFromUi(largeText)
                        }
                    }

                    assertTrue(
                        "Staging hook hit for $payloadKind / $interruptKind",
                        stagedLatch.await(3, TimeUnit.SECONDS)
                    )
                    assertTrue(
                        "Staging batch dir should exist during staging window ($payloadKind)",
                        outgoingRoot.listFiles()?.isNotEmpty() == true
                    )

                    when (interruptKind) {
                        "CANCEL" -> scenario.onActivity { ctrl.cancelActiveTransfer("Cancelled at staging handoff") }
                        "HOME" -> scenario.onActivity { ctrl.onForegroundStop() }
                        "DISCONNECT" -> listener.onDisconnected("Disconnected at staging handoff")
                    }

                    releaseLatch.countDown()
                    waitUntil(3_000, { "$payloadKind/$interruptKind" }) {
                        ctrl.activeWorkerCountForTesting() == 0 &&
                            ctrl.openResourceCountForTesting() == 0 &&
                            !ctrl.retiringTransferActiveForTesting()
                    }
                    val expectedState = if (interruptKind == "DISCONNECT") TransferState.FAILED else TransferState.CANCELLED
                    assertEquals("$payloadKind/$interruptKind terminal state", expectedState, ctrl.uiState.value.transferState)
                    assertEquals("$payloadKind/$interruptKind must emit zero offers", 0, transport.sentOffers.size)
                    assertTrue(
                        "$payloadKind/$interruptKind must clean all outgoing staging files/dirs",
                        outgoingRoot.listFiles()?.isEmpty() != false
                    )
                    ctrl.onAfterStagingBeforeContextAssignForTesting = null
                }
            }
        } finally {
            ctrlRef?.onAfterStagingBeforeContextAssignForTesting = null
            runCatching { ctx.contentResolver.call(TestMutableImageProvider.CONTENT_URI, "cleanup", null, null) }
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }

    @Test
    fun testR4A03SlowContentProviderUiResponsivenessSameLengthMutationAndUnknownStream() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val uploadedMap = ConcurrentHashMap<String, ByteArray>()
        val server = MockWebServer()
        val (_, profile, http) = makeTestEnv(server)
        server.dispatcher = object : Dispatcher() {
            override fun dispatch(request: RecordedRequest): MockResponse {
                if (request.method == "PUT") {
                    uploadedMap[request.path!!] = request.body.readByteArray()
                    return MockResponse().setResponseCode(200).setBody("{}")
                }
                return MockResponse().setResponseCode(404)
            }
        }
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity { ctrl = it.getControllerForTesting() }
            waitUntil(5_000) { ctrl.hasWindowFocus }

            val (pngRed, pngBlue) = makeEqualSizePngPair()
            val redSha = sha256(pngRed)

            // 1. Slow ContentProvider (slowGetTypeMs=700, slowOpenMs=700) MUST NOT block Main thread UI (< 80 ms!)
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "writeBytes",
                null,
                android.os.Bundle().apply {
                    putByteArray("bytes", pngRed)
                    putLong("slowGetTypeMs", 700L)
                    putLong("slowOpenMs", 700L)
                }
            )
            val transportSlow = FakeWsTransport(onOfferSent = { offer, self ->
                self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-slow", System.currentTimeMillis() + 60_000))
                Thread {
                    waitUntil(3_000) { uploadedMap.keys.any { it.contains(offer.transferId) } }
                    self.listener?.onStatusReceived(TransferStatusMessage(offer.transferId, TransferState.COMPLETED, appliedItemId = "item-0"))
                }.start()
            })
            val listenerSlow = ctrl.installTransportForTesting(profile, server.port, http, transportSlow)
            transportSlow.listener = listenerSlow

            var mainBlockMs = 0.0
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("SlowImg", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                val t0 = System.nanoTime()
                ctrl.sendFromUi(null)
                mainBlockMs = (System.nanoTime() - t0) / 1_000_000.0
            }
            assertTrue("sendFromUi on slow ContentProvider MUST return immediately without UI stall ($mainBlockMs ms)", mainBlockMs < 80.0)
            waitUntil(5_000) { !ctrl.uiState.value.isTransferActive && transportSlow.sentOffers.isNotEmpty() }
            assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
            val slowStats = ctx.contentResolver.call(TestMutableImageProvider.CONTENT_URI, "stats", null, null)!!
            val openerThread = slowStats.getString("lastOpenedThread").orEmpty()
            assertFalse("ContentProvider must NEVER open on main thread ($openerThread)", openerThread.equals("main", ignoreCase = true))

            // 2. Same-length in-place pwrite mutation after staging preserves immutable PNG1 & matching SHA-256;
            // and same-length torn/corrupted bytes before offer fail container validation cleanly!
            assertEquals("Test same-size solid PNGs expected for same-len pwrite", pngRed.size, pngBlue.size)
            val pwriteOnce = AtomicBoolean(false)
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "writeBytes",
                null,
                android.os.Bundle().apply { putByteArray("bytes", pngRed) }
            )
            val transportSameLen = FakeWsTransport(onOfferSent = { offer, self ->
                if (pwriteOnce.compareAndSet(false, true)) {
                    ctx.contentResolver.call(
                        TestMutableImageProvider.CONTENT_URI,
                        "pwriteSameLen",
                        null,
                        android.os.Bundle().apply { putByteArray("bytes", pngBlue) }
                    )
                }
                self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-sl", System.currentTimeMillis() + 60_000))
                Thread {
                    waitUntil(3_000) { uploadedMap.keys.any { it.contains(offer.transferId) } }
                    self.listener?.onStatusReceived(TransferStatusMessage(offer.transferId, TransferState.COMPLETED, appliedItemId = "item-0"))
                }.start()
            })
            val listenerSameLen = ctrl.installTransportForTesting(profile, server.port, http, transportSameLen)
            transportSameLen.listener = listenerSameLen
            val prevTidSame = ctrl.uiState.value.lastTransferId
            waitUntil(2_000) { ctrl.activeWorkerCountForTesting() == 0 && !ctrl.retiringTransferActiveForTesting() }
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("SameLen", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(4_000) { !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.lastTransferId != prevTidSame }
            assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
            val sameTid = transportSameLen.sentOffers.first().transferId
            val sameOfferSha = transportSameLen.sentOffers.first().items.first().sha256
            assertEquals(redSha, sameOfferSha)
            assertEquals(sameOfferSha, sha256(uploadedMap.entries.first { it.key.contains(sameTid) }.value))

            // 3. Unknown-length (-1L) valid pipe stream succeeds with exact pre-offer computed size & SHA-256
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "writeBytes",
                null,
                android.os.Bundle().apply {
                    putByteArray("bytes", pngRed)
                    putBoolean("unknownLength", true)
                }
            )
            val prevTidUnk = ctrl.uiState.value.lastTransferId
            waitUntil(2_000) { ctrl.activeWorkerCountForTesting() == 0 && !ctrl.retiringTransferActiveForTesting() }
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("UnknownLen", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(4_000) { !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.lastTransferId != prevTidUnk }
            assertEquals(TransferState.COMPLETED, ctrl.uiState.value.transferState)
            val unkOffer = transportSameLen.sentOffers.last()
            assertEquals(pngRed.size.toLong(), unkOffer.items.first().sizeBytes)
            assertEquals(redSha, sha256(uploadedMap.entries.first { it.key.contains(unkOffer.transferId) }.value))

            // 4. Unknown-length (-1L) oversized > 50 MiB stream aborts safely BEFORE buffering/sending offer
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "setFlags",
                null,
                android.os.Bundle().apply {
                    putBoolean("unknownLength", false)
                    putBoolean("unknownOverLimit", true)
                }
            )
            val prevTidOver = ctrl.uiState.value.lastTransferId
            waitUntil(2_000) { ctrl.activeWorkerCountForTesting() == 0 && !ctrl.retiringTransferActiveForTesting() }
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("UnknownOver", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(10_000) { !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.lastTransferId != prevTidOver }
            assertEquals(TransferState.FAILED, ctrl.uiState.value.transferState)
            assertEquals("Oversized unknown-length stream must never emit transfer.offer", 2, transportSameLen.sentOffers.size)

            // 5. Same-length in-place pwrite corrupting image body rejects cleanly BEFORE sending offer
            val tornSameLen = pngRed.clone().apply {
                for (k in 24 until size) this[k] = 0x5A.toByte()
            }
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "writeBytes",
                null,
                android.os.Bundle().apply {
                    putByteArray("bytes", pngRed)
                    putBoolean("unknownLength", false)
                    putBoolean("unknownOverLimit", false)
                }
            )
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "pwriteSameLen",
                null,
                android.os.Bundle().apply { putByteArray("bytes", tornSameLen) }
            )
            val prevTidTorn = ctrl.uiState.value.lastTransferId
            waitUntil(2_000) { ctrl.activeWorkerCountForTesting() == 0 && !ctrl.retiringTransferActiveForTesting() }
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("TornSameLen", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(4_000) { !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.lastTransferId != prevTidTorn }
            assertEquals(TransferState.FAILED, ctrl.uiState.value.transferState)
            assertEquals("Torn same-length PNG must be rejected before transfer.offer", 2, transportSameLen.sentOffers.size)
        } finally {
            runCatching { ctx.contentResolver.call(TestMutableImageProvider.CONTENT_URI, "cleanup", null, null) }
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }

    @Test
    fun testR4A04StalledHttpAndBlockingProviderStreamCleanupEnforcesConcurrencyOne() {
        val ctx = InstrumentationRegistry.getInstrumentation().targetContext
        val cm = ctx.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val httpCallEntered = CountDownLatch(1)
        val releaseServerHttp = CountDownLatch(1)
        val server = MockWebServer()
        val (_, profile, http) = makeTestEnv(server)
        server.dispatcher = object : Dispatcher() {
            override fun dispatch(request: RecordedRequest): MockResponse {
                if (request.method == "PUT") {
                    httpCallEntered.countDown()
                    releaseServerHttp.await(4, TimeUnit.SECONDS)
                    return MockResponse().setResponseCode(200).setBody("{}")
                }
                return MockResponse().setResponseCode(404)
            }
        }
        val scenario = ActivityScenario.launch(MainActivity::class.java)
        try {
            lateinit var ctrl: com.clipquicksend.app.transfer.TransferController
            scenario.onActivity { ctrl = it.getControllerForTesting() }
            waitUntil(5_000) { ctrl.hasWindowFocus }

            // 1. Stalled HTTP PUT + onDisconnected() cancels HTTP call, cleans staging dirs, and quiesces cleanly
            val t1 = FakeWsTransport(onOfferSent = { offer, self ->
                self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-disc", System.currentTimeMillis() + 60_000))
            })
            val l1 = ctrl.installTransportForTesting(profile, server.port, http, t1)
            t1.listener = l1
            scenario.onActivity { ctrl.sendFromUi("R4A04_HTTP_STALL_" + "Q".repeat(40_000)) }
            assertTrue("HTTP PUT reached stalled server", httpCallEntered.await(4, TimeUnit.SECONDS))
            l1.onDisconnected("Simulated Wi-Fi drop during stalled HTTPS PUT")
            waitUntil(3_000) {
                !ctrl.uiState.value.isTransferActive &&
                    ctrl.activeWorkerCountForTesting() == 0 &&
                    !ctrl.retiringTransferActiveForTesting()
            }
            assertEquals(TransferState.FAILED, ctrl.uiState.value.transferState)
            val outgoingRoot = File(ctx.cacheDir, "outgoing_staging")
            assertTrue("Outgoing staging cleaned on disconnect", outgoingRoot.listFiles()?.isEmpty() != false)

            // 2. Blocking provider pipe stream + Cancel closes tracked AFD/stream & drains worker before next transfer
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "setFlags",
                null,
                android.os.Bundle().apply { putBoolean("stallPipe", true) }
            )
            lateinit var l2Ref: WsEventListener
            val t2 = FakeWsTransport(
                onOfferSent = { offer, self ->
                    self.listener?.onAcceptReceived(TransferAccept(offer.transferId, "tok-pipe", System.currentTimeMillis() + 60_000))
                },
                onAsyncText = { tid, _, _, f ->
                    f.complete(true)
                    Thread {
                        Thread.sleep(30)
                        l2Ref.onStatusReceived(TransferStatusMessage(tid, TransferState.COMPLETED, appliedItemId = "item-0"))
                    }.apply { isDaemon = true; start() }
                }
            )
            val l2 = ctrl.installTransportForTesting(profile, server.port, http, t2)
            l2Ref = l2
            t2.listener = l2

            var uiCancelMs = 0.0
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("StallPipe", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(2_000) { ctrl.openResourceCountForTesting() > 0 }
            scenario.onActivity {
                val c0 = System.nanoTime()
                ctrl.cancelActiveTransfer("User aborted blocked provider stream")
                uiCancelMs = (System.nanoTime() - c0) / 1_000_000.0
            }
            assertTrue("Cancel on blocked provider pipe must return immediately ($uiCancelMs ms)", uiCancelMs < 80.0)
            waitUntil(3_000) {
                ctrl.activeWorkerCountForTesting() == 0 &&
                    ctrl.openResourceCountForTesting() == 0 &&
                    !ctrl.retiringTransferActiveForTesting()
            }
            assertEquals("Stalled pipe offer never sent", 0, t2.sentOffers.size)

            // 3. Read deadline (stagingTimeoutMs) on blocked pipe fails cleanly and resets ownership
            ctrl.stagingTimeoutMs = 350L
            val prevTid3 = ctrl.uiState.value.lastTransferId
            scenario.onActivity { ctrl.sendFromUi(null) }
            waitUntil(3_000) {
                ctrl.uiState.value.lastTransferId != prevTid3 &&
                    ctrl.activeWorkerCountForTesting() == 0 &&
                    ctrl.openResourceCountForTesting() == 0 &&
                    !ctrl.retiringTransferActiveForTesting()
            }
            assertEquals(TransferState.FAILED, ctrl.uiState.value.transferState)
            ctrl.stagingTimeoutMs = 30_000L

            // 3b. Concurrency=1 enforcement when old uninterruptible Binder openAssetFile is retiring
            ctx.contentResolver.call(
                TestMutableImageProvider.CONTENT_URI,
                "writeBytes",
                null,
                android.os.Bundle().apply {
                    putByteArray("bytes", makeSolidPng(16, 16, android.graphics.Color.GREEN))
                    putLong("slowOpenMs", 600L)
                }
            )
            val prevTidBinder = ctrl.uiState.value.lastTransferId
            scenario.onActivity {
                cm.setPrimaryClip(ClipData(ClipDescription("SlowBinder", arrayOf("image/png")), ClipData.Item(TestMutableImageProvider.CONTENT_URI)))
                ctrl.sendFromUi(null)
            }
            waitUntil(1_500) { ctrl.activeWorkerCountForTesting() == 1 }
            Thread.sleep(80)
            scenario.onActivity {
                ctrl.cancelActiveTransfer("Cancelled during slow Binder open")
                // Immediately attempt to launch a second transfer while old worker is retiring (< 250ms wait rejects!)
                ctrl.sendFromUi("REJECTED_WHILE_RETIRING")
            }
            assertTrue("Only <= 1 active/retiring worker allowed at any time", ctrl.activeWorkerCountForTesting() <= 1)
            waitUntil(3_000) {
                ctrl.uiState.value.lastTransferId != prevTidBinder &&
                    ctrl.activeWorkerCountForTesting() == 0 &&
                    !ctrl.retiringTransferActiveForTesting()
            }
            assertEquals("Neither cancelled nor retiring rejection may emit offers", 0, t2.sentOffers.size)

            // 4. Subsequent normal text transfer succeeds cleanly with zero leaked state
            ctx.contentResolver.call(TestMutableImageProvider.CONTENT_URI, "cleanup", null, null)
            scenario.onActivity { ctrl.sendFromUi("R4A04_AFTER_CLEANUP_OK") }
            waitUntil(3_000) { !ctrl.uiState.value.isTransferActive && ctrl.uiState.value.transferState == TransferState.COMPLETED }
            assertEquals(1, t2.sentOffers.size)
            assertEquals(0, ctrl.activeWorkerCountForTesting())
            assertTrue("Outgoing staging completely clean", outgoingRoot.listFiles()?.isEmpty() != false)
        } finally {
            releaseServerHttp.countDown()
            runCatching { ctx.contentResolver.call(TestMutableImageProvider.CONTENT_URI, "cleanup", null, null) }
            server.shutdown()
            http.dispatcher.executorService.shutdown()
            http.connectionPool.evictAll()
            scenario.close()
        }
    }
}
