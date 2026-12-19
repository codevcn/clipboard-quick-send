package com.cliptransfer.poc

import android.content.ContentProvider
import android.content.ContentResolver
import android.content.ContentValues
import android.content.Context
import android.database.Cursor
import android.database.MatrixCursor
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import java.io.File
import java.io.FileNotFoundException
import java.io.InputStream
import java.util.UUID

class ClipboardImageProvider : ContentProvider() {

    override fun onCreate(): Boolean = true

    override fun query(
        uri: Uri,
        projection: Array<out String>?,
        selection: String?,
        selectionArgs: Array<out String>?,
        sortOrder: String?
    ): Cursor? {
        val file = resolveSafeFile(uri) ?: return null
        val cols = projection ?: arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE)
        val cursor = MatrixCursor(cols, 1)
        val row = Array<Any?>(cols.size) { idx ->
            when (cols[idx]) {
                OpenableColumns.DISPLAY_NAME -> file.name
                OpenableColumns.SIZE -> file.length()
                else -> null
            }
        }
        cursor.addRow(row)
        return cursor
    }

    override fun getType(uri: Uri): String? {
        val file = resolveSafeFile(uri) ?: return null
        return mimeFromFileName(file.name)
    }

    override fun getStreamTypes(uri: Uri, mimeTypeFilter: String): Array<String>? {
        val mime = getType(uri) ?: return null
        return if (mimeTypeFilter == "*/*" || mimeTypeFilter == "image/*" || mimeTypeFilter.equals(mime, ignoreCase = true)) {
            arrayOf(mime)
        } else {
            null
        }
    }

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
        if (mode != "r") {
            throw SecurityException("Read-only ContentProvider: mode=$mode rejected")
        }
        val file = resolveSafeFile(uri) ?: throw FileNotFoundException("Unknown or expired clipboard image URI: $uri")
        return ParcelFileDescriptor.open(file, ParcelFileDescriptor.MODE_READ_ONLY)
    }

    override fun insert(uri: Uri, values: ContentValues?): Uri? =
        throw UnsupportedOperationException("Insert not supported")

    override fun delete(uri: Uri, selection: String?, selectionArgs: Array<out String>?): Int =
        throw UnsupportedOperationException("Delete not supported")

    override fun update(
        uri: Uri,
        values: ContentValues?,
        selection: String?,
        selectionArgs: Array<out String>?
    ): Int = throw UnsupportedOperationException("Update not supported")

    private fun resolveSafeFile(uri: Uri): File? {
        val ctx = context ?: return null
        val segments = uri.pathSegments
        if (segments.size != 2 || segments[0] != PATH_ITEMS) {
            return null
        }
        val itemName = segments[1]
        if (!SAFE_FILENAME_REGEX.matches(itemName)) {
            return null
        }
        val dir = cacheDir(ctx)
        val candidate = File(dir, itemName)
        val dirCanonical = dir.canonicalPath
        val fileCanonical = candidate.canonicalPath
        if (!fileCanonical.startsWith(dirCanonical + File.separator)) {
            return null
        }
        return if (candidate.isFile) candidate else null
    }

    companion object {
        const val AUTHORITY = "com.cliptransfer.poc.clipboard"
        private const val PATH_ITEMS = "items"
        private const val DIR_NAME = "clipboard_cache"
        private const val DEFAULT_TTL_MS = 30L * 60L * 1000L
        private const val DEFAULT_MAX_TOTAL_BYTES = 100L * 1024L * 1024L
        private const val DEFAULT_MAX_FILES = 20
        private val SAFE_FILENAME_REGEX = Regex("^[a-zA-Z0-9._-]+$")

        fun cacheDir(context: Context): File = File(context.filesDir, DIR_NAME).apply {
            if (!exists()) mkdirs()
        }

        fun storeStreamAsUri(
            context: Context,
            input: InputStream,
            mimeType: String,
            maxBytes: Long
        ): Uri {
            cleanupCache(context)
            val ext = extensionForMime(mimeType)
            val fileName = "${UUID.randomUUID()}.$ext"
            val dir = cacheDir(context)
            val tmpFile = File(dir, "$fileName.tmp")
            val finalFile = File(dir, fileName)

            var total = 0L
            val buffer = ByteArray(64 * 1024)
            try {
                tmpFile.outputStream().use { out ->
                    while (true) {
                        val read = input.read(buffer)
                        if (read <= 0) break
                        total += read
                        if (total > maxBytes) {
                            throw IllegalArgumentException("Image exceeds maxBytes=$maxBytes")
                        }
                        out.write(buffer, 0, read)
                    }
                }
                if (!tmpFile.renameTo(finalFile)) {
                    tmpFile.copyTo(finalFile, overwrite = true)
                    tmpFile.delete()
                }
            } catch (t: Throwable) {
                tmpFile.delete()
                finalFile.delete()
                throw t
            }

            return Uri.Builder()
                .scheme(ContentResolver.SCHEME_CONTENT)
                .authority(AUTHORITY)
                .appendPath(PATH_ITEMS)
                .appendPath(fileName)
                .build()
        }

        fun cleanupCache(
            context: Context,
            ttlMs: Long = DEFAULT_TTL_MS,
            maxTotalBytes: Long = DEFAULT_MAX_TOTAL_BYTES,
            maxFiles: Int = DEFAULT_MAX_FILES
        ): Int {
            val dir = cacheDir(context)
            val now = System.currentTimeMillis()
            val files = dir.listFiles()?.filter { it.isFile }?.toMutableList() ?: return 0
            var removed = 0

            val iter = files.iterator()
            while (iter.hasNext()) {
                val f = iter.next()
                if (f.name.endsWith(".tmp") || now - f.lastModified() > ttlMs) {
                    if (f.delete()) {
                        removed++
                        iter.remove()
                    }
                }
            }

            files.sortBy { it.lastModified() }
            var totalBytes = files.sumOf { it.length() }
            while (files.size > maxFiles || totalBytes > maxTotalBytes) {
                val oldest = files.removeAt(0)
                val len = oldest.length()
                if (oldest.delete()) {
                    removed++
                    totalBytes -= len
                }
            }
            return removed
        }

        fun mimeFromFileName(name: String): String = when {
            name.endsWith(".png", ignoreCase = true) -> "image/png"
            name.endsWith(".jpg", ignoreCase = true) || name.endsWith(".jpeg", ignoreCase = true) -> "image/jpeg"
            name.endsWith(".webp", ignoreCase = true) -> "image/webp"
            else -> "application/octet-stream"
        }

        private fun extensionForMime(mimeType: String): String = when (mimeType.lowercase()) {
            "image/png" -> "png"
            "image/jpeg", "image/jpg" -> "jpg"
            "image/webp" -> "webp"
            else -> "bin"
        }
    }
}
