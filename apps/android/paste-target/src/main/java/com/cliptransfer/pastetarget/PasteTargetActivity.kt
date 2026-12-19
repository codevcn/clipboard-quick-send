package com.cliptransfer.pastetarget

import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.graphics.BitmapFactory
import android.os.Bundle
import android.provider.OpenableColumns
import android.util.Log
import android.view.View
import androidx.activity.ComponentActivity
import com.cliptransfer.pastetarget.databinding.ActivityPasteTargetBinding
import java.security.MessageDigest

class PasteTargetActivity : ComponentActivity() {

    private lateinit var binding: ActivityPasteTargetBinding
    private var pendingAutoInspect = false
    private var pendingAutoEditTextPaste = false
    private var hasFocusNow = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityPasteTargetBinding.inflate(layoutInflater)
        setContentView(binding.root)

        pendingAutoInspect = intent?.getBooleanExtra("auto_inspect", false) == true
        pendingAutoEditTextPaste = intent?.getBooleanExtra("auto_edittext_paste", false) == true

        binding.btnInspectAndPaste.setOnClickListener {
            readClipboardCrossApp()
        }
        binding.btnTriggerEditTextPaste.setOnClickListener {
            triggerEditTextPaste()
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        pendingAutoInspect = intent.getBooleanExtra("auto_inspect", false)
        pendingAutoEditTextPaste = intent.getBooleanExtra("auto_edittext_paste", false)
        if (hasFocusNow) {
            consumePendingActions()
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        hasFocusNow = hasFocus
        if (hasFocus) {
            consumePendingActions()
        }
    }

    private fun consumePendingActions() {
        if (pendingAutoInspect) {
            pendingAutoInspect = false
            readClipboardCrossApp()
        }
        if (pendingAutoEditTextPaste) {
            pendingAutoEditTextPaste = false
            triggerEditTextPaste()
        }
    }

    private fun triggerEditTextPaste() {
        binding.etPasteField.setText("")
        binding.etPasteField.requestFocus()
        val handled = binding.etPasteField.onTextContextMenuItem(android.R.id.paste)
        val resultText = binding.etPasteField.text?.toString() ?: ""
        log("EDITTEXT_PASTE: handled=$handled, len=${resultText.length}, text=[$resultText]")
    }

    private fun readClipboardCrossApp() {
        val cm = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val clip = cm.primaryClip
        if (clip == null) {
            binding.ivTargetPreview.visibility = View.GONE
            log("PASTE_TARGET: primaryClip is null (hasPrimaryClip=${cm.hasPrimaryClip()}, focus=$hasFocusNow)")
            return
        }

        val desc = clip.description
        val mimes = (0 until desc.mimeTypeCount).map { desc.getMimeType(it) }
        val sb = StringBuilder()
        sb.appendLine("UID=${android.os.Process.myUid()}, mimeTypes=$mimes, itemCount=${clip.itemCount}")
        var previewSet = false

        for (i in 0 until clip.itemCount) {
            val item = clip.getItemAt(i)
            sb.appendLine("--- Item #$i ---")
            if (item.text != null) {
                val utf8 = item.text.toString().toByteArray(Charsets.UTF_8)
                sb.appendLine("  textBytes=${utf8.size}, sha256=${sha256(utf8)}")
                sb.appendLine("  text=${item.text}")
            }
            val uri = item.uri
            if (uri != null) {
                sb.appendLine("  uri=$uri")
                val type = runCatching { contentResolver.getType(uri) }.getOrElse { "ERR:${it.message}" }
                val streams = runCatching { contentResolver.getStreamTypes(uri, "image/*")?.toList() }
                    .getOrNull()
                sb.appendLine("  getType=$type, streamTypes=$streams")

                runCatching {
                    contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)
                        ?.use { c ->
                            if (c.moveToFirst()) {
                                val name = c.getString(0)
                                val size = c.getLong(1)
                                sb.appendLine("  OpenableColumns: name=$name, size=$size")
                            }
                        }
                }.onFailure {
                    sb.appendLine("  OpenableColumns query failed: ${it.javaClass.simpleName}: ${it.message}")
                }

                runCatching {
                    contentResolver.openInputStream(uri)?.use { stream ->
                        val bytes = stream.readBytes()
                        val bmp = BitmapFactory.decodeByteArray(bytes, 0, bytes.size)
                        sb.appendLine("  openInputStream: OK bytes=${bytes.size}, sha256=${sha256(bytes)}, bitmap=${bmp?.width}x${bmp?.height}")
                        if (bmp != null && !previewSet) {
                            binding.ivTargetPreview.setImageBitmap(bmp)
                            binding.ivTargetPreview.visibility = View.VISIBLE
                            previewSet = true
                        }
                    } ?: sb.appendLine("  openInputStream returned null")
                }.onFailure {
                    sb.appendLine("  openInputStream FAILED: ${it.javaClass.simpleName}: ${it.message}")
                }
            }
        }

        if (!previewSet) {
            binding.ivTargetPreview.visibility = View.GONE
        }
        log(sb.toString())
    }

    private fun sha256(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    private fun log(text: String) {
        binding.tvTargetLog.text = text
        Log.i("PasteTarget", "PASTE_TARGET_RESULT:\n$text")
    }
}
