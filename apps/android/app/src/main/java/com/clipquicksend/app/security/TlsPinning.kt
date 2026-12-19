package com.clipquicksend.app.security

import okhttp3.ConnectionPool
import okhttp3.ConnectionSpec
import okhttp3.Dns
import okhttp3.OkHttpClient
import okhttp3.TlsVersion
import java.net.InetAddress
import java.security.MessageDigest
import java.security.cert.CertificateException
import java.security.cert.X509Certificate
import java.util.Base64
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import javax.net.ssl.HostnameVerifier
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLSession
import javax.net.ssl.X509TrustManager

data class ObservedCertPin(
    val certSha256Hex: String,
    val spkiSha256Base64: String
)

data class PinSpec(
    val expectedServerHost: String,
    val resolvedIps: List<String>,
    val expectedCertSha256Hex: String? = null,
    val expectedSpkiSha256Base64: String? = null
)

object TlsPinning {

    fun certSha256Hex(cert: X509Certificate): String {
        val digest = MessageDigest.getInstance("SHA-256").digest(cert.encoded)
        return digest.joinToString("") { "%02x".format(it) }
    }

    fun spkiSha256Base64(cert: X509Certificate): String {
        val spki = cert.publicKey.encoded
        val digest = MessageDigest.getInstance("SHA-256").digest(spki)
        return Base64.getEncoder().encodeToString(digest)
    }

    fun extractDnsSans(cert: X509Certificate): List<String> {
        val sans = cert.subjectAlternativeNames ?: return emptyList()
        val out = mutableListOf<String>()
        for (entry in sans) {
            if (entry.size >= 2 && (entry[0] as? Int) == 2) {
                val dns = entry[1] as? String
                if (!dns.isNullOrBlank()) out.add(dns.lowercase())
            }
        }
        return out
    }

    fun createPinnedClient(
        spec: PinSpec,
        observedCertRef: AtomicReference<ObservedCertPin?>? = null,
        readTimeoutSeconds: Long = 30L,
        writeTimeoutSeconds: Long = 30L
    ): OkHttpClient {
        require(spec.expectedServerHost.isNotBlank()) { "expectedServerHost required" }
        val fullCertPin = spec.expectedCertSha256Hex?.lowercase()?.takeIf { it.isNotBlank() }
        val spkiPin = spec.expectedSpkiSha256Base64?.takeIf { it.isNotBlank() }
        if (fullCertPin != null) {
            require(fullCertPin.matches(Regex("^[0-9a-f]{64}$"))) {
                "expectedCertSha256Hex must be full 64-character lowercase SHA-256 hex"
            }
        }
        require(fullCertPin != null || spkiPin != null) {
            "Full 64-hex certSha256 or spkiSha256 pin is required (prefix pins are disallowed)"
        }

        val trustManager = object : X509TrustManager {
            override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                throw CertificateException("Client certificates not verified here")
            }

            override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                if (chain.isNullOrEmpty()) {
                    throw CertificateException("Empty server certificate chain")
                }
                val leaf = chain[0]
                leaf.checkValidity()

                val actualCertHex = certSha256Hex(leaf).lowercase()
                val actualSpkiB64 = spkiSha256Base64(leaf)

                val fullExpected = spec.expectedCertSha256Hex?.lowercase()?.takeIf { it.isNotBlank() }
                if (fullExpected != null && !MessageDigest.isEqual(
                        actualCertHex.toByteArray(Charsets.US_ASCII),
                        fullExpected.toByteArray(Charsets.US_ASCII)
                    )
                ) {
                    throw CertificateException("Pinned certSha256 mismatch")
                }

                val spkiExpected = spec.expectedSpkiSha256Base64?.takeIf { it.isNotBlank() }
                if (spkiExpected != null && !MessageDigest.isEqual(
                        actualSpkiB64.toByteArray(Charsets.US_ASCII),
                        spkiExpected.toByteArray(Charsets.US_ASCII)
                    )
                ) {
                    throw CertificateException("Pinned spkiSha256 mismatch")
                }

                observedCertRef?.set(ObservedCertPin(actualCertHex, actualSpkiB64))
            }

            override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
        }

        val sslContext = SSLContext.getInstance("TLS")
        sslContext.init(null, arrayOf(trustManager), null)

        val hostnameVerifier = HostnameVerifier { hostname, session: SSLSession ->
            if (!hostname.equals(spec.expectedServerHost, ignoreCase = true)) {
                return@HostnameVerifier false
            }
            val peer = runCatching { session.peerCertificates.firstOrNull() as? X509Certificate }
                .getOrNull() ?: return@HostnameVerifier false
            val dnsSans = extractDnsSans(peer)
            dnsSans.any { it.equals(spec.expectedServerHost, ignoreCase = true) }
        }

        val pinnedDns = object : Dns {
            override fun lookup(hostname: String): List<InetAddress> {
                if (hostname.equals(spec.expectedServerHost, ignoreCase = true) && spec.resolvedIps.isNotEmpty()) {
                    val addrs = spec.resolvedIps.mapNotNull { ip ->
                        runCatching { InetAddress.getByName(ip) }.getOrNull()
                    }
                    if (addrs.isNotEmpty()) return addrs
                }
                return Dns.SYSTEM.lookup(hostname)
            }
        }

        val modernTlsSpec = ConnectionSpec.Builder(ConnectionSpec.MODERN_TLS)
            .tlsVersions(TlsVersion.TLS_1_3, TlsVersion.TLS_1_2)
            .build()

        return OkHttpClient.Builder()
            .sslSocketFactory(sslContext.socketFactory, trustManager)
            .hostnameVerifier(hostnameVerifier)
            .dns(pinnedDns)
            .connectionSpecs(listOf(modernTlsSpec))
            // Keep idle pooled connections strictly below Windows server's 15s read_next_header timeout
            .connectionPool(ConnectionPool(5, 10, TimeUnit.SECONDS))
            .connectTimeout(8, TimeUnit.SECONDS)
            .readTimeout(readTimeoutSeconds, TimeUnit.SECONDS)
            .writeTimeout(writeTimeoutSeconds, TimeUnit.SECONDS)
            .pingInterval(20, TimeUnit.SECONDS)
            .build()
    }

    /** Creates and verifies a TLS 1.2/1.3 pinned SSLSocket over an abortable raw TCP Socket. */
    fun createPinnedVerifiedSocket(
        spec: PinSpec,
        endpointIp: String,
        port: Int,
        connectTimeoutMs: Int = 8_000,
        soTimeoutMs: Int = 35_000,
        onAbortHandleCreated: ((java.io.Closeable) -> Unit)? = null
    ): javax.net.ssl.SSLSocket {
        require(spec.expectedServerHost.isNotBlank()) { "expectedServerHost required" }
        val fullCertPin = spec.expectedCertSha256Hex?.lowercase()?.takeIf { it.isNotBlank() }
        val spkiPin = spec.expectedSpkiSha256Base64?.takeIf { it.isNotBlank() }
        if (fullCertPin != null) {
            require(fullCertPin.matches(Regex("^[0-9a-f]{64}$"))) {
                "expectedCertSha256Hex must be full 64-character lowercase SHA-256 hex"
            }
        }
        require(fullCertPin != null || spkiPin != null) {
            "Full 64-hex certSha256 or spkiSha256 pin is required"
        }

        val trustManager = object : X509TrustManager {
            override fun checkClientTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                throw CertificateException("Client certificates not verified here")
            }

            override fun checkServerTrusted(chain: Array<out X509Certificate>?, authType: String?) {
                if (chain.isNullOrEmpty()) throw CertificateException("Empty server certificate chain")
                val leaf = chain[0]
                leaf.checkValidity()
                val actualCertHex = certSha256Hex(leaf).lowercase()
                val actualSpkiB64 = spkiSha256Base64(leaf)
                if (fullCertPin != null && !MessageDigest.isEqual(
                        actualCertHex.toByteArray(Charsets.US_ASCII),
                        fullCertPin.toByteArray(Charsets.US_ASCII)
                    )
                ) {
                    throw CertificateException("Pinned certSha256 mismatch")
                }
                if (spkiPin != null && !MessageDigest.isEqual(
                        actualSpkiB64.toByteArray(Charsets.US_ASCII),
                        spkiPin.toByteArray(Charsets.US_ASCII)
                    )
                ) {
                    throw CertificateException("Pinned spkiSha256 mismatch")
                }
            }

            override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
        }

        val sslContext = SSLContext.getInstance("TLS")
        sslContext.init(null, arrayOf(trustManager), null)
        val rawTcp = java.net.Socket()
        onAbortHandleCreated?.invoke(rawTcp)
        var sslSocket: javax.net.ssl.SSLSocket? = null
        try {
            rawTcp.connect(java.net.InetSocketAddress(InetAddress.getByName(endpointIp), port), connectTimeoutMs)
            rawTcp.soTimeout = soTimeoutMs
            val socket = sslContext.socketFactory.createSocket(
                rawTcp,
                spec.expectedServerHost,
                port,
                true
            ) as javax.net.ssl.SSLSocket
            sslSocket = socket
            socket.soTimeout = soTimeoutMs
            val supported = socket.supportedProtocols?.toSet() ?: emptySet()
            val allowedProtos = listOf("TLSv1.3", "TLSv1.2").filter { it in supported }
            if (allowedProtos.isNotEmpty()) {
                socket.enabledProtocols = allowedProtos.toTypedArray()
            }
            val sslParams = socket.sslParameters
            sslParams.serverNames = listOf(javax.net.ssl.SNIHostName(spec.expectedServerHost))
            socket.sslParameters = sslParams
            socket.startHandshake()

            val peer = socket.session.peerCertificates.firstOrNull() as? X509Certificate
                ?: throw javax.net.ssl.SSLPeerUnverifiedException("Missing peer X509 certificate")
            val dnsSans = extractDnsSans(peer)
            if (dnsSans.none { it.equals(spec.expectedServerHost, ignoreCase = true) }) {
                throw javax.net.ssl.SSLPeerUnverifiedException(
                    "SAN DNS mismatch for ${spec.expectedServerHost}: got $dnsSans"
                )
            }
            return socket
        } catch (t: Throwable) {
            runCatching { rawTcp.close() }
            runCatching { sslSocket?.close() }
            throw t
        }
    }
}
