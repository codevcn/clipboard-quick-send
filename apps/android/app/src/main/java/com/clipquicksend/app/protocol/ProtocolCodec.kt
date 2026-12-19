package com.clipquicksend.app.protocol

import android.util.Base64
import org.json.JSONArray
import org.json.JSONObject
import java.nio.ByteBuffer
import java.nio.CharBuffer
import java.nio.charset.CodingErrorAction
import java.security.MessageDigest
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

object ProtocolCodec {

    private val SHA256_REGEX = Regex("^[0-9a-f]{64}$")
    private val IDENT_REGEX = Regex("^[A-Za-z0-9_-]{1,128}$")
    private val ITEM_ID_REGEX = Regex("^[A-Za-z0-9_-]{1,64}$")
    private val SUPPORTED_WIRE_TYPES = setOf(
        "device.hello",
        "device.challenge",
        "device.auth",
        "device.ready",
        "transfer.offer",
        "transfer.accept",
        "transfer.text",
        "transfer.progress",
        "transfer.status",
        "transfer.cancel",
        "error",
        "ping",
        "pong"
    )

    fun isValidSha256Hex(s: String?): Boolean = s != null && SHA256_REGEX.matches(s)
    fun isValidIdentifier(s: String?): Boolean = s != null && IDENT_REGEX.matches(s)
    fun isValidItemId(s: String?): Boolean = s != null && ITEM_ID_REGEX.matches(s)
    fun isSupportedWireType(type: String?): Boolean = type != null && type in SUPPORTED_WIRE_TYPES

    fun encodeStrictUtf8NoNul(text: String): ByteArray {
        var idx = 0
        while (idx < text.length) {
            val ch = text[idx]
            if (ch == '\u0000') {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Văn bản chứa ký tự NUL không hợp lệ.")
            }
            if (Character.isHighSurrogate(ch)) {
                if (idx + 1 >= text.length || !Character.isLowSurrogate(text[idx + 1])) {
                    throw ProtocolException("ERR_MALFORMED_MESSAGE", "Văn bản chứa UTF-16 surrogate không hợp lệ.")
                }
                idx += 2
            } else if (Character.isLowSurrogate(ch)) {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Văn bản chứa UTF-16 surrogate lẻ.")
            } else {
                idx++
            }
        }
        return try {
            val encoder = Charsets.UTF_8.newEncoder()
                .onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
            val bb = encoder.encode(CharBuffer.wrap(text))
            ByteArray(bb.remaining()).also { bb.get(it) }
        } catch (e: Exception) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Không thể mã hóa văn bản sang UTF-8 nghiêm ngặt.")
        }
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

    /** Rejects duplicate JSON object keys at any nesting level before DOM materialization. */
    fun checkNoDuplicateJsonKeys(rawJson: String) {
        val objectScopes = ArrayDeque<HashSet<String>>()
        val isObjectStack = ArrayDeque<Boolean>()
        val expectKeyStack = ArrayDeque<Boolean>()
        var i = 0
        val n = rawJson.length

        fun parseString(): String {
            i++ // skip opening quote
            val sb = StringBuilder()
            while (i < n) {
                val c = rawJson[i++]
                if (c == '"') return sb.toString()
                if (c == '\\') {
                    if (i >= n) throw ProtocolException("ERR_MALFORMED_MESSAGE", "Malformed JSON string escape")
                    when (val esc = rawJson[i++]) {
                        '"', '\\', '/' -> sb.append(esc)
                        'b' -> sb.append('\b')
                        'f' -> sb.append('\u000C')
                        'n' -> sb.append('\n')
                        'r' -> sb.append('\r')
                        't' -> sb.append('\t')
                        'u' -> {
                            if (i + 4 > n) throw ProtocolException("ERR_MALFORMED_MESSAGE", "Incomplete unicode escape")
                            val hex = rawJson.substring(i, i + 4)
                            val cp = hex.toIntOrNull(16)
                                ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid unicode escape")
                            sb.append(cp.toChar())
                            i += 4
                        }
                        else -> throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid JSON escape \\$esc")
                    }
                } else {
                    sb.append(c)
                }
            }
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Unterminated JSON string")
        }

        while (i < n) {
            val c = rawJson[i]
            when (c) {
                ' ', '\t', '\r', '\n' -> i++
                '{' -> {
                    objectScopes.addLast(HashSet())
                    isObjectStack.addLast(true)
                    expectKeyStack.addLast(true)
                    i++
                }
                '}' -> {
                    if (isObjectStack.isEmpty() || !isObjectStack.removeLast()) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Mismatched JSON object")
                    }
                    objectScopes.removeLast()
                    expectKeyStack.removeLast()
                    i++
                }
                '[' -> {
                    isObjectStack.addLast(false)
                    expectKeyStack.addLast(false)
                    i++
                }
                ']' -> {
                    if (isObjectStack.isEmpty() || isObjectStack.removeLast()) {
                        throw ProtocolException("ERR_MALFORMED_MESSAGE", "Mismatched JSON array")
                    }
                    expectKeyStack.removeLast()
                    i++
                }
                ':' -> {
                    if (isObjectStack.lastOrNull() == true && expectKeyStack.isNotEmpty()) {
                        expectKeyStack.removeLast()
                        expectKeyStack.addLast(false)
                    }
                    i++
                }
                ',' -> {
                    if (isObjectStack.lastOrNull() == true && expectKeyStack.isNotEmpty()) {
                        expectKeyStack.removeLast()
                        expectKeyStack.addLast(true)
                    }
                    i++
                }
                '"' -> {
                    val str = parseString()
                    if (isObjectStack.lastOrNull() == true && expectKeyStack.lastOrNull() == true) {
                        var j = i
                        while (j < n && (rawJson[j] == ' ' || rawJson[j] == '\t' || rawJson[j] == '\r' || rawJson[j] == '\n')) {
                            j++
                        }
                        if (j < n && rawJson[j] == ':') {
                            if (!objectScopes.last().add(str)) {
                                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Duplicate JSON key: $str")
                            }
                        }
                    }
                }
                else -> i++
            }
        }
    }

    private fun reqString(obj: JSONObject, key: String, allowEmpty: Boolean = false): String {
        val value = obj.opt(key)
        if (value !is String || (!allowEmpty && value.isBlank())) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid or missing string field: $key")
        }
        return value
    }

    private fun optStringStrict(obj: JSONObject, key: String): String? {
        if (!obj.has(key) || obj.isNull(key)) return null
        val value = obj.opt(key)
        if (value !is String) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Field $key must be a string")
        }
        return value
    }

    private fun reqExactLong(obj: JSONObject, key: String): Long {
        if (!obj.has(key) || obj.isNull(key)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Missing integer field: $key")
        }
        return when (val value = obj.opt(key)) {
            is Int -> value.toLong()
            is Long -> value
            else -> throw ProtocolException("ERR_MALFORMED_MESSAGE", "Field $key must be an integer")
        }
    }

    private fun reqExactInt(obj: JSONObject, key: String): Int {
        val longVal = reqExactLong(obj, key)
        if (longVal < Int.MIN_VALUE || longVal > Int.MAX_VALUE) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Field $key out of int range")
        }
        return longVal.toInt()
    }

    fun isSupportedMime(kind: ItemKind, mime: String): Boolean = when (kind) {
        ItemKind.TEXT -> mime == "text/plain"
        ItemKind.IMAGE -> mime in ProtocolConstants.SUPPORTED_IMAGE_MIMES
    }

    fun buildAuthTranscript(
        sessionId: String,
        serverNonce: String,
        clientNonce: String,
        deviceId: String,
        serverId: String
    ): String = "clipqs-v1-auth|$sessionId|$serverNonce|$clientNonce|$deviceId|$serverId"

    fun computeAuthProofBase64Url(deviceSecretBytes: ByteArray, transcript: String): String {
        val mac = Mac.getInstance("HmacSHA256")
        mac.init(SecretKeySpec(deviceSecretBytes, "HmacSHA256"))
        val digest = mac.doFinal(transcript.toByteArray(Charsets.UTF_8))
        return base64UrlEncodeNoPadding(digest)
    }

    fun base64UrlEncodeNoPadding(bytes: ByteArray): String {
        // Pure JVM fallback for unit tests vs Android runtime
        return try {
            java.util.Base64.getUrlEncoder().withoutPadding().encodeToString(bytes)
        } catch (_: Throwable) {
            Base64.encodeToString(bytes, Base64.URL_SAFE or Base64.NO_WRAP or Base64.NO_PADDING)
        }
    }

    fun base64UrlDecode(encoded: String): ByteArray {
        return try {
            java.util.Base64.getUrlDecoder().decode(encoded)
        } catch (_: Throwable) {
            Base64.decode(encoded, Base64.URL_SAFE or Base64.NO_WRAP or Base64.NO_PADDING)
        }
    }

    fun sha256Hex(bytes: ByteArray): String {
        val md = MessageDigest.getInstance("SHA-256")
        return md.digest(bytes).joinToString("") { "%02x".format(it) }
    }

    fun parseEnvelope(rawJson: String): Triple<JSONObject, String, Pair<String, Long>> {
        val rawBytes = encodeStrictUtf8NoNul(rawJson)
        if (rawBytes.size > ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES) {
            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Control frame exceeded 64 KiB limit")
        }
        checkNoDuplicateJsonKeys(rawJson)
        val obj = try {
            JSONObject(rawJson)
        } catch (e: Exception) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Malformed JSON control message")
        }
        val version = reqExactInt(obj, "protocolVersion")
        if (version != ProtocolConstants.PROTOCOL_VERSION) {
            throw ProtocolException("ERR_UNSUPPORTED_VERSION", "Unsupported protocolVersion: $version")
        }
        val type = reqString(obj, "type")
        if (!isSupportedWireType(type)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Unsupported message type: $type")
        }
        val messageId = reqString(obj, "messageId")
        if (!isValidIdentifier(messageId)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Missing type or invalid messageId")
        }
        val seq = reqExactLong(obj, "seq")
        if (seq <= 0L) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "seq must be positive integer")
        }
        return Triple(obj, type, messageId to seq)
    }

    fun parseQrPairingPayload(rawQrText: String): QrPairingPayload {
        encodeStrictUtf8NoNul(rawQrText)
        checkNoDuplicateJsonKeys(rawQrText)
        val obj = try {
            JSONObject(rawQrText)
        } catch (e: Exception) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Mã QR không phải định dạng hợp lệ")
        }
        val v = reqExactInt(obj, "v")
        val service = reqString(obj, "service")
        if (v != ProtocolConstants.PROTOCOL_VERSION || service != "clipqs") {
            throw ProtocolException("ERR_UNSUPPORTED_VERSION", "Mã QR không tương thích với Clipboard Quick Send")
        }
        val serverId = reqString(obj, "serverId")
        val serverName = reqString(obj, "serverName")
        val serverHost = reqString(obj, "serverHost")
        val port = reqExactInt(obj, "port")
        val certSha256 = reqString(obj, "certSha256").lowercase()
        val spkiSha256 = reqString(obj, "spkiSha256")
        val pairingToken = reqString(obj, "pairingToken")
        val expiresAtMs = reqExactLong(obj, "expiresAtMs")
        if (expiresAtMs <= 0L) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Mã QR thiếu thời hạn hợp lệ")
        }
        val epArr = obj.optJSONArray("endpoints") ?: JSONArray()
        val endpoints = (0 until epArr.length()).mapNotNull { idx ->
            (epArr.opt(idx) as? String)?.takeIf { it.isNotBlank() }
        }

        if (!isValidIdentifier(serverId) || serverName.isBlank() || serverHost.isBlank() ||
            endpoints.isEmpty() || port !in 1..65535 ||
            !isValidSha256Hex(certSha256) || spkiSha256.isBlank() || pairingToken.isBlank()
        ) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Mã QR thiếu thông tin bảo mật bắt buộc")
        }

        return QrPairingPayload(
            v = v,
            service = service,
            serverId = serverId,
            serverName = serverName,
            serverHost = serverHost,
            endpoints = endpoints,
            port = port,
            certSha256 = certSha256,
            spkiSha256 = spkiSha256,
            pairingToken = pairingToken,
            expiresAtMs = expiresAtMs
        )
    }

    fun parseDeviceHello(obj: JSONObject) {
        val deviceId = reqString(obj, "deviceId")
        val deviceName = reqString(obj, "deviceName")
        val clientNonce = reqString(obj, "clientNonce")
        if (!isValidIdentifier(deviceId) || deviceName.length > 128 || clientNonce.length > 128) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid device.hello fields")
        }
        val minVer = if (obj.has("minSupportedVersion") && !obj.isNull("minSupportedVersion")) {
            reqExactInt(obj, "minSupportedVersion")
        } else {
            ProtocolConstants.PROTOCOL_VERSION
        }
        val maxVer = if (obj.has("maxSupportedVersion") && !obj.isNull("maxSupportedVersion")) {
            reqExactInt(obj, "maxSupportedVersion")
        } else {
            ProtocolConstants.PROTOCOL_VERSION
        }
        if (minVer < 1 || maxVer < minVer) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid version range in device.hello")
        }
        if (minVer > ProtocolConstants.PROTOCOL_VERSION || maxVer < ProtocolConstants.PROTOCOL_VERSION) {
            throw ProtocolException("ERR_UNSUPPORTED_VERSION", "No overlapping protocol version")
        }
    }

    fun parseDeviceChallenge(obj: JSONObject): DeviceChallenge {
        val sessionId = reqString(obj, "sessionId")
        val serverId = reqString(obj, "serverId")
        val serverNonce = reqString(obj, "serverNonce")
        val negotiatedVersion = reqExactInt(obj, "negotiatedVersion")
        if (!isValidIdentifier(sessionId) || !isValidIdentifier(serverId)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid device.challenge fields")
        }
        if (negotiatedVersion != ProtocolConstants.PROTOCOL_VERSION) {
            throw ProtocolException("ERR_UNSUPPORTED_VERSION", "Unsupported negotiatedVersion=$negotiatedVersion")
        }
        return DeviceChallenge(sessionId, serverId, serverNonce, negotiatedVersion)
    }

    fun parseDeviceReady(obj: JSONObject): DeviceReady {
        val sessionId = reqString(obj, "sessionId")
        val serverId = reqString(obj, "serverId")
        val serverName = optStringStrict(obj, "serverName")?.takeIf { it.isNotBlank() } ?: "Windows PC"
        if (!isValidIdentifier(sessionId) || !isValidIdentifier(serverId)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid device.ready fields")
        }
        return DeviceReady(sessionId, serverId, serverName)
    }

    fun parseErrorMessage(obj: JSONObject): ProtocolErrorMessage {
        val errorCode = reqString(obj, "errorCode")
        val errorMessage = reqString(obj, "errorMessage")
        val transferId = optStringStrict(obj, "transferId")?.also {
            if (!isValidIdentifier(it)) {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transferId in error message")
            }
        }
        return ProtocolErrorMessage(errorCode = errorCode, errorMessage = errorMessage, transferId = transferId)
    }

    fun makeErrorMessage(
        messageId: String,
        seq: Long,
        errorCode: String,
        errorMessage: String,
        transferId: String? = null
    ): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "error")
        put("messageId", messageId)
        put("seq", seq)
        put("errorCode", errorCode)
        put("errorMessage", errorMessage)
        if (!transferId.isNullOrBlank()) put("transferId", transferId)
    }

    fun serializedTransferTextByteSize(
        messageId: String,
        seq: Long,
        transferId: String,
        itemId: String,
        text: String
    ): Int = encodeStrictUtf8NoNul(
        makeTransferText(messageId, seq, transferId, itemId, text).toString()
    ).size

    fun parseTransferProgress(obj: JSONObject): TransferProgress {
        val transferId = reqString(obj, "transferId")
        if (!isValidIdentifier(transferId)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transferId in transfer.progress")
        }
        val completedItems = reqExactInt(obj, "completedItems")
        val totalItems = reqExactInt(obj, "totalItems")
        val bytesTransferred = reqExactLong(obj, "bytesTransferred")
        val totalBytes = reqExactLong(obj, "totalBytes")
        if (totalItems !in 1..ProtocolConstants.MAX_ITEMS_PER_TRANSFER ||
            completedItems !in 0..totalItems ||
            totalBytes !in 1L..ProtocolConstants.MAX_AGGREGATE_PAYLOAD_BYTES ||
            bytesTransferred !in 0L..totalBytes
        ) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Out-of-range counters in transfer.progress")
        }
        return TransferProgress(transferId, completedItems, totalItems, bytesTransferred, totalBytes)
    }

    fun makeTransferProgress(
        messageId: String,
        seq: Long,
        transferId: String,
        completedItems: Int,
        totalItems: Int,
        bytesTransferred: Long,
        totalBytes: Long
    ): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "transfer.progress")
        put("messageId", messageId)
        put("seq", seq)
        put("transferId", transferId)
        put("completedItems", completedItems)
        put("totalItems", totalItems)
        put("bytesTransferred", bytesTransferred)
        put("totalBytes", totalBytes)
    }

    fun parseTransferOffer(obj: JSONObject): TransferOffer {
        val transferId = reqString(obj, "transferId")
        val senderDeviceId = reqString(obj, "senderDeviceId")
        val dir = TransferDirection.fromWire(reqString(obj, "direction"))
            ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid direction")
        if (!isValidIdentifier(transferId) || !isValidIdentifier(senderDeviceId)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transferId or senderDeviceId")
        }
        val createdAtMs = reqExactLong(obj, "createdAtMs")
        if (createdAtMs <= 0L) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "createdAtMs must be positive integer")
        }
        val rawToken = optStringStrict(obj, "transferToken")
        if (rawToken != null && (rawToken.isBlank() || rawToken.length > 256)) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid transferToken format")
        }
        val transferToken = rawToken?.takeIf { it.isNotBlank() }
        val expiresAtMs = if (obj.has("expiresAtMs") && !obj.isNull("expiresAtMs")) {
            reqExactLong(obj, "expiresAtMs").also {
                if (it <= 0L) throw ProtocolException("ERR_MALFORMED_MESSAGE", "expiresAtMs must be positive")
            }
        } else {
            0L
        }
        if (transferToken != null && expiresAtMs <= 0L) {
            throw ProtocolException("ERR_MALFORMED_MESSAGE", "expiresAtMs required when transferToken is present")
        }
        val arr = obj.optJSONArray("items")
            ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Missing items array")
        if (arr.length() < 1 || arr.length() > ProtocolConstants.MAX_ITEMS_PER_TRANSFER) {
            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Item count out of bounds [1..8]")
        }

        val items = mutableListOf<ClipboardItemMeta>()
        val seenItemIds = mutableSetOf<String>()
        val seenOrders = mutableSetOf<Int>()
        var aggregateBytes = 0L

        for (i in 0 until arr.length()) {
            val itObj = arr.optJSONObject(i)
                ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid item entry")
            val itemId = reqString(itObj, "itemId")
            if (!isValidItemId(itemId) || !seenItemIds.add(itemId)) {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid or duplicate itemId")
            }
            val order = reqExactInt(itObj, "order")
            if (order < 0 || order >= arr.length() || !seenOrders.add(order)) {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid or duplicate item order")
            }
            val kind = ItemKind.fromWire(reqString(itObj, "kind"))
                ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid item kind")
            val mimeType = reqString(itObj, "mimeType")
            if (!isSupportedMime(kind, mimeType)) {
                throw ProtocolException("ERR_UNSUPPORTED_MIME", "Unsupported mimeType=$mimeType")
            }
            val sizeBytes = reqExactLong(itObj, "sizeBytes")
            val sha256 = reqString(itObj, "sha256")
            if (sizeBytes < 1L || !isValidSha256Hex(sha256)) {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid sizeBytes or sha256")
            }
            val maxItem = if (kind == ItemKind.TEXT) {
                ProtocolConstants.MAX_TEXT_UTF8_BYTES
            } else {
                ProtocolConstants.MAX_IMAGE_ENCODED_BYTES
            }
            if (sizeBytes > maxItem) {
                throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Item exceeds max bytes limit")
            }
            aggregateBytes += sizeBytes
            if (aggregateBytes > ProtocolConstants.MAX_AGGREGATE_PAYLOAD_BYTES) {
                throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "Aggregate transfer exceeds 100 MiB")
            }

            val textEncoding = optStringStrict(itObj, "textEncoding") ?: "utf-8"
            if (kind == ItemKind.TEXT && textEncoding != "utf-8") {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Unsupported textEncoding=$textEncoding")
            }
            val transport = PayloadTransport.fromWire(reqString(itObj, "payloadTransport"))
                ?: throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid payloadTransport")

            if (transport == PayloadTransport.WSS_INLINE) {
                if (kind != ItemKind.TEXT || arr.length() != 1 ||
                    sizeBytes > ProtocolConstants.INLINE_TEXT_THRESHOLD_BYTES
                ) {
                    throw ProtocolException(
                        "ERR_PAYLOAD_TOO_LARGE",
                        "wss_inline allowed only for single text <= 32 KiB"
                    )
                }
            }
            items.add(
                ClipboardItemMeta(
                    itemId = itemId,
                    order = order,
                    kind = kind,
                    mimeType = mimeType,
                    sizeBytes = sizeBytes,
                    sha256 = sha256,
                    textEncoding = textEncoding,
                    payloadTransport = transport
                )
            )
        }

        for (expectedOrder in 0 until arr.length()) {
            if (expectedOrder !in seenOrders) {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Item order values must be contiguous 0..n-1")
            }
        }
        if (dir == TransferDirection.WINDOWS_TO_ANDROID &&
            items.any { it.payloadTransport == PayloadTransport.HTTPS } &&
            (transferToken == null || expiresAtMs <= 0L)
        ) {
            throw ProtocolException(
                "ERR_MALFORMED_MESSAGE",
                "windows_to_android HTTPS offer requires transferToken and expiresAtMs"
            )
        }

        return TransferOffer(
            protocolVersion = reqExactInt(obj, "protocolVersion"),
            messageId = reqString(obj, "messageId"),
            seq = reqExactLong(obj, "seq"),
            transferId = transferId,
            senderDeviceId = senderDeviceId,
            direction = dir,
            createdAtMs = createdAtMs,
            transferToken = transferToken,
            expiresAtMs = expiresAtMs,
            items = items
        )
    }

    fun makeDeviceHello(
        messageId: String,
        seq: Long,
        deviceId: String,
        deviceName: String,
        clientNonce: String
    ): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "device.hello")
        put("messageId", messageId)
        put("seq", seq)
        put("deviceId", deviceId)
        put("deviceName", deviceName)
        put("minSupportedVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("maxSupportedVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("clientNonce", clientNonce)
    }

    fun makeDeviceAuth(
        messageId: String,
        seq: Long,
        sessionId: String,
        authProofBase64Url: String
    ): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "device.auth")
        put("messageId", messageId)
        put("seq", seq)
        put("sessionId", sessionId)
        put("authProof", authProofBase64Url)
    }

    fun makeTransferOffer(offer: TransferOffer): JSONObject = JSONObject().apply {
        put("protocolVersion", offer.protocolVersion)
        put("type", "transfer.offer")
        put("messageId", offer.messageId)
        put("seq", offer.seq)
        put("transferId", offer.transferId)
        put("senderDeviceId", offer.senderDeviceId)
        put("direction", offer.direction.wireValue)
        put("createdAtMs", offer.createdAtMs)
        if (!offer.transferToken.isNullOrBlank()) {
            put("transferToken", offer.transferToken)
            put("expiresAtMs", offer.expiresAtMs)
        }
        put("items", JSONArray().apply {
            for (item in offer.items) {
                put(JSONObject().apply {
                    put("itemId", item.itemId)
                    put("order", item.order)
                    put("kind", item.kind.wireValue)
                    put("mimeType", item.mimeType)
                    put("sizeBytes", item.sizeBytes)
                    put("sha256", item.sha256)
                    if (item.kind == ItemKind.TEXT) {
                        put("textEncoding", item.textEncoding)
                    }
                    put("payloadTransport", item.payloadTransport.wireValue)
                })
            }
        })
    }

    fun makeTransferAccept(
        messageId: String,
        seq: Long,
        transferId: String,
        transferToken: String,
        expiresAtMs: Long
    ): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "transfer.accept")
        put("messageId", messageId)
        put("seq", seq)
        put("transferId", transferId)
        put("transferToken", transferToken)
        put("expiresAtMs", expiresAtMs)
    }

    fun makeTransferText(
        messageId: String,
        seq: Long,
        transferId: String,
        itemId: String,
        text: String
    ): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "transfer.text")
        put("messageId", messageId)
        put("seq", seq)
        put("transferId", transferId)
        put("itemId", itemId)
        put("text", text)
    }

    fun makeTransferStatus(
        messageId: String,
        seq: Long,
        transferId: String,
        state: TransferState,
        errorCode: String? = null,
        errorMessage: String? = null,
        appliedItemId: String? = null
    ): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "transfer.status")
        put("messageId", messageId)
        put("seq", seq)
        put("transferId", transferId)
        put("state", state.wireValue)
        if (!errorCode.isNullOrBlank()) put("errorCode", errorCode)
        if (!errorMessage.isNullOrBlank()) put("errorMessage", errorMessage)
        if (!appliedItemId.isNullOrBlank()) put("appliedItemId", appliedItemId)
    }

    fun makeTransferCancel(
        messageId: String,
        seq: Long,
        transferId: String,
        reason: String = ""
    ): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "transfer.cancel")
        put("messageId", messageId)
        put("seq", seq)
        put("transferId", transferId)
        if (reason.isNotBlank()) put("reason", reason)
    }

    fun makePing(messageId: String, seq: Long, timestampMs: Long): JSONObject = JSONObject().apply {
        put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
        put("type", "ping")
        put("messageId", messageId)
        put("seq", seq)
        put("timestampMs", timestampMs)
    }
}
