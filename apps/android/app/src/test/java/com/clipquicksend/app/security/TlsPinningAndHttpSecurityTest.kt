package com.clipquicksend.app.security

import okhttp3.Request
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import okhttp3.tls.HandshakeCertificates
import okhttp3.tls.HeldCertificate
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.net.UnknownServiceException
import javax.net.ssl.SSLHandshakeException
import javax.net.ssl.SSLPeerUnverifiedException

class TlsPinningAndHttpSecurityTest {

    @Test
    fun validPinnedCertAndSanSucceeds() {
        val heldCert = HeldCertificate.Builder()
            .commonName("DESKTOP-TEST")
            .addSubjectAlternativeName("clipqs-12345678.local")
            .build()
        val serverCerts = HandshakeCertificates.Builder()
            .heldCertificate(heldCert)
            .build()
        val certSha256 = TlsPinning.certSha256Hex(heldCert.certificate)
        val spkiSha256 = TlsPinning.spkiSha256Base64(heldCert.certificate)

        val server = MockWebServer()
        server.useHttps(serverCerts.sslSocketFactory(), false)
        server.enqueue(MockResponse().setBody("{\"ok\":true}"))
        server.start()
        try {
            val client = TlsPinning.createPinnedClient(
                PinSpec(
                    expectedServerHost = "clipqs-12345678.local",
                    resolvedIps = listOf("127.0.0.1"),
                    expectedCertSha256Hex = certSha256,
                    expectedSpkiSha256Base64 = spkiSha256
                )
            )
            val req = Request.Builder()
                .url("https://clipqs-12345678.local:${server.port}/v1/health")
                .build()
            client.newCall(req).execute().use { resp ->
                assertEquals(200, resp.code)
                assertEquals("{\"ok\":true}", resp.body?.string())
            }
        } finally {
            server.shutdown()
        }
    }

    @Test
    fun mismatchedCertPinIsRejected() {
        val heldCert = HeldCertificate.Builder()
            .addSubjectAlternativeName("clipqs-12345678.local")
            .build()
        val serverCerts = HandshakeCertificates.Builder()
            .heldCertificate(heldCert)
            .build()
        val server = MockWebServer()
        server.useHttps(serverCerts.sslSocketFactory(), false)
        server.enqueue(MockResponse().setBody("{}"))
        server.start()
        try {
            val client = TlsPinning.createPinnedClient(
                PinSpec(
                    expectedServerHost = "clipqs-12345678.local",
                    resolvedIps = listOf("127.0.0.1"),
                    expectedCertSha256Hex = "0".repeat(64)
                )
            )
            val req = Request.Builder()
                .url("https://clipqs-12345678.local:${server.port}/v1/health")
                .build()
            try {
                client.newCall(req).execute()
                fail("Expected pinned cert mismatch to fail TLS handshake")
            } catch (_: SSLHandshakeException) {
                assertTrue(true)
            }
        } finally {
            server.shutdown()
        }
    }

    @Test
    fun wrongSanHostnameRejectedEvenWhenCertPinMatches() {
        val heldCert = HeldCertificate.Builder()
            .addSubjectAlternativeName("clipqs-wronghost.local")
            .build()
        val serverCerts = HandshakeCertificates.Builder()
            .heldCertificate(heldCert)
            .build()
        val certSha256 = TlsPinning.certSha256Hex(heldCert.certificate)

        val server = MockWebServer()
        server.useHttps(serverCerts.sslSocketFactory(), false)
        server.enqueue(MockResponse().setBody("{}"))
        server.start()
        try {
            val client = TlsPinning.createPinnedClient(
                PinSpec(
                    expectedServerHost = "clipqs-12345678.local",
                    resolvedIps = listOf("127.0.0.1"),
                    expectedCertSha256Hex = certSha256
                )
            )
            val req = Request.Builder()
                .url("https://clipqs-12345678.local:${server.port}/v1/health")
                .build()
            try {
                client.newCall(req).execute()
                fail("Expected HostnameVerifier to reject mismatched SAN")
            } catch (_: SSLPeerUnverifiedException) {
                assertTrue(true)
            }
        } finally {
            server.shutdown()
        }
    }

    @Test
    fun cleartextHttpRejectedByTlsConnectionSpec() {
        val server = MockWebServer()
        server.enqueue(MockResponse().setBody("{\"ok\":true}"))
        server.start()
        try {
            val client = TlsPinning.createPinnedClient(
                PinSpec(
                    expectedServerHost = "clipqs-12345678.local",
                    resolvedIps = listOf("127.0.0.1"),
                    expectedCertSha256Hex = "a".repeat(64)
                )
            )
            val req = Request.Builder()
                .url("http://clipqs-12345678.local:${server.port}/v1/health")
                .build()
            try {
                client.newCall(req).execute()
                fail("Expected UnknownServiceException blocking cleartext http")
            } catch (e: UnknownServiceException) {
                assertTrue(e.message?.contains("CLEARTEXT", ignoreCase = true) == true)
            }
        } finally {
            server.shutdown()
        }
    }

    @Test
    fun pairingCompleteRejectsWrongServerHostOrProtocolVersion() {
        val heldCert = HeldCertificate.Builder()
            .addSubjectAlternativeName("clipqs-12345678.local")
            .build()
        val serverCerts = HandshakeCertificates.Builder()
            .heldCertificate(heldCert)
            .build()
        val certSha256 = TlsPinning.certSha256Hex(heldCert.certificate)

        val server = MockWebServer()
        server.useHttps(serverCerts.sslSocketFactory(), false)
        // Return mismatched serverHost even though TLS cert matched!
        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setBody("""{"protocolVersion":1,"serverId":"srv-1","serverName":"PC","serverHost":"clipqs-other.local","deviceSecret":"AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"}""")
        )
        // Also verify mismatched expectedServerId (from QR) is rejected!
        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setBody("""{"protocolVersion":1,"serverId":"srv-WRONG","serverName":"PC","serverHost":"clipqs-12345678.local","deviceSecret":"AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"}""")
        )
        // Also verify oversized JSON response body > 64 KiB on /v1/health is bounded-rejected!
        server.enqueue(
            MockResponse()
                .setResponseCode(200)
                .setBody("""{"protocolVersion":1,"serverId":"srv-1","pad":"${"A".repeat(70_000)}"}""")
        )
        server.start()
        try {
            val http = com.clipquicksend.app.network.ClipHttpClient()
            val pin = PinSpec(
                expectedServerHost = "clipqs-12345678.local",
                resolvedIps = listOf("127.0.0.1"),
                expectedCertSha256Hex = certSha256
            )
            try {
                http.completePairing(
                    pinSpec = pin, endpointIp = "127.0.0.1", port = server.port,
                    pairingToken = "tok-1234", clientDeviceId = "dev-1234", clientName = "SM-A505F"
                )
                fail("Expected serverHost mismatch in pairing response to throw ProtocolException")
            } catch (e: com.clipquicksend.app.protocol.ProtocolException) {
                assertEquals("ERR_MALFORMED_MESSAGE", e.errorCode)
            }

            try {
                http.completePairing(
                    pinSpec = pin, endpointIp = "127.0.0.1", port = server.port,
                    pairingToken = "tok-1234", clientDeviceId = "dev-1234", clientName = "SM-A505F",
                    expectedServerId = "srv-EXPECTED"
                )
                fail("Expected serverId mismatch vs QR to throw ERR_UNAUTHORIZED")
            } catch (e: com.clipquicksend.app.protocol.ProtocolException) {
                assertEquals("ERR_UNAUTHORIZED", e.errorCode)
            }

            val pinnedClient = TlsPinning.createPinnedClient(pin)
            try {
                http.checkHealth(pinnedClient, "clipqs-12345678.local", server.port)
                fail("Expected >64 KiB health response to be rejected")
            } catch (e: com.clipquicksend.app.protocol.ProtocolException) {
                assertEquals("ERR_PAYLOAD_TOO_LARGE", e.errorCode)
            }
        } finally {
            server.shutdown()
        }
    }
}
