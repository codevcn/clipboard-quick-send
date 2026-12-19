package com.clipquicksend.app.protocol

import com.clipquicksend.app.security.PinSpec
import com.clipquicksend.app.security.TlsPinning
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.io.File

class ProtocolCodecTest {

    private fun loadVectorsJson(): JSONObject {
        var dir = File(System.getProperty("user.dir") ?: ".")
        repeat(6) {
            val candidate = File(dir, "protocol/test-vectors/vectors.json")
            if (candidate.isFile) {
                return JSONObject(candidate.readText(Charsets.UTF_8))
            }
            dir = dir.parentFile ?: return@repeat
        }
        error("Unable to locate protocol/test-vectors/vectors.json from ${System.getProperty("user.dir")}")
    }

    @Test
    fun authHmacMatchesSharedVector() {
        val root = loadVectorsJson()
        val vec = root.getJSONObject("auth_hmac_vector")
        val transcript = ProtocolCodec.buildAuthTranscript(
            sessionId = vec.getString("sessionId"),
            serverNonce = vec.getString("serverNonce"),
            clientNonce = vec.getString("clientNonce"),
            deviceId = vec.getString("deviceId"),
            serverId = vec.getString("serverId")
        )
        assertEquals(vec.getString("expectedTranscript"), transcript)

        val secretBytes = ProtocolCodec.base64UrlDecode(vec.getString("deviceSecretBase64Url"))
        val proof = ProtocolCodec.computeAuthProofBase64Url(secretBytes, transcript)
        assertEquals(vec.getString("expectedAuthProofBase64Url"), proof)
    }

    @Test
    fun validAndInvalidVectorMessagesMatchContract() {
        val root = loadVectorsJson()
        val validArr = root.getJSONArray("valid_messages")
        for (i in 0 until validArr.length()) {
            val item = validArr.getJSONObject(i)
            val json = item.getJSONObject("json")
            val (parsed, type, _) = ProtocolCodec.parseEnvelope(json.toString())
            when (type) {
                "transfer.offer" -> {
                    val offer = ProtocolCodec.parseTransferOffer(parsed)
                    assertTrue(offer.items.isNotEmpty())
                }
                "transfer.progress" -> {
                    val prog = ProtocolCodec.parseTransferProgress(parsed)
                    assertTrue(prog.totalItems in 1..ProtocolConstants.MAX_ITEMS_PER_TRANSFER)
                }
                "error" -> {
                    val err = ProtocolCodec.parseErrorMessage(parsed)
                    assertTrue(err.errorCode.isNotBlank())
                }
            }
        }

        val invalidArr = root.getJSONArray("invalid_messages")
        for (i in 0 until invalidArr.length()) {
            val item = invalidArr.getJSONObject(i)
            val expectedErr = item.getString("expectedError")
            if (item.has("itemsCount")) {
                val synthetic = ProtocolCodec.makeTransferOffer(
                    TransferOffer(
                        messageId = "msg-9",
                        seq = 9,
                        transferId = "tr-9",
                        senderDeviceId = "dev-1",
                        direction = TransferDirection.ANDROID_TO_WINDOWS,
                        createdAtMs = 1766078400000L,
                        items = (0 until item.getInt("itemsCount")).map { idx ->
                            ClipboardItemMeta(
                                itemId = "i-$idx",
                                order = idx,
                                kind = ItemKind.TEXT,
                                mimeType = "text/plain",
                                sizeBytes = 5,
                                sha256 = "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824",
                                payloadTransport = PayloadTransport.HTTPS
                            )
                        }
                    )
                )
                try {
                    ProtocolCodec.parseTransferOffer(synthetic)
                    fail("Expected $expectedErr for >8 items")
                } catch (e: ProtocolException) {
                    assertEquals(expectedErr, e.errorCode)
                }
                continue
            }

            val jsonStr = if (item.has("rawJson")) {
                item.getString("rawJson")
            } else {
                item.getJSONObject("json").toString()
            }
            try {
                val (parsed, type, _) = ProtocolCodec.parseEnvelope(jsonStr)
                when (type) {
                    "transfer.offer" -> ProtocolCodec.parseTransferOffer(parsed)
                    "transfer.progress" -> ProtocolCodec.parseTransferProgress(parsed)
                    "device.hello" -> ProtocolCodec.parseDeviceHello(parsed)
                }
                fail("Expected $expectedErr for ${item.getString("name")}")
            } catch (e: ProtocolException) {
                assertEquals("Vector ${item.getString("name")}", expectedErr, e.errorCode)
            }
        }
    }

    @Test
    fun qrPairingPayloadRejectsMissingSecurityFields() {
        val goodQr = """
            {
              "v": 1,
              "service": "clipqs",
              "serverId": "99999999-8888-4777-8666-555555555555",
              "serverName": "DESKTOP-WORK",
              "serverHost": "clipqs-99999999.local",
              "endpoints": ["192.168.1.25"],
              "port": 48721,
              "certSha256": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
              "spkiSha256": "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=",
              "pairingToken": "token-value-1234567890",
              "expiresAtMs": 1766078400000
            }
        """.trimIndent()
        val parsed = ProtocolCodec.parseQrPairingPayload(goodQr)
        assertEquals("clipqs-99999999.local", parsed.serverHost)
        assertEquals(48721, parsed.port)

        try {
            ProtocolCodec.parseQrPairingPayload(goodQr.replace("clipqs-99999999.local", ""))
            fail("Expected empty serverHost to fail")
        } catch (e: ProtocolException) {
            assertEquals("ERR_MALFORMED_MESSAGE", e.errorCode)
        }
    }

    @Test
    fun tlsPinningRequiresFull64HexAndRejectsShortOrMalformedPin() {
        for (bad in listOf("", "1234", "a".repeat(16), "g".repeat(64))) {
            try {
                TlsPinning.createPinnedClient(
                    PinSpec(
                        expectedServerHost = "clipqs-a1b2c3d4.local",
                        resolvedIps = listOf("192.168.1.25"),
                        expectedCertSha256Hex = bad
                    )
                )
                fail("Short or malformed manual pin '$bad' must be rejected")
            } catch (_: IllegalArgumentException) {
                assertTrue(true)
            }
        }
    }

    @Test
    fun serializedTransferTextByteSizeDetectsEscapedOverflow() {
        val thirtyKiBQuotes = "\"".repeat(30_000)
        val rawUtf8 = thirtyKiBQuotes.toByteArray(Charsets.UTF_8).size
        val jsonBytes = ProtocolCodec.serializedTransferTextByteSize(
            "msg-1", 10L, "tr-1", "item-0", thirtyKiBQuotes
        )
        assertTrue(rawUtf8 <= ProtocolConstants.INLINE_TEXT_THRESHOLD_BYTES)
        assertTrue(jsonBytes.toLong() <= ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES)

        val overflowQuotes = "\"".repeat(33_000)
        val overflowJsonBytes = ProtocolCodec.serializedTransferTextByteSize(
            "msg-1", 10L, "tr-1", "item-0", overflowQuotes
        )
        assertTrue(overflowJsonBytes.toLong() > ProtocolConstants.MAX_CONTROL_MESSAGE_BYTES)
    }
}
