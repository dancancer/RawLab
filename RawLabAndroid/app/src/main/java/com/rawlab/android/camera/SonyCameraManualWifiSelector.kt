package com.rawlab.android.camera

import java.net.Inet4Address

internal fun cleanWifiSsid(raw: String?): String? {
    val cleaned = raw?.trim()?.removeSurrounding("\"")?.trim().orEmpty()
    if (cleaned.isEmpty() || cleaned.equals("<unknown ssid>", ignoreCase = true)) return null
    return cleaned
}

internal data class ManualWifiObservation(
    val networkKey: String,
    val ssid: String?,
    val bssid: String?,
    val gateway: Inet4Address?,
    val validated: Boolean,
) {
    val isDirectSsid: Boolean
        get() = cleanWifiSsid(ssid)?.startsWith("DIRECT-", ignoreCase = true) == true

    val strictIdentity: String?
        get() = SonyCameraModel.networkIdentity(ssid, bssid)

    fun fallbackIdentity(): String? {
        strictIdentity?.let { return it }
        cleanWifiSsid(ssid)?.let { return "sony-wifi-ssid:$it" }
        gateway?.hostAddress?.takeIf { it.isNotBlank() }?.let { return "sony-wifi-route:$it" }
        return null
    }
}

internal class ManualWifiSelector(
    private val dualWlanSettleDelayMs: Long = 400L,
    private val bssidGraceDelayMs: Long = 2_000L,
) {
    private data class Entry(
        val observation: ManualWifiObservation,
        val firstSeenMs: Long,
    )

    private val entries = LinkedHashMap<String, Entry>()

    fun update(observation: ManualWifiObservation, nowMs: Long) {
        val previous = entries[observation.networkKey]
        val firstSeen = previous?.firstSeenMs ?: nowMs
        entries[observation.networkKey] = Entry(observation, firstSeen)
    }

    fun remove(networkKey: String) {
        entries.remove(networkKey)
    }

    fun nextEvaluationDelayMs(nowMs: Long): Long? {
        val readyAt = readyTimestampMs() ?: return null
        return maxOf(0L, readyAt - nowMs)
    }

    fun pollSelected(nowMs: Long): Pair<ManualWifiObservation, String>? {
        val best = bestEntry() ?: return null
        val readyAt = readyTimestampMsFor(best) ?: return null
        if (nowMs < readyAt) return null
        val allowFallback = nowMs - best.firstSeenMs >= bssidGraceDelayMs
        val identity = best.observation.strictIdentity
            ?: if (allowFallback) best.observation.fallbackIdentity() else null
        return identity?.let { best.observation to it }
    }

    private fun bestEntry(): Entry? = entries.values
        .asSequence()
        .filter { it.observation.gateway != null }
        .maxWithOrNull(
            compareBy<Entry> { rank(it.observation) }
                .thenBy { if (it.observation.strictIdentity != null) 1 else 0 }
                .thenBy { -it.firstSeenMs },
        )

    private fun rank(observation: ManualWifiObservation): Int = when {
        observation.isDirectSsid && !observation.validated -> 3
        !observation.validated -> 2
        observation.isDirectSsid -> 1
        else -> 0
    }

    private fun readyTimestampMs(): Long? = bestEntry()?.let(::readyTimestampMsFor)

    private fun readyTimestampMsFor(best: Entry): Long? {
        val obs = best.observation
        if (obs.gateway == null) return null
        if (obs.isDirectSsid && !obs.validated && obs.strictIdentity != null) {
            return best.firstSeenMs
        }
        val bssidWait = if (obs.strictIdentity != null) 0L else bssidGraceDelayMs
        val dualWait = if (obs.isDirectSsid && !obs.validated) 0L else dualWlanSettleDelayMs
        return best.firstSeenMs + maxOf(bssidWait, dualWait)
    }
}
