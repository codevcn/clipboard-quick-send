package com.clipquicksend.app.network

import com.clipquicksend.app.protocol.ProtocolCodec
import com.clipquicksend.app.protocol.ProtocolConstants
import com.clipquicksend.app.protocol.ProtocolException
import com.clipquicksend.app.security.ObservedCertPin
import com.clipquicksend.app.security.PinSpec
import com.clipquicksend.app.security.TlsPinning
import okhttp3.Call
import okhttp3.MediaType.Companion.toMediaType
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import okhttp3.ResponseBody
import okio.BufferedSink
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.security.MessageDigest
import java.util.concurrent.atomic.AtomicReference

data class PairingCompleteResult(
    val serverId: String,
    val serverName: String,
    val serverHost: String,
    val deviceSecretBase64Url: String,
    val observedPin: ObservedCertPin
)

class ClipHttpClient {

    private fun readBoundedBodyString(body: ResponseBody?, maxBytes: Long = 65_536L): String {
        if (body == null) return ""
        val declaredLen = body.contentLength()
        if (declaredLen > maxBytes) {
            throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "HTTP JSON response exceeded $maxBytes bytes")
        }
        val baos = ByteArrayOutputStream()
        val buf = ByteArray(4096)
        var total = 0L
        body.byteStream().use { inp ->
            while (true) {
                val read = inp.read(buf)
                if (read <= 0) break
                total += read
                if (total > maxBytes) {
                    throw ProtocolException("ERR_PAYLOAD_TOO_LARGE", "HTTP JSON response exceeded $maxBytes bytes")
                }
                baos.write(buf, 0, read)
            }
        }
        return ProtocolCodec.decodeStrictUtf8NoNul(baos.toByteArray())
    }

    private inline fun <T> executeTracked(
        client: OkHttpClient,
        request: Request,
        noinline registerCall: ((Call) -> Unit)?,
        noinline unregisterCall: ((Call) -> Unit)?,
        block: (Response) -> T
    ): T {
        val call = client.newCall(request)
        registerCall?.invoke(call)
        return try {
            call.execute().use(block)
        } finally {
            unregisterCall?.invoke(call)
        }
    }

    fun completePairing(
        pinSpec: PinSpec,
        endpointIp: String,
        port: Int,
        pairingToken: String,
        clientDeviceId: String,
        clientName: String,
        expectedServerId: String? = null,
        registerCall: ((Call) -> Unit)? = null,
        unregisterCall: ((Call) -> Unit)? = null
    ): PairingCompleteResult {
        val observedRef = AtomicReference<ObservedCertPin?>()
        val client = TlsPinning.createPinnedClient(
            spec = pinSpec.copy(resolvedIps = listOf(endpointIp)),
            observedCertRef = observedRef,
            readTimeoutSeconds = 65L
        )
        val url = "https://${pinSpec.expectedServerHost}:$port/v1/pair/complete"
        val bodyJson = JSONObject().apply {
            put("protocolVersion", ProtocolConstants.PROTOCOL_VERSION)
            put("pairingToken", pairingToken)
            put("clientDeviceId", clientDeviceId)
            put("clientName", clientName)
        }.toString()

        val req = Request.Builder()
            .url(url)
            .post(bodyJson.toRequestBody("application/json; charset=utf-8".toMediaType()))
            .build()

        return executeTracked(client, req, registerCall, unregisterCall) { resp ->
            val raw = readBoundedBodyString(resp.body, ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES)
            val obj = runCatching {
                ProtocolCodec.checkNoDuplicateJsonKeys(raw)
                JSONObject(raw)
            }.getOrNull()
            if (!resp.isSuccessful || obj == null) {
                val code = obj?.optString("errorCode", "ERR_PAIRING_INVALID") ?: "ERR_PAIRING_INVALID"
                val msg = obj?.optString("errorMessage", "HTTP ${resp.code}") ?: "HTTP ${resp.code}"
                throw ProtocolException(code, msg)
            }
            val observed = observedRef.get()
                ?: throw ProtocolException("ERR_UNAUTHORIZED", "Missing observed server TLS pin")
            val rawVer = obj.opt("protocolVersion")
            val protoVersion = when (rawVer) {
                is Int -> rawVer
                is Long -> if (rawVer in Int.MIN_VALUE..Int.MAX_VALUE) rawVer.toInt() else -1
                else -> -1
            }
            val secret = (obj.opt("deviceSecret") as? String).orEmpty()
            val serverId = (obj.opt("serverId") as? String).orEmpty()
            val serverName = (obj.opt("serverName") as? String)?.takeIf { it.isNotBlank() } ?: "Windows PC"
            val serverHost = (obj.opt("serverHost") as? String)?.takeIf { it.isNotBlank() } ?: pinSpec.expectedServerHost
            val decodedSecretOk = runCatching {
                ProtocolCodec.base64UrlDecode(secret).size == 32
            }.getOrDefault(false)

            if (protoVersion != ProtocolConstants.PROTOCOL_VERSION ||
                !decodedSecretOk ||
                !ProtocolCodec.isValidIdentifier(serverId) ||
                (!expectedServerId.isNullOrBlank() && serverId != expectedServerId) ||
                !serverHost.equals(pinSpec.expectedServerHost, ignoreCase = true)
            ) {
                throw ProtocolException(
                    if (!expectedServerId.isNullOrBlank() && serverId != expectedServerId) "ERR_UNAUTHORIZED"
                    else "ERR_MALFORMED_MESSAGE",
                    "Invalid pairing response payload or mismatched serverId/serverHost"
                )
            }
            PairingCompleteResult(serverId, serverName, serverHost, secret, observed)
        }
    }

    fun checkHealth(
        client: OkHttpClient,
        serverHost: String,
        port: Int,
        expectedServerId: String? = null,
        registerCall: ((Call) -> Unit)? = null,
        unregisterCall: ((Call) -> Unit)? = null
    ): JSONObject {
        val req = Request.Builder()
            .url("https://$serverHost:$port/v1/health")
            .get()
            .build()
        return executeTracked(client, req, registerCall, unregisterCall) { resp ->
            if (!resp.isSuccessful) {
                throw ProtocolException("ERR_UNAUTHORIZED", "Health HTTP ${resp.code}")
            }
            val raw = readBoundedBodyString(resp.body, ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES)
            ProtocolCodec.checkNoDuplicateJsonKeys(raw)
            val obj = JSONObject(raw)
            val ver = obj.opt("protocolVersion")
            val sid = obj.opt("serverId") as? String
            if (ver != ProtocolConstants.PROTOCOL_VERSION || !ProtocolCodec.isValidIdentifier(sid)) {
                throw ProtocolException("ERR_MALFORMED_MESSAGE", "Invalid health JSON")
            }
            if (!expectedServerId.isNullOrBlank() && sid != expectedServerId) {
                throw ProtocolException("ERR_UNAUTHORIZED", "Server ID mismatch on health check")
            }
            obj
        }
    }

    fun uploadItemStreaming(
        client: OkHttpClient,
        serverHost: String,
        port: Int,
        transferId: String,
        itemId: String,
        deviceId: String,
        transferToken: String,
        mimeType: String,
        sourceFile: File,
        expectedSizeBytes: Long,
        onProgressBytes: (Long) -> Unit,
        isCancelled: () -> Boolean,
        registerCall: ((Call) -> Unit)? = null,
        unregisterCall: ((Call) -> Unit)? = null,
        onRequestFlushed: (() -> Unit)? = null
    ) {
        if (!sourceFile.isFile || sourceFile.length() != expectedSizeBytes) {
            throw ProtocolException("ERR_SIZE_MISMATCH", "Staged upload file missing or wrong length")
        }
        val mediaType = mimeType.toMediaType()
        val body = object : RequestBody() {
            override fun contentType() = mediaType
            override fun contentLength(): Long = expectedSizeBytes
            override fun isOneShot(): Boolean = false

            override fun writeTo(sink: BufferedSink) {
                val buf = ByteArray(ProtocolConstants.STREAMING_CHUNK_BYTES)
                var sent = 0L
                sourceFile.inputStream().use { input ->
                    while (true) {
                        if (isCancelled()) {
                            throw ProtocolException("ERR_CANCELLED", "Transfer cancelled during upload")
                        }
                        val read = input.read(buf)
                        if (read <= 0) break
                        sink.write(buf, 0, read)
                        sent += read
                        onProgressBytes(sent)
                    }
                    sink.flush()
                    if (!isCancelled() && sent >= expectedSizeBytes) {
                        onRequestFlushed?.invoke()
                    }
                }
            }
        }

        val req = Request.Builder()
            .url("https://$serverHost:$port/v1/transfers/$transferId/items/$itemId")
            .put(body)
            .header("Authorization", "Bearer $transferToken")
            .header("X-ClipQS-Device-Id", deviceId)
            .build()

        executeTracked(client, req, registerCall, unregisterCall) { resp ->
            val raw = readBoundedBodyString(resp.body, ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES)
            if (!resp.isSuccessful) {
                val obj = runCatching { JSONObject(raw) }.getOrNull()
                val code = obj?.optString("errorCode", "ERR_INTERNAL") ?: "ERR_INTERNAL"
                val msg = obj?.optString("errorMessage", "Upload failed (${resp.code})") ?: "Upload failed"
                throw ProtocolException(code, msg)
            }
        }
    }

    fun downloadItemStreaming(
        client: OkHttpClient,
        serverHost: String,
        port: Int,
        transferId: String,
        itemId: String,
        deviceId: String,
        transferToken: String,
        destFile: File,
        expectedSizeBytes: Long,
        expectedSha256: String,
        onProgressBytes: (Long) -> Unit,
        isCancelled: () -> Boolean,
        registerCall: ((Call) -> Unit)? = null,
        unregisterCall: ((Call) -> Unit)? = null
    ) {
        val req = Request.Builder()
            .url("https://$serverHost:$port/v1/transfers/$transferId/items/$itemId")
            .get()
            .header("Authorization", "Bearer $transferToken")
            .header("X-ClipQS-Device-Id", deviceId)
            .build()

        executeTracked(client, req, registerCall, unregisterCall) { resp ->
            if (!resp.isSuccessful) {
                val raw = readBoundedBodyString(resp.body, ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES)
                val obj = runCatching { JSONObject(raw) }.getOrNull()
                val code = obj?.optString("errorCode", "ERR_INTERNAL") ?: "ERR_INTERNAL"
                val msg = obj?.optString("errorMessage", "Download HTTP ${resp.code}") ?: "Download failed"
                throw ProtocolException(code, msg)
            }
            val respBody = resp.body ?: throw ProtocolException("ERR_INTERNAL", "Empty download body")
            val cl = respBody.contentLength()
            if (cl >= 0 && cl != expectedSizeBytes) {
                throw ProtocolException("ERR_SIZE_MISMATCH", "Content-Length ($cl) != expected ($expectedSizeBytes)")
            }

            val md = MessageDigest.getInstance("SHA-256")
            var received = 0L
            val buf = ByteArray(ProtocolConstants.STREAMING_CHUNK_BYTES)
            val tmpFile = File(destFile.parentFile, "${destFile.name}.part")
            try {
                respBody.byteStream().use { input ->
                    tmpFile.outputStream().use { out ->
                        while (true) {
                            if (isCancelled()) {
                                throw ProtocolException("ERR_CANCELLED", "Download cancelled")
                            }
                            val read = input.read(buf)
                            if (read <= 0) break
                            received += read
                            if (received > expectedSizeBytes) {
                                throw ProtocolException("ERR_SIZE_MISMATCH", "Download exceeded expected sizeBytes")
                            }
                            md.update(buf, 0, read)
                            out.write(buf, 0, read)
                            onProgressBytes(received)
                        }
                    }
                }
                if (received != expectedSizeBytes) {
                    throw ProtocolException("ERR_SIZE_MISMATCH", "Truncated download stream")
                }
                val actualSha = md.digest().joinToString("") { "%02x".format(it) }
                if (!actualSha.equals(expectedSha256, ignoreCase = true)) {
                    throw ProtocolException("ERR_HASH_MISMATCH", "SHA-256 mismatch on downloaded item")
                }
                if (!tmpFile.renameTo(destFile)) {
                    tmpFile.copyTo(destFile, overwrite = true)
                    tmpFile.delete()
                }
            } catch (t: Throwable) {
                tmpFile.delete()
                destFile.delete()
                throw t
            }
        }
    }

    fun deleteTransferBestEffort(
        client: OkHttpClient,
        serverHost: String,
        port: Int,
        transferId: String,
        deviceId: String,
        transferToken: String
    ) {
        val req = Request.Builder()
            .url("https://$serverHost:$port/v1/transfers/$transferId")
            .delete()
            .header("Authorization", "Bearer $transferToken")
            .header("X-ClipQS-Device-Id", deviceId)
            .build()
        runCatching { client.newCall(req).execute().close() }
    }
}
