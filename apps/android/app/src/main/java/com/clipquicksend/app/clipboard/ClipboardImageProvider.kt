package com.clipquicksend.app.clipboard

import android.content.ContentProvider
import android.content.ContentResolver
import android.content.ContentValues
import android.content.Context
import android.database.Cursor
import android.database.MatrixCursor
import android.net.Uri
import android.os.ParcelFileDescriptor
import android.provider.OpenableColumns
import com.clipquicksend.app.BuildConfig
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
        return if (mimeTypeFilter == "*/*" || mimeTypeFilter == "image/*" ||
            mimeTypeFilter.equals(mime, ignoreCase = true)
        ) {
            arrayOf(mime)
        } else {
            null
        }
    }

    override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor {
        if (mode != "r") {
            throw SecurityException("Read-only ContentProvider: mode=$mode rejected")
        }
        val file = resolveSafeFile(uri)
            ?: throw FileNotFoundException("Unknown or expired clipboard image URI: $uri")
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
        if (!candidate.isFile) {
            return null
        }
        if (System.currentTimeMillis() - candidate.lastModified() > DEFAULT_TTL_MS) {
            candidate.delete()
            return null
        }
        return candidate
    }

    companion object {
        const val AUTHORITY = "${BuildConfig.APPLICATION_ID}.clipboard"
        private const val PATH_ITEMS = "items"
        private const val DIR_NAME = "clipboard_cache"
        private const val DEFAULT_TTL_MS = 30L * 60L * 1000L
        private const val DEFAULT_MAX_TOTAL_BYTES = 100L * 1024L * 1024L
        private const val DEFAULT_MAX_FILES = 20
        private val SAFE_FILENAME_REGEX = Regex("^[a-zA-Z0-9._-]+$")
        private val cacheLock = Any()

        @Volatile
        private var activeProtectedFileName: String? = null
        private val pendingReservedFileNames = HashSet<String>()

        data class PreparedProviderUri(
            val fileName: String,
            val contentUri: Uri,
            val file: File
        )

        fun cacheDir(context: Context): File = File(context.filesDir, DIR_NAME).apply {
            if (!exists()) mkdirs()
        }

        fun getProtectedActiveFileName(): String? = activeProtectedFileName

        /**
         * Stages incoming image inside ContentProvider cache WITHOUT overwriting activeProtectedFileName
         * and NEVER evicts activeProtectedFileName. Caller must invoke commitPreparedUri() only after
         * ClipboardManager.setPrimaryClip() succeeds, or discardPreparedUri() on failure/cancellation.
         */
        fun prepareFileForUri(
            context: Context,
            sourceFile: File,
            mimeType: String,
            maxBytes: Long
        ): PreparedProviderUri = synchronized(cacheLock) {
            if (!sourceFile.isFile || sourceFile.length() <= 0L || sourceFile.length() > maxBytes) {
                throw IllegalArgumentException("Source image invalid or exceeds limit")
            }
            val incomingBytes = sourceFile.length()
            reserveSpaceLocked(context, incomingBytes)

            val ext = extensionForMime(mimeType)
            val fileName = "${UUID.randomUUID()}.$ext"
            val dir = cacheDir(context)
            val finalFile = File(dir, fileName)
            pendingReservedFileNames.add(fileName)
            try {
                if (!sourceFile.renameTo(finalFile)) {
                    sourceFile.inputStream().use { input ->
                        finalFile.outputStream().use { out -> input.copyTo(out, 128 * 1024) }
                    }
                    sourceFile.delete()
                }
            } catch (t: Throwable) {
                pendingReservedFileNames.remove(fileName)
                finalFile.delete()
                throw t
            }
            PreparedProviderUri(fileName, buildUri(fileName), finalFile)
        }

        fun commitPreparedUri(context: Context, fileName: String) = synchronized(cacheLock) {
            pendingReservedFileNames.remove(fileName)
            activeProtectedFileName = fileName
            enforcePostCommitQuotaLocked(context, fileName)
        }

        fun discardPreparedUri(context: Context, fileName: String) = synchronized(cacheLock) {
            pendingReservedFileNames.remove(fileName)
            if (fileName != activeProtectedFileName) {
                File(cacheDir(context), fileName).delete()
            }
        }

        fun storeFileAsUri(
            context: Context,
            sourceFile: File,
            mimeType: String,
            maxBytes: Long
        ): Uri = synchronized(cacheLock) {
            val prep = prepareFileForUri(context, sourceFile, mimeType, maxBytes)
            commitPreparedUri(context, prep.fileName)
            prep.contentUri
        }

        fun storeStreamAsUri(
            context: Context,
            input: InputStream,
            mimeType: String,
            maxBytes: Long
        ): Uri = synchronized(cacheLock) {
            reserveSpaceLocked(context, maxBytes.coerceAtMost(DEFAULT_MAX_TOTAL_BYTES))
            val ext = extensionForMime(mimeType)
            val fileName = "${UUID.randomUUID()}.$ext"
            val dir = cacheDir(context)
            val tmpFile = File(dir, "$fileName.tmp")
            val finalFile = File(dir, fileName)
            pendingReservedFileNames.add(tmpFile.name)

            var total = 0L
            val buffer = ByteArray(128 * 1024)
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
                if (total <= 0L) {
                    throw IllegalArgumentException("Empty image stream")
                }
                // Verify post-write size + count fit quota cleanly without evicting protected item or active .tmp
                reserveSpaceLocked(context, total)
                if (!tmpFile.renameTo(finalFile)) {
                    tmpFile.copyTo(finalFile, overwrite = true)
                    tmpFile.delete()
                }
            } catch (t: Throwable) {
                tmpFile.delete()
                finalFile.delete()
                throw t
            } finally {
                pendingReservedFileNames.remove(tmpFile.name)
            }
            activeProtectedFileName = fileName
            enforcePostCommitQuotaLocked(context, fileName)
            buildUri(fileName)
        }

        private fun reserveSpaceLocked(context: Context, incomingBytes: Long) {
            if (incomingBytes > DEFAULT_MAX_TOTAL_BYTES) {
                throw IllegalArgumentException("Incoming item exceeds cache total quota")
            }
            val protectedSet = HashSet<String>().apply {
                activeProtectedFileName?.let { add(it) }
                addAll(pendingReservedFileNames)
            }
            cleanupCacheLocked(
                context = context,
                ttlMs = DEFAULT_TTL_MS,
                maxTotalBytes = (DEFAULT_MAX_TOTAL_BYTES - incomingBytes).coerceAtLeast(0L),
                maxFiles = (DEFAULT_MAX_FILES - 1).coerceAtLeast(0),
                protectedNames = protectedSet
            )
            // Enforce hard safety: if after evicting all unprotected files protected items + incoming
            // still exceed 100 MiB or file count limit, refuse cleanly instead of deleting active URI!
            val dir = cacheDir(context)
            val remaining = dir.listFiles()?.filter { it.isFile && !it.name.endsWith(".tmp") } ?: emptyList()
            val remainingBytes = remaining.sumOf { it.length() }
            if (remaining.size + 1 > DEFAULT_MAX_FILES || remainingBytes + incomingBytes > DEFAULT_MAX_TOTAL_BYTES) {
                throw IllegalStateException("Provider cache quota full while preserving active protected URI")
            }
        }

        private fun enforcePostCommitQuotaLocked(context: Context, newActiveName: String) {
            val protectedSet = HashSet<String>().apply {
                add(newActiveName)
                addAll(pendingReservedFileNames)
            }
            cleanupCacheLocked(
                context = context,
                ttlMs = DEFAULT_TTL_MS,
                maxTotalBytes = DEFAULT_MAX_TOTAL_BYTES,
                maxFiles = DEFAULT_MAX_FILES,
                protectedNames = protectedSet
            )
        }

        private fun buildUri(fileName: String): Uri = Uri.Builder()
            .scheme(ContentResolver.SCHEME_CONTENT)
            .authority(AUTHORITY)
            .appendPath(PATH_ITEMS)
            .appendPath(fileName)
            .build()

        fun cleanupCache(
            context: Context,
            ttlMs: Long = DEFAULT_TTL_MS,
            maxTotalBytes: Long = DEFAULT_MAX_TOTAL_BYTES,
            maxFiles: Int = DEFAULT_MAX_FILES
        ): Int = synchronized(cacheLock) {
            val protectedSet = HashSet<String>().apply {
                activeProtectedFileName?.let { add(it) }
                addAll(pendingReservedFileNames)
            }
            cleanupCacheLocked(context, ttlMs, maxTotalBytes, maxFiles, protectedSet)
        }

        private fun cleanupCacheLocked(
            context: Context,
            ttlMs: Long,
            maxTotalBytes: Long,
            maxFiles: Int,
            protectedNames: Set<String>
        ): Int {
            val dir = cacheDir(context)
            val now = System.currentTimeMillis()
            val files = dir.listFiles()?.filter { it.isFile }?.toMutableList() ?: return 0
            var removed = 0

            val iter = files.iterator()
            while (iter.hasNext()) {
                val f = iter.next()
                val isProtected = f.name in protectedNames
                if (!isProtected && (f.name.endsWith(".tmp") || now - f.lastModified() > ttlMs)) {
                    if (f.delete()) {
                        removed++
                        iter.remove()
                    }
                }
            }

            files.sortBy { it.lastModified() }
            var totalBytes = files.sumOf { it.length() }
            while (files.size > maxFiles || totalBytes > maxTotalBytes) {
                val evictIdx = files.indexOfFirst { it.name !in protectedNames }
                if (evictIdx < 0) {
                    // NEVER evict active protected clipboard URI or pending reserved items!
                    break
                }
                val victim = files.removeAt(evictIdx)
                val len = victim.length()
                if (victim.delete()) {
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
