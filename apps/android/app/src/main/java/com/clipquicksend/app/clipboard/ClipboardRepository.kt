package com.clipquicksend.app.clipboard

import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.content.Context
import android.graphics.BitmapFactory
import android.net.Uri
import com.clipquicksend.app.protocol.ClipboardItemMeta
import com.clipquicksend.app.protocol.ItemKind
import com.clipquicksend.app.protocol.PayloadTransport
import com.clipquicksend.app.protocol.ProtocolCodec
import com.clipquicksend.app.protocol.ProtocolConstants
import com.clipquicksend.app.protocol.ProtocolException
import java.io.Closeable
import java.io.File
import java.io.IOException
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.charset.CodingErrorAction
import java.security.MessageDigest
import java.util.UUID

sealed class PreparedIncomingClip {
    data class Text(val text: String) : PreparedIncomingClip()
    data class ImageUri(
        val contentUri: Uri,
        val mimeType: String,
        val providerFileName: String
    ) : PreparedIncomingClip()
}

sealed class CapturedClipRef {
    abstract val order: Int
    abstract val itemId: String

    data class TextSnapshot(
        override val order: Int,
        override val itemId: String,
        val text: String
    ) : CapturedClipRef()

    data class ContentUriRef(
        override val order: Int,
        override val itemId: String,
        val uri: Uri,
        val clipMimeHints: List<String>
    ) : CapturedClipRef()
}

sealed class StagedOutgoingItem {
    abstract val meta: ClipboardItemMeta

    data class InlineText(
        override val meta: ClipboardItemMeta,
        val text: String
    ) : StagedOutgoingItem()

    data class FileBacked(
        override val meta: ClipboardItemMeta,
        val file: File
    ) : StagedOutgoingItem()
}

class StagedOutgoingBatch(
    val items: List<StagedOutgoingItem>,
    private val stagingDir: File
) {
    fun cleanup() {
        runCatching { stagingDir.deleteRecursively() }
    }
}

class ClipboardRepository(context: Context) {

    private val appContext = context.applicationContext
    private val stagingRoot = File(appContext.cacheDir, "outgoing_staging").apply {
        if (!exists()) mkdirs()
    }

    fun purgeOrphanStaging() {
        runCatching {
            stagingRoot.listFiles()?.forEach { it.deleteRecursively() }
        }
        runCatching {
            File(appContext.cacheDir, "incoming_staging").listFiles()?.forEach { it.deleteRecursively() }
        }
        ClipboardImageProvider.cleanupCache(appContext)
    }

    fun incomingTempDir(transferId: String): File {
        if (!ProtocolCodec.isValidIdentifier(transferId)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transferId path segment")
        }
        val root = File(appContext.cacheDir, "incoming_staging").apply { if (!exists()) mkdirs() }
        val candidate = File(root, transferId)
        val rootCanon = root.canonicalPath
        val candCanon = candidate.canonicalPath
        if (!candCanon.startsWith(rootCanon + File.separator)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Path traversal rejected for transferId")
        }
        if (!candidate.exists()) {
            candidate.mkdirs()
        }
        return candidate
    }

    fun writeTextToClipboard(text: String) {
        val utf8 = ProtocolCodec.encodeStrictUtf8NoNul(text)
        if (utf8.size.toLong() > ProtocolConstants.MAX_TEXT_UTF8_BYTES) {
            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Văn bản vượt quá giới hạn 8 MiB.")
        }
        val cm = appContext.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val clip = ClipData.newPlainText("Clipboard Quick Send", text)
        cm.setPrimaryClip(clip)
    }

    private fun fitsWssInlineControlFrame(itemId: String, text: String, utf8Size: Long): Boolean {
        if (utf8Size > ProtocolConstants.INLINE_TEXT_THRESHOLD_BYTES) return false
        val frameBytes = ProtocolCodec.serializedTransferTextByteSize(
            messageId = "00000000-0000-0000-0000-000000000000",
            seq = 9_999_999_999L,
            transferId = "00000000-0000-0000-0000-000000000000",
            itemId = itemId,
            text = text
        )
        return frameBytes.toLong() <= ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES
    }

    fun stageSingleTextDirect(text: String): StagedOutgoingBatch {
        val utf8 = ProtocolCodec.encodeStrictUtf8NoNul(text)
        if (utf8.size.toLong() > ProtocolConstants.MAX_TEXT_UTF8_BYTES) {
            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Văn bản vượt quá giới hạn 8 MiB.")
        }
        val batchDir = File(stagingRoot, UUID.randomUUID().toString()).apply { mkdirs() }
        try {
            val sha = ProtocolCodec.sha256Hex(utf8)
            val itemId = "item-0"
            val item = if (fitsWssInlineControlFrame(itemId, text, utf8.size.toLong())) {
                StagedOutgoingItem.InlineText(
                    ClipboardItemMeta(
                        itemId = itemId,
                        order = 0,
                        kind = ItemKind.TEXT,
                        mimeType = "text/plain",
                        sizeBytes = utf8.size.toLong(),
                        sha256 = sha,
                        payloadTransport = PayloadTransport.WSS_INLINE
                    ),
                    text = text
                )
            } else {
                val file = File(batchDir, "$itemId.txt")
                file.writeBytes(utf8)
                StagedOutgoingItem.FileBacked(
                    ClipboardItemMeta(
                        itemId = itemId,
                        order = 0,
                        kind = ItemKind.TEXT,
                        mimeType = "text/plain",
                        sizeBytes = utf8.size.toLong(),
                        sha256 = sha,
                        payloadTransport = PayloadTransport.HTTPS
                    ),
                    file = file
                )
            }
            return StagedOutgoingBatch(listOf(item), batchDir)
        } catch (t: Throwable) {
            runCatching { batchDir.deleteRecursively() }
            throw t
        }
    }

    /** Captures ONLY the ClipData handle reference on the UI thread (zero ContentResolver I/O on Main). */
    fun capturePrimaryClipSnapshotOnMain(hasWindowFocus: Boolean): ClipData {
        if (!hasWindowFocus) {
            throw ProtocolException(
                "ERR_CANCELLED",
                "Ứng dụng cần hiển thị trên màn hình để đọc clipboard."
            )
        }
        val cm = appContext.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        val clip = cm.primaryClip
        if (clip == null || clip.itemCount == 0) {
            throw ProtocolException(
                "ERR_CLIPBOARD_EMPTY",
                "Clipboard đang trống. Hãy gõ chữ vào ô trên hoặc copy văn bản / ảnh trước."
            )
        }
        if (clip.itemCount > ProtocolConstants.MAX_ITEMS_PER_TRANSFER) {
            throw ProtocolException(
                "ERR_PAYLOAD_TOO_LARGE",
                "Clipboard chứa ${clip.itemCount} mục, vượt quá giới hạn tối đa ${ProtocolConstants.MAX_ITEMS_PER_TRANSFER} mục."
            )
        }
        return clip
    }

    /**
     * Captures ONLY immutable text values and ContentUri references on Main thread
     * (zero ContentResolver Binder I/O or stream reads on UI thread).
     */
    fun captureClipRefsOnMain(hasWindowFocus: Boolean): List<CapturedClipRef> {
        val clip = capturePrimaryClipSnapshotOnMain(hasWindowFocus)
        return extractClipRefs(clip)
    }

    private fun extractClipRefs(clip: ClipData): List<CapturedClipRef> {
        val clipMimes = (0 until clip.description.mimeTypeCount).map {
            clip.description.getMimeType(it)
        }
        val refs = ArrayList<CapturedClipRef>(clip.itemCount)
        for (i in 0 until clip.itemCount) {
            val clipItem = clip.getItemAt(i)
            val itemId = "item-$i"
            val uri = clipItem.uri
            val text = clipItem.text?.toString()
            if (uri != null) {
                refs.add(CapturedClipRef.ContentUriRef(i, itemId, uri, clipMimes))
            } else if (text != null) {
                refs.add(CapturedClipRef.TextSnapshot(i, itemId, text))
            } else {
                throw ProtocolException(
                    "ERR_UNSUPPORTED_MIME",
                    "Mục trong clipboard không phải văn bản hoặc ảnh được hỗ trợ."
                )
            }
        }
        if (refs.isEmpty()) {
            throw ProtocolException("ERR_CLIPBOARD_EMPTY", "Clipboard đang trống.")
        }
        return refs
    }

    /** Executes all ContentResolver.getType/openInputStream + staging copies safely off UI thread. */
    fun stageClipDataOffMain(
        clip: ClipData,
        registerResource: (Closeable) -> Unit = {},
        unregisterResource: (Closeable) -> Unit = {},
        isCancelled: () -> Boolean = { false }
    ): StagedOutgoingBatch = stageClipRefsOffMain(
        refs = extractClipRefs(clip),
        registerResource = registerResource,
        unregisterResource = unregisterResource,
        isCancelled = isCancelled
    )

    /**
     * Resolves URIs via ContentResolver and freezes an immutable SHA-256-verified byte snapshot on a
     * cancellable off-main IO worker BEFORE transfer.offer is emitted.
     */
    fun stageClipRefsOffMain(
        refs: List<CapturedClipRef>,
        registerResource: (Closeable) -> Unit = {},
        unregisterResource: (Closeable) -> Unit = {},
        isCancelled: () -> Boolean = { false }
    ): StagedOutgoingBatch {
        val resolver = appContext.contentResolver
        val batchDir = File(stagingRoot, UUID.randomUUID().toString()).apply { mkdirs() }
        val staged = mutableListOf<StagedOutgoingItem>()
        var totalBytes = 0L
        val singleItem = refs.size == 1
        try {
            for (ref in refs) {
                if (isCancelled()) {
                    throw ProtocolException("ERR_CANCELLED", "Đã hủy chuẩn bị dữ liệu clipboard.")
                }
                when (ref) {
                    is CapturedClipRef.ContentUriRef -> {
                        val rawMime = runCatching { resolver.getType(ref.uri) }.getOrNull()
                            ?: runCatching { resolver.getStreamTypes(ref.uri, "image/*")?.firstOrNull() }.getOrNull()
                            ?: ref.clipMimeHints.firstOrNull { it.startsWith("image/") }
                            ?: throw ProtocolException("ERR_UNSUPPORTED_MIME", "Không xác định được định dạng ảnh từ clipboard.")
                        if (isCancelled()) {
                            throw ProtocolException("ERR_CANCELLED", "Đã hủy chuẩn bị dữ liệu clipboard.")
                        }
                        val afd = runCatching { resolver.openAssetFileDescriptor(ref.uri, "r") }.getOrNull()
                        if (afd != null) {
                            registerResource(afd)
                        }
                        val stream = try {
                            if (isCancelled()) {
                                throw ProtocolException("ERR_CANCELLED", "Đã hủy chuẩn bị dữ liệu clipboard.")
                            }
                            val declaredLen = afd?.length?.takeIf { it >= 0L }
                            if (declaredLen != null) {
                                if (declaredLen == 0L) {
                                    throw ProtocolException("ERR_MALFORMED_MESSAGE", "Tệp ảnh trong clipboard rỗng.")
                                }
                                if (declaredLen > ProtocolConstants.MAX_IMAGE_ENCODED_BYTES) {
                                    throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Ảnh vượt quá giới hạn 50 MiB.")
                                }
                                if (totalBytes + declaredLen > ProtocolConstants.MAX_AGGREGATE_PAYLOAD_BYTES) {
                                    throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Tổng dung lượng vượt quá 100 MiB.")
                                }
                            }
                            if (afd != null) {
                                runCatching { afd.createInputStream() }.getOrNull()
                            } else {
                                runCatching { resolver.openInputStream(ref.uri) }.getOrNull()
                            } ?: throw ProtocolException(
                                "ERR_CLIPBOARD_WRITE_FAILED",
                                "Ảnh trong Clipboard không còn đọc được (có thể đã hết hạn hoặc bị xóa). Hãy copy lại ảnh, hoặc bấm 'Chọn ảnh từ thư viện' để gửi."
                            )
                        } catch (t: Throwable) {
                            if (afd != null) {
                                unregisterResource(afd)
                                runCatching { afd.close() }
                            }
                            throw t
                        }
                        registerResource(stream)
                        try {
                            val imgItem = stageImageStreamItem(
                                order = ref.order,
                                itemId = ref.itemId,
                                rawMime = rawMime,
                                stream = stream,
                                batchDir = batchDir,
                                currentTotalBytes = totalBytes,
                                declaredSizeBytes = afd?.length?.takeIf { it >= 0L },
                                isCancelled = isCancelled
                            )
                            totalBytes += imgItem.meta.sizeBytes
                            staged.add(imgItem)
                        } finally {
                            unregisterResource(stream)
                            runCatching { stream.close() }
                            if (afd != null) {
                                unregisterResource(afd)
                                runCatching { afd.close() }
                            }
                        }
                    }
                    is CapturedClipRef.TextSnapshot -> {
                        val utf8 = ProtocolCodec.encodeStrictUtf8NoNul(ref.text)
                        if (utf8.size.toLong() > ProtocolConstants.MAX_TEXT_UTF8_BYTES) {
                            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Văn bản vượt quá giới hạn 8 MiB.")
                        }
                        totalBytes += utf8.size.toLong()
                        if (totalBytes > ProtocolConstants.MAX_AGGREGATE_PAYLOAD_BYTES) {
                            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Tổng dung lượng vượt quá 100 MiB.")
                        }
                        val sha = ProtocolCodec.sha256Hex(utf8)
                        val useInline = singleItem && fitsWssInlineControlFrame(ref.itemId, ref.text, utf8.size.toLong())
                        if (useInline) {
                            staged.add(
                                StagedOutgoingItem.InlineText(
                                    ClipboardItemMeta(
                                        itemId = ref.itemId,
                                        order = ref.order,
                                        kind = ItemKind.TEXT,
                                        mimeType = "text/plain",
                                        sizeBytes = utf8.size.toLong(),
                                        sha256 = sha,
                                        payloadTransport = PayloadTransport.WSS_INLINE
                                    ),
                                    text = ref.text
                                )
                            )
                        } else {
                            val file = File(batchDir, "${ref.itemId}.txt")
                            file.writeBytes(utf8)
                            staged.add(
                                StagedOutgoingItem.FileBacked(
                                    ClipboardItemMeta(
                                        itemId = ref.itemId,
                                        order = ref.order,
                                        kind = ItemKind.TEXT,
                                        mimeType = "text/plain",
                                        sizeBytes = utf8.size.toLong(),
                                        sha256 = sha,
                                        payloadTransport = PayloadTransport.HTTPS
                                    ),
                                    file = file
                                )
                            )
                        }
                    }
                }
            }
            if (staged.isEmpty()) {
                throw ProtocolException("ERR_CLIPBOARD_EMPTY", "Clipboard đang trống.")
            }
            return StagedOutgoingBatch(staged, batchDir)
        } catch (t: Throwable) {
            batchDir.deleteRecursively()
            throw t
        }
    }

    fun stageFromSystemClipboard(hasWindowFocus: Boolean): StagedOutgoingBatch =
        stageClipRefsOffMain(captureClipRefsOnMain(hasWindowFocus))

    private fun stageImageStreamItem(
        order: Int,
        itemId: String,
        rawMime: String,
        stream: InputStream,
        batchDir: File,
        currentTotalBytes: Long,
        declaredSizeBytes: Long? = null,
        isCancelled: () -> Boolean = { false }
    ): StagedOutgoingItem.FileBacked {
        val stagedFile = File(batchDir, "$itemId.img")
        val md = MessageDigest.getInstance("SHA-256")
        var size = 0L
        val buf = ByteArray(ProtocolConstants.STREAMING_CHUNK_BYTES)

        try {
            stream.use { input ->
                stagedFile.outputStream().use { out ->
                    while (true) {
                        if (isCancelled()) {
                            throw ProtocolException("ERR_CANCELLED", "Đã hủy đọc ảnh từ clipboard.")
                        }
                        val read = input.read(buf)
                        if (read <= 0) break
                        if (isCancelled()) {
                            throw ProtocolException("ERR_CANCELLED", "Đã hủy đọc ảnh từ clipboard.")
                        }
                        size += read
                        if (size > ProtocolConstants.MAX_IMAGE_ENCODED_BYTES) {
                            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Ảnh vượt quá giới hạn 50 MiB.")
                        }
                        if (currentTotalBytes + size > ProtocolConstants.MAX_AGGREGATE_PAYLOAD_BYTES) {
                            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Tổng dung lượng vượt quá 100 MiB.")
                        }
                        md.update(buf, 0, read)
                        out.write(buf, 0, read)
                    }
                }
            }
        } catch (ioe: IOException) {
            if (isCancelled()) {
                throw ProtocolException("ERR_CANCELLED", "Đã hủy đọc ảnh từ clipboard.")
            }
            throw ioe
        }

        if (isCancelled()) {
            throw ProtocolException("ERR_CANCELLED", "Đã hủy đọc ảnh từ clipboard.")
        }
        if (size == 0L) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Tệp ảnh trong clipboard rỗng.")
        }
        if (declaredSizeBytes != null && declaredSizeBytes >= 0L && size != declaredSizeBytes) {
            throw ProtocolException(
                "ERR_SIZE_MISMATCH",
                "Nguồn ảnh trong clipboard đã thay đổi kích thước trong lúc đọc snapshot ($size != $declaredSizeBytes)."
            )
        }

        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(stagedFile.absolutePath, bounds)
        val w = bounds.outWidth
        val h = bounds.outHeight
        val detectedMime = normalizeMime(bounds.outMimeType ?: rawMime)
        if (detectedMime !in ProtocolConstants.SUPPORTED_IMAGE_MIMES) {
            throw ProtocolException(
                "ERR_UNSUPPORTED_MIME",
                "Định dạng ảnh '$detectedMime' chưa được hỗ trợ (chỉ PNG, JPEG, WebP)."
            )
        }
        validateBounds(w, h)
        validateStaticImageContainerAndDecode(stagedFile, detectedMime, w, h)

        val shaHex = md.digest().joinToString("") { "%02x".format(it) }
        return StagedOutgoingItem.FileBacked(
            meta = ClipboardItemMeta(
                itemId = itemId,
                order = order,
                kind = ItemKind.IMAGE,
                mimeType = detectedMime,
                sizeBytes = size,
                sha256 = shaHex,
                payloadTransport = PayloadTransport.HTTPS
            ),
            file = stagedFile
        )
    }

    fun decodeStrictUtf8NoNul(bytes: ByteArray): String {
        val decoded = try {
            Charsets.UTF_8.newDecoder()
                .onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
                .decode(ByteBuffer.wrap(bytes))
                .toString()
        } catch (e: Exception) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Văn bản không phải UTF-8 hợp lệ.")
        }
        if (decoded.indexOf('\u0000') >= 0) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Văn bản chứa ký tự NUL không hợp lệ.")
        }
        return decoded
    }

    fun prepareIncomingText(
        text: String,
        expectedSizeBytes: Long,
        expectedSha256: String
    ): PreparedIncomingClip.Text {
        val utf8 = ProtocolCodec.encodeStrictUtf8NoNul(text)
        if (utf8.size.toLong() > ProtocolConstants.MAX_TEXT_UTF8_BYTES) {
            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Văn bản vượt quá giới hạn 8 MiB.")
        }
        if (utf8.size.toLong() != expectedSizeBytes) {
            throw ProtocolException("ERR_SIZE_MISMATCH", "Kích thước văn bản không khớp.")
        }
        if (!ProtocolCodec.sha256Hex(utf8).equals(expectedSha256, ignoreCase = true)) {
            throw ProtocolException("ERR_HASH_MISMATCH", "SHA-256 văn bản không khớp.")
        }
        return PreparedIncomingClip.Text(text)
    }

    fun prepareIncomingFile(file: File, meta: ClipboardItemMeta): PreparedIncomingClip {
        if (!file.isFile || file.length() != meta.sizeBytes) {
            throw ProtocolException("ERR_SIZE_MISMATCH", "Dung lượng tệp nhận được không khớp.")
        }
        val actualSha = computeFileSha256(file)
        if (!actualSha.equals(meta.sha256, ignoreCase = true)) {
            throw ProtocolException("ERR_HASH_MISMATCH", "Kiểm tra SHA-256 thất bại.")
        }

        if (meta.kind == ItemKind.TEXT) {
            if (meta.sizeBytes > ProtocolConstants.MAX_TEXT_UTF8_BYTES) {
                throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Văn bản vượt quá giới hạn 8 MiB.")
            }
            val bytes = file.readBytes()
            val text = decodeStrictUtf8NoNul(bytes)
            file.delete()
            return PreparedIncomingClip.Text(text)
        }

        val mime = normalizeMime(meta.mimeType)
        if (mime !in ProtocolConstants.SUPPORTED_IMAGE_MIMES) {
            throw ProtocolException("ERR_UNSUPPORTED_MIME", "Định dạng ảnh không được hỗ trợ.")
        }
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(file.absolutePath, bounds)
        val decodedMime = bounds.outMimeType?.let(::normalizeMime)
            ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Không giải mã được header ảnh hợp lệ.")
        if (decodedMime != mime) {
            throw ProtocolException(
                "ERR_UNSUPPORTED_MIME",
                "Định dạng ảnh thực tế ($decodedMime) không khớp $mime."
            )
        }
        validateBounds(bounds.outWidth, bounds.outHeight)
        validateStaticImageContainerAndDecode(file, mime, bounds.outWidth, bounds.outHeight)

        val prep = try {
            ClipboardImageProvider.prepareFileForUri(
                context = appContext,
                sourceFile = file,
                mimeType = mime,
                maxBytes = ProtocolConstants.MAX_IMAGE_ENCODED_BYTES
            )
        } catch (t: Throwable) {
            file.delete()
            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", t.message ?: "Không đủ dung lượng bộ nhớ đệm clipboard.")
        }
        return PreparedIncomingClip.ImageUri(prep.contentUri, mime, prep.fileName)
    }

    fun discardPreparedClipboard(prepared: PreparedIncomingClip) {
        if (prepared is PreparedIncomingClip.ImageUri) {
            ClipboardImageProvider.discardPreparedUri(appContext, prepared.providerFileName)
        }
    }

    fun commitPreparedClipboard(prepared: PreparedIncomingClip, hasWindowFocus: Boolean) {
        if (!hasWindowFocus) {
            discardPreparedClipboard(prepared)
            throw ProtocolException("ERR_CANCELLED", "Ứng dụng vừa rời khỏi màn hình chính.")
        }
        val cm = appContext.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        when (prepared) {
            is PreparedIncomingClip.Text -> {
                cm.setPrimaryClip(ClipData.newPlainText("Clipboard Quick Send", prepared.text))
            }
            is PreparedIncomingClip.ImageUri -> {
                try {
                    val desc = ClipDescription("Clipboard Quick Send Image", arrayOf(prepared.mimeType))
                    val clip = ClipData(desc, ClipData.Item(prepared.contentUri))
                    cm.setPrimaryClip(clip)
                    ClipboardImageProvider.commitPreparedUri(appContext, prepared.providerFileName)
                } catch (t: Throwable) {
                    discardPreparedClipboard(prepared)
                    throw t
                }
            }
        }
    }

    fun applyIncomingText(text: String, expectedSizeBytes: Long, expectedSha256: String, hasWindowFocus: Boolean) {
        if (!hasWindowFocus) {
            throw ProtocolException("ERR_CANCELLED", "Ứng dụng vừa rời khỏi màn hình chính.")
        }
        val prepared = prepareIncomingText(text, expectedSizeBytes, expectedSha256)
        commitPreparedClipboard(prepared, hasWindowFocus)
    }

    fun applyIncomingFile(
        file: File,
        meta: ClipboardItemMeta,
        hasWindowFocus: Boolean
    ) {
        if (!hasWindowFocus) {
            throw ProtocolException("ERR_CANCELLED", "Ứng dụng vừa rời khỏi màn hình chính.")
        }
        val prepared = prepareIncomingFile(file, meta)
        commitPreparedClipboard(prepared, hasWindowFocus)
    }

    fun computeFileSha256(file: File): String {
        val md = MessageDigest.getInstance("SHA-256")
        val buf = ByteArray(ProtocolConstants.STREAMING_CHUNK_BYTES)
        file.inputStream().use { input ->
            while (true) {
                val read = input.read(buf)
                if (read <= 0) break
                md.update(buf, 0, read)
            }
        }
        return md.digest().joinToString("") { "%02x".format(it) }
    }

    private fun validateStaticImageContainerAndDecode(file: File, mime: String, w: Int, h: Int) {
        if (mime == "image/webp") {
            file.inputStream().use { inp ->
                val riff = ByteArray(12)
                var got = 0
                while (got < 12) {
                    val r = inp.read(riff, got, 12 - got)
                    if (r <= 0) break
                    got += r
                }
                if (got < 12 ||
                    riff[0] != 'R'.code.toByte() || riff[1] != 'I'.code.toByte() ||
                    riff[2] != 'F'.code.toByte() || riff[3] != 'F'.code.toByte() ||
                    riff[8] != 'W'.code.toByte() || riff[9] != 'E'.code.toByte() ||
                    riff[10] != 'B'.code.toByte() || riff[11] != 'P'.code.toByte()
                ) {
                    throw ProtocolException("ERR_UNSUPPORTED_MIME", "Tệp WebP không hợp lệ.")
                }
                val chunkHdr = ByteArray(8)
                var scanned = 12L
                while (scanned + 8L <= file.length()) {
                    var chRead = 0
                    while (chRead < 8) {
                        val r = inp.read(chunkHdr, chRead, 8 - chRead)
                        if (r <= 0) break
                        chRead += r
                    }
                    if (chRead < 8) break
                    val fourCc = String(chunkHdr, 0, 4, Charsets.US_ASCII)
                    val chunkSize = ((chunkHdr[4].toLong() and 0xFFL)) or
                        ((chunkHdr[5].toLong() and 0xFFL) shl 8) or
                        ((chunkHdr[6].toLong() and 0xFFL) shl 16) or
                        ((chunkHdr[7].toLong() and 0xFFL) shl 24)
                    val padded = chunkSize + (chunkSize and 1L)
                    if (fourCc == "ANIM" || fourCc == "ANMF") {
                        throw ProtocolException("ERR_UNSUPPORTED_MIME", "Không hỗ trợ ảnh WebP động (animated).")
                    }
                    if (fourCc == "VP8X" && chunkSize >= 1L) {
                        val flags = inp.read()
                        if (flags >= 0 && (flags and 0x02) != 0) {
                            throw ProtocolException("ERR_UNSUPPORTED_MIME", "Không hỗ trợ ảnh WebP động (VP8X ANIM).")
                        }
                        val rem = (padded - 1L).coerceAtLeast(0L)
                        var skipped = 0L
                        while (skipped < rem) {
                            val s = inp.skip(rem - skipped)
                            if (s <= 0L) break
                            skipped += s
                        }
                    } else {
                        var skipped = 0L
                        while (skipped < padded) {
                            val s = inp.skip(padded - skipped)
                            if (s <= 0L) break
                            skipped += s
                        }
                    }
                    scanned += 8L + padded
                }
            }
        }

        // Bounded full-stream decode check so truncated/corrupted PNG/JPEG/WebP payloads never reach clipboard.
        var sample = 1
        while ((w / sample) > 1024 || (h / sample) > 1024) {
            sample *= 2
        }
        val decodeOpts = BitmapFactory.Options().apply {
            inSampleSize = sample
            inPreferredConfig = android.graphics.Bitmap.Config.ARGB_8888
        }
        val bmp = BitmapFactory.decodeFile(file.absolutePath, decodeOpts)
            ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Dữ liệu ảnh bị hỏng, không thể giải mã.")
        bmp.recycle()
    }

    private fun validateBounds(w: Int, h: Int) {
        if (w <= 0 || h <= 0) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Không thể đọc kích thước ảnh hợp lệ.")
        }
        if (w > ProtocolConstants.MAX_IMAGE_WIDTH || h > ProtocolConstants.MAX_IMAGE_HEIGHT) {
            throw ProtocolException("ERR_IMAGE_BOUNDS_EXCEEDED", "Kích thước ảnh vượt quá 16384 px.")
        }
        if (w.toLong() * h.toLong() > ProtocolConstants.MAX_IMAGE_PIXELS) {
            throw ProtocolException("ERR_IMAGE_BOUNDS_EXCEEDED", "Độ phân giải ảnh vượt quá 64 MP.")
        }
    }

    private fun normalizeMime(raw: String): String = when (raw.lowercase()) {
        "image/jpg" -> "image/jpeg"
        else -> raw.lowercase()
    }
}
