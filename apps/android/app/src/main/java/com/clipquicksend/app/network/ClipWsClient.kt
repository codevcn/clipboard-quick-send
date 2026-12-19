package com.clipquicksend.app.network

import com.clipquicksend.app.protocol.PairedServerProfile
import com.clipquicksend.app.protocol.ProtocolCodec
import com.clipquicksend.app.protocol.ProtocolConstants
import com.clipquicksend.app.protocol.ProtocolException
import com.clipquicksend.app.protocol.TransferAccept
import com.clipquicksend.app.protocol.TransferOffer
import com.clipquicksend.app.protocol.TransferProgress
import com.clipquicksend.app.protocol.TransferState
import com.clipquicksend.app.protocol.TransferStatusMessage
import com.clipquicksend.app.protocol.TransferTextPayload
import com.clipquicksend.app.security.PinSpec
import com.clipquicksend.app.security.TlsPinning
import okhttp3.OkHttpClient
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.ByteArrayOutputStream
import java.io.EOFException
import java.io.InputStream
import java.io.OutputStream
import java.net.SocketTimeoutException
import java.security.MessageDigest
import java.security.SecureRandom
import java.util.Base64
import java.util.UUID
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.CompletableFuture
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference
import javax.net.ssl.SSLSocket

interface WsEventListener {
    fun onAuthenticated(serverName: String)
    fun onOfferReceived(offer: TransferOffer)
    fun onAcceptReceived(accept: TransferAccept)
    fun onTextReceived(text: TransferTextPayload)
    fun onProgressReceived(progress: TransferProgress) {}
    fun onStatusReceived(status: TransferStatusMessage)
    fun onCancelReceived(transferId: String, reason: String)
    fun onProtocolError(errorCode: String, errorMessage: String)
    fun onDisconnected(reason: String)
}

interface WsTransport {
    fun connect()
    fun isAuthenticated(): Boolean
    fun sendOffer(offer: TransferOffer): Boolean
    fun sendAccept(transferId: String, transferToken: String, expiresAtMs: Long): Boolean
    fun sendTextPayload(transferId: String, itemId: String, text: String): Boolean
    fun sendTextPayloadAsync(transferId: String, itemId: String, text: String): CompletableFuture<Boolean> =
        CompletableFuture.completedFuture(sendTextPayload(transferId, itemId, text))
    fun sendStatus(
        transferId: String,
        state: TransferState,
        errorCode: String? = null,
        errorMessage: String? = null,
        appliedItemId: String? = null
    ): Boolean
    fun sendCancel(transferId: String, reason: String): Boolean
    fun close()
}

private object WsCloseReaper {
    private val executor = Executors.newCachedThreadPool { r ->
        Thread(r, "ClipQS-WSS-Close").apply { isDaemon = true }
    }

    fun closeAsync(handle: java.io.Closeable?) {
        if (handle == null) return
        executor.execute {
            runCatching { handle.close() }
        }
    }
}

/**
 * Bounded RFC-6455 TLS WebSocket control transport built directly on TlsPinning's pinned SSLSocket.
 * Enforces MAX_CONTROL_MESSAGE_BYTES (64 KiB) from frame header lengths BEFORE allocating payload
 * buffers or Strings, uses a non-blocking bounded outbound writer queue so UI/lifecycle callers never
 * block on stalled socket writes, and tracks the raw SSLSocket prior to connect()/handshake() so
 * close() aborts in-flight TCP/TLS establishment immediately.
 */
class ClipWsClient(
    private val pinSpec: PinSpec,
    private val profile: PairedServerProfile,
    private val port: Int,
    private val listener: WsEventListener,
    private val writeStallAbortMs: Long = DEFAULT_WRITE_STALL_ABORT_MS,
    private val keepalivePingIntervalMs: Long = DEFAULT_KEEPALIVE_PING_INTERVAL_MS
) : WsTransport {
    @Suppress("UNUSED_PARAMETER")
    constructor(
        ignoredClient: OkHttpClient,
        profile: PairedServerProfile,
        port: Int,
        listener: WsEventListener
    ) : this(
        PinSpec(
            expectedServerHost = profile.serverHost,
            resolvedIps = profile.endpoints,
            expectedCertSha256Hex = profile.certSha256,
            expectedSpkiSha256Base64 = profile.spkiSha256
        ),
        profile,
        port,
        listener
    )

    companion object {
        private const val MAX_OUTBOUND_QUEUE_FRAMES = 64
        private const val MAX_OUTBOUND_QUEUE_BYTES = 1024L * 1024L
        private const val READ_POLL_TIMEOUT_MS = 5_000
        private const val DEFAULT_KEEPALIVE_PING_INTERVAL_MS = 30_000L
        private const val DEFAULT_WRITE_STALL_ABORT_MS = 8_000L
    }

    private data class OutboundFrame(
        val opcode: Int,
        val payload: ByteArray,
        val writeFuture: CompletableFuture<Boolean>? = null
    )

    private val writeStallAbortNs = writeStallAbortMs.coerceAtLeast(50L) * 1_000_000L
    private val keepalivePingIntervalNs = keepalivePingIntervalMs.coerceAtLeast(500L) * 1_000_000L

    private val nextSeq = AtomicLong(1L)
    private var lastServerSeq = 0L
    private val seenServerMsgIds = LinkedHashSet<String>()
    private val closed = AtomicBoolean(false)
    private val authenticated = AtomicBoolean(false)
    private val disconnectedEmitted = AtomicBoolean(false)
    private val protocolErrorEmitted = AtomicBoolean(false)
    private val secureRandom = SecureRandom()

    private val socketRef = AtomicReference<java.io.Closeable?>(null)
    private val sslSocketRef = AtomicReference<SSLSocket?>(null)
    private val outStreamRef = AtomicReference<OutputStream?>(null)
    private val outboundQueue = ArrayBlockingQueue<OutboundFrame>(MAX_OUTBOUND_QUEUE_FRAMES)
    private val activeOutboundFrameRef = AtomicReference<OutboundFrame?>(null)
    private val queuedBytes = AtomicLong(0L)
    private val writingStartNs = AtomicLong(0L)
    private val watchdogStopLatch = CountDownLatch(1)
    private val writerLock = Any()

    @Volatile
    private var readerThread: Thread? = null
    @Volatile
    private var writerThread: Thread? = null
    @Volatile
    private var watchdogThread: Thread? = null
    @Volatile
    private var abortReasonRef: String? = null
    private var clientNonce: String = ""

    override fun connect() {
        val thread = Thread({
            runLoop()
        }, "ClipQS-WSS-$port").apply {
            isDaemon = true
        }
        readerThread = thread
        thread.start()
    }

    override fun isAuthenticated(): Boolean = authenticated.get() && !closed.get()

    internal fun queuedFrameCountForTesting(): Int = outboundQueue.size

    override fun sendOffer(offer: TransferOffer): Boolean {
        val full = offer.copy(
            messageId = UUID.randomUUID().toString(),
            seq = nextSeq.getAndIncrement()
        )
        return sendTextFrame(ProtocolCodec.makeTransferOffer(full).toString())
    }

    override fun sendAccept(transferId: String, transferToken: String, expiresAtMs: Long): Boolean {
        val json = ProtocolCodec.makeTransferAccept(
            messageId = UUID.randomUUID().toString(),
            seq = nextSeq.getAndIncrement(),
            transferId = transferId,
            transferToken = transferToken,
            expiresAtMs = expiresAtMs
        )
        return sendTextFrame(json.toString())
    }

    override fun sendTextPayload(transferId: String, itemId: String, text: String): Boolean {
        return sendTextPayloadInternal(transferId, itemId, text, null)
    }

    override fun sendTextPayloadAsync(transferId: String, itemId: String, text: String): CompletableFuture<Boolean> {
        val future = CompletableFuture<Boolean>()
        if (!sendTextPayloadInternal(transferId, itemId, text, future)) {
            future.complete(false)
        }
        return future
    }

    private fun sendTextPayloadInternal(
        transferId: String,
        itemId: String,
        text: String,
        writeFuture: CompletableFuture<Boolean>?
    ): Boolean {
        val raw = ProtocolCodec.makeTransferText(
            messageId = UUID.randomUUID().toString(),
            seq = nextSeq.getAndIncrement(),
            transferId = transferId,
            itemId = itemId,
            text = text
        ).toString()
        val utf8 = runCatching { ProtocolCodec.encodeStrictUtf8NoNul(raw) }.getOrNull() ?: return false
        if (utf8.size.toLong() > ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES) {
            return false
        }
        return enqueueFrame(0x1, utf8, writeFuture)
    }

    override fun sendStatus(
        transferId: String,
        state: TransferState,
        errorCode: String?,
        errorMessage: String?,
        appliedItemId: String?
    ): Boolean {
        val json = ProtocolCodec.makeTransferStatus(
            messageId = UUID.randomUUID().toString(),
            seq = nextSeq.getAndIncrement(),
            transferId = transferId,
            state = state,
            errorCode = errorCode,
            errorMessage = errorMessage,
            appliedItemId = appliedItemId
        )
        return sendTextFrame(json.toString())
    }

    override fun sendCancel(transferId: String, reason: String): Boolean {
        val json = ProtocolCodec.makeTransferCancel(
            messageId = UUID.randomUUID().toString(),
            seq = nextSeq.getAndIncrement(),
            transferId = transferId,
            reason = reason
        )
        return sendTextFrame(json.toString())
    }

    override fun close() {
        abortNow("Ứng dụng đóng kết nối")
    }

    private fun abortNow(reason: String, errorCode: String? = null) {
        if (closed.compareAndSet(false, true)) {
            abortReasonRef = reason
            authenticated.set(false)
            drainOutboundQueue()
            watchdogStopLatch.countDown()
            val rawHandle = socketRef.getAndSet(null)
            val sslSock = sslSocketRef.getAndSet(null)
            outStreamRef.set(null)
            writerThread?.interrupt()
            readerThread?.interrupt()
            WsCloseReaper.closeAsync(rawHandle)
            WsCloseReaper.closeAsync(sslSock)
            if (errorCode != null && protocolErrorEmitted.compareAndSet(false, true)) {
                listener.onProtocolError(errorCode, reason)
            }
            if (readerThread == null && disconnectedEmitted.compareAndSet(false, true)) {
                listener.onDisconnected(reason)
            }
        }
    }

    private fun drainOutboundQueue() {
        synchronized(writerLock) {
            while (true) {
                val frame = outboundQueue.poll() ?: break
                frame.writeFuture?.complete(false)
            }
            activeOutboundFrameRef.getAndSet(null)?.writeFuture?.complete(false)
            queuedBytes.set(0L)
        }
    }

    private fun sendTextFrame(text: String): Boolean {
        val utf8 = runCatching { ProtocolCodec.encodeStrictUtf8NoNul(text) }.getOrNull() ?: return false
        if (utf8.size.toLong() > ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES) {
            return false
        }
        return enqueueFrame(0x1, utf8, null)
    }

    private fun enqueueFrame(
        opcode: Int,
        payload: ByteArray,
        writeFuture: CompletableFuture<Boolean>? = null
    ): Boolean {
        if (closed.get() || payload.size > 65535) {
            writeFuture?.complete(false)
            return false
        }
        synchronized(writerLock) {
            if (closed.get() || outStreamRef.get() == null) {
                writeFuture?.complete(false)
                return false
            }
            val addBytes = payload.size.toLong()
            if (queuedBytes.get() + addBytes > MAX_OUTBOUND_QUEUE_BYTES) {
                writeFuture?.complete(false)
                return false
            }
            if (!outboundQueue.offer(OutboundFrame(opcode, payload, writeFuture))) {
                writeFuture?.complete(false)
                return false
            }
            queuedBytes.addAndGet(addBytes)
            return true
        }
    }

    private fun writeFrameOnWorker(out: OutputStream, opcode: Int, payload: ByteArray): Boolean {
        return try {
            val maskKey = ByteArray(4).apply { secureRandom.nextBytes(this) }
            val len = payload.size
            val header = when {
                len <= 125 -> byteArrayOf((0x80 or opcode).toByte(), (0x80 or len).toByte())
                len <= 65535 -> byteArrayOf(
                    (0x80 or opcode).toByte(),
                    (0x80 or 126).toByte(),
                    ((len ushr 8) and 0xFF).toByte(),
                    (len and 0xFF).toByte()
                )
                else -> return false
            }
            val masked = ByteArray(len)
            for (i in 0 until len) {
                masked[i] = (payload[i].toInt() xor maskKey[i and 3].toInt()).toByte()
            }
            writingStartNs.set(System.nanoTime())
            out.write(header)
            out.write(maskKey)
            out.write(masked)
            out.flush()
            writingStartNs.set(0L)
            true
        } catch (_: Exception) {
            writingStartNs.set(0L)
            false
        }
    }

    private fun startWriterLoop(out: OutputStream) {
        val t = Thread({
            try {
                while (!closed.get() && !Thread.currentThread().isInterrupted) {
                    val frame = try {
                        outboundQueue.take()
                    } catch (_: InterruptedException) {
                        break
                    }
                    queuedBytes.addAndGet(-frame.payload.size.toLong())
                    if (closed.get()) {
                        frame.writeFuture?.complete(false)
                        break
                    }
                    activeOutboundFrameRef.set(frame)
                    val ok = writeFrameOnWorker(out, frame.opcode, frame.payload)
                    activeOutboundFrameRef.compareAndSet(frame, null)
                    val writtenCleanly = ok && !closed.get()
                    frame.writeFuture?.complete(writtenCleanly)
                    if (!ok) {
                        abortNow("Gửi khung WebSocket thất bại")
                        break
                    }
                }
            } finally {
                writingStartNs.set(0L)
                activeOutboundFrameRef.getAndSet(null)?.writeFuture?.complete(false)
            }
        }, "ClipQS-WSS-Tx-$port").apply {
            isDaemon = true
        }
        writerThread = t
        t.start()
        startWriteWatchdog()
    }

    private fun startWriteWatchdog() {
        val pollMs = (writeStallAbortMs / 4L).coerceIn(25L, 250L)
        val wd = Thread({
            try {
                while (!closed.get() && !Thread.currentThread().isInterrupted) {
                    if (watchdogStopLatch.await(pollMs, TimeUnit.MILLISECONDS)) {
                        break
                    }
                    val wsNs = writingStartNs.get()
                    if (wsNs != 0L && (System.nanoTime() - wsNs) >= writeStallAbortNs) {
                        abortNow("WebSocket write stalled on slow peer", errorCode = "ERR_TIMEOUT")
                        break
                    }
                }
            } catch (_: InterruptedException) {
            }
        }, "ClipQS-WSS-Wd-$port").apply {
            isDaemon = true
        }
        watchdogThread = wd
        wd.start()
    }

    private fun runLoop() {
        var disconnectReason = "Kết nối đã đóng"
        try {
            val targetIp = pinSpec.resolvedIps.firstOrNull { it.isNotBlank() }
                ?: profile.endpoints.firstOrNull { it.isNotBlank() }
                ?: throw ProtocolException("ERR_INTERNAL", "Missing pinned endpoint IP")
            val socket = TlsPinning.createPinnedVerifiedSocket(
                spec = pinSpec,
                endpointIp = targetIp,
                port = port,
                connectTimeoutMs = 8_000,
                soTimeoutMs = READ_POLL_TIMEOUT_MS,
                onAbortHandleCreated = { rawHandle ->
                    socketRef.set(rawHandle)
                    if (closed.get()) {
                        WsCloseReaper.closeAsync(rawHandle)
                    }
                }
            )
            sslSocketRef.set(socket)
            if (closed.get()) {
                WsCloseReaper.closeAsync(socketRef.getAndSet(null))
                WsCloseReaper.closeAsync(socket)
                return
            }

            val rawOut = BufferedOutputStream(socket.outputStream, 8192)
            performWebSocketUpgrade(socket.inputStream, rawOut)
            if (closed.get()) return

            outStreamRef.set(rawOut)
            startWriterLoop(rawOut)

            val bufferedInp = BufferedInputStream(socket.inputStream, 8192)
            clientNonce = ProtocolCodec.base64UrlEncodeNoPadding(ByteArray(16).apply { secureRandom.nextBytes(this) })
            val hello = ProtocolCodec.makeDeviceHello(
                messageId = UUID.randomUUID().toString(),
                seq = nextSeq.getAndIncrement(),
                deviceId = profile.clientDeviceId,
                deviceName = profile.clientDeviceName,
                clientNonce = clientNonce
            )
            if (!sendTextFrame(hello.toString())) {
                throw ProtocolException("ERR_INTERNAL", "Failed sending device.hello")
            }

            readFramesLoop(bufferedInp)
        } catch (pe: ProtocolException) {
            disconnectReason = pe.message
            if (!closed.get() && protocolErrorEmitted.compareAndSet(false, true)) {
                listener.onProtocolError(pe.errorCode, pe.message)
            }
        } catch (e: Exception) {
            if (!closed.get()) {
                disconnectReason = e.message ?: "Mất kết nối TLS/WSS"
            }
        } finally {
            authenticated.set(false)
            closed.set(true)
            watchdogStopLatch.countDown()
            drainOutboundQueue()
            val rawHandle = socketRef.getAndSet(null)
            val sslSock = sslSocketRef.getAndSet(null)
            outStreamRef.set(null)
            writerThread?.interrupt()
            WsCloseReaper.closeAsync(rawHandle)
            WsCloseReaper.closeAsync(sslSock)
            if (disconnectedEmitted.compareAndSet(false, true)) {
                listener.onDisconnected(abortReasonRef ?: disconnectReason)
            }
        }
    }

    private fun performWebSocketUpgrade(inp: InputStream, out: OutputStream) {
        val nonceKeyBytes = ByteArray(16).apply { secureRandom.nextBytes(this) }
        val wsKey = Base64.getEncoder().encodeToString(nonceKeyBytes)
        val reqText = buildString {
            append("GET /v1/ws HTTP/1.1\r\n")
            append("Host: ${profile.serverHost}:$port\r\n")
            append("Upgrade: websocket\r\n")
            append("Connection: Upgrade\r\n")
            append("Sec-WebSocket-Key: $wsKey\r\n")
            append("Sec-WebSocket-Version: 13\r\n\r\n")
        }
        out.write(reqText.toByteArray(Charsets.US_ASCII))
        out.flush()

        val hdrBuf = ByteArrayOutputStream(512)
        var tail = 0
        while (hdrBuf.size() < 16_384) {
            val b = inp.read()
            if (b < 0) throw EOFException("Server closed during WSS upgrade")
            hdrBuf.write(b)
            tail = ((tail shl 8) or (b and 0xFF))
            if (tail == 0x0D0A0D0A) break
        }
        if (tail != 0x0D0A0D0A) {
            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "WSS handshake header exceeded 16 KiB")
        }
        val hdrLines = hdrBuf.toByteArray().toString(Charsets.ISO_8859_1).split("\r\n")
        val statusLine = hdrLines.firstOrNull().orEmpty()
        if (!statusLine.startsWith("HTTP/1.1 101")) {
            throw ProtocolException("ERR_UNAUTHORIZED", "WebSocket upgrade rejected: $statusLine")
        }
        var acceptHeader: String? = null
        for (line in hdrLines.drop(1)) {
            val idx = line.indexOf(':')
            if (idx > 0 && line.substring(0, idx).trim().equals("Sec-WebSocket-Accept", ignoreCase = true)) {
                acceptHeader = line.substring(idx + 1).trim()
            }
        }
        val expectedAccept = Base64.getEncoder().encodeToString(
            MessageDigest.getInstance("SHA-1")
                .digest((wsKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").toByteArray(Charsets.US_ASCII))
        )
        if (acceptHeader != expectedAccept) {
            throw ProtocolException("ERR_UNAUTHORIZED", "Invalid Sec-WebSocket-Accept header")
        }
    }

    private fun readExact(inp: InputStream, buf: ByteArray, offset: Int, len: Int) {
        var off = offset
        var lastKeepaliveNs = System.nanoTime()
        while (off < offset + len) {
            if (closed.get()) throw EOFException("Closed")
            val r = try {
                inp.read(buf, off, offset + len - off)
            } catch (ste: SocketTimeoutException) {
                if (closed.get()) throw ste
                val wsNs = writingStartNs.get()
                if (wsNs != 0L && (System.nanoTime() - wsNs) >= writeStallAbortNs) {
                    throw ProtocolException("ERR_TIMEOUT", "WebSocket write stalled on slow peer")
                }
                if (authenticated.get()) {
                    val nowNs = System.nanoTime()
                    if (nowNs - lastKeepaliveNs >= keepalivePingIntervalNs) {
                        lastKeepaliveNs = nowNs
                        enqueueFrame(0x9, byteArrayOf(0x43, 0x51), null)
                    }
                    continue
                }
                throw ste
            }
            if (r < 0) throw EOFException("Stream ended cleanly")
            off += r
        }
    }

    private fun readFramesLoop(inp: InputStream) {
        val hdr2 = ByteArray(2)
        val ext2 = ByteArray(2)
        val ext8 = ByteArray(8)
        val maskBuf = ByteArray(4)
        val fragOut = ByteArrayOutputStream()
        var fragOpcode = -1

        while (!closed.get()) {
            readExact(inp, hdr2, 0, 2)
            val b0 = hdr2[0].toInt() and 0xFF
            val b1 = hdr2[1].toInt() and 0xFF
            val fin = (b0 and 0x80) != 0
            val rsv = b0 and 0x70
            val opcode = b0 and 0x0F
            val masked = (b1 and 0x80) != 0
            val len7 = b1 and 0x7F

            if (rsv != 0) {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Reserved WS RSV/compression bits disallowed")
            }

            val payloadLen: Long = when (len7) {
                in 0..125 -> len7.toLong()
                126 -> {
                    readExact(inp, ext2, 0, 2)
                    (((ext2[0].toInt() and 0xFF) shl 8) or (ext2[1].toInt() and 0xFF)).toLong()
                }
                else -> {
                    readExact(inp, ext8, 0, 8)
                    var v = 0L
                    for (k in 0..7) {
                        v = (v shl 8) or (ext8[k].toLong() and 0xFFL)
                    }
                    v
                }
            }

            if (opcode >= 0x8) {
                if (!fin || payloadLen < 0L || payloadLen > 125L) {
                    throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid WS control frame header")
                }
                if (masked) readExact(inp, maskBuf, 0, 4)
                val ctrlBytes = ByteArray(payloadLen.toInt())
                if (ctrlBytes.isNotEmpty()) {
                    readExact(inp, ctrlBytes, 0, ctrlBytes.size)
                    if (masked) {
                        for (i in ctrlBytes.indices) {
                            ctrlBytes[i] = (ctrlBytes[i].toInt() xor maskBuf[i and 3].toInt()).toByte()
                        }
                    }
                }
                when (opcode) {
                    0x8 -> return
                    0x9 -> enqueueFrame(0xA, ctrlBytes)
                    0xA -> Unit
                    else -> throw ProtocolException("ERR_MALFORMED_MESSAGE", "Unsupported WS control opcode=$opcode")
                }
                continue
            }

            if (payloadLen < 0L ||
                payloadLen > ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES ||
                fragOut.size().toLong() + payloadLen > ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES
            ) {
                throw ProtocolException(
                    "ERR_PAYLOAD_TOO_LARGE",
                    "Control frame exceeded 64 KiB limit ($payloadLen bytes) before buffering"
                )
            }

            if (masked) readExact(inp, maskBuf, 0, 4)
            val chunk = ByteArray(payloadLen.toInt())
            if (chunk.isNotEmpty()) {
                readExact(inp, chunk, 0, chunk.size)
                if (masked) {
                    for (i in chunk.indices) {
                        chunk[i] = (chunk[i].toInt() xor maskBuf[i and 3].toInt()).toByte()
                    }
                }
            }

            when (opcode) {
                0x1, 0x2 -> {
                    if (fragOpcode != -1) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Interleaved WS frame during fragmentation")
                    }
                    if (opcode == 0x2) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Binary WS frames rejected on control channel")
                    }
                    if (fin) {
                        val text = ProtocolCodec.decodeStrictUtf8NoNul(chunk)
                        handleIncomingJson(text)
                    } else {
                        fragOpcode = opcode
                        fragOut.reset()
                        fragOut.write(chunk)
                    }
                }
                0x0 -> {
                    if (fragOpcode == -1) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Unexpected WS continuation frame")
                    }
                    fragOut.write(chunk)
                    if (fin) {
                        val fullBytes = fragOut.toByteArray()
                        fragOut.reset()
                        fragOpcode = -1
                        val text = ProtocolCodec.decodeStrictUtf8NoNul(fullBytes)
                        handleIncomingJson(text)
                    }
                }
                else -> throw ProtocolException("ERR_MALFORMED_MESSAGE", "Unsupported WS opcode=$opcode")
            }
        }
    }

    @Synchronized
    private fun handleIncomingJson(rawText: String) {
        if (closed.get()) return
        try {
            val (obj, type, idSeq) = ProtocolCodec.parseEnvelope(rawText)
            val (msgId, seq) = idSeq
            if (seq <= lastServerSeq || seenServerMsgIds.contains(msgId)) {
                throw ProtocolException("ERR_REPLAY_DETECTED", "Replay seq/messageId from peer")
            }
            lastServerSeq = seq
            if (seenServerMsgIds.size >= 512) {
                val iter = seenServerMsgIds.iterator()
                if (iter.hasNext()) {
                    iter.next()
                    iter.remove()
                }
            }
            seenServerMsgIds.add(msgId)

            when (type) {
                "device.challenge" -> {
                    val ch = ProtocolCodec.parseDeviceChallenge(obj)
                    if (ch.serverId != profile.serverId) {
                        throw ProtocolException("ERR_UNAUTHORIZED", "Mismatched serverId in device.challenge")
                    }
                    val secretBytes = ProtocolCodec.base64UrlDecode(profile.deviceSecretBase64Url)
                    val transcript = ProtocolCodec.buildAuthTranscript(
                        sessionId = ch.sessionId,
                        serverNonce = ch.serverNonce,
                        clientNonce = clientNonce,
                        deviceId = profile.clientDeviceId,
                        serverId = profile.serverId
                    )
                    val proof = ProtocolCodec.computeAuthProofBase64Url(secretBytes, transcript)
                    secretBytes.fill(0)
                    val authJson = ProtocolCodec.makeDeviceAuth(
                        messageId = UUID.randomUUID().toString(),
                        seq = nextSeq.getAndIncrement(),
                        sessionId = ch.sessionId,
                        authProofBase64Url = proof
                    )
                    sendTextFrame(authJson.toString())
                }
                "device.ready" -> {
                    val ready = ProtocolCodec.parseDeviceReady(obj)
                    if (ready.serverId != profile.serverId) {
                        throw ProtocolException("ERR_UNAUTHORIZED", "Mismatched serverId in device.ready")
                    }
                    authenticated.set(true)
                    listener.onAuthenticated(ready.serverName)
                }
                "transfer.offer" -> {
                    val offer = ProtocolCodec.parseTransferOffer(obj)
                    listener.onOfferReceived(offer)
                }
                "transfer.accept" -> {
                    val tid = obj.opt("transferId") as? String
                    val tok = obj.opt("transferToken") as? String
                    val exp = (obj.opt("expiresAtMs") as? Number)?.toLong() ?: -1L
                    if (!ProtocolCodec.isValidIdentifier(tid) || tok.isNullOrBlank() || exp <= 0L) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transfer.accept fields")
                    }
                    listener.onAcceptReceived(
                        TransferAccept(
                            transferId = tid!!,
                            transferToken = tok,
                            expiresAtMs = exp
                        )
                    )
                }
                "transfer.text" -> {
                    val tid = obj.opt("transferId") as? String
                    val iid = obj.opt("itemId") as? String
                    val textVal = obj.opt("text") as? String
                    if (!ProtocolCodec.isValidIdentifier(tid) || !ProtocolCodec.isValidItemId(iid) || textVal == null) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transfer.text fields")
                    }
                    listener.onTextReceived(
                        TransferTextPayload(
                            transferId = tid!!,
                            itemId = iid!!,
                            text = textVal
                        )
                    )
                }
                "transfer.progress" -> {
                    val prog = ProtocolCodec.parseTransferProgress(obj)
                    listener.onProgressReceived(prog)
                }
                "transfer.status" -> {
                    val tid = obj.opt("transferId") as? String
                    val stateWire = obj.opt("state") as? String
                    val state = stateWire?.let { TransferState.fromWire(it) }
                        ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Unknown transfer state")
                    if (!ProtocolCodec.isValidIdentifier(tid)) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transferId in transfer.status")
                    }
                    listener.onStatusReceived(
                        TransferStatusMessage(
                            transferId = tid!!,
                            state = state,
                            errorCode = (obj.opt("errorCode") as? String)?.takeIf { it.isNotBlank() },
                            errorMessage = (obj.opt("errorMessage") as? String)?.takeIf { it.isNotBlank() },
                            appliedItemId = (obj.opt("appliedItemId") as? String)?.takeIf { it.isNotBlank() }
                        )
                    )
                }
                "transfer.cancel" -> {
                    val tid = obj.opt("transferId") as? String
                    if (!ProtocolCodec.isValidIdentifier(tid)) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transferId in transfer.cancel")
                    }
                    listener.onCancelReceived(
                        transferId = tid!!,
                        reason = (obj.opt("reason") as? String)?.takeIf { it.isNotBlank() } ?: "Đã hủy từ máy tính"
                    )
                }
                "ping" -> {
                    val pong = JSONObject().apply {
                        put("protocolVersion", 1)
                        put("type", "pong")
                        put("messageId", UUID.randomUUID().toString())
                        put("seq", nextSeq.getAndIncrement())
                        put("timestampMs", obj.optLong("timestampMs", System.currentTimeMillis()))
                    }
                    sendTextFrame(pong.toString())
                }
                "error" -> {
                    val err = ProtocolCodec.parseErrorMessage(obj)
                    listener.onProtocolError(err.errorCode, err.errorMessage)
                }
                else -> {
                    throw ProtocolException("ERR_MALFORMED_MESSAGE", "Unsupported message type=$type")
                }
            }
        } catch (e: ProtocolException) {
            listener.onProtocolError(e.errorCode, e.message)
        } catch (e: Exception) {
            listener.onProtocolError("ERR_MALFORMED_MESSAGE", e.message ?: "Lỗi đọc bản tin")
        }
    }
}
