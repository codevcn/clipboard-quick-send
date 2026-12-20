package com.clipquicksend.app.transfer

import android.content.Context
import android.net.Uri
import android.os.Handler
import android.os.Looper
import com.clipquicksend.app.clipboard.CapturedClipRef
import com.clipquicksend.app.clipboard.ClipboardRepository
import com.clipquicksend.app.clipboard.PreparedIncomingClip
import com.clipquicksend.app.clipboard.StagedOutgoingBatch
import com.clipquicksend.app.clipboard.StagedOutgoingItem
import com.clipquicksend.app.discovery.MdnsDiscoveryManager
import com.clipquicksend.app.media.MediaStoreImageSaver
import com.clipquicksend.app.network.ClipHttpClient
import com.clipquicksend.app.network.ClipWsClient
import com.clipquicksend.app.network.WsEventListener
import com.clipquicksend.app.network.WsTransport
import com.clipquicksend.app.protocol.ClipboardItemMeta
import com.clipquicksend.app.protocol.DiscoveredServer
import com.clipquicksend.app.protocol.ItemKind
import com.clipquicksend.app.protocol.PairedServerProfile
import com.clipquicksend.app.protocol.PayloadTransport
import com.clipquicksend.app.protocol.ProtocolCodec
import com.clipquicksend.app.protocol.ProtocolConstants
import com.clipquicksend.app.protocol.ProtocolException
import com.clipquicksend.app.protocol.TransferAccept
import com.clipquicksend.app.protocol.TransferDirection
import com.clipquicksend.app.protocol.TransferOffer
import com.clipquicksend.app.protocol.TransferState
import com.clipquicksend.app.protocol.TransferStatusMessage
import com.clipquicksend.app.protocol.TransferTextPayload
import com.clipquicksend.app.security.AndroidAppSettings
import com.clipquicksend.app.security.KeystoreTrustStore
import com.clipquicksend.app.security.PinSpec
import com.clipquicksend.app.security.TlsPinning
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.TimeoutCancellationException
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withTimeout
import okhttp3.Call
import okhttp3.OkHttpClient
import java.io.Closeable
import java.io.File
import java.util.Collections
import java.util.EnumMap
import java.util.UUID
import java.util.concurrent.CompletableFuture
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicReference
import kotlin.coroutines.resume

enum class ConnectionStatus {
    NOT_PAIRED,
    DISCOVERING_OR_CONNECTING,
    CONNECTED,
    OFFLINE
}

data class PendingIncomingConfirmation(
    val transferId: String,
    val itemMeta: ClipboardItemMeta,
    val inlineText: String?,
    val downloadedFile: File?
)

data class ReceivedImagePreview(
    val contentUri: Uri,
    val mimeType: String,
    val sizeBytes: Long,
    val providerFileName: String,
    val alreadyAutoSaved: Boolean = false
)

data class PendingBackgroundClip(
    val transferId: String,
    val serverName: String,
    val itemMeta: ClipboardItemMeta,
    val prepared: PreparedIncomingClip,
    val autoSavedDisplayName: String?,
    val receivedAtMs: Long
)

data class MainUiState(
    val connectionStatus: ConnectionStatus = ConnectionStatus.NOT_PAIRED,
    val serverName: String? = null,
    val connectionSubtitle: String = "Bấm Quét QR trên màn hình máy tính để kết nối lần đầu.",
    val transferState: TransferState = TransferState.IDLE,
    val transferMessage: String = "Sẵn sàng gửi hoặc nhận clipboard.",
    val lastTransferId: String? = null,
    val isTransferActive: Boolean = false,
    val progressPercent: Int = 0,
    val pendingConfirmation: PendingIncomingConfirmation? = null,
    val lastReceivedImage: ReceivedImagePreview? = null,
    val backgroundReceiveEnabled: Boolean = false,
    val hasPendingBackgroundClip: Boolean = false,
    val toastOrError: String? = null
)

class TransferController(context: Context) {

    private class TransferContext(
        val transferId: String,
        val generation: Long,
        val wsGeneration: Long,
        val direction: TransferDirection,
        val cancelled: AtomicBoolean = AtomicBoolean(false),
        val terminated: AtomicBoolean = AtomicBoolean(false),
        val allBytesSent: AtomicBoolean = AtomicBoolean(false),
        val allItemsDelivered: AtomicBoolean = AtomicBoolean(false),
        @Volatile var wireState: TransferState = TransferState.OFFERED,
        val expectedFgGen: Long = 0L,
        val expectedBgGen: Long = 0L,
        val allowBackground: Boolean = false,
        @Volatile var workerActive: Boolean = false,
        @Volatile var activeWorkerToken: Long = 0L,
        @Volatile var workerDoneLatch: CountDownLatch? = null,
        @Volatile var job: Job? = null,
        val acceptDeferred: CompletableDeferred<TransferAccept>? = null,
        var incomingOffer: TransferOffer? = null,
        val deferredStatusesByState: EnumMap<TransferState, TransferStatusMessage> = EnumMap(TransferState::class.java),
        var deferredMaxRank: Int = 0,
        var deferredUpdateCount: Int = 0,
        val calls: MutableSet<Call> = Collections.synchronizedSet(HashSet()),
        val resources: MutableSet<Closeable> = Collections.synchronizedSet(HashSet()),
        @Volatile var stagingBatch: StagedOutgoingBatch? = null,
        @Volatile var pendingConfirmation: PendingIncomingConfirmation? = null,
        @Volatile var pendingAwaitingConfirmation: PendingIncomingConfirmation? = null,
        @Volatile var pendingAwaitingClient: WsTransport? = null,
        @Volatile var preparedClip: PreparedIncomingClip? = null,
        @Volatile var pendingCompletionMessage: String? = null,
        @Volatile var pendingPostCleanupAction: (() -> Unit)? = null
    ) {
        fun registerResource(resource: Closeable) {
            resources.add(resource)
            if (cancelled.get() || terminated.get()) {
                runCatching { resource.close() }
            }
        }

        fun unregisterResource(resource: Closeable) {
            resources.remove(resource)
        }

        fun cancelCallsSync() {
            val callSnap = synchronized(calls) { calls.toList() }
            for (c in callSnap) {
                runCatching { c.cancel() }
            }
        }

        fun closeTrackedResources() {
            cancelCallsSync()
            val resSnap = synchronized(resources) {
                val copy = resources.toList()
                resources.clear()
                copy
            }
            for (r in resSnap) {
                runCatching { r.close() }
            }
        }
    }

    private val appContext = context.applicationContext
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private val mainHandler = Handler(Looper.getMainLooper())
    private val cleanupExecutor = Executors.newCachedThreadPool { r ->
        Thread(r, "ClipQS-Cleanup").apply { isDaemon = true }
    }

    val trustStore = KeystoreTrustStore(appContext)
    private val clipboardRepo = ClipboardRepository(appContext)
    private val httpClient = ClipHttpClient()

    private val _uiState = MutableStateFlow(MainUiState())
    val uiState: StateFlow<MainUiState> = _uiState.asStateFlow()

    private var mdnsManager: MdnsDiscoveryManager? = null
    private var discoveredServers: List<DiscoveredServer> = emptyList()

    @Volatile
    var hasWindowFocus: Boolean = false

    @Volatile
    var onBackgroundClipReady: ((PendingBackgroundClip) -> Unit)? = null

    @Volatile
    var onBackgroundClipConsumed: (() -> Unit)? = null

    @Volatile
    private var isInForeground: Boolean = false

    @Volatile
    private var cachedBgReceiveEnabled: Boolean = false

    @Volatile
    private var cachedPaired: Boolean = false

    private var pendingBackgroundClip: PendingBackgroundClip? = null

    private var pinnedHttpClient: OkHttpClient? = null
    private var activeProfile: PairedServerProfile? = null
    private var activePort: Int = ProtocolConstants.DEFAULT_PORT
    private var wsClient: WsTransport? = null
    private var activeWsGeneration: Long = 0L
    internal var wsFactory: (PinSpec, PairedServerProfile, Int, WsEventListener) -> WsTransport =
        { spec, profile, port, listener -> ClipWsClient(spec, profile, port, listener) }
    private var connectJob: Job? = null
    private var pairingJob: Job? = null

    private val stateLock = Any()
    @Volatile
    private var foregroundGeneration: Long = 0L
    @Volatile
    private var backgroundSessionGeneration: Long = 0L
    private var transferGenerationSeq: Long = 0L
    private var workerTokenSeq: Long = 0L
    private var activeCtx: TransferContext? = null
    private var retiringCtx: TransferContext? = null
    private val inFlightWorkerCount = AtomicInteger(0)
    private var pendingConfirmation: PendingIncomingConfirmation? = null
    private data class PendingOutgoingShare(
        val batch: StagedOutgoingBatch,
        val createdAtMs: Long,
        val expectedFgGen: Long
    )
    private var pendingShare: PendingOutgoingShare? = null
    private var pendingShareStageJob: Job? = null
    private var pendingShareTimeoutJob: Job? = null
    private val recentCompletedIds = LinkedHashSet<String>()
    private val activeHttpCalls = Collections.synchronizedSet(HashSet<Call>())

    @androidx.annotation.VisibleForTesting
    @Volatile
    internal var stagingTimeoutMs: Long = 30_000L

    @androidx.annotation.VisibleForTesting
    @Volatile
    internal var deferFutureResumeHookForTesting: ((() -> Unit) -> Unit)? = null

    @androidx.annotation.VisibleForTesting
    @Volatile
    internal var onAfterAwaitingSelectionPublishedForTesting: ((String) -> Unit)? = null

    @androidx.annotation.VisibleForTesting
    @Volatile
    internal var onBeforeApplyCommitForTesting: ((String) -> Unit)? = null

    @androidx.annotation.VisibleForTesting
    @Volatile
    internal var onAfterStagingBeforeContextAssignForTesting: ((String) -> Unit)? = null

    private val registerHttpCall: (Call) -> Unit = { call -> activeHttpCalls.add(call) }
    private val unregisterHttpCall: (Call) -> Unit = { call -> activeHttpCalls.remove(call) }

    private fun cancelAllActiveHttpCalls() {
        val snapshot = synchronized(activeHttpCalls) { activeHttpCalls.toList() }
        for (c in snapshot) {
            runCatching { c.cancel() }
        }
    }

    private inline fun updateStateIfActive(
        expectedTid: String,
        expectedGen: Long,
        transform: (MainUiState) -> MainUiState
    ) {
        synchronized(stateLock) {
            val ctx = activeCtx ?: return
            if (ctx.transferId == expectedTid && ctx.generation == expectedGen) {
                _uiState.value = transform(_uiState.value)
            }
        }
    }

    init {
        clipboardRepo.purgeOrphanStaging()
        cachedBgReceiveEnabled = trustStore.loadSettings().backgroundReceiveEnabled
        cachedPaired = trustStore.loadPairedServer() != null
        refreshInitialState()
    }

    fun isConnected(): Boolean = synchronized(stateLock) {
        wsClient?.isAuthenticated() == true
    }

    fun isBackgroundReceiveActive(): Boolean = cachedBgReceiveEnabled && cachedPaired

    private fun isIncomingValidLocked(ctx: TransferContext): Boolean {
        if (ctx.cancelled.get() || ctx.terminated.get()) return false
        return if (ctx.allowBackground) {
            cachedBgReceiveEnabled && cachedPaired && backgroundSessionGeneration == ctx.expectedBgGen
        } else {
            foregroundGeneration == ctx.expectedFgGen
        }
    }

    fun refreshInitialState() {
        val profile = trustStore.loadPairedServer()
        cachedPaired = profile != null
        cachedBgReceiveEnabled = trustStore.loadSettings().backgroundReceiveEnabled
        if (profile == null) {
            _uiState.value = MainUiState(
                connectionStatus = ConnectionStatus.NOT_PAIRED,
                serverName = null,
                connectionSubtitle = "Bấm Quét QR trên màn hình máy tính để kết nối lần đầu.",
                backgroundReceiveEnabled = cachedBgReceiveEnabled,
                hasPendingBackgroundClip = synchronized(stateLock) { pendingBackgroundClip != null }
            )
        } else {
            _uiState.value = MainUiState(
                connectionStatus = ConnectionStatus.DISCOVERING_OR_CONNECTING,
                serverName = profile.serverName,
                connectionSubtitle = "Đang kết nối tới ${profile.serverName}...",
                backgroundReceiveEnabled = cachedBgReceiveEnabled,
                hasPendingBackgroundClip = synchronized(stateLock) { pendingBackgroundClip != null }
            )
        }
    }

    fun onForegroundStart() {
        val gen = synchronized(stateLock) {
            isInForeground = true
            cachedBgReceiveEnabled = trustStore.loadSettings().backgroundReceiveEnabled
            cachedPaired = trustStore.loadPairedServer() != null
            ++foregroundGeneration
        }
        _uiState.value = _uiState.value.copy(
            backgroundReceiveEnabled = cachedBgReceiveEnabled,
            hasPendingBackgroundClip = synchronized(stateLock) { pendingBackgroundClip != null }
        )
        if (mdnsManager == null) {
            mdnsManager = MdnsDiscoveryManager(appContext) { list ->
                val allowMdnsCallback = isInForeground || (isBackgroundReceiveActive() && !isConnected())
                if (!allowMdnsCallback) return@MdnsDiscoveryManager
                if (isInForeground && foregroundGeneration != gen) return@MdnsDiscoveryManager
                discoveredServers = list
                val prof = trustStore.loadPairedServer()
                if (prof != null && wsClient?.isAuthenticated() != true && connectJob?.isActive != true) {
                    connectIfPaired(forBackground = !isInForeground && isBackgroundReceiveActive())
                }
            }
        }
        mdnsManager?.startForegroundDiscovery()
        connectIfPaired(forBackground = false)
    }

    fun onForegroundStop() {
        val keepAliveBg: Boolean
        val cancelActiveNow: Boolean
        synchronized(stateLock) {
            isInForeground = false
            foregroundGeneration++
            keepAliveBg = isBackgroundReceiveActive()
            val cur = activeCtx
            cancelActiveNow = cur != null && (!keepAliveBg ||
                cur.direction != TransferDirection.WINDOWS_TO_ANDROID ||
                !cur.allowBackground)
        }
        discardPendingShare()
        pairingJob?.cancel()
        pairingJob = null
        if (cancelActiveNow) {
            cancelActiveTransfer("Ứng dụng đã chuyển xuống nền")
        }
        if (keepAliveBg) {
            // Release multicast lock whenever already connected or while waiting between retries.
            mdnsManager?.stopDiscovery()
            _uiState.value = _uiState.value.copy(lastReceivedImage = null)
            return
        }
        mdnsManager?.stopDiscovery()
        connectJob?.cancel()
        connectJob = null
        cancelAllActiveHttpCalls()
        disconnectWs()
        _uiState.value = _uiState.value.copy(lastReceivedImage = null)
    }

    fun onBackgroundModeEnabled() {
        synchronized(stateLock) {
            cachedBgReceiveEnabled = trustStore.loadSettings().backgroundReceiveEnabled
            cachedPaired = trustStore.loadPairedServer() != null
        }
        _uiState.value = _uiState.value.copy(backgroundReceiveEnabled = cachedBgReceiveEnabled)
        if (isBackgroundReceiveActive() && !isConnected()) {
            ensureConnectedForBackground()
        }
    }

    fun onBackgroundModeDisabled() {
        val stalePending: PendingBackgroundClip?
        val shouldDisconnect: Boolean
        val shouldCancelActive: Boolean
        synchronized(stateLock) {
            cachedBgReceiveEnabled = false
            backgroundSessionGeneration++
            stalePending = pendingBackgroundClip.also { pendingBackgroundClip = null }
            val cur = activeCtx
            shouldCancelActive = !isInForeground && cur != null
            shouldDisconnect = !isInForeground
        }
        stalePending?.let { clipboardRepo.discardPreparedClipboard(it.prepared) }
        onBackgroundClipConsumed?.invoke()
        _uiState.value = _uiState.value.copy(
            backgroundReceiveEnabled = false,
            hasPendingBackgroundClip = false
        )
        if (shouldCancelActive) {
            cancelActiveTransfer("Đã tắt chế độ chạy nền")
        }
        if (shouldDisconnect) {
            mdnsManager?.stopDiscovery()
            connectJob?.cancel()
            connectJob = null
            cancelAllActiveHttpCalls()
            disconnectWs()
        }
    }

    fun ensureConnectedForBackground() {
        if (!isBackgroundReceiveActive() || isConnected()) return
        if (connectJob?.isActive == true) return
        if (mdnsManager == null) {
            mdnsManager = MdnsDiscoveryManager(appContext) { list ->
                if (!isBackgroundReceiveActive() || isConnected()) return@MdnsDiscoveryManager
                discoveredServers = list
                if (wsClient?.isAuthenticated() != true && connectJob?.isActive != true) {
                    connectIfPaired(forBackground = true)
                }
            }
        }
        connectIfPaired(forBackground = true)
    }

    fun peekPendingBackgroundClip(): PendingBackgroundClip? = synchronized(stateLock) {
        val clip = pendingBackgroundClip ?: return null
        if (System.currentTimeMillis() - clip.receivedAtMs > PENDING_BG_CLIP_TTL_MS) {
            pendingBackgroundClip = null
            scope.launch { clipboardRepo.discardPreparedClipboard(clip.prepared) }
            onBackgroundClipConsumed?.invoke()
            _uiState.value = _uiState.value.copy(hasPendingBackgroundClip = false)
            return null
        }
        clip
    }

    fun discardPendingBackgroundClip() {
        val discarded = synchronized(stateLock) {
            pendingBackgroundClip.also { pendingBackgroundClip = null }
        }
        if (discarded != null) {
            clipboardRepo.discardPreparedClipboard(discarded.prepared)
            onBackgroundClipConsumed?.invoke()
            _uiState.value = _uiState.value.copy(hasPendingBackgroundClip = false)
        }
    }

    /**
     * Commits a background-received clipboard item once MainActivity holds window focus.
     * Returns a user-facing confirmation message on success, or null if nothing was applied.
     */
    fun consumePendingBackgroundClipIfReady(hasWindowFocus: Boolean): String? {
        if (!hasWindowFocus) return null
        val clip = synchronized(stateLock) {
            pendingBackgroundClip?.also { pendingBackgroundClip = null }
        } ?: return null

        if (System.currentTimeMillis() - clip.receivedAtMs > PENDING_BG_CLIP_TTL_MS) {
            clipboardRepo.discardPreparedClipboard(clip.prepared)
            onBackgroundClipConsumed?.invoke()
            _uiState.value = _uiState.value.copy(hasPendingBackgroundClip = false)
            return "Dữ liệu chờ đã hết hạn (quá 30 phút), hãy gửi lại từ máy tính."
        }

        return try {
            runOnMainSync {
                clipboardRepo.commitPreparedClipboard(clip.prepared, hasWindowFocus)
            }
            val previewAfterCommit = if (clip.prepared is PreparedIncomingClip.ImageUri) {
                ReceivedImagePreview(
                    contentUri = clip.prepared.contentUri,
                    mimeType = clip.prepared.mimeType,
                    sizeBytes = clip.itemMeta.sizeBytes,
                    providerFileName = clip.prepared.providerFileName,
                    alreadyAutoSaved = clip.autoSavedDisplayName != null
                )
            } else {
                null
            }
            onBackgroundClipConsumed?.invoke()
            val msg = when {
                clip.itemMeta.kind == ItemKind.IMAGE && clip.autoSavedDisplayName != null ->
                    "Đã nạp ảnh vào Clipboard (đã lưu sẵn ${clip.autoSavedDisplayName})!"
                clip.itemMeta.kind == ItemKind.IMAGE ->
                    "Đã nạp ảnh từ ${clip.serverName} vào Clipboard!"
                else ->
                    "Đã nạp văn bản từ ${clip.serverName} vào Clipboard!"
            }
            _uiState.value = _uiState.value.copy(
                lastReceivedImage = previewAfterCommit,
                hasPendingBackgroundClip = false,
                transferState = TransferState.COMPLETED,
                transferMessage = msg
            )
            msg
        } catch (t: Throwable) {
            clipboardRepo.discardPreparedClipboard(clip.prepared)
            onBackgroundClipConsumed?.invoke()
            _uiState.value = _uiState.value.copy(hasPendingBackgroundClip = false)
            "Không thể nạp dữ liệu vào Clipboard: ${t.message ?: "lỗi không xác định"}"
        }
    }

    fun destroy() {
        val stalePending = synchronized(stateLock) {
            backgroundSessionGeneration++
            pendingBackgroundClip.also { pendingBackgroundClip = null }
        }
        stalePending?.let { clipboardRepo.discardPreparedClipboard(it.prepared) }
        onForegroundStop()
        mdnsManager?.stopDiscovery()
        connectJob?.cancel()
        connectJob = null
        cancelAllActiveHttpCalls()
        disconnectWs()
        clipboardRepo.purgeOrphanStaging()
        scope.cancel()
    }

    fun pairWithQr(qrRawText: String) {
        val gen = foregroundGeneration
        pairingJob?.cancel()
        cancelAllActiveHttpCalls()
        pairingJob = scope.launch {
            runCatching {
                if (foregroundGeneration != gen) {
                    throw ProtocolException("ERR_CANCELLED", "Ứng dụng đã chuyển xuống nền")
                }
                val qr = ProtocolCodec.parseQrPairingPayload(qrRawText)
                if (qr.expiresAtMs > 0 && System.currentTimeMillis() > qr.expiresAtMs) {
                    throw ProtocolException("ERR_PAIRING_EXPIRED", "Mã QR đã hết hạn (quá 5 phút / 300 giây). Hãy bấm 'Tạo mã mới' trên máy tính.")
                }
                val pinSpec = PinSpec(
                    expectedServerHost = qr.serverHost,
                    resolvedIps = qr.endpoints,
                    expectedCertSha256Hex = qr.certSha256,
                    expectedSpkiSha256Base64 = qr.spkiSha256
                )
                completePairingAcrossEndpoints(
                    endpoints = qr.endpoints,
                    port = qr.port,
                    pinSpec = pinSpec,
                    pairingToken = qr.pairingToken,
                    expectedServerId = qr.serverId,
                    expectedGen = gen
                )
            }.onFailure { err ->
                if (foregroundGeneration == gen) {
                    handlePairingFailure(err)
                }
            }
        }
    }

    fun pairManually(
        hostIp: String,
        port: Int,
        serverHost: String,
        certShaPrefixOrFull: String,
        pairingToken: String
    ) {
        val cleanHost = hostIp.trim()
        val cleanServerHost = serverHost.trim()
        val cleanFp = certShaPrefixOrFull.trim().lowercase()
        val cleanToken = pairingToken.trim()
        if (cleanHost.isBlank() || port !in 1..65535 || cleanServerHost.isBlank() ||
            !ProtocolCodec.isValidSha256Hex(cleanFp) || cleanToken.isBlank()
        ) {
            val err = ProtocolException(
                "ERR_MALFORMED_MESSAGE",
                "Vui lòng nhập đầy đủ IP, cổng, Server Host, SHA-256 đủ 64 ký tự hex và mã ghép nối."
            )
            handlePairingFailure(err)
            return
        }

        val gen = foregroundGeneration
        pairingJob?.cancel()
        cancelAllActiveHttpCalls()
        pairingJob = scope.launch {
            runCatching {
                val pinSpec = PinSpec(
                    expectedServerHost = cleanServerHost,
                    resolvedIps = listOf(cleanHost),
                    expectedCertSha256Hex = cleanFp
                )
                completePairingAcrossEndpoints(
                    endpoints = listOf(cleanHost),
                    port = port,
                    pinSpec = pinSpec,
                    pairingToken = cleanToken,
                    expectedServerId = null,
                    expectedGen = gen
                )
            }.onFailure { err ->
                if (foregroundGeneration == gen) {
                    handlePairingFailure(err)
                }
            }
        }
    }

    private fun completePairingAcrossEndpoints(
        endpoints: List<String>,
        port: Int,
        pinSpec: PinSpec,
        pairingToken: String,
        expectedServerId: String?,
        expectedGen: Long
    ) {
        _uiState.value = _uiState.value.copy(
            connectionStatus = ConnectionStatus.DISCOVERING_OR_CONNECTING,
            connectionSubtitle = "Đang xác thực và ghép nối an toàn..."
        )
        val clientId = trustStore.getOrCreateClientDeviceId()
        val clientName = trustStore.getDefaultClientName()
        var lastErr: Throwable? = null
        for (ip in endpoints) {
            if (foregroundGeneration != expectedGen) {
                throw ProtocolException("ERR_CANCELLED", "Ứng dụng đã chuyển xuống nền")
            }
            try {
                val res = httpClient.completePairing(
                    pinSpec = pinSpec,
                    endpointIp = ip,
                    port = port,
                    pairingToken = pairingToken,
                    clientDeviceId = clientId,
                    clientName = clientName,
                    expectedServerId = expectedServerId,
                    registerCall = registerHttpCall,
                    unregisterCall = unregisterHttpCall
                )
                if (foregroundGeneration != expectedGen) {
                    throw ProtocolException("ERR_CANCELLED", "Ứng dụng đã chuyển xuống nền")
                }
                val profile = PairedServerProfile(
                    serverId = res.serverId,
                    serverName = res.serverName,
                    serverHost = res.serverHost,
                    endpoints = endpoints,
                    port = port,
                    certSha256 = res.observedPin.certSha256Hex,
                    spkiSha256 = res.observedPin.spkiSha256Base64,
                    clientDeviceId = clientId,
                    clientDeviceName = clientName,
                    deviceSecretBase64Url = res.deviceSecretBase64Url,
                    pairedAtMs = System.currentTimeMillis()
                )
                if (foregroundGeneration != expectedGen) {
                    throw ProtocolException("ERR_CANCELLED", "Ứng dụng đã chuyển xuống nền")
                }
                trustStore.savePairedServer(profile)
                cachedPaired = true
                _uiState.value = _uiState.value.copy(
                    toastOrError = "Đã ghép nối thành công với ${profile.serverName}!"
                )
                connectIfPaired()
                return
            } catch (e: ProtocolException) {
                throw e
            } catch (t: Throwable) {
                lastErr = t
            }
        }
        throw lastErr ?: ProtocolException("ERR_INTERNAL", "Không thể kết nối tới IP máy tính.")
    }

    fun forceReconnect() {
        val profile = trustStore.loadPairedServer()
        if (profile == null) {
            _uiState.value = _uiState.value.copy(
                connectionStatus = ConnectionStatus.NOT_PAIRED,
                serverName = null,
                connectionSubtitle = "Bấm Quét QR trên màn hình máy tính để kết nối lần đầu.",
                toastOrError = "Chưa ghép nối máy tính."
            )
            return
        }
        if (synchronized(stateLock) { activeCtx != null }) {
            emitError("Đang có lượt truyền dữ liệu. Hãy đợi xong hoặc bấm Hủy trước khi kết nối lại.")
            return
        }
        connectJob?.cancel()
        connectJob = null
        disconnectWs()
        val gen = foregroundGeneration
        mdnsManager?.stopDiscovery()
        if (mdnsManager == null) {
            mdnsManager = MdnsDiscoveryManager(appContext) { list ->
                if (foregroundGeneration != gen) return@MdnsDiscoveryManager
                discoveredServers = list
                val prof = trustStore.loadPairedServer()
                if (prof != null && wsClient?.isAuthenticated() != true && connectJob?.isActive != true) {
                    connectIfPaired()
                }
            }
        }
        mdnsManager?.startForegroundDiscovery()
        _uiState.value = _uiState.value.copy(
            connectionStatus = ConnectionStatus.DISCOVERING_OR_CONNECTING,
            serverName = profile.serverName,
            connectionSubtitle = "Đang kết nối lại tới ${profile.serverName}..."
        )
        connectIfPaired()
    }

    fun connectIfPaired(forBackground: Boolean = false) {
        val expectedGen = foregroundGeneration
        val expectedBgGen = backgroundSessionGeneration
        val profile = trustStore.loadPairedServer()
        if (profile == null) {
            cachedPaired = false
            disconnectWs()
            _uiState.value = _uiState.value.copy(
                connectionStatus = ConnectionStatus.NOT_PAIRED,
                serverName = null,
                connectionSubtitle = "Bấm Quét QR trên màn hình máy tính để kết nối lần đầu."
            )
            return
        }
        cachedPaired = true
        if (wsClient?.isAuthenticated() == true || connectJob?.isActive == true) {
            return
        }

        val isConnectValid: () -> Boolean = {
            if (trustStore.loadPairedServer() == null) {
                false
            } else if (forBackground) {
                cachedBgReceiveEnabled && backgroundSessionGeneration == expectedBgGen
            } else {
                foregroundGeneration == expectedGen
            }
        }

        connectJob = scope.launch {
            if (!isConnectValid()) return@launch
            _uiState.value = _uiState.value.copy(
                connectionStatus = ConnectionStatus.DISCOVERING_OR_CONNECTING,
                serverName = profile.serverName,
                connectionSubtitle = "Đang kết nối tới ${profile.serverName}..."
            )

            val mdnsMatch = discoveredServers.firstOrNull { it.serverId == profile.serverId }
            val candidates = linkedSetOf<String>()
            if (mdnsMatch != null) candidates.add(mdnsMatch.hostIp)
            candidates.addAll(profile.endpoints)
            val port = mdnsMatch?.port ?: profile.port

            var chosenIp: String? = null
            var chosenClient: OkHttpClient? = null
            for (ip in candidates) {
                if (!isConnectValid()) {
                    return@launch
                }
                val client = TlsPinning.createPinnedClient(
                    PinSpec(
                        expectedServerHost = profile.serverHost,
                        resolvedIps = listOf(ip),
                        expectedCertSha256Hex = profile.certSha256,
                        expectedSpkiSha256Base64 = profile.spkiSha256
                    )
                )
                val healthy = runCatching {
                    httpClient.checkHealth(
                        client = client,
                        serverHost = profile.serverHost,
                        port = port,
                        expectedServerId = profile.serverId,
                        registerCall = registerHttpCall,
                        unregisterCall = unregisterHttpCall
                    )
                }.isSuccess
                if (healthy) {
                    chosenIp = ip
                    chosenClient = client
                    break
                }
            }

            if (!isConnectValid()) {
                return@launch
            }

            if (chosenIp == null || chosenClient == null) {
                if (forBackground && isBackgroundReceiveActive()) {
                    // Kick off mDNS briefly so DHCP / Hotspot IP changes can be rediscovered.
                    mdnsManager?.startForegroundDiscovery()
                }
                discardPendingShare("Không tìm thấy ${profile.serverName} để tự gửi. Hãy kiểm tra Wi-Fi rồi thử lại.")
                _uiState.value = _uiState.value.copy(
                    connectionStatus = ConnectionStatus.OFFLINE,
                    serverName = profile.serverName,
                    connectionSubtitle = "Không tìm thấy ${profile.serverName} trên mạng Wi-Fi/Hotspot hiện tại."
                )
                return@launch
            }

            if (mdnsMatch != null && !profile.endpoints.contains(chosenIp)) {
                if (!isConnectValid()) {
                    return@launch
                }
                trustStore.savePairedServer(
                    profile.copy(endpoints = listOf(chosenIp) + profile.endpoints, port = port)
                )
            }

            if (!isConnectValid()) return@launch
            val pinSpec = PinSpec(
                expectedServerHost = profile.serverHost,
                resolvedIps = listOf(chosenIp),
                expectedCertSha256Hex = profile.certSha256,
                expectedSpkiSha256Base64 = profile.spkiSha256
            )
            val prevClient: WsTransport?
            val client: WsTransport
            synchronized(stateLock) {
                if (!isConnectValid()) return@launch
                prevClient = wsClient
                val connGen = ++activeWsGeneration
                pinnedHttpClient = chosenClient
                activeProfile = profile
                activePort = port
                val listener = createWsListener(connGen)
                client = wsFactory(pinSpec, profile, port, listener)
                wsClient = client
            }
            prevClient?.close()
            client.connect()
        }
    }

    private fun disconnectWs() {
        val prevClient: WsTransport?
        synchronized(stateLock) {
            prevClient = wsClient
            wsClient = null
            activeWsGeneration++
        }
        prevClient?.close()
    }

    @androidx.annotation.VisibleForTesting
    internal fun installTransportForTesting(
        profile: PairedServerProfile,
        port: Int,
        httpClient: OkHttpClient,
        transport: WsTransport,
        markAuthenticated: Boolean = true
    ): WsEventListener {
        val prevClient: WsTransport?
        val listener: WsEventListener
        synchronized(stateLock) {
            prevClient = wsClient
            val connGen = ++activeWsGeneration
            activeProfile = profile
            activePort = port
            pinnedHttpClient = httpClient
            listener = createWsListener(connGen)
            wsClient = transport
        }
        prevClient?.close()
        if (markAuthenticated) {
            listener.onAuthenticated(profile.serverName)
        }
        return listener
    }

    @androidx.annotation.VisibleForTesting
    internal fun activeDeferredStatusCountForTesting(): Int =
        synchronized(stateLock) { activeCtx?.deferredStatusesByState?.size ?: 0 }

    @androidx.annotation.VisibleForTesting
    internal fun deferredUpdateCountForTesting(): Int =
        synchronized(stateLock) { activeCtx?.deferredUpdateCount ?: 0 }

    @androidx.annotation.VisibleForTesting
    internal fun activeWorkerCountForTesting(): Int = inFlightWorkerCount.get()

    @androidx.annotation.VisibleForTesting
    internal fun openResourceCountForTesting(): Int =
        synchronized(stateLock) { (activeCtx?.resources?.size ?: 0) + (retiringCtx?.resources?.size ?: 0) }

    @androidx.annotation.VisibleForTesting
    internal fun retiringTransferActiveForTesting(): Boolean =
        synchronized(stateLock) { retiringCtx != null }

    @androidx.annotation.VisibleForTesting
    @Volatile
    internal var lastErrorMessageForTesting: String? = null

    private fun quiesceRetiringBeforeStart(): Boolean {
        val retiring = synchronized(stateLock) { retiringCtx } ?: return true
        val waitMs = if (Looper.myLooper() == Looper.getMainLooper()) 25L else 200L
        retiring.workerDoneLatch?.await(waitMs, TimeUnit.MILLISECONDS)
        return synchronized(stateLock) { activeCtx == null && retiringCtx == null }
    }

    private fun beginWorkerLocked(ctx: TransferContext): Long {
        check(!ctx.workerActive && ctx.activeWorkerToken == 0L) {
            "Concurrent worker activation attempted on transfer ${ctx.transferId}"
        }
        val token = ++workerTokenSeq
        ctx.workerActive = true
        ctx.activeWorkerToken = token
        ctx.workerDoneLatch = CountDownLatch(1)
        inFlightWorkerCount.incrementAndGet()
        return token
    }

    private fun markFinalPayloadSent(
        ctx: TransferContext,
        expectedTid: String,
        expectedWsGen: Long,
        expectedFgGen: Long
    ) {
        synchronized(stateLock) {
            if (activeCtx !== ctx ||
                ctx.transferId != expectedTid ||
                ctx.wsGeneration != expectedWsGen ||
                expectedWsGen != activeWsGeneration ||
                ctx.cancelled.get() ||
                ctx.terminated.get() ||
                foregroundGeneration != expectedFgGen
            ) {
                return
            }
            ctx.allBytesSent.set(true)
        }
    }

    private fun finishWorkerOwnership(ctx: TransferContext, expectedToken: Long) {
        if (expectedToken == 0L) return

        // Phase 1: Snapshot & detach owned resources/batches while workerActive & retiringCtx STILL protect invariants.
        val resSnap: List<Closeable>
        val batchSnapshot: StagedOutgoingBatch?
        val prepSnapshot: PreparedIncomingClip?
        var pendingSnapshot: PendingIncomingConfirmation?
        var dirToDelete: File? = null
        val awaiting: PendingIncomingConfirmation?
        val awaitingClient: WsTransport?
        synchronized(stateLock) {
            if (ctx.activeWorkerToken != expectedToken) {
                return
            }
            resSnap = synchronized(ctx.resources) {
                val copy = ctx.resources.toList()
                ctx.resources.clear()
                copy
            }
            batchSnapshot = ctx.stagingBatch.also { ctx.stagingBatch = null }
            prepSnapshot = ctx.preparedClip.also { ctx.preparedClip = null }
            awaiting = ctx.pendingAwaitingConfirmation.also { ctx.pendingAwaitingConfirmation = null }
            awaitingClient = ctx.pendingAwaitingClient.also { ctx.pendingAwaitingClient = null }

            val tentativeAwaiting = awaiting != null &&
                activeCtx === ctx &&
                !ctx.cancelled.get() &&
                !ctx.terminated.get() &&
                ctx.wsGeneration == activeWsGeneration &&
                foregroundGeneration == ctx.expectedFgGen

            val curPending = ctx.pendingConfirmation
            pendingSnapshot = when {
                tentativeAwaiting -> null
                curPending != null && (ctx.cancelled.get() || ctx.terminated.get()) -> {
                    ctx.pendingConfirmation = null
                    if (pendingConfirmation === curPending) {
                        pendingConfirmation = null
                    }
                    curPending
                }
                awaiting != null -> awaiting
                else -> null
            }

            val keepDirForAwaiting = tentativeAwaiting || (
                activeCtx === ctx &&
                    ctx.pendingConfirmation != null &&
                    pendingConfirmation?.transferId == ctx.transferId &&
                    !ctx.cancelled.get() &&
                    !ctx.terminated.get()
                )
            if (!keepDirForAwaiting &&
                ctx.direction == TransferDirection.WINDOWS_TO_ANDROID &&
                (ctx.cancelled.get() || ctx.terminated.get() || ctx.wireState != TransferState.COMPLETED)
            ) {
                dirToDelete = clipboardRepo.incomingTempDir(ctx.transferId)
            }
        }

        // Phase 2: Perform ALL blocking/disk cleanup OUTSIDE stateLock BEFORE releasing workerActive / retiringCtx!
        if (ctx.cancelled.get() || ctx.terminated.get()) {
            ctx.cancelCallsSync()
        }
        for (r in resSnap) {
            runCatching { r.close() }
        }
        batchSnapshot?.cleanup()
        prepSnapshot?.let { clipboardRepo.discardPreparedClipboard(it) }
        pendingSnapshot?.downloadedFile?.delete()
        dirToDelete?.let { dir -> runCatching { dir.deleteRecursively() } }

        // Phase 3: Check if awaiting transfer was cancelled/disconnected during Phase 2 cleanup, then atomically retire worker.
        var staleAwaitingToDelete: PendingIncomingConfirmation? = null
        var staleIncomingDir: File? = null
        synchronized(stateLock) {
            if (ctx.activeWorkerToken != expectedToken) return
            if (awaiting != null) {
                val stillValid = activeCtx === ctx &&
                    !ctx.cancelled.get() &&
                    !ctx.terminated.get() &&
                    ctx.wsGeneration == activeWsGeneration &&
                    foregroundGeneration == ctx.expectedFgGen
                if (!stillValid) {
                    staleAwaitingToDelete = awaiting
                    if (ctx.direction == TransferDirection.WINDOWS_TO_ANDROID) {
                        staleIncomingDir = clipboardRepo.incomingTempDir(ctx.transferId)
                    }
                }
            }
        }
        if (staleAwaitingToDelete != null || staleIncomingDir != null) {
            staleAwaitingToDelete?.downloadedFile?.delete()
            staleIncomingDir?.let { dir -> runCatching { dir.deleteRecursively() } }
        }

        val latchToSignal: CountDownLatch?
        val postCleanup: (() -> Unit)?
        val awaitingClientToSend: WsTransport?
        val publishAwaitingTid: String?
        synchronized(stateLock) {
            if (ctx.activeWorkerToken != expectedToken) {
                return
            }
            val canPublishAwaiting = awaiting != null &&
                staleAwaitingToDelete == null &&
                activeCtx === ctx &&
                !ctx.cancelled.get() &&
                !ctx.terminated.get() &&
                ctx.wsGeneration == activeWsGeneration &&
                foregroundGeneration == ctx.expectedFgGen

            ctx.job = null
            if (ctx.workerActive) {
                ctx.workerActive = false
                ctx.activeWorkerToken = 0L
                inFlightWorkerCount.updateAndGet { n -> if (n > 0) n - 1 else 0 }
            } else {
                ctx.activeWorkerToken = 0L
            }
            if (retiringCtx === ctx) {
                retiringCtx = null
            }
            latchToSignal = ctx.workerDoneLatch
            ctx.workerDoneLatch = null

            if (canPublishAwaiting) {
                val awaitingNonNull = awaiting!!
                ctx.pendingConfirmation = awaitingNonNull
                pendingConfirmation = awaitingNonNull
                ctx.wireState = TransferState.AWAITING_SELECTION
                _uiState.value = _uiState.value.copy(
                    transferState = TransferState.AWAITING_SELECTION,
                    transferMessage = "Đã nhận dữ liệu — chờ bạn xác nhận lưu vào Clipboard.",
                    lastTransferId = ctx.transferId,
                    isTransferActive = false,
                    progressPercent = 100,
                    pendingConfirmation = awaitingNonNull
                )
                awaitingClientToSend = awaitingClient
                publishAwaitingTid = ctx.transferId
                postCleanup = null
            } else {
                awaitingClientToSend = null
                publishAwaitingTid = null
                val pendingMsg = ctx.pendingCompletionMessage
                postCleanup = ctx.pendingPostCleanupAction
                ctx.pendingCompletionMessage = null
                ctx.pendingPostCleanupAction = null
                if (pendingMsg != null && !ctx.cancelled.get() && ctx.wireState == TransferState.COMPLETED && activeProfile != null) {
                    _uiState.value = _uiState.value.copy(
                        transferState = TransferState.COMPLETED,
                        transferMessage = pendingMsg,
                        lastTransferId = ctx.transferId,
                        isTransferActive = false,
                        progressPercent = 100,
                        pendingConfirmation = null
                    )
                }
            }
        }

        latchToSignal?.countDown()
        if (publishAwaitingTid != null) {
            awaitingClientToSend?.sendStatus(publishAwaitingTid, TransferState.AWAITING_SELECTION)
            onAfterAwaitingSelectionPublishedForTesting?.invoke(publishAwaitingTid)
        }
        postCleanup?.let { action -> runCatching { action() } }
    }

    private fun terminateActiveTransfer(
        expectedTid: String,
        expectedGen: Long,
        state: TransferState,
        message: String,
        notifyPeerCancel: Boolean = false,
        statusErrorCodeToPeer: String? = null,
        postCleanupAction: (() -> Unit)? = null
    ) {
        val ctx: TransferContext
        val clientToNotify: WsTransport?
        val batchSnapshot: StagedOutgoingBatch?
        val pendingSnapshot: PendingIncomingConfirmation?
        val preparedSnapshot: PreparedIncomingClip?
        val hasLiveWorker: Boolean
        val deferCompletedUntilWorkerDone: Boolean
        synchronized(stateLock) {
            val cur = activeCtx ?: return
            if (cur.transferId != expectedTid || cur.generation != expectedGen) return
            if (!cur.terminated.compareAndSet(false, true)) return
            ctx = cur
            if (state != TransferState.COMPLETED) {
                cur.cancelled.set(true)
            }
            cur.wireState = state
            clientToNotify = if (notifyPeerCancel && cur.wsGeneration == activeWsGeneration) wsClient else null
            hasLiveWorker = cur.workerActive
            deferCompletedUntilWorkerDone = (state == TransferState.COMPLETED) && hasLiveWorker
            activeCtx = null
            if (hasLiveWorker) {
                retiringCtx = cur
            }
            if (deferCompletedUntilWorkerDone) {
                batchSnapshot = null
                pendingSnapshot = null
                preparedSnapshot = null
                cur.pendingCompletionMessage = message
                cur.pendingPostCleanupAction = postCleanupAction
            } else {
                if (hasLiveWorker) {
                    // Ownership belongs to the retiring worker; finishWorkerOwnership will delete
                    // staging/prepared files synchronously BEFORE clearing workerActive/retiringCtx.
                    batchSnapshot = null
                    pendingSnapshot = null
                    preparedSnapshot = null
                    pendingConfirmation = null
                } else {
                    batchSnapshot = cur.stagingBatch
                    cur.stagingBatch = null
                    pendingSnapshot = cur.pendingConfirmation ?: pendingConfirmation
                    cur.pendingConfirmation = null
                    pendingConfirmation = null
                    preparedSnapshot = cur.preparedClip
                    cur.preparedClip = null
                }
                if (state == TransferState.FAILED || state == TransferState.INTEGRITY_FAILED) {
                    lastErrorMessageForTesting = message
                }
                _uiState.value = _uiState.value.copy(
                    transferState = state,
                    transferMessage = message,
                    lastTransferId = expectedTid,
                    isTransferActive = false,
                    progressPercent = if (state == TransferState.COMPLETED) 100 else 0,
                    pendingConfirmation = null,
                    toastOrError = if (state == TransferState.FAILED || state == TransferState.INTEGRITY_FAILED) {
                        message
                    } else {
                        _uiState.value.toastOrError
                    }
                )
            }
        }

        if (!deferCompletedUntilWorkerDone) {
            if (state != TransferState.COMPLETED) {
                ctx.acceptDeferred?.cancel()
                ctx.cancelCallsSync()
                ctx.job?.cancel()
            }
        }

        if (notifyPeerCancel && clientToNotify != null) {
            if (statusErrorCodeToPeer != null) {
                clientToNotify.sendStatus(expectedTid, state, statusErrorCodeToPeer, message)
            } else if (ctx.direction == TransferDirection.ANDROID_TO_WINDOWS) {
                clientToNotify.sendCancel(expectedTid, message)
            } else {
                clientToNotify.sendStatus(expectedTid, state, "ERR_CANCELLED", message)
            }
        }

        if (!deferCompletedUntilWorkerDone) {
            cleanupExecutor.execute {
                ctx.closeTrackedResources()
                if (!hasLiveWorker) {
                    preparedSnapshot?.let { clipboardRepo.discardPreparedClipboard(it) }
                    pendingSnapshot?.downloadedFile?.delete()
                    batchSnapshot?.cleanup()
                    if (state != TransferState.COMPLETED && ctx.direction == TransferDirection.WINDOWS_TO_ANDROID) {
                        runCatching { clipboardRepo.incomingTempDir(expectedTid).deleteRecursively() }
                    }
                    val latch = synchronized(stateLock) {
                        if (retiringCtx === ctx) retiringCtx = null
                        ctx.workerDoneLatch
                    }
                    latch?.countDown()
                    postCleanupAction?.let { action -> runCatching { action() } }
                }
            }
        }
    }

    private suspend fun awaitFutureCancellably(
        future: CompletableFuture<Boolean>,
        onSucceededBeforeResume: (() -> Unit)? = null
    ): Boolean =
        suspendCancellableCoroutine { cont ->
            cont.invokeOnCancellation { future.cancel(false) }
            future.whenComplete { result, err ->
                val ok = err == null && result == true
                if (ok) {
                    onSucceededBeforeResume?.invoke()
                }
                val resumeFn: () -> Unit = {
                    if (cont.isActive) {
                        cont.resume(ok)
                    }
                }
                val deferHook = deferFutureResumeHookForTesting
                if (deferHook != null) {
                    deferHook(resumeFn)
                } else {
                    resumeFn()
                }
            }
        }

    private fun discardPendingShare(errorMessage: String? = null) {
        val stageJob: Job?
        val timeoutJob: Job?
        val shareToClean: PendingOutgoingShare?
        synchronized(stateLock) {
            stageJob = pendingShareStageJob.also { pendingShareStageJob = null }
            timeoutJob = pendingShareTimeoutJob.also { pendingShareTimeoutJob = null }
            shareToClean = pendingShare.also { pendingShare = null }
        }
        stageJob?.cancel()
        timeoutJob?.cancel()
        shareToClean?.batch?.cleanup()
        if (errorMessage != null) {
            emitError(errorMessage)
        }
    }

    private fun handlePreparedAutoSendBatch(batch: StagedOutgoingBatch, expectedFgGen: Long) {
        if (foregroundGeneration != expectedFgGen) {
            batch.cleanup()
            return
        }
        val profileStored = trustStore.loadPairedServer()
        if (profileStored == null) {
            batch.cleanup()
            emitError("Chưa ghép nối máy tính. Hãy quét QR trên máy tính rồi thử lại.")
            return
        }

        val client: WsTransport?
        val profile: PairedServerProfile?
        val http: OkHttpClient?
        val connGen: Long
        val busy: Boolean
        synchronized(stateLock) {
            client = wsClient
            profile = activeProfile
            http = pinnedHttpClient
            connGen = activeWsGeneration
            busy = activeCtx != null
        }

        if (client != null && client.isAuthenticated() && profile != null && http != null) {
            if (busy) {
                batch.cleanup()
                emitError("Đang có một lượt truyền khác đang chạy.")
                return
            }
            if (!quiesceRetiringBeforeStart()) {
                batch.cleanup()
                emitError("Đang dọn dẹp lượt truyền trước, vui lòng thử lại sau giây lát.")
                return
            }
            launchOutgoingTransfer(
                client = client,
                profile = profile,
                http = http,
                connGen = connGen,
                fgGen = expectedFgGen,
                hasInputText = false,
                directText = "",
                capturedRefs = null,
                preStagedBatch = batch
            )
            return
        }

        // Not authenticated yet (e.g., cold start from Share Sheet or returning from Photo Picker).
        val oldShare: PendingOutgoingShare?
        val oldTimeout: Job?
        val newPending = PendingOutgoingShare(
            batch = batch,
            createdAtMs = System.currentTimeMillis(),
            expectedFgGen = expectedFgGen
        )
        synchronized(stateLock) {
            if (foregroundGeneration != expectedFgGen) {
                batch.cleanup()
                return
            }
            oldShare = pendingShare
            oldTimeout = pendingShareTimeoutJob
            pendingShare = newPending
            _uiState.value = _uiState.value.copy(
                transferMessage = "Đang kết nối tới ${profileStored.serverName} để tự động gửi..."
            )
            pendingShareTimeoutJob = scope.launch {
                delay(20_000L)
                val expired = synchronized(stateLock) {
                    if (pendingShare === newPending) {
                        pendingShare = null
                        pendingShareTimeoutJob = null
                        newPending
                    } else {
                        null
                    }
                }
                if (expired != null) {
                    expired.batch.cleanup()
                    if (foregroundGeneration == expectedFgGen) {
                        _uiState.value = _uiState.value.copy(
                            transferMessage = "Hết thời gian chờ kết nối để tự động gửi.",
                            toastOrError = "Không kết nối kịp tới máy tính để gửi tự động. Hãy bấm 'Kết nối lại' rồi thử lại."
                        )
                    }
                }
            }
        }
        oldTimeout?.cancel()
        oldShare?.batch?.cleanup()
        connectIfPaired()
    }

    fun sendPickedOrSharedUris(uris: List<Uri>, clipMimeHints: List<String> = emptyList()) {
        if (uris.isEmpty()) {
            return
        }
        if (uris.size > ProtocolConstants.MAX_ITEMS_PER_TRANSFER) {
            emitError("Chỉ hỗ trợ gửi tối đa ${ProtocolConstants.MAX_ITEMS_PER_TRANSFER} ảnh mỗi lượt.")
            return
        }
        if (trustStore.loadPairedServer() == null) {
            emitError("Chưa ghép nối máy tính. Hãy quét QR trên máy tính rồi thử lại.")
            return
        }
        val fgGen = foregroundGeneration
        val refs = uris.mapIndexed { idx, uri ->
            CapturedClipRef.ContentUriRef(
                order = idx,
                itemId = "item-$idx",
                uri = uri,
                clipMimeHints = clipMimeHints
            )
        }
        val prevStage: Job?
        synchronized(stateLock) {
            prevStage = pendingShareStageJob
            _uiState.value = _uiState.value.copy(
                transferMessage = "Đang chuẩn bị ảnh để gửi đến máy tính..."
            )
        }
        prevStage?.cancel()
        val job = scope.launch(Dispatchers.IO) {
            var staged: StagedOutgoingBatch? = null
            try {
                staged = clipboardRepo.stageClipRefsOffMain(
                    refs = refs,
                    isCancelled = { foregroundGeneration != fgGen }
                )
                val ready = staged
                staged = null
                handlePreparedAutoSendBatch(ready, fgGen)
            } catch (t: Throwable) {
                staged?.cleanup()
                if (foregroundGeneration == fgGen) {
                    val msg = t.message ?: "Không đọc được ảnh đã chọn."
                    _uiState.value = _uiState.value.copy(
                        transferMessage = msg,
                        toastOrError = msg
                    )
                }
            } finally {
                synchronized(stateLock) {
                    if (pendingShareStageJob === coroutineContext[Job]) {
                        pendingShareStageJob = null
                    }
                }
            }
        }
        synchronized(stateLock) {
            pendingShareStageJob = job
        }
    }

    fun sendSharedText(rawText: String) {
        if (rawText.isEmpty()) {
            emitError("Nội dung văn bản được chia sẻ đang trống.")
            return
        }
        if (trustStore.loadPairedServer() == null) {
            emitError("Chưa ghép nối máy tính. Hãy quét QR trên máy tính rồi thử lại.")
            return
        }
        try {
            val utf8 = ProtocolCodec.encodeStrictUtf8NoNul(rawText)
            if (utf8.size.toLong() > ProtocolConstants.MAX_TEXT_UTF8_BYTES) {
                throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Văn bản vượt quá giới hạn 8 MiB.")
            }
        } catch (pe: ProtocolException) {
            emitError(pe.message)
            return
        }
        val fgGen = foregroundGeneration
        val prevStage: Job?
        synchronized(stateLock) {
            prevStage = pendingShareStageJob
            _uiState.value = _uiState.value.copy(
                transferMessage = "Đang chuẩn bị văn bản chia sẻ để gửi..."
            )
        }
        prevStage?.cancel()
        val job = scope.launch(Dispatchers.IO) {
            var staged: StagedOutgoingBatch? = null
            try {
                if (foregroundGeneration != fgGen) return@launch
                staged = clipboardRepo.stageSingleTextDirect(rawText)
                val ready = staged
                staged = null
                handlePreparedAutoSendBatch(ready, fgGen)
            } catch (t: Throwable) {
                staged?.cleanup()
                if (foregroundGeneration == fgGen) {
                    val msg = t.message ?: "Không gửi được văn bản đã chia sẻ."
                    _uiState.value = _uiState.value.copy(
                        transferMessage = msg,
                        toastOrError = msg
                    )
                }
            } finally {
                synchronized(stateLock) {
                    if (pendingShareStageJob === coroutineContext[Job]) {
                        pendingShareStageJob = null
                    }
                }
            }
        }
        synchronized(stateLock) {
            pendingShareStageJob = job
        }
    }

    fun sendFromUi(directTextInput: String?) {
        val client: WsTransport?
        val profile: PairedServerProfile?
        val http: OkHttpClient?
        val connGen: Long
        val fgGen = foregroundGeneration
        synchronized(stateLock) {
            client = wsClient
            profile = activeProfile
            http = pinnedHttpClient
            connGen = activeWsGeneration
        }
        if (client == null || !client.isAuthenticated() || profile == null || http == null) {
            _uiState.value = _uiState.value.copy(
                toastOrError = "Chưa kết nối tới máy tính. Hãy kiểm tra Wi-Fi hoặc ghép nối lại."
            )
            connectIfPaired()
            return
        }

        if (synchronized(stateLock) { activeCtx != null }) {
            _uiState.value = _uiState.value.copy(toastOrError = "Đang có một lượt truyền khác đang chạy.")
            return
        }
        if (!quiesceRetiringBeforeStart()) {
            _uiState.value = _uiState.value.copy(toastOrError = "Đang dọn dẹp lượt truyền trước, vui lòng thử lại sau giây lát.")
            return
        }

        val trimmedOrRaw = directTextInput ?: ""
        val hasInputText = trimmedOrRaw.isNotEmpty()
        if (hasInputText) {
            // R2-A03: Validate strict UTF-8 / NUL / length BEFORE overwriting Android system clipboard!
            try {
                val utf8 = ProtocolCodec.encodeStrictUtf8NoNul(trimmedOrRaw)
                if (utf8.size.toLong() > ProtocolConstants.MAX_TEXT_UTF8_BYTES) {
                    throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Văn bản vượt quá giới hạn 8 MiB.")
                }
            } catch (pe: ProtocolException) {
                emitError(pe.message)
                return
            }
        }

        // R4-A03: Main thread captures ONLY immutable text or ContentUri refs (ZERO ContentResolver I/O on Main!).
        var capturedRefs: List<CapturedClipRef>? = null
        try {
            if (hasInputText) {
                runOnMainSync {
                    clipboardRepo.writeTextToClipboard(trimmedOrRaw)
                }
            } else {
                capturedRefs = runOnMainSync {
                    clipboardRepo.captureClipRefsOnMain(hasWindowFocus)
                }
            }
        } catch (pe: ProtocolException) {
            emitError(pe.message)
            return
        } catch (t: Throwable) {
            emitError(t.message ?: "Không đọc được Clipboard hiện tại.")
            return
        }

        launchOutgoingTransfer(
            client = client,
            profile = profile,
            http = http,
            connGen = connGen,
            fgGen = fgGen,
            hasInputText = hasInputText,
            directText = trimmedOrRaw,
            capturedRefs = capturedRefs,
            preStagedBatch = null
        )
    }

    private fun launchOutgoingTransfer(
        client: WsTransport,
        profile: PairedServerProfile,
        http: OkHttpClient,
        connGen: Long,
        fgGen: Long,
        hasInputText: Boolean,
        directText: String,
        capturedRefs: List<CapturedClipRef>?,
        preStagedBatch: StagedOutgoingBatch?
    ) {
        val acceptDeferred = CompletableDeferred<TransferAccept>()
        val newTid = UUID.randomUUID().toString()
        val ctx: TransferContext
        val workerToken: Long
        synchronized(stateLock) {
            if (activeCtx != null || retiringCtx != null || activeWsGeneration != connGen || wsClient !== client) {
                preStagedBatch?.cleanup()
                _uiState.value = _uiState.value.copy(toastOrError = "Đang có một lượt truyền khác đang chạy.")
                return
            }
            val gen = ++transferGenerationSeq
            val c = TransferContext(
                transferId = newTid,
                generation = gen,
                wsGeneration = connGen,
                direction = TransferDirection.ANDROID_TO_WINDOWS,
                wireState = TransferState.OFFERED,
                expectedFgGen = fgGen,
                acceptDeferred = acceptDeferred
            )
            workerToken = beginWorkerLocked(c)
            activeCtx = c
            _uiState.value = _uiState.value.copy(
                transferState = TransferState.OFFERED,
                transferMessage = "Đang chuẩn bị gửi đến ${profile.serverName}...",
                isTransferActive = true,
                progressPercent = 2
            )
            ctx = c
        }

        val entered = AtomicBoolean(false)
        val stagedHolder = AtomicReference<StagedOutgoingBatch?>(preStagedBatch)
        val job = scope.launch {
            entered.set(true)
            var activeStageJob: Job? = null
            try {
                if (ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen) {
                    throw ProtocolException("ERR_CANCELLED", "Đã hủy gửi.")
                }

                val currentBatch = if (preStagedBatch != null) {
                    preStagedBatch
                } else if (hasInputText) {
                    clipboardRepo.stageSingleTextDirect(directText).also { b ->
                        stagedHolder.set(b)
                    }
                } else {
                    val stageDone = CompletableDeferred<Result<StagedOutgoingBatch>>()
                    val stageJob = scope.launch(Dispatchers.IO) {
                        val res = try {
                            val b = clipboardRepo.stageClipRefsOffMain(
                                refs = capturedRefs!!,
                                registerResource = { res -> ctx.registerResource(res) },
                                unregisterResource = { res -> ctx.unregisterResource(res) },
                                isCancelled = { ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen }
                            )
                            stagedHolder.set(b)
                            Result.success(b)
                        } catch (t: Throwable) {
                            Result.failure(t)
                        }
                        stageDone.complete(res)
                    }
                    activeStageJob = stageJob
                    val stageResult = try {
                        withTimeout(stagingTimeoutMs) { stageDone.await() }
                    } catch (_: TimeoutCancellationException) {
                        ctx.cancelled.set(true)
                        ctx.closeTrackedResources()
                        stageJob.cancel()
                        throw ProtocolException("ERR_TIMEOUT", "Quá thời gian đọc dữ liệu clipboard từ ứng dụng nguồn.")
                    } catch (t: Throwable) {
                        ctx.closeTrackedResources()
                        stageJob.cancel()
                        throw t
                    }
                    stageResult.getOrThrow()
                }
                activeStageJob = null
                onAfterStagingBeforeContextAssignForTesting?.invoke(newTid)

                synchronized(stateLock) {
                    if (ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen) {
                        throw ProtocolException("ERR_CANCELLED", "Đã hủy gửi.")
                    }
                    ctx.stagingBatch = stagedHolder.getAndSet(null) ?: currentBatch
                }

                val totalBytes = currentBatch.items.sumOf { it.meta.sizeBytes }.coerceAtLeast(1L)
                updateStateIfActive(newTid, ctx.generation) {
                    it.copy(
                        transferState = TransferState.OFFERED,
                        transferMessage = "Đang gửi yêu cầu đến ${profile.serverName}...",
                        isTransferActive = true,
                        progressPercent = 5
                    )
                }

                val offer = TransferOffer(
                    messageId = UUID.randomUUID().toString(),
                    seq = 0L,
                    transferId = newTid,
                    senderDeviceId = profile.clientDeviceId,
                    direction = TransferDirection.ANDROID_TO_WINDOWS,
                    createdAtMs = System.currentTimeMillis(),
                    items = currentBatch.items.map { it.meta }
                )
                if (!client.sendOffer(offer)) {
                    throw ProtocolException("ERR_INTERNAL", "Không gửi được bản tin đến máy tính.")
                }

                val accept = withTimeout(15_000L) { acceptDeferred.await() }
                if (ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen) {
                    throw ProtocolException("ERR_CANCELLED", "Đã hủy gửi.")
                }
                ctx.wireState = TransferState.TRANSFERRING
                updateStateIfActive(newTid, ctx.generation) {
                    it.copy(
                        transferState = TransferState.TRANSFERRING,
                        transferMessage = "Đang truyền dữ liệu sang máy tính...",
                        progressPercent = 15
                    )
                }

                var sentCumulative = 0L
                val registerTransferCall: (Call) -> Unit = { call ->
                    ctx.calls.add(call)
                    activeHttpCalls.add(call)
                    if (ctx.cancelled.get() || ctx.terminated.get()) {
                        runCatching { call.cancel() }
                    }
                }
                val unregisterTransferCall: (Call) -> Unit = { call ->
                    ctx.calls.remove(call)
                    activeHttpCalls.remove(call)
                }
                for ((idx, item) in currentBatch.items.withIndex()) {
                    if (ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen) {
                        throw ProtocolException("ERR_CANCELLED", "Đã hủy gửi.")
                    }
                    val isLastItem = idx == currentBatch.items.lastIndex
                    when (item) {
                        is StagedOutgoingItem.InlineText -> {
                            // R5-A01: synchronize physical WS writer flush ack with context & inbound status handler BEFORE coroutine resumes.
                            val writeFuture = client.sendTextPayloadAsync(newTid, item.meta.itemId, item.text)
                            val cancelHook = Closeable { writeFuture.cancel(false) }
                            ctx.registerResource(cancelHook)
                            val flushedOk = try {
                                awaitFutureCancellably(writeFuture) {
                                    if (isLastItem) {
                                        markFinalPayloadSent(ctx, newTid, connGen, fgGen)
                                    }
                                }
                            } finally {
                                ctx.unregisterResource(cancelHook)
                            }
                            if (!flushedOk || ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen) {
                                throw ProtocolException(
                                    if (ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen) "ERR_CANCELLED" else "ERR_INTERNAL",
                                    if (ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen) "Đã hủy gửi." else "Không ghi được nội dung văn bản lên WebSocket."
                                )
                            }
                            sentCumulative += item.meta.sizeBytes
                            val pct = 20 + ((sentCumulative * 70L) / totalBytes).toInt()
                            updateStateIfActive(newTid, ctx.generation) {
                                it.copy(progressPercent = maxOf(it.progressPercent, pct.coerceIn(20, 90)))
                            }
                        }
                        is StagedOutgoingItem.FileBacked -> {
                            val baseSent = sentCumulative
                            httpClient.uploadItemStreaming(
                                client = http,
                                serverHost = profile.serverHost,
                                port = activePort,
                                transferId = newTid,
                                itemId = item.meta.itemId,
                                deviceId = profile.clientDeviceId,
                                transferToken = accept.transferToken,
                                mimeType = item.meta.mimeType,
                                sourceFile = item.file,
                                expectedSizeBytes = item.meta.sizeBytes,
                                onProgressBytes = { itemSent ->
                                    val pct = 15 + (((baseSent + itemSent) * 75L) / totalBytes).toInt()
                                    updateStateIfActive(newTid, ctx.generation) {
                                        it.copy(progressPercent = maxOf(it.progressPercent, pct.coerceIn(15, 92)))
                                    }
                                },
                                isCancelled = { ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != fgGen },
                                registerCall = registerTransferCall,
                                unregisterCall = unregisterTransferCall,
                                onRequestFlushed = {
                                    if (isLastItem) {
                                        markFinalPayloadSent(ctx, newTid, connGen, fgGen)
                                    }
                                }
                            )
                            sentCumulative += item.meta.sizeBytes
                        }
                    }
                }
                val deferredOrder = listOf(
                    TransferState.RECEIVED,
                    TransferState.AWAITING_SELECTION,
                    TransferState.APPLYING,
                    TransferState.COMPLETED
                )
                val deferredStatuses: List<TransferStatusMessage>
                synchronized(stateLock) {
                    if (ctx.terminated.get() || ctx.cancelled.get()) {
                        throw ProtocolException("ERR_CANCELLED", "Đã hủy gửi.")
                    }
                    ctx.allItemsDelivered.set(true)
                    ctx.wireState = TransferState.VERIFYING
                    deferredStatuses = deferredOrder.mapNotNull { st -> ctx.deferredStatusesByState.remove(st) }
                    ctx.deferredStatusesByState.clear()
                }
                updateStateIfActive(newTid, ctx.generation) {
                    if (it.transferState == TransferState.RECEIVED ||
                        it.transferState == TransferState.AWAITING_SELECTION ||
                        it.transferState == TransferState.APPLYING
                    ) {
                        it
                    } else {
                        it.copy(
                            transferState = TransferState.VERIFYING,
                            transferMessage = "Máy tính đang kiểm tra và ghi Clipboard...",
                            progressPercent = maxOf(it.progressPercent, 95)
                        )
                    }
                }
                for (st in deferredStatuses) {
                    if (ctx.wireState.isTerminal || ctx.cancelled.get() || ctx.terminated.get()) break
                    handleStatusMessage(st, ctx.wsGeneration)
                }
            } catch (t: Throwable) {
                val stillActive = synchronized(stateLock) {
                    activeCtx?.transferId == newTid && activeCtx?.generation == ctx.generation && !ctx.terminated.get()
                }
                if (stillActive) {
                    val code = (t as? ProtocolException)?.errorCode ?: "ERR_INTERNAL"
                    val msg = t.message ?: "Gửi thất bại."
                    val st = if (code == "ERR_CANCELLED") TransferState.CANCELLED else TransferState.FAILED
                    terminateActiveTransfer(
                        expectedTid = newTid,
                        expectedGen = ctx.generation,
                        state = st,
                        message = msg,
                        notifyPeerCancel = true
                    )
                }
            } finally {
                val pendingStage = activeStageJob
                if (pendingStage != null && !pendingStage.isCompleted) {
                    ctx.closeTrackedResources()
                    pendingStage.invokeOnCompletion {
                        stagedHolder.getAndSet(null)?.cleanup()
                        finishWorkerOwnership(ctx, workerToken)
                    }
                } else {
                    stagedHolder.getAndSet(null)?.cleanup()
                    finishWorkerOwnership(ctx, workerToken)
                }
            }
        }
        ctx.job = job
        job.invokeOnCompletion {
            if (!entered.get()) {
                stagedHolder.getAndSet(null)?.cleanup()
                finishWorkerOwnership(ctx, workerToken)
            }
        }
    }

    fun resolveIncomingConfirmation(applyToClipboard: Boolean) {
        val pending: PendingIncomingConfirmation
        val ctx: TransferContext
        val expectedGen = foregroundGeneration
        if (!applyToClipboard) {
            synchronized(stateLock) {
                pending = pendingConfirmation ?: return
                val active = activeCtx ?: return
                if (active.transferId != pending.transferId) return
                ctx = active
            }
            terminateActiveTransfer(
                expectedTid = pending.transferId,
                expectedGen = ctx.generation,
                state = TransferState.CANCELLED,
                message = "Đã bỏ qua nội dung nhận từ máy tính.",
                notifyPeerCancel = true,
                statusErrorCodeToPeer = "ERR_CANCELLED"
            )
            return
        }

        val client: WsTransport?
        val workerToken: Long
        synchronized(stateLock) {
            pending = pendingConfirmation ?: return
            val active = activeCtx ?: return
            if (active.transferId != pending.transferId ||
                active.cancelled.get() ||
                active.terminated.get() ||
                active.workerActive ||
                active.activeWorkerToken != 0L ||
                foregroundGeneration != expectedGen
            ) return
            active.pendingConfirmation = null
            pendingConfirmation = null
            ctx = active
            client = if (ctx.wsGeneration == activeWsGeneration) wsClient else null
            workerToken = beginWorkerLocked(ctx)
            _uiState.value = _uiState.value.copy(
                pendingConfirmation = null,
                transferState = TransferState.APPLYING,
                transferMessage = "Đang lưu vào Clipboard điện thoại...",
                isTransferActive = true,
                progressPercent = 96
            )
        }
        val entered = AtomicBoolean(false)
        val job = scope.launch {
            entered.set(true)
            var prepared: PreparedIncomingClip? = null
            try {
                if (ctx.cancelled.get() || ctx.terminated.get() || foregroundGeneration != expectedGen) {
                    throw ProtocolException("ERR_CANCELLED", "Lượt truyền đã hủy.")
                }
                updateStateIfActive(pending.transferId, ctx.generation) {
                    it.copy(
                        pendingConfirmation = null,
                        transferState = TransferState.APPLYING,
                        transferMessage = "Đang lưu vào Clipboard điện thoại...",
                        isTransferActive = true,
                        progressPercent = 96
                    )
                }
                ctx.wireState = TransferState.APPLYING
                client?.sendStatus(pending.transferId, TransferState.APPLYING)

                prepared = if (pending.inlineText != null) {
                    clipboardRepo.prepareIncomingText(
                        text = pending.inlineText,
                        expectedSizeBytes = pending.itemMeta.sizeBytes,
                        expectedSha256 = pending.itemMeta.sha256
                    )
                } else if (pending.downloadedFile != null) {
                    clipboardRepo.prepareIncomingFile(
                        file = pending.downloadedFile,
                        meta = pending.itemMeta
                    )
                } else {
                    throw ProtocolException("ERR_INTERNAL", "Thiếu dữ liệu clipboard chờ áp dụng.")
                }

                synchronized(stateLock) {
                    if (ctx.cancelled.get() || ctx.terminated.get()) {
                        throw ProtocolException("ERR_CANCELLED", "Lượt truyền đã hủy trước khi ghi clipboard.")
                    }
                    ctx.preparedClip = prepared
                }

                onBeforeApplyCommitForTesting?.invoke(pending.transferId)

                val commitClip = prepared
                runOnMainSync {
                    synchronized(stateLock) {
                        val cur = activeCtx
                        if (cur == null ||
                            cur.transferId != pending.transferId ||
                            cur.generation != ctx.generation ||
                            cur.cancelled.get() ||
                            cur.terminated.get() ||
                            foregroundGeneration != expectedGen
                        ) {
                            throw ProtocolException("ERR_CANCELLED", "Lượt truyền đã hủy trước khi ghi clipboard.")
                        }
                        clipboardRepo.commitPreparedClipboard(commitClip, hasWindowFocus)
                        cur.preparedClip = null
                    }
                }
                prepared = null
                val previewAfterCommit = if (commitClip is PreparedIncomingClip.ImageUri) {
                    ReceivedImagePreview(
                        contentUri = commitClip.contentUri,
                        mimeType = commitClip.mimeType,
                        sizeBytes = pending.itemMeta.sizeBytes,
                        providerFileName = commitClip.providerFileName
                    )
                } else {
                    null
                }
                _uiState.value = _uiState.value.copy(lastReceivedImage = previewAfterCommit)
                clipboardRepo.incomingTempDir(pending.transferId).deleteRecursively()
                synchronized(stateLock) { recordCompleted(pending.transferId) }
                terminateActiveTransfer(
                    expectedTid = pending.transferId,
                    expectedGen = ctx.generation,
                    state = TransferState.COMPLETED,
                    message = "Đã nhận từ máy tính vào Clipboard!",
                    notifyPeerCancel = false,
                    postCleanupAction = {
                        client?.sendStatus(
                            pending.transferId,
                            TransferState.COMPLETED,
                            appliedItemId = pending.itemMeta.itemId
                        )
                    }
                )
            } catch (t: Throwable) {
                prepared?.let { clipboardRepo.discardPreparedClipboard(it) }
                pending.downloadedFile?.delete()
                runCatching { clipboardRepo.incomingTempDir(pending.transferId).deleteRecursively() }
                val code = (t as? ProtocolException)?.errorCode ?: "ERR_CLIPBOARD_WRITE_FAILED"
                val st = when (code) {
                    "ERR_SIZE_MISMATCH", "ERR_HASH_MISMATCH" -> TransferState.INTEGRITY_FAILED
                    "ERR_CANCELLED" -> TransferState.CANCELLED
                    else -> TransferState.FAILED
                }
                val msg = t.message ?: "Không ghi được Clipboard"
                terminateActiveTransfer(
                    expectedTid = pending.transferId,
                    expectedGen = ctx.generation,
                    state = st,
                    message = msg,
                    notifyPeerCancel = true,
                    statusErrorCodeToPeer = code
                )
            } finally {
                finishWorkerOwnership(ctx, workerToken)
            }
        }
        ctx.job = job
        job.invokeOnCompletion {
            if (!entered.get()) {
                finishWorkerOwnership(ctx, workerToken)
            }
        }
    }

    fun cancelActiveTransfer(reason: String = "Người dùng đã hủy") {
        val ctx = synchronized(stateLock) { activeCtx } ?: return
        terminateActiveTransfer(
            expectedTid = ctx.transferId,
            expectedGen = ctx.generation,
            state = TransferState.CANCELLED,
            message = reason,
            notifyPeerCancel = true,
            statusErrorCodeToPeer = if (ctx.direction == TransferDirection.WINDOWS_TO_ANDROID) "ERR_CANCELLED" else null
        )
    }

    fun unpairServer() {
        val stalePending: PendingBackgroundClip?
        synchronized(stateLock) {
            foregroundGeneration++
            backgroundSessionGeneration++
            cachedPaired = false
            stalePending = pendingBackgroundClip.also { pendingBackgroundClip = null }
        }
        stalePending?.let { clipboardRepo.discardPreparedClipboard(it.prepared) }
        onBackgroundClipConsumed?.invoke()
        discardPendingShare()
        mdnsManager?.stopDiscovery()
        connectJob?.cancel()
        connectJob = null
        pairingJob?.cancel()
        pairingJob = null
        cancelAllActiveHttpCalls()
        cancelActiveTransfer("Ngắt ghép nối máy tính")
        disconnectWs()
        trustStore.clearPairedServer()
        _uiState.value = _uiState.value.copy(
            lastReceivedImage = null,
            hasPendingBackgroundClip = false
        )
        refreshInitialState()
    }

    fun getSettings(): AndroidAppSettings = trustStore.loadSettings()
    fun saveSettings(settings: AndroidAppSettings) {
        trustStore.saveSettings(settings)
        cachedBgReceiveEnabled = settings.backgroundReceiveEnabled
        _uiState.value = _uiState.value.copy(backgroundReceiveEnabled = settings.backgroundReceiveEnabled)
    }
    fun clearToast() {
        _uiState.value = _uiState.value.copy(toastOrError = null)
    }

    fun dismissReceivedImagePreview() {
        _uiState.value = _uiState.value.copy(lastReceivedImage = null)
    }

    private fun handleIncomingOffer(offer: TransferOffer, connGen: Long) {
        quiesceRetiringBeforeStart()
        val client: WsTransport
        val http: OkHttpClient
        val profile: PairedServerProfile
        val fgGen = foregroundGeneration
        val item = offer.items.firstOrNull()
        val ctx: TransferContext
        var workerToken = 0L
        synchronized(stateLock) {
            if (connGen != activeWsGeneration) return
            client = wsClient ?: return
            if (offer.direction != TransferDirection.WINDOWS_TO_ANDROID) return
            if (recentCompletedIds.contains(offer.transferId) || activeCtx?.transferId == offer.transferId) {
                client.sendStatus(offer.transferId, TransferState.REJECTED, "ERR_REPLAY_DETECTED", "Duplicate transferId")
                return
            }
            if (activeCtx != null || retiringCtx != null) {
                client.sendStatus(offer.transferId, TransferState.REJECTED, "ERR_CONCURRENT_TRANSFER", "Busy")
                return
            }
            if (offer.items.size != 1 || item == null) {
                client.sendStatus(offer.transferId, TransferState.REJECTED, "ERR_PAYLOAD_TOO_LARGE", "Expected single canonical item")
                return
            }
            if (!hasWindowFocus && !isBackgroundReceiveActive()) {
                client.sendStatus(offer.transferId, TransferState.CANCELLED, "ERR_CANCELLED", "Android app not in foreground focus")
                return
            }
            http = pinnedHttpClient ?: return
            profile = activeProfile ?: return
            val allowBg = isBackgroundReceiveActive()
            val expectedBg = backgroundSessionGeneration
            val gen = ++transferGenerationSeq
            val newCtx = TransferContext(
                transferId = offer.transferId,
                generation = gen,
                wsGeneration = connGen,
                direction = TransferDirection.WINDOWS_TO_ANDROID,
                wireState = TransferState.ACCEPTED,
                expectedFgGen = fgGen,
                expectedBgGen = expectedBg,
                allowBackground = allowBg,
                incomingOffer = offer
            )
            if (item.payloadTransport == PayloadTransport.HTTPS) {
                workerToken = beginWorkerLocked(newCtx)
            }
            activeCtx = newCtx
            _uiState.value = _uiState.value.copy(
                transferState = TransferState.ACCEPTED,
                transferMessage = "Đang nhận từ ${profile.serverName}...",
                isTransferActive = true,
                progressPercent = 10
            )
            ctx = newCtx
        }

        val acceptedItem = item ?: return
        try {
            client.sendAccept(
                transferId = offer.transferId,
                transferToken = offer.transferToken ?: "",
                expiresAtMs = offer.expiresAtMs
            )

            if (acceptedItem.payloadTransport == PayloadTransport.HTTPS) {
                downloadAndApplyIncomingHttpsItem(offer, acceptedItem, ctx, workerToken, http, profile, fgGen)
            }
        } catch (t: Throwable) {
            if (workerToken != 0L) {
                finishWorkerOwnership(ctx, workerToken)
            }
            throw t
        }
    }

    private fun downloadAndApplyIncomingHttpsItem(
        offer: TransferOffer,
        item: ClipboardItemMeta,
        ctx: TransferContext,
        workerToken: Long,
        http: OkHttpClient,
        profile: PairedServerProfile,
        fgGen: Long
    ) {
        val token = offer.transferToken.orEmpty()
        val entered = AtomicBoolean(false)
        val job = scope.launch {
            entered.set(true)
            val destDir = clipboardRepo.incomingTempDir(offer.transferId)
            val destFile = File(destDir, "${item.itemId}.bin")
            val reg: (Call) -> Unit = { c ->
                ctx.calls.add(c)
                activeHttpCalls.add(c)
                if (ctx.cancelled.get() || ctx.terminated.get()) {
                    runCatching { c.cancel() }
                }
            }
            val unreg: (Call) -> Unit = { c ->
                ctx.calls.remove(c)
                activeHttpCalls.remove(c)
            }
            try {
                if (!isIncomingValidLocked(ctx)) {
                    throw ProtocolException("ERR_CANCELLED", "Đã hủy tải.")
                }
                ctx.wireState = TransferState.TRANSFERRING
                httpClient.downloadItemStreaming(
                    client = http,
                    serverHost = profile.serverHost,
                    port = activePort,
                    transferId = offer.transferId,
                    itemId = item.itemId,
                    deviceId = profile.clientDeviceId,
                    transferToken = token,
                    destFile = destFile,
                    expectedSizeBytes = item.sizeBytes,
                    expectedSha256 = item.sha256,
                    onProgressBytes = { rec ->
                        val pct = 15 + ((rec * 75L) / item.sizeBytes.coerceAtLeast(1L)).toInt()
                        updateStateIfActive(offer.transferId, ctx.generation) {
                            it.copy(
                                transferState = TransferState.TRANSFERRING,
                                progressPercent = pct.coerceIn(15, 92)
                            )
                        }
                    },
                    isCancelled = { !isIncomingValidLocked(ctx) },
                    registerCall = reg,
                    unregisterCall = unreg
                )
                if (!isIncomingValidLocked(ctx)) {
                    throw ProtocolException("ERR_CANCELLED", "Đã hủy tải.")
                }
                ctx.allItemsDelivered.set(true)
                ctx.wireState = TransferState.RECEIVED
                synchronized(stateLock) {
                    if (ctx.wsGeneration == activeWsGeneration) wsClient else null
                }?.sendStatus(offer.transferId, TransferState.RECEIVED)
                completeIncomingAfterVerification(offer.transferId, ctx, item, null, destFile, destDir, fgGen)
            } catch (t: Throwable) {
                destDir.deleteRecursively()
                val code = (t as? ProtocolException)?.errorCode ?: "ERR_INTERNAL"
                val state = when (code) {
                    "ERR_HASH_MISMATCH", "ERR_SIZE_MISMATCH" -> TransferState.INTEGRITY_FAILED
                    "ERR_CANCELLED" -> TransferState.CANCELLED
                    else -> TransferState.FAILED
                }
                terminateActiveTransfer(
                    expectedTid = offer.transferId,
                    expectedGen = ctx.generation,
                    state = state,
                    message = t.message ?: "Nhận dữ liệu thất bại.",
                    notifyPeerCancel = true,
                    statusErrorCodeToPeer = code
                )
            } finally {
                finishWorkerOwnership(ctx, workerToken)
            }
        }
        ctx.job = job
        job.invokeOnCompletion {
            if (!entered.get()) {
                finishWorkerOwnership(ctx, workerToken)
            }
        }
    }

    private fun completeIncomingAfterVerification(
        transferId: String,
        ctx: TransferContext,
        item: ClipboardItemMeta,
        inlineText: String?,
        downloadedFile: File?,
        destDir: File?,
        expectedFgGen: Long
    ) {
        val activeOk = synchronized(stateLock) {
            activeCtx?.transferId == transferId &&
                activeCtx?.generation == ctx.generation &&
                isIncomingValidLocked(ctx)
        }
        if (!activeOk) {
            downloadedFile?.delete()
            destDir?.deleteRecursively()
            return
        }
        val settings = trustStore.loadSettings()
        val deliverInBackground = !hasWindowFocus && ctx.allowBackground
        if (!deliverInBackground && settings.confirmBeforeApplyingClipboard) {
            val pending = PendingIncomingConfirmation(transferId, item, inlineText, downloadedFile)
            val rejected = synchronized(stateLock) {
                if (activeCtx?.transferId != transferId || activeCtx?.generation != ctx.generation ||
                    ctx.wsGeneration != activeWsGeneration ||
                    !isIncomingValidLocked(ctx)
                ) {
                    true
                } else {
                    ctx.pendingAwaitingConfirmation = pending
                    ctx.pendingAwaitingClient = wsClient
                    false
                }
            }
            if (rejected) {
                downloadedFile?.delete()
                destDir?.deleteRecursively()
            }
            return
        }

        val client = synchronized(stateLock) {
            if (ctx.wsGeneration == activeWsGeneration) wsClient else null
        }
        ctx.wireState = TransferState.APPLYING
        client?.sendStatus(transferId, TransferState.APPLYING)
        var prepared: PreparedIncomingClip? = null
        try {
            prepared = if (inlineText != null) {
                clipboardRepo.prepareIncomingText(inlineText, item.sizeBytes, item.sha256)
            } else if (downloadedFile != null) {
                clipboardRepo.prepareIncomingFile(downloadedFile, item)
            } else {
                throw ProtocolException("ERR_INTERNAL", "Thiếu dữ liệu clipboard đến.")
            }

            synchronized(stateLock) {
                if (!isIncomingValidLocked(ctx)) {
                    throw ProtocolException("ERR_CANCELLED", "Lượt truyền đã hủy trước khi ghi clipboard.")
                }
                ctx.preparedClip = prepared
            }

            val commitClip = prepared
            if (deliverInBackground) {
                val autoSavedName = if (commitClip is PreparedIncomingClip.ImageUri &&
                    settings.autoSaveReceivedImages
                ) {
                    MediaStoreImageSaver.saveImageToGallery(
                        appContext,
                        commitClip.contentUri,
                        commitClip.mimeType
                    )
                } else {
                    null
                }
                val serverName = synchronized(stateLock) {
                    activeProfile?.serverName ?: trustStore.loadPairedServer()?.serverName ?: "máy tính"
                }
                val newPending = PendingBackgroundClip(
                    transferId = transferId,
                    serverName = serverName,
                    itemMeta = item,
                    prepared = commitClip,
                    autoSavedDisplayName = autoSavedName,
                    receivedAtMs = System.currentTimeMillis()
                )
                val oldPending: PendingBackgroundClip?
                synchronized(stateLock) {
                    val cur = activeCtx
                    if (cur == null ||
                        cur.transferId != transferId ||
                        cur.generation != ctx.generation ||
                        !isIncomingValidLocked(cur)
                    ) {
                        throw ProtocolException("ERR_CANCELLED", "Lượt truyền đã hủy trước khi lưu thông báo.")
                    }
                    oldPending = pendingBackgroundClip
                    pendingBackgroundClip = newPending
                    cur.preparedClip = null
                }
                prepared = null
                oldPending?.let { clipboardRepo.discardPreparedClipboard(it.prepared) }
                destDir?.deleteRecursively()
                synchronized(stateLock) { recordCompleted(transferId) }
                val bgMsg = when {
                    item.kind == ItemKind.IMAGE && autoSavedName != null ->
                        "Đã nhận & lưu ảnh ($autoSavedName). Chạm thông báo để nạp vào Clipboard."
                    item.kind == ItemKind.IMAGE ->
                        "Đã nhận ảnh ở nền. Chạm thông báo để nạp vào Clipboard."
                    else ->
                        "Đã nhận văn bản ở nền. Chạm thông báo để nạp vào Clipboard."
                }
                _uiState.value = _uiState.value.copy(hasPendingBackgroundClip = true)
                terminateActiveTransfer(
                    expectedTid = transferId,
                    expectedGen = ctx.generation,
                    state = TransferState.COMPLETED,
                    message = bgMsg,
                    notifyPeerCancel = false,
                    postCleanupAction = {
                        client?.sendStatus(transferId, TransferState.COMPLETED, appliedItemId = item.itemId)
                        onBackgroundClipReady?.invoke(newPending)
                    }
                )
                return
            }

            runOnMainSync {
                synchronized(stateLock) {
                    val cur = activeCtx
                    if (cur == null ||
                        cur.transferId != transferId ||
                        cur.generation != ctx.generation ||
                        !isIncomingValidLocked(cur)
                    ) {
                        throw ProtocolException("ERR_CANCELLED", "Lượt truyền đã hủy trước khi ghi clipboard.")
                    }
                    clipboardRepo.commitPreparedClipboard(commitClip, hasWindowFocus)
                    cur.preparedClip = null
                }
            }
            prepared = null
            // Supersede any older queued background clip so tapping an old notification never overwrites this.
            val staleBg = synchronized(stateLock) {
                pendingBackgroundClip.also { pendingBackgroundClip = null }
            }
            staleBg?.let { clipboardRepo.discardPreparedClipboard(it.prepared) }
            onBackgroundClipConsumed?.invoke()
            val previewAfterCommit = if (commitClip is PreparedIncomingClip.ImageUri) {
                ReceivedImagePreview(
                    contentUri = commitClip.contentUri,
                    mimeType = commitClip.mimeType,
                    sizeBytes = item.sizeBytes,
                    providerFileName = commitClip.providerFileName
                )
            } else {
                null
            }
            _uiState.value = _uiState.value.copy(
                lastReceivedImage = previewAfterCommit,
                hasPendingBackgroundClip = false
            )
            destDir?.deleteRecursively()
            synchronized(stateLock) { recordCompleted(transferId) }
            val kindLabel = if (item.kind == ItemKind.IMAGE) "ảnh" else "văn bản"
            terminateActiveTransfer(
                expectedTid = transferId,
                expectedGen = ctx.generation,
                state = TransferState.COMPLETED,
                message = "Đã nhận $kindLabel từ máy tính vào Clipboard!",
                notifyPeerCancel = false,
                postCleanupAction = {
                    client?.sendStatus(transferId, TransferState.COMPLETED, appliedItemId = item.itemId)
                }
            )
        } catch (t: Throwable) {
            prepared?.let { clipboardRepo.discardPreparedClipboard(it) }
            downloadedFile?.delete()
            destDir?.deleteRecursively()
            val code = (t as? ProtocolException)?.errorCode ?: "ERR_CLIPBOARD_WRITE_FAILED"
            val statusState = when (code) {
                "ERR_SIZE_MISMATCH", "ERR_HASH_MISMATCH" -> TransferState.INTEGRITY_FAILED
                "ERR_CANCELLED" -> TransferState.CANCELLED
                else -> TransferState.FAILED
            }
            terminateActiveTransfer(
                expectedTid = transferId,
                expectedGen = ctx.generation,
                state = statusState,
                message = t.message ?: "Không thể lưu vào Clipboard.",
                notifyPeerCancel = true,
                statusErrorCodeToPeer = code
            )
        }
    }

    private fun deferredStatusRank(state: TransferState): Int = when (state) {
        TransferState.RECEIVED -> 1
        TransferState.AWAITING_SELECTION -> 2
        TransferState.APPLYING -> 3
        TransferState.COMPLETED -> 4
        else -> 0
    }

    private fun createWsListener(connGen: Long): WsEventListener = object : WsEventListener {
        override fun onAuthenticated(serverName: String) {
            val shareToDispatch: PendingOutgoingShare?
            val timeoutToCancel: Job?
            val clientSnap: WsTransport?
            val profileSnap: PairedServerProfile?
            val httpSnap: OkHttpClient?
            synchronized(stateLock) {
                if (connGen != activeWsGeneration || wsClient == null) return
                _uiState.value = _uiState.value.copy(
                    connectionStatus = ConnectionStatus.CONNECTED,
                    serverName = serverName,
                    connectionSubtitle = "Đã kết nối bảo mật với $serverName"
                )
                val pending = pendingShare
                if (pending != null &&
                    pending.expectedFgGen == foregroundGeneration &&
                    (System.currentTimeMillis() - pending.createdAtMs) <= 20_000L
                ) {
                    shareToDispatch = pending
                    pendingShare = null
                    timeoutToCancel = pendingShareTimeoutJob.also { pendingShareTimeoutJob = null }
                    clientSnap = wsClient
                    profileSnap = activeProfile
                    httpSnap = pinnedHttpClient
                } else {
                    shareToDispatch = null
                    timeoutToCancel = null
                    clientSnap = null
                    profileSnap = null
                    httpSnap = null
                }
            }
            timeoutToCancel?.cancel()
            if (!isInForeground && isBackgroundReceiveActive()) {
                // Release MulticastLock immediately once the background WebSocket is up.
                mdnsManager?.stopDiscovery()
            }
            if (shareToDispatch != null && clientSnap != null && profileSnap != null && httpSnap != null) {
                scope.launch(Dispatchers.IO) {
                    if (!quiesceRetiringBeforeStart()) {
                        shareToDispatch.batch.cleanup()
                        emitError("Đang dọn dẹp lượt truyền trước, vui lòng thử lại sau giây lát.")
                        return@launch
                    }
                    launchOutgoingTransfer(
                        client = clientSnap,
                        profile = profileSnap,
                        http = httpSnap,
                        connGen = connGen,
                        fgGen = shareToDispatch.expectedFgGen,
                        hasInputText = false,
                        directText = "",
                        capturedRefs = null,
                        preStagedBatch = shareToDispatch.batch
                    )
                }
            }
        }

        override fun onOfferReceived(offer: TransferOffer) {
            handleIncomingOffer(offer, connGen)
        }

        override fun onAcceptReceived(accept: TransferAccept) {
            val ctx = synchronized(stateLock) {
                if (connGen != activeWsGeneration) return
                activeCtx
            } ?: return
            if (ctx.wsGeneration == connGen && accept.transferId == ctx.transferId && !ctx.cancelled.get()) {
                ctx.acceptDeferred?.complete(accept)
            }
        }

        override fun onTextReceived(text: TransferTextPayload) {
            val ctx: TransferContext
            val offer: TransferOffer
            val item: ClipboardItemMeta
            val expectedFgGen: Long
            val workerToken: Long
            synchronized(stateLock) {
                if (connGen != activeWsGeneration || wsClient == null) return
                ctx = activeCtx ?: return
                if (ctx.wsGeneration != connGen || ctx.terminated.get() || ctx.cancelled.get()) return
                offer = ctx.incomingOffer ?: return
                item = offer.items.firstOrNull() ?: return
                if (text.transferId != ctx.transferId ||
                    text.itemId != item.itemId ||
                    ctx.workerActive ||
                    ctx.activeWorkerToken != 0L ||
                    ctx.wireState != TransferState.ACCEPTED
                ) return
                expectedFgGen = ctx.expectedFgGen
                workerToken = beginWorkerLocked(ctx)
            }
            val entered = AtomicBoolean(false)
            val job = scope.launch {
                entered.set(true)
                try {
                    if (!isIncomingValidLocked(ctx)) {
                        throw ProtocolException("ERR_CANCELLED", "Đã hủy.")
                    }
                    clipboardRepo.prepareIncomingText(text.text, item.sizeBytes, item.sha256)
                    ctx.allItemsDelivered.set(true)
                    ctx.wireState = TransferState.RECEIVED
                    synchronized(stateLock) {
                        if (ctx.wsGeneration == activeWsGeneration) wsClient else null
                    }?.sendStatus(offer.transferId, TransferState.RECEIVED)
                    completeIncomingAfterVerification(offer.transferId, ctx, item, text.text, null, null, expectedFgGen)
                } catch (t: Throwable) {
                    val code = (t as? ProtocolException)?.errorCode ?: "ERR_MALFORMED_MESSAGE"
                    val state = when (code) {
                        "ERR_SIZE_MISMATCH", "ERR_HASH_MISMATCH" -> TransferState.INTEGRITY_FAILED
                        "ERR_CANCELLED" -> TransferState.CANCELLED
                        else -> TransferState.FAILED
                    }
                    terminateActiveTransfer(
                        expectedTid = offer.transferId,
                        expectedGen = ctx.generation,
                        state = state,
                        message = t.message ?: "Nội dung nhận không hợp lệ.",
                        notifyPeerCancel = true,
                        statusErrorCodeToPeer = code
                    )
                } finally {
                    finishWorkerOwnership(ctx, workerToken)
                }
            }
            ctx.job = job
            job.invokeOnCompletion {
                if (!entered.get()) {
                    finishWorkerOwnership(ctx, workerToken)
                }
            }
        }

        override fun onStatusReceived(status: TransferStatusMessage) {
            handleStatusMessage(status, connGen)
        }

        override fun onCancelReceived(transferId: String, reason: String) {
            val ctx = synchronized(stateLock) {
                if (connGen != activeWsGeneration) return
                val cur = activeCtx ?: return
                if (cur.wsGeneration != connGen || cur.transferId != transferId) return
                cur
            }
            terminateActiveTransfer(
                expectedTid = transferId,
                expectedGen = ctx.generation,
                state = TransferState.CANCELLED,
                message = reason,
                notifyPeerCancel = false
            )
        }

        override fun onProtocolError(errorCode: String, errorMessage: String) {
            synchronized(stateLock) {
                if (connGen != activeWsGeneration || wsClient == null) return
                if (errorCode == "ERR_UNAUTHORIZED") {
                    _uiState.value = _uiState.value.copy(
                        connectionStatus = ConnectionStatus.OFFLINE,
                        connectionSubtitle = "Máy tính đã ngắt quyền tin cậy thiết bị này. Hãy ghép nối lại."
                    )
                    scope.launch { discardPendingShare() }
                }
                emitError("$errorMessage ($errorCode)")
            }
        }

        override fun onDisconnected(reason: String) {
            val ctxToFail: TransferContext?
            val prof: PairedServerProfile?
            synchronized(stateLock) {
                if (connGen != activeWsGeneration || wsClient == null) return
                wsClient = null
                activeWsGeneration++
                val cur = activeCtx
                ctxToFail = if (cur != null && cur.wsGeneration == connGen && !cur.wireState.isTerminal) cur else null
                prof = trustStore.loadPairedServer()
                if (prof != null) {
                    _uiState.value = _uiState.value.copy(
                        connectionStatus = ConnectionStatus.OFFLINE,
                        connectionSubtitle = "Chưa kết nối tới ${prof.serverName}"
                    )
                }
            }
            if (ctxToFail != null) {
                terminateActiveTransfer(
                    expectedTid = ctxToFail.transferId,
                    expectedGen = ctxToFail.generation,
                    state = TransferState.FAILED,
                    message = "Mất kết nối trong lúc truyền: $reason",
                    notifyPeerCancel = false
                )
            }
        }
    }

    private fun handleStatusMessage(status: TransferStatusMessage, expectedWsGen: Long) {
        var abortInvalidRoleStatus = false
        var abortPremature = false
        var terminalStateFromPeer: TransferState? = null
        var terminalMsgFromPeer = ""
        var ctxRef: TransferContext? = null
        synchronized(stateLock) {
            if (expectedWsGen != activeWsGeneration) return
            val ctx = activeCtx ?: return
            if (ctx.wsGeneration != expectedWsGen || status.transferId != ctx.transferId || ctx.wireState.isTerminal) return
            ctxRef = ctx

            // R4-A01: Role-aware FSM guard. On incoming WINDOWS_TO_ANDROID transfers, the remote sender
            // MUST NEVER send receiver-owned states (RECEIVED / AWAITING_SELECTION / APPLYING / COMPLETED).
            if (ctx.direction == TransferDirection.WINDOWS_TO_ANDROID &&
                status.state in setOf(
                    TransferState.RECEIVED,
                    TransferState.AWAITING_SELECTION,
                    TransferState.APPLYING,
                    TransferState.COMPLETED
                )
            ) {
                abortInvalidRoleStatus = true
            } else {
                var shouldProcessNow = true
                when (status.state) {
                    TransferState.RECEIVED,
                    TransferState.AWAITING_SELECTION,
                    TransferState.APPLYING,
                    TransferState.COMPLETED -> {
                        if (!ctx.allItemsDelivered.get()) {
                            if (ctx.wireState == TransferState.TRANSFERRING && ctx.allBytesSent.get()) {
                                val rank = deferredStatusRank(status.state)
                                if (rank > ctx.deferredMaxRank) {
                                    ctx.deferredMaxRank = rank
                                    ctx.deferredStatusesByState[status.state] = status
                                } else if (rank == ctx.deferredMaxRank && ctx.deferredUpdateCount < 64) {
                                    ctx.deferredUpdateCount++
                                    ctx.deferredStatusesByState[status.state] = status
                                }
                                shouldProcessNow = false
                            } else {
                                if (status.state == TransferState.COMPLETED) {
                                    abortPremature = true
                                }
                                shouldProcessNow = false
                            }
                        }
                    }
                    else -> Unit
                }
                if (shouldProcessNow) when (status.state) {
                    TransferState.RECEIVED -> {
                        if (ctx.wireState in setOf(TransferState.TRANSFERRING, TransferState.VERIFYING, TransferState.OFFERED) &&
                            ctx.allItemsDelivered.get()
                        ) {
                            ctx.wireState = TransferState.RECEIVED
                            _uiState.value = _uiState.value.copy(
                                transferState = TransferState.RECEIVED,
                                transferMessage = "Máy tính đã nhận đủ dữ liệu...",
                                progressPercent = 96
                            )
                        }
                    }
                    TransferState.AWAITING_SELECTION -> {
                        if (ctx.allItemsDelivered.get() &&
                            ctx.wireState in setOf(TransferState.TRANSFERRING, TransferState.VERIFYING, TransferState.RECEIVED)
                        ) {
                            ctx.wireState = TransferState.AWAITING_SELECTION
                            _uiState.value = _uiState.value.copy(
                                transferState = TransferState.AWAITING_SELECTION,
                                transferMessage = "Máy tính đã nhận đủ — hãy chọn mục trên màn hình máy tính!",
                                isTransferActive = true,
                                progressPercent = 98
                            )
                        }
                    }
                    TransferState.APPLYING -> {
                        if (ctx.allItemsDelivered.get() &&
                            ctx.wireState in setOf(
                                TransferState.TRANSFERRING,
                                TransferState.VERIFYING,
                                TransferState.RECEIVED,
                                TransferState.AWAITING_SELECTION
                            )
                        ) {
                            ctx.wireState = TransferState.APPLYING
                        }
                    }
                    TransferState.COMPLETED -> {
                        val validPrior = ctx.allItemsDelivered.get() &&
                            ctx.allBytesSent.get() &&
                            ctx.wireState in setOf(
                                TransferState.TRANSFERRING,
                                TransferState.VERIFYING,
                                TransferState.RECEIVED,
                                TransferState.AWAITING_SELECTION,
                                TransferState.APPLYING
                            )
                        if (!validPrior) {
                            abortPremature = true
                        } else {
                            recordCompleted(status.transferId)
                            terminalStateFromPeer = TransferState.COMPLETED
                            terminalMsgFromPeer = "Đã gửi xong đến máy tính!"
                        }
                    }
                    TransferState.REJECTED,
                    TransferState.CANCELLED,
                    TransferState.EXPIRED,
                    TransferState.FAILED,
                    TransferState.INTEGRITY_FAILED -> {
                        terminalStateFromPeer = status.state
                        terminalMsgFromPeer = status.errorMessage ?: "Truyền không thành công (${status.errorCode.orEmpty()})"
                    }
                    else -> Unit
                }
            }
        }

        val c = ctxRef ?: return
        if (abortInvalidRoleStatus) {
            terminateActiveTransfer(
                expectedTid = c.transferId,
                expectedGen = c.generation,
                state = TransferState.FAILED,
                message = "Lỗi giao thức: máy gửi không được báo trạng thái ${status.state} trước khi clipboard điện thoại xác nhận.",
                notifyPeerCancel = true,
                statusErrorCodeToPeer = "ERR_MALFORMED_MESSAGE"
            )
            return
        }
        if (abortPremature) {
            terminateActiveTransfer(
                expectedTid = c.transferId,
                expectedGen = c.generation,
                state = TransferState.FAILED,
                message = "Máy tính báo hoàn tất trước khi truyền xong dữ liệu.",
                notifyPeerCancel = true,
                statusErrorCodeToPeer = "ERR_MALFORMED_MESSAGE"
            )
            return
        }
        val finalState = terminalStateFromPeer
        if (finalState != null) {
            terminateActiveTransfer(
                expectedTid = c.transferId,
                expectedGen = c.generation,
                state = finalState,
                message = terminalMsgFromPeer,
                notifyPeerCancel = false
            )
        }
    }

    private fun recordCompleted(transferId: String) {
        if (recentCompletedIds.size >= 128) {
            val iter = recentCompletedIds.iterator()
            if (iter.hasNext()) {
                iter.next()
                iter.remove()
            }
        }
        recentCompletedIds.add(transferId)
    }

    private fun emitError(msg: String) {
        lastErrorMessageForTesting = msg
        _uiState.value = _uiState.value.copy(toastOrError = msg)
    }

    private fun handlePairingFailure(err: Throwable) {
        val msg = friendlyPairingError(err)
        if (trustStore.loadPairedServer() == null) {
            _uiState.value = _uiState.value.copy(
                connectionStatus = ConnectionStatus.NOT_PAIRED,
                serverName = null,
                connectionSubtitle = msg,
                toastOrError = msg
            )
        } else {
            emitError(msg)
            connectIfPaired()
        }
    }

    private fun friendlyPairingError(err: Throwable): String {
        val code = (err as? ProtocolException)?.errorCode
        return when (code) {
            "ERR_PAIRING_EXPIRED" -> "Mã ghép nối đã hết hạn. Hãy bấm 'Tạo mã mới' trên máy tính."
            "ERR_PAIRING_INVALID" -> "Mã ghép nối không đúng hoặc đã được sử dụng."
            "ERR_UNAUTHORIZED" -> "Máy tính đã từ chối yêu cầu ghép nối."
            else -> err.message ?: "Ghép nối không thành công. Hãy kiểm tra cùng mạng Wi-Fi."
        }
    }

    private fun <T> runOnMainSync(block: () -> T): T {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            return block()
        }
        val box = arrayOfNulls<Any>(1)
        val err = arrayOfNulls<Throwable>(1)
        val latch = java.util.concurrent.CountDownLatch(1)
        mainHandler.post {
            try {
                box[0] = block()
            } catch (t: Throwable) {
                err[0] = t
            } finally {
                latch.countDown()
            }
        }
        latch.await()
        err[0]?.let { throw it }
        @Suppress("UNCHECKED_CAST")
        return box[0] as T
    }

    companion object {
        private const val PENDING_BG_CLIP_TTL_MS = 30L * 60L * 1000L
    }
}
