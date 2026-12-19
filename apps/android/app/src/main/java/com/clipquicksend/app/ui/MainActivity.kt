package com.clipquicksend.app.ui

import android.Manifest
import android.content.pm.PackageManager
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.text.Editable
import android.text.TextWatcher
import android.view.LayoutInflater
import android.view.View
import android.widget.EditText
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.lifecycle.lifecycleScope
import com.clipquicksend.app.R
import com.clipquicksend.app.databinding.ActivityMainBinding
import com.clipquicksend.app.protocol.ItemKind
import com.clipquicksend.app.security.AndroidAppSettings
import com.clipquicksend.app.transfer.ConnectionStatus
import com.clipquicksend.app.transfer.MainUiState
import com.clipquicksend.app.transfer.PendingIncomingConfirmation
import com.clipquicksend.app.transfer.TransferController
import com.google.android.material.switchmaterial.SwitchMaterial
import com.journeyapps.barcodescanner.ScanContract
import com.journeyapps.barcodescanner.ScanOptions
import kotlinx.coroutines.launch

class MainActivity : AppCompatActivity() {

    private lateinit var binding: ActivityMainBinding
    private lateinit var controller: TransferController
    private var activeConfirmationDialog: AlertDialog? = null
    private var activityWindowFocus: Boolean = false
    private var activityResumed: Boolean = false
    private var dlgConfirmFocusGrace: Boolean = false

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

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        controller = TransferController(this)
        setupInputControls()
        setupButtons()
        observeUiState()
    }

    override fun onStart() {
        super.onStart()
        controller.onForegroundStart()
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
        super.onStop()
        dlgConfirmFocusGrace = false
        activeConfirmationDialog?.dismiss()
        activeConfirmationDialog = null
        updateControllerWindowFocus()
        controller.onForegroundStop()
    }

    override fun onDestroy() {
        controller.destroy()
        super.onDestroy()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        activityWindowFocus = hasFocus
        if (hasFocus) {
            dlgConfirmFocusGrace = false
        }
        updateControllerWindowFocus()
    }

    private fun setupInputControls() {
        binding.etQuickText.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) {
                val hasText = !s.isNullOrEmpty()
                binding.btnClearText.visibility = if (hasText) View.VISIBLE else View.GONE
                binding.tvInputHintRule.text = if (hasText) {
                    "Bấm gửi sẽ tự động copy chữ ở trên vào Clipboard rồi gửi đến máy tính."
                } else {
                    "Chưa có chữ trong ô — bấm gửi sẽ lấy từ clipboard hiện tại."
                }
            }
        })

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
                binding.layoutPairActions.visibility = View.GONE
            }
            ConnectionStatus.DISCOVERING_OR_CONNECTING -> {
                dotBg?.setColor(ContextCompat.getColor(this, R.color.cqs_warning))
                binding.tvConnectionTitle.text = "Đang kết nối ${state.serverName ?: "máy tính"}..."
                binding.layoutPairActions.visibility = View.VISIBLE
            }
            ConnectionStatus.OFFLINE -> {
                dotBg?.setColor(ContextCompat.getColor(this, R.color.cqs_warning))
                binding.tvConnectionTitle.text = "Chưa liên lạc được ${state.serverName ?: "máy tính"}"
                binding.layoutPairActions.visibility = View.VISIBLE
            }
            ConnectionStatus.NOT_PAIRED -> {
                dotBg?.setColor(ContextCompat.getColor(this, R.color.cqs_text_secondary))
                binding.tvConnectionTitle.text = "Chưa ghép nối máy tính"
                binding.layoutPairActions.visibility = View.VISIBLE
            }
        }
        binding.tvConnectionSubtitle.text = state.connectionSubtitle

        binding.tvTransferMessage.text = state.transferMessage
        binding.layoutProgressRow.visibility = if (state.isTransferActive) View.VISIBLE else View.GONE
        binding.progressTransfer.setProgressCompat(state.progressPercent, true)
        binding.btnSendToPc.isEnabled = !state.isTransferActive &&
            state.connectionStatus == ConnectionStatus.CONNECTED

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
        val swConfirm = view.findViewById<SwitchMaterial>(R.id.switchConfirmReceive)
        val tvSummary = view.findViewById<TextView>(R.id.tvPairedServerSummary)

        val currentSettings = controller.getSettings()
        swConfirm.isChecked = currentSettings.confirmBeforeApplyingClipboard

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
                controller.saveSettings(AndroidAppSettings(confirmBeforeApplyingClipboard = swConfirm.isChecked))
            }
            .setNegativeButton("Đóng", null)

        if (paired != null) {
            builder.setNeutralButton("Ngắt ghép nối") { _, _ ->
                controller.unpairServer()
                Toast.makeText(this, "Đã ngắt ghép nối khỏi ${paired.serverName}", Toast.LENGTH_SHORT).show()
            }
        }
        builder.show()
    }
}
