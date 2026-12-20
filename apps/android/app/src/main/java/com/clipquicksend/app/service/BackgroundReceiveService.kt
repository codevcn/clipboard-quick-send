package com.clipquicksend.app.service

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.IBinder
import androidx.core.app.NotificationCompat
import androidx.core.app.ServiceCompat
import androidx.core.content.ContextCompat
import com.clipquicksend.app.AppRuntime
import com.clipquicksend.app.R
import com.clipquicksend.app.protocol.ItemKind
import com.clipquicksend.app.transfer.ConnectionStatus
import com.clipquicksend.app.transfer.PendingBackgroundClip
import com.clipquicksend.app.transfer.TransferController
import com.clipquicksend.app.ui.MainActivity
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch

class BackgroundReceiveService : Service() {

    private val serviceScope = CoroutineScope(SupervisorJob() + Dispatchers.IO)
    private lateinit var controller: TransferController
    private var observerJob: Job? = null
    private var reconnectJob: Job? = null
    private var lastNotifSubtitle: String? = null

    private val clipReadyListener: (PendingBackgroundClip) -> Unit = { clip ->
        showIncomingNotification(this@BackgroundReceiveService, clip)
    }

    override fun onCreate() {
        super.onCreate()
        isRunning = true
        ensureChannels(this)
        controller = AppRuntime.getController(this)
        controller.onBackgroundClipReady = clipReadyListener
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_DISABLE_BG_MODE -> {
                val latest = controller.getSettings()
                controller.saveSettings(latest.copy(backgroundReceiveEnabled = false))
                controller.onBackgroundModeDisabled()
                cancelIncomingNotification(this)
                stopServiceCleanly()
                return START_NOT_STICKY
            }
            ACTION_STOP -> {
                stopServiceCleanly()
                return START_NOT_STICKY
            }
        }

        val serverName = controller.trustStore.loadPairedServer()?.serverName ?: "máy tính"
        val initialText = "Đang chờ nhận từ $serverName"
        lastNotifSubtitle = initialText
        startForegroundSafe(buildServiceNotification(initialText))

        if (!controller.isBackgroundReceiveActive()) {
            stopServiceCleanly()
            return START_NOT_STICKY
        }

        controller.onBackgroundModeEnabled()
        startObserversIfNeeded()
        return START_STICKY
    }

    private fun startObserversIfNeeded() {
        if (observerJob?.isActive != true) {
            observerJob = serviceScope.launch {
                controller.uiState.collect { state ->
                    if (!controller.isBackgroundReceiveActive()) return@collect
                    val name = state.serverName ?: "máy tính"
                    val subtitle = when (state.connectionStatus) {
                        ConnectionStatus.CONNECTED -> "Đang chờ nhận từ $name"
                        ConnectionStatus.DISCOVERING_OR_CONNECTING -> "Đang kết nối tới $name…"
                        ConnectionStatus.OFFLINE -> "Mất kết nối $name — tự thử lại"
                        ConnectionStatus.NOT_PAIRED -> "Chưa ghép nối máy tính"
                    }
                    if (subtitle != lastNotifSubtitle) {
                        lastNotifSubtitle = subtitle
                        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
                        runCatching {
                            nm.notify(NOTIF_ID_SERVICE, buildServiceNotification(subtitle))
                        }
                    }
                }
            }
        }
        if (reconnectJob?.isActive != true) {
            reconnectJob = serviceScope.launch {
                // Initial connection nudge right after entering background mode.
                controller.ensureConnectedForBackground()
                while (isActive) {
                    delay(RECONNECT_INTERVAL_MS)
                    if (!controller.isBackgroundReceiveActive()) {
                        stopServiceCleanly()
                        break
                    }
                    if (!controller.isConnected()) {
                        controller.ensureConnectedForBackground()
                    }
                }
            }
        }
    }

    private fun startForegroundSafe(notification: Notification) {
        val fgsType = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
            ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE
        } else {
            0
        }
        ServiceCompat.startForeground(this, NOTIF_ID_SERVICE, notification, fgsType)
    }

    private fun stopServiceCleanly() {
        observerJob?.cancel()
        reconnectJob?.cancel()
        ServiceCompat.stopForeground(this, ServiceCompat.STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    private fun buildServiceNotification(subtitle: String): Notification {
        val openIntent = Intent(this, MainActivity::class.java).apply {
            flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
        }
        val openPi = PendingIntent.getActivity(
            this,
            REQ_OPEN_APP,
            openIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        val disableIntent = Intent(this, BackgroundReceiveService::class.java).apply {
            action = ACTION_DISABLE_BG_MODE
        }
        val disablePi = PendingIntent.getService(
            this,
            REQ_DISABLE_BG,
            disableIntent,
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        )

        return NotificationCompat.Builder(this, CHANNEL_BG_LISTENER)
            .setSmallIcon(R.drawable.ic_stat_cqs)
            .setContentTitle(getString(R.string.app_name))
            .setContentText(subtitle)
            .setColor(ContextCompat.getColor(this, R.color.cqs_teal))
            .setOngoing(true)
            .setOnlyAlertOnce(true)
            .setSilent(true)
            .setPriority(NotificationCompat.PRIORITY_LOW)
            .setCategory(NotificationCompat.CATEGORY_SERVICE)
            .setVisibility(NotificationCompat.VISIBILITY_PUBLIC)
            .setContentIntent(openPi)
            .addAction(0, "Tắt", disablePi)
            .build()
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        isRunning = false
        observerJob?.cancel()
        reconnectJob?.cancel()
        if (this::controller.isInitialized && controller.onBackgroundClipReady === clipReadyListener) {
            controller.onBackgroundClipReady = null
        }
        serviceScope.cancel()
        super.onDestroy()
    }

    companion object {
        const val CHANNEL_BG_LISTENER = "cqs_bg_listener"
        const val CHANNEL_INCOMING_CLIP = "cqs_incoming_clip"
        const val NOTIF_ID_SERVICE = 1001
        const val NOTIF_ID_INCOMING_CLIP = 1002

        const val ACTION_START = "com.clipquicksend.app.action.BG_START"
        const val ACTION_STOP = "com.clipquicksend.app.action.BG_STOP"
        const val ACTION_DISABLE_BG_MODE = "com.clipquicksend.app.action.BG_DISABLE"
        const val ACTION_APPLY_PENDING_CLIP = "com.clipquicksend.app.action.APPLY_PENDING_CLIP"

        private const val REQ_OPEN_APP = 101
        private const val REQ_DISABLE_BG = 102
        private const val REQ_APPLY_CLIP = 103
        private const val RECONNECT_INTERVAL_MS = 15_000L

        @Volatile
        var isRunning: Boolean = false
            private set

        fun ensureChannels(context: Context) {
            val nm = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            val bgChannel = NotificationChannel(
                CHANNEL_BG_LISTENER,
                "Chạy nền chờ nhận",
                NotificationManager.IMPORTANCE_LOW
            ).apply {
                description = "Thông báo tĩnh khi bật chế độ chạy nền chờ nhận từ máy tính."
                setShowBadge(false)
                enableVibration(false)
                setSound(null, null)
            }
            val incomingChannel = NotificationChannel(
                CHANNEL_INCOMING_CLIP,
                "Dữ liệu nhận từ máy tính",
                NotificationManager.IMPORTANCE_HIGH
            ).apply {
                description = "Thông báo rung khi máy tính gửi văn bản hoặc ảnh khi ứng dụng chạy nền."
                enableVibration(true)
                vibrationPattern = longArrayOf(0L, 140L, 80L, 140L)
                lockscreenVisibility = Notification.VISIBILITY_PRIVATE
            }
            nm.createNotificationChannel(bgChannel)
            nm.createNotificationChannel(incomingChannel)
        }

        fun start(context: Context) {
            ensureChannels(context)
            val intent = Intent(context, BackgroundReceiveService::class.java).apply {
                action = ACTION_START
            }
            runCatching {
                ContextCompat.startForegroundService(context, intent)
            }
        }

        fun stop(context: Context) {
            if (!isRunning) return
            val intent = Intent(context, BackgroundReceiveService::class.java).apply {
                action = ACTION_STOP
            }
            runCatching {
                context.stopService(intent)
            }
        }

        fun showIncomingNotification(context: Context, clip: PendingBackgroundClip) {
            ensureChannels(context)
            val applyIntent = Intent(context, MainActivity::class.java).apply {
                action = ACTION_APPLY_PENDING_CLIP
                flags = Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP
            }
            val applyPi = PendingIntent.getActivity(
                context,
                REQ_APPLY_CLIP,
                applyIntent,
                PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
            )

            val isImage = clip.itemMeta.kind == ItemKind.IMAGE
            val title = when {
                isImage && clip.autoSavedDisplayName != null ->
                    "Đã nhận & lưu ảnh từ ${clip.serverName}"
                isImage ->
                    "Đã nhận ảnh từ ${clip.serverName}"
                else ->
                    "Đã nhận văn bản từ ${clip.serverName}"
            }
            val body = when {
                isImage && clip.autoSavedDisplayName != null ->
                    "Đã lưu vào Pictures/ClipboardQuickSend. Chạm để nạp vào Clipboard."
                isImage ->
                    "Chạm để nạp vào Clipboard và xem/lưu ảnh."
                else ->
                    "Chạm để nạp vào Clipboard (${clip.itemMeta.sizeBytes} bytes)."
            }

            val publicVersion = NotificationCompat.Builder(context, CHANNEL_INCOMING_CLIP)
                .setSmallIcon(R.drawable.ic_stat_cqs)
                .setContentTitle(context.getString(R.string.app_name))
                .setContentText("Có dữ liệu mới từ máy tính. Chạm để mở.")
                .setColor(ContextCompat.getColor(context, R.color.cqs_teal))
                .build()

            val notif = NotificationCompat.Builder(context, CHANNEL_INCOMING_CLIP)
                .setSmallIcon(R.drawable.ic_stat_cqs)
                .setContentTitle(title)
                .setContentText(body)
                .setColor(ContextCompat.getColor(context, R.color.cqs_teal))
                .setAutoCancel(true)
                .setPriority(NotificationCompat.PRIORITY_HIGH)
                .setCategory(NotificationCompat.CATEGORY_MESSAGE)
                .setDefaults(NotificationCompat.DEFAULT_VIBRATE)
                .setVibrate(longArrayOf(0L, 140L, 80L, 140L))
                .setVisibility(NotificationCompat.VISIBILITY_PRIVATE)
                .setPublicVersion(publicVersion)
                .setContentIntent(applyPi)
                .build()

            val nm = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            runCatching {
                nm.notify(NOTIF_ID_INCOMING_CLIP, notif)
            }
        }

        fun cancelIncomingNotification(context: Context) {
            val nm = context.getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
            nm.cancel(NOTIF_ID_INCOMING_CLIP)
        }
    }
}
