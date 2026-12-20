package com.clipquicksend.app.media

import android.content.ContentValues
import android.content.Context
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

object MediaStoreImageSaver {

    fun buildDisplayName(mimeType: String, nowMs: Long = System.currentTimeMillis()): String {
        val ext = when (mimeType.lowercase(Locale.US)) {
            "image/png" -> "png"
            "image/webp" -> "webp"
            else -> "jpg"
        }
        val ts = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date(nowMs))
        return "CQS_$ts.$ext"
    }

    /**
     * Saves an image URI directly into Pictures/ClipboardQuickSend via MediaStore (Android 10+).
     * Returns the saved displayName on success, or null if unsupported / failed.
     */
    fun saveImageToGallery(
        context: Context,
        sourceUri: Uri,
        mimeType: String,
        displayName: String = buildDisplayName(mimeType)
    ): String? {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
            return null
        }
        val resolver = context.applicationContext.contentResolver
        val values = ContentValues().apply {
            put(MediaStore.Images.Media.DISPLAY_NAME, displayName)
            put(MediaStore.Images.Media.MIME_TYPE, mimeType)
            put(MediaStore.Images.Media.RELATIVE_PATH, "${Environment.DIRECTORY_PICTURES}/ClipboardQuickSend")
            put(MediaStore.Images.Media.IS_PENDING, 1)
        }
        var createdUri: Uri? = null
        return try {
            val input = resolver.openInputStream(sourceUri) ?: return null
            createdUri = resolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)
                ?: return null
            input.use { src ->
                resolver.openOutputStream(createdUri)?.use { dst ->
                    src.copyTo(dst, 64 * 1024)
                } ?: throw IllegalStateException("Cannot open output stream")
            }
            val doneValues = ContentValues().apply { put(MediaStore.Images.Media.IS_PENDING, 0) }
            resolver.update(createdUri, doneValues, null, null)
            displayName
        } catch (_: Throwable) {
            createdUri?.let { runCatching { resolver.delete(it, null, null) } }
            null
        }
    }
}
