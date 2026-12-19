package com.cliptransfer.poc

import android.content.Intent
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.View
import androidx.activity.ComponentActivity
import com.cliptransfer.poc.databinding.ActivityMainBinding

class MainActivity : ComponentActivity() {

    private lateinit var binding: ActivityMainBinding
    private val mainHandler = Handler(Looper.getMainLooper())
    private var pendingAutoAction: String? = null
    private var currentWindowFocus = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        val cleaned = ClipboardImageProvider.cleanupCache(this)
        if (cleaned > 0) {
            logAndShow("Startup cleaned $cleaned expired/over-quota cache file(s).")
        }

        pendingAutoAction = intent?.getStringExtra(EXTRA_AUTO_ACTION)

        binding.btnReadClipboard.setOnClickListener { runInspect() }
        binding.btnWriteSampleText.setOnClickListener {
            val msg = ClipboardPocHelper.writePlainText(
                this,
                "Clipboard Transfer PoC 🚀\nTiếng Việt UTF-8: ă â đ ê ô ơ ư 🧑‍💻"
            )
            binding.ivPreview.visibility = View.GONE
            logAndShow(msg)
        }
        binding.btnWriteSensitiveText.setOnClickListener {
            val msg = ClipboardPocHelper.writePlainText(
                this,
                "OTP-SECRET-948271",
                sensitive = true
            )
            binding.ivPreview.visibility = View.GONE
            logAndShow(msg)
        }
        binding.btnWriteSampleImage.setOnClickListener {
            val (uri, sha) = ClipboardPocHelper.writeSamplePng(this)
            binding.ivPreview.visibility = View.GONE
            logAndShow("Wrote sample PNG URI=$uri\nsha256=$sha")
        }
        binding.btnWriteMultiText.setOnClickListener {
            val msg = ClipboardPocHelper.writeMultiTextClip(
                this,
                listOf("Item 1: First line 🚀", "Item 2: Second independent ClipData.Item")
            )
            binding.ivPreview.visibility = View.GONE
            logAndShow(msg)
        }
        binding.btnWriteMixedClip.setOnClickListener {
            val (uri, sha) = ClipboardPocHelper.writeMixedTextAndImageClip(
                this,
                "Mixed Item 0 text + Item 1 image"
            )
            binding.ivPreview.visibility = View.GONE
            logAndShow("Wrote mixed ClipData (Item 0 text + Item 1 URI=$uri, sha256=$sha)")
        }
        binding.btnClearClipboard.setOnClickListener {
            val msg = ClipboardPocHelper.clearClipboard(this)
            binding.ivPreview.visibility = View.GONE
            logAndShow(msg)
        }
        binding.btnDelayedBgRead.setOnClickListener { scheduleDelayedRead(4000L) }
        binding.btnOpenPasteTarget.setOnClickListener {
            val launch = packageManager.getLaunchIntentForPackage("com.cliptransfer.pastetarget")
            if (launch != null) {
                startActivity(launch)
            } else {
                logAndShow("com.cliptransfer.pastetarget is not installed on this device.")
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        pendingAutoAction = intent.getStringExtra(EXTRA_AUTO_ACTION)
        if (currentWindowFocus) {
            consumePendingAutoAction()
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        currentWindowFocus = hasFocus
        if (hasFocus) {
            consumePendingAutoAction()
        }
    }

    private fun consumePendingAutoAction() {
        val action = pendingAutoAction ?: return
        pendingAutoAction = null
        when (action) {
            "read" -> runInspect()
            "write_text" -> binding.btnWriteSampleText.performClick()
            "write_sensitive" -> binding.btnWriteSensitiveText.performClick()
            "write_image" -> binding.btnWriteSampleImage.performClick()
            "write_multi_text" -> binding.btnWriteMultiText.performClick()
            "write_mixed" -> binding.btnWriteMixedClip.performClick()
            "clear" -> binding.btnClearClipboard.performClick()
            "delayed_bg_read" -> scheduleDelayedRead(3500L)
        }
    }

    private fun runInspect() {
        val report = ClipboardPocHelper.inspectCurrentClipboard(this, currentWindowFocus)
        if (report.previewBitmap != null) {
            binding.ivPreview.setImageBitmap(report.previewBitmap)
            binding.ivPreview.visibility = View.VISIBLE
        } else {
            binding.ivPreview.visibility = View.GONE
        }
        logAndShow(report.formatSummary())
    }

    private fun scheduleDelayedRead(delayMs: Long) {
        logAndShow("Scheduled clipboard read in ${delayMs}ms. Move app to background now to verify Android 10+ restriction.")
        mainHandler.postDelayed({
            val report = ClipboardPocHelper.inspectCurrentClipboard(this, currentWindowFocus)
            logAndShow("[DELAYED_READ]\n" + report.formatSummary())
        }, delayMs)
    }

    private fun logAndShow(text: String) {
        binding.tvOutput.text = text
        Log.i(TAG, "CLIP_POC_RESULT:\n$text")
    }

    override fun onDestroy() {
        mainHandler.removeCallbacksAndMessages(null)
        super.onDestroy()
    }

    companion object {
        const val TAG = "ClipPoc"
        const val EXTRA_AUTO_ACTION = "auto_action"
    }
}
