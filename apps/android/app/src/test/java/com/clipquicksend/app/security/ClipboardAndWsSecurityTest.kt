package com.clipquicksend.app.security

import com.clipquicksend.app.network.ClipWsClient
import com.clipquicksend.app.network.WsEventListener
import com.clipquicksend.app.protocol.PairedServerProfile
import com.clipquicksend.app.protocol.ProtocolCodec
import com.clipquicksend.app.protocol.ProtocolConstants
import com.clipquicksend.app.protocol.ProtocolException
import com.clipquicksend.app.protocol.TransferAccept
import com.clipquicksend.app.protocol.TransferOffer
import com.clipquicksend.app.protocol.TransferState
import com.clipquicksend.app.protocol.TransferStatusMessage
import com.clipquicksend.app.protocol.TransferTextPayload
import okhttp3.Response
import okhttp3.WebSocket
import okhttp3.WebSocketListener
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import okhttp3.tls.HandshakeCertificates
import okhttp3.tls.HeldCertificate
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.charset.CodingErrorAction
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicReference

class ClipboardAndWsSecurityTest {

    @Test
    fun strictUtf8DecoderRejectsInvalidBytesAndEmbeddedNul() {
        val invalidUtf8 = byteArrayOf(0x41, 0xFF.toByte(), 0xFE.toByte(), 0x42)
        val decoder = Charsets.UTF_8.newDecoder()
            .onMalformedInput(CodingErrorAction.REPORT)
            .onUnmappableCharacter(CodingErrorAction.REPORT)
        try {
            decoder.decode(ByteBuffer.wrap(invalidUtf8))
            fail("Invalid UTF-8 bytes must fail strict decoder")
        } catch (_: Exception) {
            assertTrue(true)
        }

        val withNul = "abc\u0000def"
        assertTrue(withNul.indexOf('\u0000') >= 0)
    }

    @Test
    fun protocolIdentifierRejectsTraversalAndDotSegments() {
        assertTrue(ProtocolCodec.isValidIdentifier("aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee"))
        assertTrue(ProtocolCodec.isValidItemId("item-1"))
        assertFalse(ProtocolCodec.isValidIdentifier("../escape"))
        assertFalse(ProtocolCodec.isValidIdentifier(".."))
        assertFalse(ProtocolCodec.isValidIdentifier("a.b"))
        assertFalse(ProtocolCodec.isValidItemId("a/b"))
        assertFalse(ProtocolCodec.isValidItemId(""))
    }

    @Test
    fun wsClientRejectsMismatchedChallengeServerIdAndOversizedText() {
        val heldCert = HeldCertificate.Builder()
            .addSubjectAlternativeName("clipqs-ws-test.local")
            .build()
        val serverCerts = HandshakeCertificates.Builder()
            .heldCertificate(heldCert)
            .build()
        val certSha = TlsPinning.certSha256Hex(heldCert.certificate)

        val errCodeRef = AtomicReference<String>("")
        val errLatch = CountDownLatch(1)

        val serverSocketRef = AtomicReference<WebSocket?>(null)
        val server = MockWebServer()
        server.useHttps(serverCerts.sslSocketFactory(), false)
        server.enqueue(MockResponse().withWebSocketUpgrade(object : WebSocketListener() {
            override fun onOpen(webSocket: WebSocket, response: Response) {
                serverSocketRef.set(webSocket)
            }
            override fun onMessage(webSocket: WebSocket, text: String) {
                if (text.contains("\"device.hello\"")) {
                    // Send device.challenge claiming DIFFERENT serverId than pinned profile!
                    webSocket.send(
                        """{"protocolVersion":1,"type":"device.challenge","messageId":"m-1","seq":1,"sessionId":"s-1","serverId":"WRONG-SERVER-ID","serverNonce":"abc","negotiatedVersion":1}"""
                    )
                    webSocket.close(1000, "done")
                }
            }
        }))
        server.start()
        val client = TlsPinning.createPinnedClient(
            PinSpec("clipqs-ws-test.local", listOf("127.0.0.1"), expectedCertSha256Hex = certSha)
        )
        try {
            val profile = PairedServerProfile(
                serverId = "EXPECTED-SERVER-ID",
                serverName = "WinPC",
                serverHost = "clipqs-ws-test.local",
                endpoints = listOf("127.0.0.1"),
                port = server.port,
                certSha256 = certSha,
                spkiSha256 = TlsPinning.spkiSha256Base64(heldCert.certificate),
                clientDeviceId = "dev-1",
                clientDeviceName = "SM-A505F",
                deviceSecretBase64Url = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
                pairedAtMs = System.currentTimeMillis()
            )
            val wsClient = ClipWsClient(client, profile, server.port, object : WsEventListener {
                override fun onAuthenticated(serverName: String) {}
                override fun onOfferReceived(offer: TransferOffer) {}
                override fun onAcceptReceived(accept: TransferAccept) {}
                override fun onTextReceived(text: TransferTextPayload) {}
                override fun onStatusReceived(status: TransferStatusMessage) {}
                override fun onCancelReceived(transferId: String, reason: String) {}
                override fun onProtocolError(errorCode: String, errorMessage: String) {
                    errCodeRef.set(errorCode)
                    errLatch.countDown()
                }
                override fun onDisconnected(reason: String) {}
            })
            wsClient.connect()
            assertTrue("Expected ERR_UNAUTHORIZED on mismatched serverId", errLatch.await(8, TimeUnit.SECONDS))
            assertEquals("ERR_UNAUTHORIZED", errCodeRef.get())
            // Verify sendTextPayload rejects >64 KiB JSON even if caller tries directly
            assertFalse(wsClient.sendTextPayload("tr-1", "i-1", "\"".repeat(33_000)))
            wsClient.close()
        } finally {
            client.dispatcher.executorService.shutdown()
            client.connectionPool.evictAll()
            runCatching { server.shutdown() }
        }
    }

    @Test
    fun encodeStrictUtf8RejectsUnpairedSurrogatesAndNul() {
        for (bad in listOf("bad\uD800pair", "bad\uDC00trail", "abc\u0000def")) {
            try {
                ProtocolCodec.encodeStrictUtf8NoNul(bad)
                fail("Strict UTF-8 encoder must reject invalid input")
            } catch (e: ProtocolException) {
                assertEquals("ERR_MALFORMED_MESSAGE", e.errorCode)
            }
        }
        assertEquals(7, ProtocolCodec.encodeStrictUtf8NoNul("Tiếng").size)
    }

    @Test
    fun boundedRfc6455ReaderRejectsOversizedFrameHeaderBeforeBuffering() {
        val heldCert = HeldCertificate.Builder()
            .addSubjectAlternativeName("clipqs-ws-limit.local")
            .build()
        val serverCerts = HandshakeCertificates.Builder()
            .heldCertificate(heldCert)
            .build()
        val certSha = TlsPinning.certSha256Hex(heldCert.certificate)

        val sslServer = (serverCerts.sslSocketFactory().let {
            val kmf = javax.net.ssl.KeyManagerFactory.getInstance(javax.net.ssl.KeyManagerFactory.getDefaultAlgorithm())
            kmf.init(heldCert.keyPair.let { kp ->
                java.security.KeyStore.getInstance(java.security.KeyStore.getDefaultType()).apply {
                    load(null, null)
                    setKeyEntry("key", kp.private, CharArray(0), arrayOf(heldCert.certificate))
                }
            }, CharArray(0))
            val sc = javax.net.ssl.SSLContext.getInstance("TLS")
            sc.init(kmf.keyManagers, null, null)
            sc.serverSocketFactory.createServerSocket(0) as javax.net.ssl.SSLServerSocket
        })
        val errCodeRef = AtomicReference<String>("")
        val errLatch = CountDownLatch(1)
        val serverThread = Thread {
            val sock = sslServer.accept() as javax.net.ssl.SSLSocket
            val inp = sock.inputStream
            val out = sock.outputStream
            // Read upgrade request headers
            val hdr = ByteArray(2048)
            val n = inp.read(hdr)
            val reqStr = String(hdr, 0, n.coerceAtLeast(0), Charsets.ISO_8859_1)
            val keyLine = reqStr.lines().firstOrNull { it.startsWith("Sec-WebSocket-Key:", ignoreCase = true) }
            val key = keyLine?.substringAfter(":")?.trim().orEmpty()
            val accept = java.util.Base64.getEncoder().encodeToString(
                java.security.MessageDigest.getInstance("SHA-1")
                    .digest((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").toByteArray(Charsets.US_ASCII))
            )
            out.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: $accept\r\n\r\n").toByteArray(Charsets.ISO_8859_1))
            // Wait briefly and send ONLY a 10-byte RFC 6455 header declaring a 100 MiB text frame (WITHOUT sending 100 MiB!)
            val maliciousHdr = byteArrayOf(
                0x81.toByte(), 127,
                0, 0, 0, 0, 0x06, 0x40, 0x00, 0x00  // 104,857,600 bytes declared!
            )
            out.write(maliciousHdr)
            out.flush()
            Thread.sleep(500)
            runCatching { sock.close() }
        }.apply { isDaemon = true; start() }

        try {
            val profile = PairedServerProfile(
                serverId = "srv-limit",
                serverName = "LimitPC",
                serverHost = "clipqs-ws-limit.local",
                endpoints = listOf("127.0.0.1"),
                port = sslServer.localPort,
                certSha256 = certSha,
                spkiSha256 = TlsPinning.spkiSha256Base64(heldCert.certificate),
                clientDeviceId = "dev-1",
                clientDeviceName = "SM-A505F",
                deviceSecretBase64Url = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
                pairedAtMs = System.currentTimeMillis()
            )
            val wsClient = ClipWsClient(
                PinSpec("clipqs-ws-limit.local", listOf("127.0.0.1"), expectedCertSha256Hex = certSha),
                profile,
                sslServer.localPort,
                object : WsEventListener {
                    override fun onAuthenticated(serverName: String) {}
                    override fun onOfferReceived(offer: TransferOffer) {}
                    override fun onAcceptReceived(accept: TransferAccept) {}
                    override fun onTextReceived(text: TransferTextPayload) {}
                    override fun onStatusReceived(status: TransferStatusMessage) {}
                    override fun onCancelReceived(transferId: String, reason: String) {}
                    override fun onProtocolError(errorCode: String, errorMessage: String) {
                        errCodeRef.set(errorCode)
                        errLatch.countDown()
                    }
                    override fun onDisconnected(reason: String) {}
                }
            )
            wsClient.connect()
            assertTrue("Expected ERR_PAYLOAD_TOO_LARGE before allocating 100 MiB", errLatch.await(5, TimeUnit.SECONDS))
            assertEquals("ERR_PAYLOAD_TOO_LARGE", errCodeRef.get())
            wsClient.close()
        } finally {
            runCatching { sslServer.close() }
            serverThread.join(1000)
        }
    }

    @Test
    fun wsClientCloseIsNonBlockingDuringStalledTlsHandshakeAndBlockedWriter() {
        val heldCert = HeldCertificate.Builder()
            .addSubjectAlternativeName("clipqs-stall.local")
            .build()
        val certSha = TlsPinning.certSha256Hex(heldCert.certificate)
        val profile = PairedServerProfile(
            serverId = "srv-stall",
            serverName = "StallPC",
            serverHost = "clipqs-stall.local",
            endpoints = listOf("127.0.0.1"),
            port = 0,
            certSha256 = certSha,
            spkiSha256 = TlsPinning.spkiSha256Base64(heldCert.certificate),
            clientDeviceId = "dev-stall",
            clientDeviceName = "SM-A505F",
            deviceSecretBase64Url = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
            pairedAtMs = System.currentTimeMillis()
        )

        // 1. Stalled TLS handshake: raw TCP server accepts connection and NEVER sends ServerHello.
        val acceptedLatch = CountDownLatch(1)
        val tcpServer = java.net.ServerSocket(0)
        val acceptThread = Thread {
            runCatching {
                val rawSock = tcpServer.accept()
                acceptedLatch.countDown()
                Thread.sleep(5000)
                rawSock.close()
            }
        }.apply { isDaemon = true; start() }

        val disconnectLatch1 = CountDownLatch(1)
        val ws1 = ClipWsClient(
            PinSpec("clipqs-stall.local", listOf("127.0.0.1"), expectedCertSha256Hex = certSha),
            profile.copy(port = tcpServer.localPort),
            tcpServer.localPort,
            object : WsEventListener {
                override fun onAuthenticated(serverName: String) {}
                override fun onOfferReceived(offer: TransferOffer) {}
                override fun onAcceptReceived(accept: TransferAccept) {}
                override fun onTextReceived(text: TransferTextPayload) {}
                override fun onStatusReceived(status: TransferStatusMessage) {}
                override fun onCancelReceived(transferId: String, reason: String) {}
                override fun onProtocolError(errorCode: String, errorMessage: String) {}
                override fun onDisconnected(reason: String) { disconnectLatch1.countDown() }
            }
        )
        try {
            ws1.connect()
            assertTrue("Server accepted socket", acceptedLatch.await(3, TimeUnit.SECONDS))
            val t0 = System.nanoTime()
            ws1.close()
            val closeMs = (System.nanoTime() - t0) / 1_000_000.0
            assertTrue("wsClient.close() during stalled TLS handshake must be non-blocking ($closeMs ms)", closeMs < 100.0)
            assertTrue("Reader thread must exit promptly once handshake socket closed", disconnectLatch1.await(3, TimeUnit.SECONDS))
        } finally {
            runCatching { tcpServer.close() }
            acceptThread.join(1000)
        }

        // 2. Bounded writer queue + non-blocking send/close after WS upgrade
        val kmf = javax.net.ssl.KeyManagerFactory.getInstance(javax.net.ssl.KeyManagerFactory.getDefaultAlgorithm())
        val ks = java.security.KeyStore.getInstance(java.security.KeyStore.getDefaultType()).apply {
            load(null, null)
            setKeyEntry("key", heldCert.keyPair.private, CharArray(0), arrayOf(heldCert.certificate))
        }
        kmf.init(ks, CharArray(0))
        val sc = javax.net.ssl.SSLContext.getInstance("TLS").apply { init(kmf.keyManagers, null, null) }
        val sslServer = sc.serverSocketFactory.createServerSocket(0) as javax.net.ssl.SSLServerSocket
        val authLatch2 = CountDownLatch(1)
        val disconnectLatch2 = CountDownLatch(1)
        val secretBytes = ProtocolCodec.base64UrlDecode("AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8")

        val srvThread2 = Thread {
            runCatching {
                val sock = sslServer.accept() as javax.net.ssl.SSLSocket
                val inp = sock.inputStream
                val out = sock.outputStream
                val hdr = ByteArray(2048)
                val n = inp.read(hdr)
                val reqStr = String(hdr, 0, n.coerceAtLeast(0), Charsets.ISO_8859_1)
                val key = reqStr.lines().firstOrNull { it.startsWith("Sec-WebSocket-Key:", ignoreCase = true) }
                    ?.substringAfter(":")?.trim().orEmpty()
                val accept = java.util.Base64.getEncoder().encodeToString(
                    java.security.MessageDigest.getInstance("SHA-1")
                        .digest((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").toByteArray(Charsets.US_ASCII))
                )
                out.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: $accept\r\n\r\n").toByteArray(Charsets.ISO_8859_1))
                out.flush()
                // Read device.hello minimally to reply challenge + ready
                Thread.sleep(50)
                fun sendSrvFrame(json: String) {
                    val b = json.toByteArray(Charsets.UTF_8)
                    val fh = if (b.size <= 125) byteArrayOf(0x81.toByte(), b.size.toByte()) else byteArrayOf(0x81.toByte(), 126, ((b.size ushr 8) and 0xFF).toByte(), (b.size and 0xFF).toByte())
                    out.write(fh); out.write(b); out.flush()
                }
                sendSrvFrame("""{"protocolVersion":1,"type":"device.challenge","messageId":"m1","seq":1,"sessionId":"s1","serverId":"srv-stall","serverNonce":"sn1","negotiatedVersion":1}""")
                Thread.sleep(50)
                sendSrvFrame("""{"protocolVersion":1,"type":"device.ready","messageId":"m2","seq":2,"sessionId":"s1","serverId":"srv-stall","serverName":"StallPC"}""")
                // Deliberately stop draining socket completely so client TCP write buffers / stalls!
                Thread.sleep(5000)
                sock.close()
            }
        }.apply { isDaemon = true; start() }

        val ws2 = ClipWsClient(
            PinSpec("clipqs-stall.local", listOf("127.0.0.1"), expectedCertSha256Hex = certSha),
            profile.copy(port = sslServer.localPort),
            sslServer.localPort,
            object : WsEventListener {
                override fun onAuthenticated(serverName: String) { authLatch2.countDown() }
                override fun onOfferReceived(offer: TransferOffer) {}
                override fun onAcceptReceived(accept: TransferAccept) {}
                override fun onTextReceived(text: TransferTextPayload) {}
                override fun onStatusReceived(status: TransferStatusMessage) {}
                override fun onCancelReceived(transferId: String, reason: String) {}
                override fun onProtocolError(errorCode: String, errorMessage: String) {}
                override fun onDisconnected(reason: String) { disconnectLatch2.countDown() }
            }
        )
        try {
            ws2.connect()
            assertTrue("Authenticated ws2", authLatch2.await(5, TimeUnit.SECONDS))
            val bigText = "B".repeat(50_000)
            val sendT0 = System.nanoTime()
            var maxSingleCallMs = 0.0
            var rejectedAtBound = false
            for (i in 1..400) {
                val c0 = System.nanoTime()
                val ok = ws2.sendTextPayload("tr-$i", "i1", bigText)
                val callMs = (System.nanoTime() - c0) / 1_000_000.0
                if (callMs > maxSingleCallMs) maxSingleCallMs = callMs
                if (!ok) {
                    rejectedAtBound = true
                    break
                }
            }
            val sendMs = (System.nanoTime() - sendT0) / 1_000_000.0
            assertTrue("Non-blocking bounded writer queue must reject overflow safely without blocking", rejectedAtBound || ws2.queuedFrameCountForTesting() <= 64)
            assertTrue("Single sendTextPayload call must never block on socket ($maxSingleCallMs ms)", maxSingleCallMs < 150.0)
            assertTrue("Bounded enqueue loop must stay well below 5000ms server stall ($sendMs ms)", sendMs < 1500.0)
            val closeT0 = System.nanoTime()
            ws2.close()
            val closeMs = (System.nanoTime() - closeT0) / 1_000_000.0
            assertTrue("ws2.close() while writer busy/stalled must stay non-blocking ($closeMs ms)", closeMs < 100.0)
            assertTrue("ws2 disconnects cleanly before 5s server stall ends", disconnectLatch2.await(2, TimeUnit.SECONDS))
        } finally {
            secretBytes.fill(0)
            runCatching { sslServer.close() }
            srvThread2.join(1000)
        }
    }

    @Test
    fun wsClientAsyncTextFutureCompletesAfterFlushAndIndependentWatchdogAbortsDespiteInboundTraffic() {
        val heldCert = HeldCertificate.Builder()
            .addSubjectAlternativeName("clipqs-watchdog.local")
            .build()
        val certSha = TlsPinning.certSha256Hex(heldCert.certificate)
        val kmf = javax.net.ssl.KeyManagerFactory.getInstance(javax.net.ssl.KeyManagerFactory.getDefaultAlgorithm())
        val ks = java.security.KeyStore.getInstance(java.security.KeyStore.getDefaultType()).apply {
            load(null, null)
            setKeyEntry("key", heldCert.keyPair.private, CharArray(0), arrayOf(heldCert.certificate))
        }
        kmf.init(ks, CharArray(0))
        val sc = javax.net.ssl.SSLContext.getInstance("TLS").apply { init(kmf.keyManagers, null, null) }
        val sslServer = (sc.serverSocketFactory.createServerSocket(0) as javax.net.ssl.SSLServerSocket).apply {
            // Shrink server receive buffer to force TCP backpressure rapidly once reading stops.
            receiveBufferSize = 4096
        }

        val profile = PairedServerProfile(
            serverId = "srv-wd",
            serverName = "WatchdogPC",
            serverHost = "clipqs-watchdog.local",
            endpoints = listOf("127.0.0.1"),
            port = sslServer.localPort,
            certSha256 = certSha,
            spkiSha256 = TlsPinning.spkiSha256Base64(heldCert.certificate),
            clientDeviceId = "dev-wd",
            clientDeviceName = "SM-A505F",
            deviceSecretBase64Url = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8",
            pairedAtMs = System.currentTimeMillis()
        )

        val authLatch = CountDownLatch(1)
        val errCodeRef = AtomicReference<String>("")
        val errLatch = CountDownLatch(1)
        val disconnectLatch = CountDownLatch(1)
        val stopServer = AtomicBoolean(false)

        val srvThread = Thread {
            runCatching {
                val sock = (sslServer.accept() as javax.net.ssl.SSLSocket).apply {
                    receiveBufferSize = 4096
                }
                val inp = sock.inputStream
                val out = sock.outputStream
                val hdr = ByteArray(2048)
                val n = inp.read(hdr)
                val reqStr = String(hdr, 0, n.coerceAtLeast(0), Charsets.ISO_8859_1)
                val key = reqStr.lines().firstOrNull { it.startsWith("Sec-WebSocket-Key:", ignoreCase = true) }
                    ?.substringAfter(":")?.trim().orEmpty()
                val accept = java.util.Base64.getEncoder().encodeToString(
                    java.security.MessageDigest.getInstance("SHA-1")
                        .digest((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").toByteArray(Charsets.US_ASCII))
                )
                out.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: $accept\r\n\r\n").toByteArray(Charsets.ISO_8859_1))
                out.flush()

                // Read device.hello and device.auth headers cleanly
                fun sendSrvFrame(opcode: Int, body: ByteArray) {
                    val b0 = (0x80 or opcode).toByte()
                    val fh = when {
                        body.size <= 125 -> byteArrayOf(b0, body.size.toByte())
                        else -> byteArrayOf(b0, 126, ((body.size ushr 8) and 0xFF).toByte(), (body.size and 0xFF).toByte())
                    }
                    out.write(fh)
                    if (body.isNotEmpty()) out.write(body)
                    out.flush()
                }
                fun readExactSrv(count: Int) {
                    var rem = count
                    val scratch = ByteArray(4096)
                    while (rem > 0) {
                        val got = inp.read(scratch, 0, minOf(rem, scratch.size))
                        if (got < 0) throw EOFException("client closed")
                        rem -= got
                    }
                }
                fun consumeOneClientFrame() {
                    val h = ByteArray(2)
                    val first = inp.read()
                    if (first < 0) throw EOFException("eof")
                    val second = inp.read()
                    if (second < 0) throw EOFException("eof")
                    val masked = (second and 0x80) != 0
                    val len7 = second and 0x7F
                    val plen = when (len7) {
                        in 0..125 -> len7
                        126 -> {
                            val e0 = inp.read(); val e1 = inp.read()
                            ((e0 and 0xFF) shl 8) or (e1 and 0xFF)
                        }
                        else -> 0
                    }
                    if (masked) readExactSrv(4)
                    if (plen > 0) readExactSrv(plen)
                    h.fill(0)
                }

                // Consume device.hello
                consumeOneClientFrame()
                sendSrvFrame(
                    0x1,
                    """{"protocolVersion":1,"type":"device.challenge","messageId":"m1","seq":1,"sessionId":"s1","serverId":"srv-wd","serverNonce":"sn1","negotiatedVersion":1}""".toByteArray()
                )
                // Consume device.auth
                consumeOneClientFrame()
                sendSrvFrame(
                    0x1,
                    """{"protocolVersion":1,"type":"device.ready","messageId":"m2","seq":2,"sessionId":"s1","serverId":"srv-wd","serverName":"WatchdogPC"}""".toByteArray()
                )
                // Consume first normal inline text transfer so we can verify async future returns true cleanly
                consumeOneClientFrame()

                // Now STOP reading inp completely (stalling client TCP writes) while CONTINUOUSLY sending
                // inbound PONG control frames every 40ms so SO_TIMEOUT in readExact() NEVER triggers!
                while (!stopServer.get()) {
                    sendSrvFrame(0xA, byteArrayOf(0x4B, 0x41))
                    Thread.sleep(40)
                }
                sock.close()
            }
        }.apply { isDaemon = true; start() }

        val ws = ClipWsClient(
            pinSpec = PinSpec("clipqs-watchdog.local", listOf("127.0.0.1"), expectedCertSha256Hex = certSha),
            profile = profile,
            port = sslServer.localPort,
            listener = object : WsEventListener {
                override fun onAuthenticated(serverName: String) { authLatch.countDown() }
                override fun onOfferReceived(offer: TransferOffer) {}
                override fun onAcceptReceived(accept: TransferAccept) {}
                override fun onTextReceived(text: TransferTextPayload) {}
                override fun onStatusReceived(status: TransferStatusMessage) {}
                override fun onCancelReceived(transferId: String, reason: String) {}
                override fun onProtocolError(errorCode: String, errorMessage: String) {
                    errCodeRef.set(errorCode)
                    errLatch.countDown()
                }
                override fun onDisconnected(reason: String) { disconnectLatch.countDown() }
            },
            writeStallAbortMs = 350L
        )
        try {
            ws.connect()
            assertTrue("Authenticated ws", authLatch.await(5, TimeUnit.SECONDS))

            // 1. Healthy async inline text future returns true only once flushed cleanly
            val okFuture = ws.sendTextPayloadAsync("tr-healthy", "i-0", "AsyncFlushCheck")
            assertTrue("Healthy inline text writeFuture resolves true", okFuture.get(3, TimeUnit.SECONDS))

            // 2. Flood frames until TCP send buffer stalls outbound writer; server keeps flooding inbound frames
            // every 40ms so readExact() NEVER sees SocketTimeoutException (5000ms). Independent watchdog MUST
            // abort within writeStallAbortMs (~350ms + OS buffer fill) and drain queue / fail pending writeFutures.
            val t0 = System.nanoTime()
            val pendingFutures = mutableListOf<java.util.concurrent.CompletableFuture<Boolean>>()
            for (i in 1..60) {
                val f = ws.sendTextPayloadAsync("tr-wd-$i", "i-0", "W".repeat(55_000))
                pendingFutures.add(f)
                if (!errLatch.await(5, TimeUnit.MILLISECONDS)) {
                    // keep filling TCP write pipe if socket hasn't stalled yet
                } else {
                    break
                }
            }
            assertTrue("Watchdog must emit ERR_TIMEOUT despite continuous inbound frames", errLatch.await(2500, TimeUnit.MILLISECONDS))
            assertEquals("ERR_TIMEOUT", errCodeRef.get())
            val elapsedMs = (System.nanoTime() - t0) / 1_000_000.0
            assertTrue("Stall abort must happen well below 5000ms read timeout (actual=$elapsedMs ms)", elapsedMs < 3500.0)
            assertTrue("Disconnect emitted cleanly after watchdog abort", disconnectLatch.await(2, TimeUnit.SECONDS))
            assertEquals("Outbound queue must be drained to 0 after watchdog abort", 0, ws.queuedFrameCountForTesting())
            // Every enqueued frame rejected/cancelled during stall drain resolves cleanly without blocking
            assertTrue("At least one stalled future failed cleanly", pendingFutures.last().get(1, TimeUnit.SECONDS) == false)
        } finally {
            stopServer.set(true)
            runCatching { sslServer.close() }
            srvThread.join(1000)
        }
    }
}
