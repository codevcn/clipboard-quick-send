package com.clipquicksend.app.protocol

object ProtocolConstants {
    const val PROTOCOL_VERSION = 1
    const val DEFAULT_PORT = 48721
    const val SERVICE_TYPE = "_clipqs._tcp."

    const val MAX_CONTROL_MESSAGE_BYTES = 65_536L
    const val INLINE_TEXT_THRESHOLD_BYTES = 32_768L
    const val MAX_TEXT_UTF8_BYTES = 8L * 1024L * 1024L
    const val MAX_IMAGE_ENCODED_BYTES = 50L * 1024L * 1024L
    const val MAX_IMAGE_WIDTH = 16_384
    const val MAX_IMAGE_HEIGHT = 16_384
    const val MAX_IMAGE_PIXELS = 64_000_000L
    const val MAX_ITEMS_PER_TRANSFER = 8
    const val MAX_AGGREGATE_PAYLOAD_BYTES = 100L * 1024L * 1024L
    const val MAX_CONCURRENT_TRANSFERS = 1
    const val STREAMING_CHUNK_BYTES = 131_072 // 128 KiB
    const val TRANSFER_EXPIRY_SECONDS = 120L

    val SUPPORTED_IMAGE_MIMES = setOf("image/png", "image/jpeg", "image/webp")
}

enum class ItemKind(val wireValue: String) {
    TEXT("text"),
    IMAGE("image");

    companion object {
        fun fromWire(v: String): ItemKind? = entries.firstOrNull { it.wireValue == v }
    }
}

enum class PayloadTransport(val wireValue: String) {
    WSS_INLINE("wss_inline"),
    HTTPS("https");

    companion object {
        fun fromWire(v: String): PayloadTransport? = entries.firstOrNull { it.wireValue == v }
    }
}

enum class TransferDirection(val wireValue: String) {
    ANDROID_TO_WINDOWS("android_to_windows"),
    WINDOWS_TO_ANDROID("windows_to_android");

    companion object {
        fun fromWire(v: String): TransferDirection? = entries.firstOrNull { it.wireValue == v }
    }
}

enum class TransferState(val wireValue: String) {
    IDLE("IDLE"),
    OFFERED("OFFERED"),
    ACCEPTED("ACCEPTED"),
    TRANSFERRING("TRANSFERRING"),
    VERIFYING("VERIFYING"),
    RECEIVED("RECEIVED"),
    AWAITING_SELECTION("AWAITING_SELECTION"),
    APPLYING("APPLYING"),
    COMPLETED("COMPLETED"),
    REJECTED("REJECTED"),
    CANCELLED("CANCELLED"),
    EXPIRED("EXPIRED"),
    FAILED("FAILED"),
    INTEGRITY_FAILED("INTEGRITY_FAILED");

    val isTerminal: Boolean
        get() = this == COMPLETED || this == REJECTED || this == CANCELLED ||
            this == EXPIRED || this == FAILED || this == INTEGRITY_FAILED

    companion object {
        fun fromWire(v: String): TransferState? = entries.firstOrNull { it.wireValue == v }
    }
}

data class ClipboardItemMeta(
    val itemId: String,
    val order: Int,
    val kind: ItemKind,
    val mimeType: String,
    val sizeBytes: Long,
    val sha256: String,
    val textEncoding: String = "utf-8",
    val payloadTransport: PayloadTransport
)

data class TransferOffer(
    val protocolVersion: Int = ProtocolConstants.PROTOCOL_VERSION,
    val messageId: String,
    val seq: Long,
    val transferId: String,
    val senderDeviceId: String,
    val direction: TransferDirection,
    val createdAtMs: Long,
    val transferToken: String? = null,
    val expiresAtMs: Long = 0L,
    val items: List<ClipboardItemMeta>
)

data class DeviceChallenge(
    val sessionId: String,
    val serverId: String,
    val serverNonce: String,
    val negotiatedVersion: Int
)

data class DeviceReady(
    val sessionId: String,
    val serverId: String,
    val serverName: String
)

data class TransferAccept(
    val transferId: String,
    val transferToken: String,
    val expiresAtMs: Long
)

data class TransferTextPayload(
    val transferId: String,
    val itemId: String,
    val text: String
)

data class TransferProgress(
    val transferId: String,
    val completedItems: Int,
    val totalItems: Int,
    val bytesTransferred: Long,
    val totalBytes: Long
)

data class TransferStatusMessage(
    val transferId: String,
    val state: TransferState,
    val errorCode: String? = null,
    val errorMessage: String? = null,
    val appliedItemId: String? = null
)

data class ProtocolErrorMessage(
    val errorCode: String,
    val errorMessage: String,
    val transferId: String? = null
)

data class QrPairingPayload(
    val v: Int,
    val service: String,
    val serverId: String,
    val serverName: String,
    val serverHost: String,
    val endpoints: List<String>,
    val port: Int,
    val certSha256: String,
    val spkiSha256: String,
    val pairingToken: String,
    val expiresAtMs: Long
)

data class PairedServerProfile(
    val serverId: String,
    val serverName: String,
    val serverHost: String,
    val endpoints: List<String>,
    val port: Int,
    val certSha256: String,
    val spkiSha256: String,
    val clientDeviceId: String,
    val clientDeviceName: String,
    val deviceSecretBase64Url: String,
    val pairedAtMs: Long
)

data class DiscoveredServer(
    val instanceName: String,
    val serverId: String,
    val serverHost: String,
    val hostIp: String,
    val port: Int,
    val certSha256Prefix: String
)

class ProtocolException(
    val errorCode: String,
    override val message: String
) : Exception(message)
