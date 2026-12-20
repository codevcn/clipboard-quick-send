package com.clipquicksend.app.ui

import android.Manifest
import android.app.Dialog
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Color
import android.graphics.Rect
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.text.Editable
import android.text.TextWatcher
import android.view.LayoutInflater
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.ImageButton
import android.widget.TextView
import android.widget.Toast
import androidx.activity.SystemBarStyle
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.content.pm.ShortcutInfoCompat
import androidx.core.content.pm.ShortcutManagerCompat
import androidx.core.graphics.drawable.IconCompat
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import androidx.lifecycle.lifecycleScope
import com.clipquicksend.app.AppRuntime
import com.clipquicksend.app.BuildConfig
import com.clipquicksend.app.R
import com.clipquicksend.app.databinding.ActivityMainBinding
import com.clipquicksend.app.media.MediaStoreImageSaver
import com.clipquicksend.app.protocol.ItemKind
import com.clipquicksend.app.security.AndroidAppSettings
import com.clipquicksend.app.service.BackgroundReceiveService
import com.clipquicksend.app.transfer.ConnectionStatus
import com.clipquicksend.app.transfer.MainUiState
import com.clipquicksend.app.transfer.PendingIncomingConfirmation
import com.clipquicksend.app.transfer.ReceivedImagePreview
import com.clipquicksend.app.transfer.TransferController
import com.clipquicksend.app.update.AndroidUpdateInfo
import com.clipquicksend.app.update.UpdateCheckResult
import com.clipquicksend.app.update.UpdateManager
import com.google.android.material.button.MaterialButton
import com.google.android.material.switchmaterial.SwitchMaterial
import com.journeyapps.barcodescanner.ScanContract
import com.journeyapps.barcodescanner.ScanOptions
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class MainActivity : AppCompatActivity() {

    private sealed class PendingExternalSend {
        data class ImageUris(val uris: List<Uri>, val mimeHints: List<String>) : PendingExternalSend()
        data class PlainText(val text: String) : PendingExternalSend()
    }

    private lateinit var binding: ActivityMainBinding
    private lateinit var controller: TransferController
    private var activeConfirmationDialog: AlertDialog? = null
    private var activityWindowFocus: Boolean = false
    private var activityResumed: Boolean = false
    private var activityStarted: Boolean = false
    private var dlgConfirmFocusGrace: Boolean = false
    private var deferredExternalSend: PendingExternalSend? = null
    private var lastShortcutServerName: String? = "__UNSET__"
    private var sendBtnIcon: Drawable? = null
    private var currentPreview: ReceivedImagePreview? = null
    private var renderedPreviewUri: Uri? = null
    private var previewBitmap: Bitmap? = null
    private var previewDecodeJob: Job? = null
    private var pendingSavePreview: ReceivedImagePreview? = null
    private var lastAutoSavedFileName: String? = null
    private var activeLightboxDialog: Dialog? = null
    private var activeBgClipDialog: AlertDialog? = null
    private var pendingApplyFromNotification: Boolean = false
    private var lastServiceSyncedRunning: Boolean? = null

    private var availableUpdate: AndroidUpdateInfo? = null
    private var updateCheckInProgress: Boolean = false
    private var updateStatusMessage: String = "Phiên bản hiện tại: v${BuildConfig.VERSION_NAME}"
    private var updateCheckJob: Job? = null
    private var refreshSettingsUpdateUi: (() -> Unit)? = null

    private val saveImageDocLauncher =
        registerForActivityResult(ActivityResultContracts.CreateDocument("image/*")) { destUri ->
            val source = pendingSavePreview
            pendingSavePreview = null
            if (destUri != null && source != null) {
                lifecycleScope.launch {
                    val ok = copyUriToDestination(source.contentUri, destUri)
                    Toast.makeText(
                        this@MainActivity,
                        if (ok) "Đã lưu ảnh thành công." else "Không thể lưu ảnh (tệp tạm có thể đã hết hạn).",
                        Toast.LENGTH_LONG
                    ).show()
                }
            }
        }

    private fun updateControllerWindowFocus() {
        val dlgFocusedOrResumed = activityResumed &&
            (activeConfirmationDialog?.isShowing == true || dlgConfirmFocusGrace)
        controller.hasWindowFocus = activityWindowFocus || dlgFocusedOrResumed
    }

    @androidx.annotation.VisibleForTesting
    internal fun getControllerForTesting(): TransferController = controller

    private val qrLauncher = registerForActivityResult(ScanContract()) { result ->
        val contents = result?.contents
        if (!contents.isNullOrBlank()) {
            controller.pairWithQr(contents)
        }
    }

    private val pickImageLauncher =
        registerForActivityResult(ActivityResultContracts.PickVisualMedia()) { uri ->
            if (uri != null) {
                val mime = runCatching { contentResolver.getType(uri) }.getOrNull()
                val hints = if (!mime.isNullOrBlank()) listOf(mime) else listOf("image/*")
                val payload = PendingExternalSend.ImageUris(listOf(uri), hints)
                if (activityStarted) {
                    dispatchExternalSend(payload)
                } else {
                    deferredExternalSend = payload
                }
            }
        }

    private val cameraPermLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            if (granted) {
                launchQrScanner()
            } else {
                Toast.makeText(
                    this,
                    "Bạn có thể dùng 'Nhập thủ công' nếu không cấp quyền camera.",
                    Toast.LENGTH_LONG
                ).show()
            }
        }

    private val notifPermLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            if (!granted) {
                Toast.makeText(
                    this,
                    "Đã bật chạy nền, nhưng quyền thông báo đang tắt nên bạn sẽ không thấy cảnh báo rung.",
                    Toast.LENGTH_LONG
                ).show()
            }
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.dark(Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.light(Color.TRANSPARENT, Color.TRANSPARENT)
        )
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        WindowInsetsControllerCompat(window, binding.root).apply {
            isAppearanceLightStatusBars = false
            isAppearanceLightNavigationBars = true
        }
        applyWindowInsets()

        controller = AppRuntime.getController(this)
        val appCtx = applicationContext
        controller.onBackgroundClipConsumed = {
            BackgroundReceiveService.cancelIncomingNotification(appCtx)
        }
        sendBtnIcon = ContextCompat.getDrawable(this, R.drawable.ic_send_horizontal)
        setupInputControls()
        setupButtons()
        observeUiState()
        maybeAutoCheckUpdates()

        if (savedInstanceState == null) {
            if (intent?.action == BackgroundReceiveService.ACTION_APPLY_PENDING_CLIP) {
                pendingApplyFromNotification = true
            } else {
                deferredExternalSend = extractSharePayload(intent)
            }
        }
        // Keep focus off EditText on launch.
        binding.rootLayout.requestFocus()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        if (intent.action == BackgroundReceiveService.ACTION_APPLY_PENDING_CLIP) {
            pendingApplyFromNotification = true
            if (activityWindowFocus) {
                handlePendingBackgroundClipOnFocus()
            }
            return
        }
        val payload = extractSharePayload(intent) ?: return
        if (activityStarted) {
            dispatchExternalSend(payload)
        } else {
            deferredExternalSend = payload
        }
    }

    override fun onStart() {
        super.onStart()
        activityStarted = true
        controller.onForegroundStart()
        if (controller.isBackgroundReceiveActive()) {
            BackgroundReceiveService.start(this)
            lastServiceSyncedRunning = true
        }
        val pending = deferredExternalSend
        deferredExternalSend = null
        if (pending != null) {
            dispatchExternalSend(pending)
        }
    }

    override fun onResume() {
        super.onResume()
        activityResumed = true
        updateControllerWindowFocus()
    }

    override fun onPause() {
        activityResumed = false
        dlgConfirmFocusGrace = false
        updateControllerWindowFocus()
        super.onPause()
    }

    override fun onStop() {
        activityStarted = false
        super.onStop()
        dlgConfirmFocusGrace = false
        activeConfirmationDialog?.dismiss()
        activeConfirmationDialog = null
        activeBgClipDialog?.dismiss()
        activeBgClipDialog = null
        activeLightboxDialog?.dismiss()
        activeLightboxDialog = null
        updateControllerWindowFocus()
        controller.onForegroundStop()
    }

    override fun onDestroy() {
        previewDecodeJob?.cancel()
        previewBitmap = null
        updateCheckJob?.cancel()
        refreshSettingsUpdateUi = null
        if (isFinishing && !controller.isBackgroundReceiveActive()) {
            AppRuntime.destroyIfIdle()
        }
        super.onDestroy()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        activityWindowFocus = hasFocus
        if (hasFocus) {
            dlgConfirmFocusGrace = false
        }
        updateControllerWindowFocus()
        if (hasFocus) {
            handlePendingBackgroundClipOnFocus()
        }
    }

    private fun handlePendingBackgroundClipOnFocus() {
        val pending = controller.peekPendingBackgroundClip() ?: run {
            pendingApplyFromNotification = false
            return
        }
        val forceImmediate = pendingApplyFromNotification ||
            !controller.getSettings().confirmBeforeApplyingClipboard
        pendingApplyFromNotification = false
        if (forceImmediate) {
            val msg = controller.consumePendingBackgroundClipIfReady(hasWindowFocus = true)
            if (!msg.isNullOrBlank()) {
                Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
            }
            return
        }
        if (activeBgClipDialog?.isShowing == true) return
        val kindDesc = if (pending.itemMeta.kind == ItemKind.IMAGE) {
            "ảnh (${pending.itemMeta.sizeBytes / 1024} KiB)"
        } else {
            "văn bản (${pending.itemMeta.sizeBytes} bytes)"
        }
        val dlg = AlertDialog.Builder(this)
            .setTitle("Nhận clipboard từ máy tính")
            .setMessage("Máy tính đã gửi $kindDesc khi ứng dụng chạy nền. Bạn có muốn nạp vào Clipboard không?")
            .setPositiveButton("Lưu vào Clipboard") { _, _ ->
                activeBgClipDialog = null
                val msg = controller.consumePendingBackgroundClipIfReady(hasWindowFocus = true)
                if (!msg.isNullOrBlank()) {
                    Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
                }
            }
            .setNegativeButton("Bỏ qua") { _, _ ->
                activeBgClipDialog = null
                controller.discardPendingBackgroundClip()
            }
            .setOnCancelListener {
                activeBgClipDialog = null
            }
            .create()
        activeBgClipDialog = dlg
        dlg.show()
    }

    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        if (ev.action == MotionEvent.ACTION_DOWN) {
            val focused = currentFocus
            if (focused is EditText) {
                val outRect = Rect()
                focused.getGlobalVisibleRect(outRect)
                if (!outRect.contains(ev.rawX.toInt(), ev.rawY.toInt())) {
                    focused.clearFocus()
                    binding.rootLayout.requestFocus()
                    val imm = getSystemService(Context.INPUT_METHOD_SERVICE) as? InputMethodManager
                    imm?.hideSoftInputFromWindow(focused.windowToken, 0)
                }
            }
        }
        return super.dispatchTouchEvent(ev)
    }

    private fun applyWindowInsets() {
        val topBarBaseLeft = binding.topBar.paddingLeft
        val topBarBaseTop = binding.topBar.paddingTop
        val topBarBaseRight = binding.topBar.paddingRight
        val topBarBaseBottom = binding.topBar.paddingBottom

        val scrollBaseLeft = binding.mainScrollView.paddingLeft
        val scrollBaseTop = binding.mainScrollView.paddingTop
        val scrollBaseRight = binding.mainScrollView.paddingRight
        val scrollBaseBottom = binding.mainScrollView.paddingBottom

        val bottomBaseLeft = binding.bottomSendBar.paddingLeft
        val bottomBaseTop = binding.bottomSendBar.paddingTop
        val bottomBaseRight = binding.bottomSendBar.paddingRight
        val bottomBaseBottom = binding.bottomSendBar.paddingBottom

        ViewCompat.setOnApplyWindowInsetsListener(binding.rootLayout) { _, insets ->
            val topInsets = insets.getInsets(
                WindowInsetsCompat.Type.statusBars() or WindowInsetsCompat.Type.displayCutout()
            )
            val bottomInsets = insets.getInsets(
                WindowInsetsCompat.Type.navigationBars() or WindowInsetsCompat.Type.ime()
            )
            val sideInsets = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout()
            )

            binding.topBar.setPadding(
                topBarBaseLeft + sideInsets.left,
                topBarBaseTop + topInsets.top,
                topBarBaseRight + sideInsets.right,
                topBarBaseBottom
            )
            binding.mainScrollView.setPadding(
                scrollBaseLeft + sideInsets.left,
                scrollBaseTop,
                scrollBaseRight + sideInsets.right,
                scrollBaseBottom
            )
            binding.bottomSendBar.setPadding(
                bottomBaseLeft + sideInsets.left,
                bottomBaseTop,
                bottomBaseRight + sideInsets.right,
                bottomBaseBottom + bottomInsets.bottom
            )
            insets
        }
        ViewCompat.requestApplyInsets(binding.rootLayout)
    }

    private fun extractSharePayload(intent: Intent?): PendingExternalSend? {
        if (intent == null) return null
        val action = intent.action ?: return null
        val type = intent.type.orEmpty()
        val mimeHints = buildList {
            if (type.isNotBlank()) add(type)
            val desc = intent.clipData?.description
            if (desc != null) {
                for (i in 0 until desc.mimeTypeCount) {
                    val m = desc.getMimeType(i)
                    if (!m.isNullOrBlank()) add(m)
                }
            }
        }
        return when (action) {
            Intent.ACTION_SEND -> {
                val streamUri = readParcelableUriExtra(intent)
                    ?: if (type.startsWith("image/")) intent.clipData?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.uri else null
                if (streamUri != null) {
                    PendingExternalSend.ImageUris(listOf(streamUri), mimeHints)
                } else {
                    val sharedText = intent.getCharSequenceExtra(Intent.EXTRA_TEXT)?.toString()
                        ?: if (type == "text/plain") {
                            intent.clipData?.takeIf { it.itemCount > 0 }?.getItemAt(0)?.coerceToText(this)?.toString()
                        } else {
                            null
                        }
                    sharedText?.takeIf { it.isNotEmpty() }?.let { PendingExternalSend.PlainText(it) }
                }
            }
            Intent.ACTION_SEND_MULTIPLE -> {
                val uris = readParcelableUriListExtra(intent).ifEmpty {
                    val cd = intent.clipData
                    if (cd != null) {
                        (0 until cd.itemCount).mapNotNull { cd.getItemAt(it)?.uri }
                    } else {
                        emptyList()
                    }
                }
                if (uris.isNotEmpty()) PendingExternalSend.ImageUris(uris, mimeHints) else null
            }
            else -> null
        }
    }

    @Suppress("DEPRECATION")
    private fun readParcelableUriExtra(intent: Intent): Uri? =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            intent.getParcelableExtra(Intent.EXTRA_STREAM, Uri::class.java)
        } else {
            intent.getParcelableExtra(Intent.EXTRA_STREAM)
        }

    @Suppress("DEPRECATION")
    private fun readParcelableUriListExtra(intent: Intent): List<Uri> =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            intent.getParcelableArrayListExtra(Intent.EXTRA_STREAM, Uri::class.java) ?: emptyList()
        } else {
            intent.getParcelableArrayListExtra(Intent.EXTRA_STREAM) ?: emptyList()
        }

    private fun dispatchExternalSend(payload: PendingExternalSend) {
        when (payload) {
            is PendingExternalSend.ImageUris ->
                controller.sendPickedOrSharedUris(payload.uris, payload.mimeHints)
            is PendingExternalSend.PlainText ->
                controller.sendSharedText(payload.text)
        }
    }

    private fun updateDirectShareShortcut(serverName: String?) {
        if (serverName == lastShortcutServerName) return
        lastShortcutServerName = serverName
        runCatching {
            val shortcutId = "share_to_pc"
            if (serverName.isNullOrBlank()) {
                ShortcutManagerCompat.removeDynamicShortcuts(this, listOf(shortcutId))
                return
            }
            val shortcutIntent = Intent(Intent.ACTION_SEND).apply {
                setClass(this@MainActivity, MainActivity::class.java)
                type = "*/*"
            }
            val shortcut = ShortcutInfoCompat.Builder(this, shortcutId)
                .setShortLabel("Gửi đến $serverName")
                .setLongLabel("Gửi nhanh đến $serverName")
                .setIcon(IconCompat.createWithResource(this, R.mipmap.ic_launcher))
                .setCategories(setOf("com.clipquicksend.app.category.SHARE_TO_PC"))
                .setLongLived(true)
                .setIntent(shortcutIntent)
                .build()
            ShortcutManagerCompat.pushDynamicShortcut(this, shortcut)
        }
    }

    private fun updateInputHintStyle(hasText: Boolean) {
        binding.btnClearText.visibility = if (hasText) View.VISIBLE else View.GONE
        if (hasText) {
            binding.tvInputHintRule.text =
                "Bấm gửi sẽ tự động copy văn bản ở trên vào Clipboard rồi gửi đến máy tính"
            binding.tvInputHintRule.setTypeface(null, Typeface.BOLD)
            binding.tvInputHintRule.setTextColor(ContextCompat.getColor(this, R.color.cqs_teal))
        } else {
            binding.tvInputHintRule.text =
                "Bạn chưa nhập văn bản vào ô nhập ở trên — bấm gửi sẽ dùng dữ liệu từ clipboard hiện tại"
            binding.tvInputHintRule.setTypeface(null, Typeface.NORMAL)
            binding.tvInputHintRule.setTextColor(ContextCompat.getColor(this, R.color.cqs_text_secondary))
        }
    }

    private fun setupInputControls() {
        binding.etQuickText.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) {
                updateInputHintStyle(!s.isNullOrEmpty())
            }
        })
        updateInputHintStyle(!binding.etQuickText.text.isNullOrEmpty())

        // Clears ONLY the input TextField; never touches Android system clipboard!
        binding.btnClearText.setOnClickListener {
            binding.etQuickText.text?.clear()
        }
    }

    private fun setupButtons() {
        binding.btnSendToPc.setOnClickListener {
            val text = binding.etQuickText.text?.toString()
            controller.sendFromUi(text)
        }

        binding.btnPickImage.setOnClickListener {
            pickImageLauncher.launch(
                PickVisualMediaRequest(ActivityResultContracts.PickVisualMedia.ImageOnly)
            )
        }

        binding.btnReconnect.setOnClickListener {
            controller.forceReconnect()
        }

        binding.btnCancelTransfer.setOnClickListener {
            controller.cancelActiveTransfer()
        }

        binding.btnScanQr.setOnClickListener {
            val granted = ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) ==
                PackageManager.PERMISSION_GRANTED
            if (granted) {
                launchQrScanner()
            } else {
                cameraPermLauncher.launch(Manifest.permission.CAMERA)
            }
        }

        binding.btnManualPair.setOnClickListener {
            showManualPairDialog()
        }

        binding.btnTopSettings.setOnClickListener {
            showSettingsDialog()
        }

        binding.ivReceivedPreview.setOnClickListener {
            currentPreview?.let { showImageLightbox(it) }
        }

        binding.btnSaveReceivedImage.setOnClickListener {
            currentPreview?.let { saveImageToDevice(it) }
        }

        binding.btnDismissPreview.setOnClickListener {
            controller.dismissReceivedImagePreview()
        }
    }

    private fun launchQrScanner() {
        val opts = ScanOptions().apply {
            setDesiredBarcodeFormats(ScanOptions.QR_CODE)
            setPrompt("Đưa camera vào mã QR trên cửa sổ ghép nối máy tính")
            setBeepEnabled(false)
            setOrientationLocked(true)
        }
        qrLauncher.launch(opts)
    }

    private fun observeUiState() {
        lifecycleScope.launch {
            controller.uiState.collect { state ->
                renderState(state)
            }
        }
    }

    private fun renderState(state: MainUiState) {
        val dotBg = binding.viewStatusDot.background as? GradientDrawable
        when (state.connectionStatus) {
            ConnectionStatus.CONNECTED -> {
                dotBg?.setColor(ContextCompat.getColor(this, R.color.cqs_teal))
                binding.tvConnectionTitle.text = "Đã kết nối: ${state.serverName ?: "Máy tính"}"
                binding.btnReconnect.visibility = View.VISIBLE
                binding.layoutPairActions.visibility = View.GONE
            }
            ConnectionStatus.DISCOVERING_OR_CONNECTING -> {
                dotBg?.setColor(ContextCompat.getColor(this, R.color.cqs_warning))
                binding.tvConnectionTitle.text = "Đang kết nối ${state.serverName ?: "máy tính"}..."
                binding.btnReconnect.visibility = View.VISIBLE
                binding.layoutPairActions.visibility = View.VISIBLE
            }
            ConnectionStatus.OFFLINE -> {
                dotBg?.setColor(ContextCompat.getColor(this, R.color.cqs_warning))
                binding.tvConnectionTitle.text = "Không kết nối được với ${state.serverName ?: "máy tính"}"
                binding.btnReconnect.visibility = View.VISIBLE
                binding.layoutPairActions.visibility = View.VISIBLE
            }
            ConnectionStatus.NOT_PAIRED -> {
                dotBg?.setColor(ContextCompat.getColor(this, R.color.cqs_text_secondary))
                binding.tvConnectionTitle.text = "Chưa ghép nối máy tính"
                binding.btnReconnect.visibility = View.GONE
                binding.layoutPairActions.visibility = View.VISIBLE
            }
        }
        binding.tvConnectionSubtitle.text = state.connectionSubtitle
        binding.btnReconnect.isEnabled = !state.isTransferActive
        binding.btnPickImage.isEnabled = !state.isTransferActive &&
            state.connectionStatus != ConnectionStatus.NOT_PAIRED

        updateDirectShareShortcut(state.serverName)

        binding.tvPrivacyFooter.text = if (state.backgroundReceiveEnabled) {
            "Đang bật chạy nền chờ nhận từ máy tính • Chỉ đọc clipboard khi bạn bấm gửi"
        } else {
            "Chỉ đọc và truyền clipboard khi bạn bấm nút • Không chạy ngầm"
        }
        val shouldRunBg = state.backgroundReceiveEnabled && state.connectionStatus != ConnectionStatus.NOT_PAIRED
        if (activityStarted && shouldRunBg != lastServiceSyncedRunning) {
            lastServiceSyncedRunning = shouldRunBg
            if (shouldRunBg) {
                BackgroundReceiveService.start(this)
            } else {
                BackgroundReceiveService.stop(this)
            }
        }

        binding.tvTransferMessage.text = state.transferMessage
        binding.layoutProgressRow.visibility = if (state.isTransferActive) View.VISIBLE else View.GONE
        binding.progressTransfer.setProgressCompat(state.progressPercent, true)

        val canSendNow = !state.isTransferActive && state.connectionStatus == ConnectionStatus.CONNECTED
        binding.btnSendToPc.isEnabled = canSendNow
        if (canSendNow) {
            binding.btnSendToPc.text = getString(R.string.btn_send_to_pc)
            binding.btnSendToPc.icon = sendBtnIcon
            binding.btnSendToPc.iconGravity = MaterialButton.ICON_GRAVITY_TEXT_END
        } else {
            binding.btnSendToPc.icon = null
            binding.btnSendToPc.text = when {
                state.isTransferActive -> "Đang gửi…"
                state.connectionStatus == ConnectionStatus.NOT_PAIRED -> "Kết nối máy tính để bắt đầu"
                state.connectionStatus == ConnectionStatus.DISCOVERING_OR_CONNECTING -> "Đang kết nối máy tính…"
                else -> "Chưa kết nối được máy tính"
            }
        }

        renderReceivedImagePreview(state.lastReceivedImage)

        state.toastOrError?.let { msg ->
            Toast.makeText(this, msg, Toast.LENGTH_LONG).show()
            controller.clearToast()
        }

        val pending = state.pendingConfirmation
        if (pending != null && activeConfirmationDialog == null) {
            showIncomingConfirmationDialog(pending)
        } else if (pending == null && activeConfirmationDialog != null) {
            val dlg = activeConfirmationDialog
            activeConfirmationDialog = null
            if (activityResumed) {
                dlgConfirmFocusGrace = true
            }
            dlg?.dismiss()
            updateControllerWindowFocus()
        }
    }

    private fun showIncomingConfirmationDialog(pending: PendingIncomingConfirmation) {
        val kindDesc = if (pending.itemMeta.kind == ItemKind.IMAGE) {
            "ảnh (${pending.itemMeta.sizeBytes / 1024} KiB)"
        } else {
            "văn bản (${pending.itemMeta.sizeBytes} bytes)"
        }
        val dlg = AlertDialog.Builder(this)
            .setTitle("Nhận clipboard từ máy tính")
            .setMessage("Máy tính vừa gửi $kindDesc. Bạn có muốn lưu vào clipboard điện thoại không?")
            .setPositiveButton("Lưu vào Clipboard") { _, _ ->
                activeConfirmationDialog = null
                if (activityResumed) {
                    dlgConfirmFocusGrace = true
                }
                updateControllerWindowFocus()
                controller.resolveIncomingConfirmation(true)
            }
            .setNegativeButton("Bỏ qua") { _, _ ->
                activeConfirmationDialog = null
                updateControllerWindowFocus()
                controller.resolveIncomingConfirmation(false)
            }
            .setOnCancelListener {
                activeConfirmationDialog = null
                updateControllerWindowFocus()
                controller.resolveIncomingConfirmation(false)
            }
            .create()
        dlg.setOnDismissListener {
            if (activeConfirmationDialog === dlg) {
                activeConfirmationDialog = null
            }
            updateControllerWindowFocus()
        }
        activeConfirmationDialog = dlg
        updateControllerWindowFocus()
        dlg.show()
    }

    private fun showManualPairDialog() {
        val view = LayoutInflater.from(this).inflate(R.layout.dialog_manual_pair, null)
        val etIp = view.findViewById<EditText>(R.id.etHostIp)
        val etPort = view.findViewById<EditText>(R.id.etPort)
        val etHost = view.findViewById<EditText>(R.id.etServerId)
        val etFp = view.findViewById<EditText>(R.id.etCertShaPrefix)
        val etToken = view.findViewById<EditText>(R.id.etPairingToken)

        AlertDialog.Builder(this)
            .setTitle("Kết nối thủ công")
            .setView(view)
            .setPositiveButton("Ghép nối") { _, _ ->
                val portVal = etPort.text.toString().toIntOrNull() ?: 48721
                controller.pairManually(
                    hostIp = etIp.text.toString(),
                    port = portVal,
                    serverHost = etHost.text.toString(),
                    certShaPrefixOrFull = etFp.text.toString(),
                    pairingToken = etToken.text.toString()
                )
            }
            .setNegativeButton("Hủy", null)
            .show()
    }

    private fun showSettingsDialog() {
        val view = LayoutInflater.from(this).inflate(R.layout.dialog_settings, null)
        val swAutoCheck = view.findViewById<SwitchMaterial>(R.id.switchAutoCheckUpdates)
        val swConfirm = view.findViewById<SwitchMaterial>(R.id.switchConfirmReceive)
        val swAutoSave = view.findViewById<SwitchMaterial>(R.id.switchAutoSaveImages)
        val swBgReceive = view.findViewById<SwitchMaterial>(R.id.switchBackgroundReceive)
        val tvSummary = view.findViewById<TextView>(R.id.tvPairedServerSummary)
        val layoutOpenAbout = view.findViewById<View>(R.id.layoutOpenAbout)
        val tvVersionBadge = view.findViewById<TextView>(R.id.tvSettingsVersionBadge)

        val viewInlineDot = view.findViewById<View>(R.id.viewInlineUpdateDot)
        val tvUpdateTitle = view.findViewById<TextView>(R.id.tvUpdateTitle)
        val tvUpdateStatus = view.findViewById<TextView>(R.id.tvUpdateStatus)
        val tvUpdateNotes = view.findViewById<TextView>(R.id.tvUpdateNotes)
        val btnUpdateAction = view.findViewById<MaterialButton>(R.id.btnUpdateAction)

        tvVersionBadge.text = "v${BuildConfig.VERSION_NAME}"

        val currentSettings = controller.getSettings()
        swAutoCheck.isChecked = currentSettings.autoCheckUpdates
        swConfirm.isChecked = currentSettings.confirmBeforeApplyingClipboard
        swAutoSave.isChecked = currentSettings.autoSaveReceivedImages
        swBgReceive.isChecked = currentSettings.backgroundReceiveEnabled

        val bindUpdateSection: () -> Unit = {
            val info = availableUpdate
            val hasUpdate = info != null
            viewInlineDot.visibility = if (hasUpdate) View.VISIBLE else View.GONE
            binding.viewUpdateDot.visibility = if (hasUpdate) View.VISIBLE else View.GONE
            tvUpdateTitle.text = if (hasUpdate) {
                "Có bản cập nhật mới: v${info.versionName}"
            } else {
                "Cập nhật ứng dụng"
            }
            tvUpdateStatus.text = updateStatusMessage
            if (hasUpdate && info.notes.isNotBlank()) {
                tvUpdateNotes.text = info.notes
                tvUpdateNotes.visibility = View.VISIBLE
            } else {
                tvUpdateNotes.visibility = View.GONE
            }
            if (updateCheckInProgress) {
                btnUpdateAction.text = "Đang kiểm tra…"
                btnUpdateAction.isEnabled = false
            } else {
                btnUpdateAction.text = if (hasUpdate) "Cập nhật ngay" else "Kiểm tra cập nhật"
                btnUpdateAction.isEnabled = true
            }
        }
        refreshSettingsUpdateUi = bindUpdateSection
        bindUpdateSection()

        btnUpdateAction.setOnClickListener {
            val info = availableUpdate
            if (info != null) {
                openUpdateInBrowser(info)
            } else {
                runUpdateCheck(manual = true)
            }
        }

        val paired = controller.trustStore.loadPairedServer()
        tvSummary.text = if (paired != null) {
            "Máy tính đã ghép nối: ${paired.serverName}\nCổng TLS: ${paired.port}"
        } else {
            "Chưa có máy tính nào được ghép nối."
        }

        val builder = AlertDialog.Builder(this)
            .setTitle("Cài đặt")
            .setView(view)
            .setPositiveButton("Lưu") { _, _ ->
                val latest = controller.getSettings()
                val wantBg = swBgReceive.isChecked
                controller.saveSettings(
                    AndroidAppSettings(
                        confirmBeforeApplyingClipboard = swConfirm.isChecked,
                        autoSaveReceivedImages = swAutoSave.isChecked,
                        backgroundReceiveEnabled = wantBg,
                        autoCheckUpdates = swAutoCheck.isChecked,
                        lastUpdateCheckMs = latest.lastUpdateCheckMs
                    )
                )
                if (wantBg) {
                    controller.onBackgroundModeEnabled()
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
                        ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) !=
                        PackageManager.PERMISSION_GRANTED
                    ) {
                        notifPermLauncher.launch(Manifest.permission.POST_NOTIFICATIONS)
                    }
                    if (controller.trustStore.loadPairedServer() != null) {
                        BackgroundReceiveService.start(this)
                        lastServiceSyncedRunning = true
                    } else {
                        Toast.makeText(
                            this,
                            "Đã bật chạy nền — dịch vụ sẽ tự kích hoạt sau khi bạn ghép nối máy tính.",
                            Toast.LENGTH_LONG
                        ).show()
                    }
                } else {
                    controller.onBackgroundModeDisabled()
                    BackgroundReceiveService.stop(this)
                    lastServiceSyncedRunning = false
                }
            }
            .setNegativeButton("Đóng", null)

        if (paired != null) {
            builder.setNeutralButton("Ngắt ghép nối") { _, _ ->
                controller.unpairServer()
                BackgroundReceiveService.stop(this)
                lastServiceSyncedRunning = false
                Toast.makeText(this, "Đã ngắt ghép nối khỏi ${paired.serverName}", Toast.LENGTH_SHORT).show()
            }
        }
        val dlg = builder.show()
        dlg.setOnDismissListener {
            if (refreshSettingsUpdateUi === bindUpdateSection) {
                refreshSettingsUpdateUi = null
            }
        }
        layoutOpenAbout.setOnClickListener {
            dlg.dismiss()
            showAboutDialog()
        }
    }

    private fun maybeAutoCheckUpdates() {
        val settings = controller.getSettings()
        if (!settings.autoCheckUpdates) return
        if (!UpdateManager.isCooldownElapsed(System.currentTimeMillis(), settings.lastUpdateCheckMs)) {
            return
        }
        runUpdateCheck(manual = false)
    }

    private fun runUpdateCheck(manual: Boolean) {
        if (updateCheckInProgress) return
        updateCheckInProgress = true
        if (manual) {
            updateStatusMessage = "Đang kiểm tra bản cập nhật mới…"
        }
        refreshSettingsUpdateUi?.invoke()

        updateCheckJob?.cancel()
        updateCheckJob = lifecycleScope.launch {
            val res = UpdateManager.checkForUpdate()
            updateCheckInProgress = false
            val now = System.currentTimeMillis()
            when (res) {
                is UpdateCheckResult.UpdateAvailable -> {
                    val s = controller.getSettings()
                    controller.saveSettings(s.copy(lastUpdateCheckMs = now))
                    availableUpdate = res.info
                    updateStatusMessage = "Hiện tại: v${BuildConfig.VERSION_NAME} → Mới: v${res.info.versionName} (${res.info.sizeBytes / 1024} KiB)"
                    binding.viewUpdateDot.visibility = View.VISIBLE
                }
                is UpdateCheckResult.UpToDate -> {
                    val s = controller.getSettings()
                    controller.saveSettings(s.copy(lastUpdateCheckMs = now))
                    availableUpdate = null
                    updateStatusMessage = "Bạn đang dùng phiên bản mới nhất (v${res.currentVersionName})."
                    binding.viewUpdateDot.visibility = View.GONE
                }
                is UpdateCheckResult.Error -> {
                    // Auto-check fails silently with zero popup or nagging.
                    if (manual) {
                        updateStatusMessage = res.message
                    }
                }
            }
            refreshSettingsUpdateUi?.invoke()
        }
    }

    private fun openUpdateInBrowser(info: AndroidUpdateInfo) {
        val url = UpdateManager.resolveBrowserUpdateUrl(info)
        val launched = runCatching {
            startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
            true
        }.getOrDefault(false)
        if (launched) {
            Toast.makeText(
                this,
                "Đang mở trình duyệt để tải v${info.versionName} — tải xong hãy mở file APK để cài đè.",
                Toast.LENGTH_LONG
            ).show()
        } else {
            Toast.makeText(
                this,
                "Không thể mở trình duyệt. Hãy truy cập GitHub Releases để tải bản mới.",
                Toast.LENGTH_LONG
            ).show()
        }
    }

    private fun showAboutDialog() {
        val view = LayoutInflater.from(this).inflate(R.layout.dialog_about, null)
        view.findViewById<TextView>(R.id.tvAboutVersion).text =
            "Phiên bản ${BuildConfig.VERSION_NAME} (build ${BuildConfig.VERSION_CODE})"
        view.findViewById<TextView>(R.id.tvAboutTechDetails).text =
            "Mã gói: ${BuildConfig.APPLICATION_ID}\nGiao thức bảo mật: WSS + HTTPS (TLS SPKI/SHA-256 pinning)\nNền tảng hỗ trợ: Android API 26–36"
        view.findViewById<TextView>(R.id.tvAboutRepoLink).setOnClickListener {
            runCatching {
                startActivity(
                    Intent(
                        Intent.ACTION_VIEW,
                        Uri.parse("https://github.com/codevcn/clipboard-quick-send")
                    )
                )
            }
        }
        AlertDialog.Builder(this)
            .setTitle("Giới thiệu ứng dụng")
            .setView(view)
            .setPositiveButton("Đóng", null)
            .show()
    }

    private fun renderReceivedImagePreview(preview: ReceivedImagePreview?) {
        currentPreview = preview
        if (preview == null) {
            previewDecodeJob?.cancel()
            renderedPreviewUri = null
            binding.ivReceivedPreview.setImageDrawable(null)
            previewBitmap = null
            binding.cardReceivedImage.visibility = View.GONE
            return
        }
        binding.cardReceivedImage.visibility = View.VISIBLE
        if (!preview.alreadyAutoSaved &&
            controller.getSettings().autoSaveReceivedImages &&
            preview.providerFileName != lastAutoSavedFileName
        ) {
            lastAutoSavedFileName = preview.providerFileName
            autoSaveReceivedImage(preview)
        }
        if (preview.contentUri == renderedPreviewUri &&
            (previewBitmap != null || previewDecodeJob?.isActive == true)
        ) {
            return
        }
        renderedPreviewUri = preview.contentUri
        val baseMeta = formatImageMeta(preview.mimeType, preview.sizeBytes, 0, 0)
        binding.tvReceivedImageMeta.text = baseMeta
        previewDecodeJob?.cancel()
        val targetUri = preview.contentUri
        previewDecodeJob = lifecycleScope.launch {
            val decoded = decodeSampledBitmapOffMain(targetUri, 960)
            if (renderedPreviewUri != targetUri) {
                decoded?.first?.recycle()
                return@launch
            }
            if (decoded == null) {
                binding.cardReceivedImage.visibility = View.GONE
                return@launch
            }
            val (bmp, origW, origH) = decoded
            previewBitmap = bmp
            binding.ivReceivedPreview.setImageBitmap(bmp)
            binding.tvReceivedImageMeta.text = formatImageMeta(preview.mimeType, preview.sizeBytes, origW, origH)
        }
    }

    private fun showImageLightbox(preview: ReceivedImagePreview) {
        activeLightboxDialog?.dismiss()
        val dlg = Dialog(this, android.R.style.Theme_Black_NoTitleBar_Fullscreen)
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE)
        val view = LayoutInflater.from(this).inflate(R.layout.dialog_image_lightbox, null)
        dlg.setContentView(view)
        dlg.window?.apply {
            setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
        }

        val root = view.findViewById<View>(R.id.lightboxRoot)
        val topBar = view.findViewById<View>(R.id.lightboxTopBar)
        val bottomBar = view.findViewById<View>(R.id.lightboxBottomBar)
        val topBase = topBar.paddingTop
        val botBase = bottomBar.paddingBottom
        ViewCompat.setOnApplyWindowInsetsListener(root) { _, insets ->
            val topIn = insets.getInsets(WindowInsetsCompat.Type.statusBars() or WindowInsetsCompat.Type.displayCutout())
            val botIn = insets.getInsets(WindowInsetsCompat.Type.navigationBars())
            topBar.setPadding(topBar.paddingLeft, topBase + topIn.top, topBar.paddingRight, topBar.paddingBottom)
            bottomBar.setPadding(bottomBar.paddingLeft, bottomBar.paddingTop, bottomBar.paddingRight, botBase + botIn.bottom)
            insets
        }

        val ivZoom = view.findViewById<ZoomableImageView>(R.id.ivLightboxImage)
        var lightboxBmp: Bitmap? = null
        val loadJob = lifecycleScope.launch {
            val decoded = decodeSampledBitmapOffMain(preview.contentUri, 2048)
            if (decoded == null) {
                Toast.makeText(this@MainActivity, "Ảnh tạm đã hết hạn, vui lòng gửi lại từ máy tính.", Toast.LENGTH_LONG).show()
                dlg.dismiss()
                return@launch
            }
            lightboxBmp = decoded.first
            ivZoom.setImageBitmap(lightboxBmp)
            view.findViewById<TextView>(R.id.tvLightboxInfo).text =
                "${formatImageMeta(preview.mimeType, preview.sizeBytes, decoded.second, decoded.third)} • Chụm/mở 2 ngón để zoom"
        }

        view.findViewById<ImageButton>(R.id.btnLightboxClose).setOnClickListener {
            dlg.dismiss()
        }
        view.findViewById<MaterialButton>(R.id.btnLightboxSave).setOnClickListener {
            saveImageToDevice(preview)
        }
        dlg.setOnDismissListener {
            loadJob.cancel()
            ivZoom.setImageDrawable(null)
            lightboxBmp?.recycle()
            lightboxBmp = null
            if (activeLightboxDialog === dlg) {
                activeLightboxDialog = null
            }
        }
        activeLightboxDialog = dlg
        dlg.show()
    }

    private fun autoSaveReceivedImage(preview: ReceivedImagePreview) {
        val ext = when (preview.mimeType.lowercase(Locale.US)) {
            "image/png" -> "png"
            "image/webp" -> "webp"
            else -> "jpg"
        }
        val ts = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val displayName = "CQS_$ts.$ext"
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            lifecycleScope.launch {
                val saved = saveViaMediaStore(preview.contentUri, preview.mimeType, displayName)
                Toast.makeText(
                    this@MainActivity,
                    if (saved) {
                        "Đã tự động lưu ảnh vào Pictures/ClipboardQuickSend ($displayName)"
                    } else {
                        "Không thể tự động lưu ảnh vào Thư viện."
                    },
                    Toast.LENGTH_LONG
                ).show()
            }
        } else {
            Toast.makeText(
                this,
                "Android 8–9 cần chọn thư mục thủ công — hãy bấm 'Lưu ảnh vào điện thoại'.",
                Toast.LENGTH_LONG
            ).show()
        }
    }

    private fun saveImageToDevice(preview: ReceivedImagePreview) {
        val ext = when (preview.mimeType.lowercase(Locale.US)) {
            "image/png" -> "png"
            "image/webp" -> "webp"
            else -> "jpg"
        }
        val ts = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val displayName = "CQS_$ts.$ext"

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            lifecycleScope.launch {
                val saved = saveViaMediaStore(preview.contentUri, preview.mimeType, displayName)
                Toast.makeText(
                    this@MainActivity,
                    if (saved) "Đã lưu ảnh vào Pictures/ClipboardQuickSend ($displayName)" else "Không thể lưu ảnh (tệp tạm có thể đã hết hạn).",
                    Toast.LENGTH_LONG
                ).show()
            }
        } else {
            pendingSavePreview = preview
            saveImageDocLauncher.launch(displayName)
        }
    }

    private suspend fun saveViaMediaStore(
        sourceUri: Uri,
        mimeType: String,
        displayName: String
    ): Boolean = withContext(Dispatchers.IO) {
        MediaStoreImageSaver.saveImageToGallery(this@MainActivity, sourceUri, mimeType, displayName) != null
    }

    private suspend fun copyUriToDestination(sourceUri: Uri, destUri: Uri): Boolean =
        withContext(Dispatchers.IO) {
            runCatching {
                val input = contentResolver.openInputStream(sourceUri) ?: return@runCatching false
                input.use { src ->
                    contentResolver.openOutputStream(destUri)?.use { dst ->
                        src.copyTo(dst, 64 * 1024)
                    } ?: return@runCatching false
                }
                true
            }.getOrDefault(false)
        }

    private suspend fun decodeSampledBitmapOffMain(
        uri: Uri,
        maxEdgePx: Int
    ): Triple<Bitmap, Int, Int>? = withContext(Dispatchers.IO) {
        runCatching {
            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            // Note: BitmapFactory.decodeStream() intentionally returns null when inJustDecodeBounds = true.
            val boundsStream = contentResolver.openInputStream(uri) ?: return@runCatching null
            boundsStream.use { BitmapFactory.decodeStream(it, null, bounds) }
            val origW = bounds.outWidth
            val origH = bounds.outHeight
            if (origW <= 0 || origH <= 0) return@runCatching null

            var sample = 1
            var longest = maxOf(origW, origH)
            while (longest / sample > maxEdgePx) {
                sample *= 2
            }
            val opts = BitmapFactory.Options().apply {
                inSampleSize = sample
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            val imgStream = contentResolver.openInputStream(uri) ?: return@runCatching null
            val bmp = imgStream.use {
                BitmapFactory.decodeStream(it, null, opts)
            } ?: return@runCatching null
            Triple(bmp, origW, origH)
        }.getOrNull()
    }

    private fun formatImageMeta(mimeType: String, sizeBytes: Long, w: Int, h: Int): String {
        val fmt = when (mimeType.lowercase(Locale.US)) {
            "image/png" -> "PNG"
            "image/webp" -> "WebP"
            else -> "JPEG"
        }
        val sizeStr = if (sizeBytes >= 1024L * 1024L) {
            String.format(Locale.US, "%.2f MiB", sizeBytes / (1024.0 * 1024.0))
        } else {
            String.format(Locale.US, "%.1f KiB", sizeBytes / 1024.0)
        }
        return if (w > 0 && h > 0) "$fmt • ${w}×${h} • $sizeStr" else "$fmt • $sizeStr"
    }
}
