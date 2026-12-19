package com.cliptransfer.poc

import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.net.Uri
import android.os.Build
import android.os.PersistableBundle
import android.provider.OpenableColumns
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.security.MessageDigest

data class ImageLimits(
    val maxBytes: Long = 50L * 1024L * 1024L,
    val maxWidth: Int = 16384,
    val maxHeight: Int = 16384,
    val maxPixels: Long = 64_000_000L
)

enum class ItemKind {
    TEXT,
    IMAGE_URI,
    UNSUPPORTED_URI,
    INTENT,
    EMPTY
}

data class ClipItemReport(
    val index: Int,
    val kind: ItemKind,
    val textValue: String? = null,
    val textByteLength: Int = 0,
    val uriString: String? = null,
    val resolvedMime: String? = null,
    val streamTypes: List<String> = emptyList(),
    val displayName: String? = null,
    val reportedSizeBytes: Long? = null,
    val actualBytes: Long = 0,
    val sha256Hex: String? = null,
    val imageWidth: Int? = null,
    val imageHeight: Int? = null,
    val error: String? = null
)

data class ClipboardInspectReport(
    val hasWindowFocus: Boolean,
    val hasPrimaryClip: Boolean,
    val clipNull: Boolean,
    val descriptionLabel: String? = null,
    val descriptionMimeTypes: List<String> = emptyList(),
    val isSensitive: Boolean = false,
    val itemCount: Int = 0,
    val items: List<ClipItemReport> = emptyList(),
    val previewBitmap: Bitmap? = null
) {
    fun formatSummary(): String = buildString {
        appendLine("hasWindowFocus=$hasWindowFocus")
        appendLine("hasPrimaryClip=$hasPrimaryClip, clipNull=$clipNull")
        if (!hasWindowFocus && clipNull) {
            appendLine("STATUS=BACKGROUND_RESTRICTED_OR_EMPTY (Android 10+ blocks background clipboard read)")
        } else if (clipNull || itemCount == 0) {
            appendLine("STATUS=EMPTY")
        } else {
            appendLine("STATUS=OK")
        }
        appendLine("label=${descriptionLabel ?: "(none)"}")
        appendLine("mimeTypes=$descriptionMimeTypes")
        appendLine("isSensitive=$isSensitive")
        appendLine("itemCount=$itemCount")
        for (item in items) {
            appendLine("--- Item #${item.index} [${item.kind}] ---")
            if (item.textValue != null) {
                appendLine("  textBytes=${item.textByteLength}, sha256=${item.sha256Hex}")
                appendLine("  textPreview=${item.textValue.take(200)}")
            }
            if (item.uriString != null) {
                appendLine("  uri=${item.uriString}")
                appendLine("  resolvedMime=${item.resolvedMime}, streamTypes=${item.streamTypes}")
                appendLine("  displayName=${item.displayName}, reportedSize=${item.reportedSizeBytes}")
                appendLine("  actualBytes=${item.actualBytes}, sha256=${item.sha256Hex}")
                if (item.imageWidth != null && item.imageHeight != null) {
                    appendLine("  dimensions=${item.imageWidth}x${item.imageHeight}")
                }
            }
            if (item.error != null) {
                appendLine("  error=${item.error}")
            }
        }
    }
}

object ClipboardPocHelper {

    fun inspectCurrentClipboard(
        context: Context,
        hasWindowFocus: Boolean,
        limits: ImageLimits = ImageLimits()
    ): ClipboardInspectReport {
        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val hasPrimary = cm.hasPrimaryClip()
        val clip = cm.primaryClip ?: return ClipboardInspectReport(
            hasWindowFocus = hasWindowFocus,
            hasPrimaryClip = hasPrimary,
            clipNull = true
        )

        val desc = clip.description
        val mimeTypes = (0 until desc.mimeTypeCount).map { desc.getMimeType(it) }
        val isSensitive = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            desc.extras?.getBoolean(ClipDescription.EXTRA_IS_SENSITIVE, false) == true
        } else {
            false
        }

        val items = mutableListOf<ClipItemReport>()
        var preview: Bitmap? = null

        for (i in 0 until clip.itemCount) {
            val item = clip.getItemAt(i)
            val report = inspectClipItem(context, i, item, mimeTypes, limits) { bmp ->
                if (preview == null) preview = bmp
            }
            items.add(report)
        }

        return ClipboardInspectReport(
            hasWindowFocus = hasWindowFocus,
            hasPrimaryClip = hasPrimary,
            clipNull = false,
            descriptionLabel = desc.label?.toString(),
            descriptionMimeTypes = mimeTypes,
            isSensitive = isSensitive,
            itemCount = clip.itemCount,
            items = items,
            previewBitmap = preview
        )
    }

    private fun inspectClipItem(
        context: Context,
        index: Int,
        item: ClipData.Item,
        clipMimeTypes: List<String>,
        limits: ImageLimits,
        onPreview: (Bitmap) -> Unit
    ): ClipItemReport {
        val text = item.text?.toString()
        val uri = item.uri
        if (uri != null) {
            return inspectUriItem(context, index, uri, clipMimeTypes, limits, onPreview)
        }
        if (text != null) {
            val utf8 = text.toByteArray(Charsets.UTF_8)
            return ClipItemReport(
                index = index,
                kind = ItemKind.TEXT,
                textValue = text,
                textByteLength = utf8.size,
                sha256Hex = sha256Hex(utf8)
            )
        }
        if (item.intent != null) {
            return ClipItemReport(index = index, kind = ItemKind.INTENT, error = "Intent items are out of MVP scope")
        }
        return ClipItemReport(index = index, kind = ItemKind.EMPTY)
    }

    private fun inspectUriItem(
        context: Context,
        index: Int,
        uri: Uri,
        clipMimeTypes: List<String>,
        limits: ImageLimits,
        onPreview: (Bitmap) -> Unit
    ): ClipItemReport {
        val resolver = context.contentResolver
        val directMime = runCatching { resolver.getType(uri) }.getOrNull()
        val streamTypes = runCatching { resolver.getStreamTypes(uri, "image/*")?.toList() ?: emptyList() }
            .getOrDefault(emptyList())
        val effectiveMime = directMime
            ?: streamTypes.firstOrNull()
            ?: clipMimeTypes.firstOrNull { it.startsWith("image/") }

        var displayName: String? = null
        var reportedSize: Long? = null
        runCatching {
            resolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)
                ?.use { cursor ->
                    if (cursor.moveToFirst()) {
                        val nameIdx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                        if (nameIdx >= 0 && !cursor.isNull(nameIdx)) {
                            displayName = cursor.getString(nameIdx)
                        }
                        val sizeIdx = cursor.getColumnIndex(OpenableColumns.SIZE)
                        if (sizeIdx >= 0 && !cursor.isNull(sizeIdx)) {
                            reportedSize = cursor.getLong(sizeIdx)
                        }
                    }
                }
        }

        if (effectiveMime == null || !effectiveMime.startsWith("image/")) {
            return ClipItemReport(
                index = index,
                kind = ItemKind.UNSUPPORTED_URI,
                uriString = uri.toString(),
                resolvedMime = directMime,
                streamTypes = streamTypes,
                displayName = displayName,
                reportedSizeBytes = reportedSize,
                error = "URI MIME is not image/* ($effectiveMime)"
            )
        }

        val tmpInspectFile = File(context.cacheDir, "inspect_${System.nanoTime()}.tmp")
        return try {
            val digest = MessageDigest.getInstance("SHA-256")
            var total = 0L
            val buf = ByteArray(64 * 1024)
            resolver.openInputStream(uri)?.use { stream ->
                tmpInspectFile.outputStream().use { out ->
                    while (true) {
                        val read = stream.read(buf)
                        if (read <= 0) break
                        total += read
                        if (total > limits.maxBytes) {
                            throw IllegalArgumentException("Stream exceeds maxBytes=${limits.maxBytes}")
                        }
                        digest.update(buf, 0, read)
                        out.write(buf, 0, read)
                    }
                }
            } ?: return ClipItemReport(
                index = index,
                kind = ItemKind.IMAGE_URI,
                uriString = uri.toString(),
                resolvedMime = effectiveMime,
                streamTypes = streamTypes,
                displayName = displayName,
                reportedSizeBytes = reportedSize,
                error = "ContentResolver.openInputStream returned null"
            )

            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeFile(tmpInspectFile.absolutePath, bounds)
            val w = bounds.outWidth
            val h = bounds.outHeight
            val decodedMime = bounds.outMimeType ?: effectiveMime
            validateImageDimensions(w, h, total, limits)?.let { err ->
                throw IllegalArgumentException(err)
            }

            // Downsample strictly for small UI preview without loading huge bitmap into RAM.
            val sampleOpts = BitmapFactory.Options().apply {
                inSampleSize = computeSampleSize(w, h, 320, 320)
            }
            BitmapFactory.decodeFile(tmpInspectFile.absolutePath, sampleOpts)?.let(onPreview)

            ClipItemReport(
                index = index,
                kind = ItemKind.IMAGE_URI,
                uriString = uri.toString(),
                resolvedMime = decodedMime,
                streamTypes = streamTypes,
                displayName = displayName,
                reportedSizeBytes = reportedSize,
                actualBytes = total,
                sha256Hex = digest.digest().joinToString("") { "%02x".format(it) },
                imageWidth = w,
                imageHeight = h
            )
        } catch (t: Throwable) {
            ClipItemReport(
                index = index,
                kind = ItemKind.IMAGE_URI,
                uriString = uri.toString(),
                resolvedMime = effectiveMime,
                streamTypes = streamTypes,
                displayName = displayName,
                reportedSizeBytes = reportedSize,
                error = "${t.javaClass.simpleName}: ${t.message}"
            )
        } finally {
            tmpInspectFile.delete()
        }
    }

    fun writePlainText(context: Context, text: String, sensitive: Boolean = false): String {
        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val clip = ClipData.newPlainText("Clipboard Transfer PoC", text)
        if (sensitive && Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            clip.description.extras = PersistableBundle().apply {
                putBoolean(ClipDescription.EXTRA_IS_SENSITIVE, true)
            }
        }
        cm.setPrimaryClip(clip)
        val bytes = text.toByteArray(Charsets.UTF_8)
        return "Wrote text (${bytes.size} UTF-8 bytes, sensitive=$sensitive, sha256=${sha256Hex(bytes)})"
    }

    fun writeSamplePng(context: Context): Pair<Uri, String> {
        val pngBytes = generateSamplePngBytes()
        val uri = ClipboardImageProvider.storeStreamAsUri(
            context = context,
            input = ByteArrayInputStream(pngBytes),
            mimeType = "image/png",
            maxBytes = 50L * 1024L * 1024L
        )
        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val desc = ClipDescription("Clipboard Transfer Sample PNG", arrayOf("image/png"))
        val clip = ClipData(desc, ClipData.Item(uri))
        cm.setPrimaryClip(clip)
        return uri to sha256Hex(pngBytes)
    }

    fun writeMultiTextClip(context: Context, items: List<String>): String {
        require(items.isNotEmpty())
        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val clip = ClipData.newPlainText("Multi-item Text PoC", items[0])
        for (i in 1 until items.size) {
            clip.addItem(ClipData.Item(items[i]))
        }
        cm.setPrimaryClip(clip)
        return "Wrote multi-text ClipData with ${clip.itemCount} items"
    }

    fun writeMixedTextAndImageClip(context: Context, text: String): Pair<Uri, String> {
        val pngBytes = generateSamplePngBytes()
        val uri = ClipboardImageProvider.storeStreamAsUri(
            context = context,
            input = ByteArrayInputStream(pngBytes),
            mimeType = "image/png",
            maxBytes = 50L * 1024L * 1024L
        )
        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val desc = ClipDescription("Mixed Text + Image PoC", arrayOf("text/plain", "image/png"))
        val clip = ClipData(desc, ClipData.Item(text))
        clip.addItem(ClipData.Item(uri))
        cm.setPrimaryClip(clip)
        return uri to sha256Hex(pngBytes)
    }

    fun clearClipboard(context: Context): String {
        val cm = context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            cm.clearPrimaryClip()
            "Called clearPrimaryClip() (API 28+)"
        } else {
            cm.setPrimaryClip(ClipData.newPlainText("", ""))
            "Cleared via empty plain text (pre-API 28)"
        }
    }

    fun generateSamplePngBytes(): ByteArray {
        val w = 96
        val h = 96
        val bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(bmp)
        canvas.drawColor(Color.argb(220, 30, 110, 220))
        val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            textSize = 24f
        }
        canvas.drawText("PNG", 22f, 56f, paint)
        val baos = ByteArrayOutputStream()
        bmp.compress(Bitmap.CompressFormat.PNG, 100, baos)
        bmp.recycle()
        return baos.toByteArray()
    }

    fun validateImageDimensions(
        width: Int,
        height: Int,
        byteCount: Long,
        limits: ImageLimits = ImageLimits()
    ): String? {
        if (byteCount <= 0L) return "Image stream is empty"
        if (byteCount > limits.maxBytes) return "Stream exceeds maxBytes=${limits.maxBytes}"
        if (width <= 0 || height <= 0) return "Failed to decode image bounds"
        val pixels = width.toLong() * height.toLong()
        if (width > limits.maxWidth || height > limits.maxHeight || pixels > limits.maxPixels) {
            return "Image bounds ${width}x${height} ($pixels px) exceed safety limits"
        }
        return null
    }

    fun sha256Hex(bytes: ByteArray): String =
        MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

    private fun computeSampleSize(w: Int, h: Int, reqW: Int, reqH: Int): Int {
        var sample = 1
        while (w / sample > reqW * 2 || h / sample > reqH * 2) {
            sample *= 2
        }
        return sample
    }
}
