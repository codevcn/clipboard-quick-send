package com.clipquicksend.app.discovery

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.net.wifi.WifiManager
import com.clipquicksend.app.protocol.DiscoveredServer
import com.clipquicksend.app.protocol.ProtocolConstants
import java.net.Inet4Address
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong

class MdnsDiscoveryManager(
    context: Context,
    private val onServersUpdated: (List<DiscoveredServer>) -> Unit
) {
    private val appContext = context.applicationContext
    private val nsdManager = appContext.getSystemService(Context.NSD_SERVICE) as NsdManager
    private val wifiManager = appContext.applicationContext.getSystemService(Context.WIFI_SERVICE) as? WifiManager

    private var multicastLock: WifiManager.MulticastLock? = null
    private var discoveryListener: NsdManager.DiscoveryListener? = null
    private val discovering = AtomicBoolean(false)
    private val resolving = AtomicBoolean(false)
    private val discoveryGeneration = AtomicLong(0L)
    private val resolveQueue = LinkedBlockingQueue<NsdServiceInfo>()
    private val discoveredMap = ConcurrentHashMap<String, DiscoveredServer>()

    fun startForegroundDiscovery() {
        val gen = discoveryGeneration.incrementAndGet()
        if (discovering.getAndSet(true)) return

        runCatching {
            val lock = wifiManager?.createMulticastLock("clipqs_mdns")?.apply {
                setReferenceCounted(false)
                acquire()
            }
            multicastLock = lock
        }

        val listener = object : NsdManager.DiscoveryListener {
            override fun onDiscoveryStarted(regType: String?) {}
            override fun onDiscoveryStopped(serviceType: String?) {}
            override fun onStartDiscoveryFailed(serviceType: String?, errorCode: Int) {
                if (discoveryGeneration.get() == gen) discovering.set(false)
            }
            override fun onStopDiscoveryFailed(serviceType: String?, errorCode: Int) {}

            override fun onServiceFound(serviceInfo: NsdServiceInfo) {
                if (discoveryGeneration.get() != gen || !discovering.get()) return
                resolveQueue.offer(serviceInfo)
                drainResolveQueue(gen)
            }

            override fun onServiceLost(serviceInfo: NsdServiceInfo) {
                if (discoveryGeneration.get() != gen || !discovering.get()) return
                discoveredMap.remove(serviceInfo.serviceName)
                emitSnapshot(gen)
            }
        }
        discoveryListener = listener
        runCatching {
            nsdManager.discoverServices(ProtocolConstants.SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, listener)
        }.onFailure {
            if (discoveryGeneration.get() == gen) {
                discovering.set(false)
                releaseLock()
            }
        }
    }

    fun stopDiscovery() {
        discoveryGeneration.incrementAndGet()
        discovering.set(false)
        resolving.set(false)
        resolveQueue.clear()
        discoveryListener?.let { listener ->
            runCatching { nsdManager.stopServiceDiscovery(listener) }
        }
        discoveryListener = null
        releaseLock()
    }

    fun currentServers(): List<DiscoveredServer> = discoveredMap.values.toList()

    private fun releaseLock() {
        runCatching {
            if (multicastLock?.isHeld == true) {
                multicastLock?.release()
            }
        }
        multicastLock = null
    }

    @Suppress("DEPRECATION")
    private fun drainResolveQueue(expectedGen: Long) {
        if (discoveryGeneration.get() != expectedGen || !discovering.get() || resolving.getAndSet(true)) return
        val next = resolveQueue.poll()
        if (next == null) {
            resolving.set(false)
            return
        }
        runCatching {
            nsdManager.resolveService(next, object : NsdManager.ResolveListener {
                override fun onResolveFailed(serviceInfo: NsdServiceInfo?, errorCode: Int) {
                    resolving.set(false)
                    if (discoveryGeneration.get() == expectedGen && discovering.get()) {
                        drainResolveQueue(expectedGen)
                    }
                }

                override fun onServiceResolved(resolved: NsdServiceInfo) {
                    resolving.set(false)
                    if (discoveryGeneration.get() != expectedGen || !discovering.get()) {
                        return
                    }
                    val hostAddr = resolved.host
                    val ip = when {
                        hostAddr is Inet4Address -> hostAddr.hostAddress
                        hostAddr != null -> hostAddr.hostAddress
                        else -> null
                    }
                    val attrs = resolved.attributes ?: emptyMap()
                    val serverId = attrs["id"]?.toString(Charsets.UTF_8).orEmpty()
                    val serverHost = attrs["host"]?.toString(Charsets.UTF_8).orEmpty()
                    val fp = attrs["fp"]?.toString(Charsets.UTF_8).orEmpty()
                    if (!ip.isNullOrBlank() && resolved.port in 1..65535 && serverId.isNotBlank()) {
                        discoveredMap[resolved.serviceName] = DiscoveredServer(
                            instanceName = resolved.serviceName,
                            serverId = serverId,
                            serverHost = serverHost,
                            hostIp = ip,
                            port = resolved.port,
                            certSha256Prefix = fp
                        )
                        emitSnapshot(expectedGen)
                    }
                    drainResolveQueue(expectedGen)
                }
            })
        }.onFailure {
            resolving.set(false)
        }
    }

    private fun emitSnapshot(expectedGen: Long) {
        if (discoveryGeneration.get() == expectedGen && discovering.get()) {
            onServersUpdated(discoveredMap.values.toList())
        }
    }
}
