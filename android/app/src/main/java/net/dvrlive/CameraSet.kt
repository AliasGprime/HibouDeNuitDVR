package net.dvrlive

import android.content.SharedPreferences

/**
 * Everything the user added: the Swann DVR, the IP cameras, the relay and the streams, and how it is kept in the settings.
 * The functions give the set after a change; same rules as windows/src/relay_merge.h.
 */
data class CameraSet(
    /** 0 channels: no Swann DVR in the application. */
    val dvr: DvrConfig = NO_DVR,
    /** Added with the relay, and kept as the relay says. */
    val dvrFromRelay: Boolean = false,
    /** Given by the user to its cameras, by channel. */
    val dvrNames: Map<Int, String> = emptyMap(),
    /** Its cameras the user removed; the others in dvr.disabled are only hidden. */
    val dvrRemoved: Set<Int> = emptySet(),
    val ips: List<IpCamConfig> = emptyList(),
    val relay: RelayConfig = RelayConfig(),
    /** Addresses the relay has, but that the user removed from the application. */
    val relayRemoved: Set<String> = emptySet(),
    val streams: List<StreamConfig> = emptyList(),
    /** Channels that left: their display choices are to be forgotten by the next [save]. */
    val forget: Set<Int> = emptySet(),
) {
    override fun toString() = "CameraSet"   // never lets a password reach a log

    /** The cameras to show, those of the DVR first. */
    val enabled: List<Int> get() = (0 until dvr.channels).filter { it !in dvr.disabled } + ips.filter { it.usable }.map { it.channel }
    /** What a layout can hold: the enabled cameras, then the streams. */
    val placeable: List<Int> get() = enabled + streams.filter { !it.hidden }.map { it.channel }
    /** Nothing was added yet, hidden cameras and streams included. */
    val isEmpty get() = dvr.channels == 0 && ips.isEmpty() && streams.isEmpty()
    /** What the connections depend on: the same in two sets, the cameras can keep playing. */
    val connections get() = copy(dvrNames = emptyMap(), dvrRemoved = emptySet(), ips = ips.map { it.copy(name = "") }, relayRemoved = emptySet(),
        streams = emptyList(), forget = emptySet())

    fun ip(channel: Int) = ips.firstOrNull { it.channel == channel }
    fun stream(channel: Int) = streams.firstOrNull { it.channel == channel }
    fun withIp(c: IpCamConfig) = copy(ips = (ips.filter { it.channel != c.channel } + c).sortedBy { it.channel })
    fun withStream(s: StreamConfig) = copy(streams = (streams.filter { it.channel != s.channel } + s).sortedBy { it.channel })

    private fun forget(channels: Iterable<Int>) = copy(forget = forget + channels, dvrNames = dvrNames - channels.toSet())

    private fun removeDvr() = forget(0 until 16).copy(dvr = NO_DVR, dvrRemoved = emptySet(), dvrFromRelay = false)

    /** The DVR as the user left it in its window. */
    fun withDvr(d: DvrConfig) = forget(d.channels until 16)
        .copy(dvr = d, dvrRemoved = dvrRemoved.filter { it < d.channels && it in d.disabled }.toSet())      // shown again, or beyond the last one

    /** One camera or stream leaves. If the relay has it, it is not to come back by itself. */
    fun remove(channel: Int): CameraSet {
        val s = forget(listOf(channel))
        if (channel >= STREAM_BASE) return s.copy(streams = streams.filter { it.channel != channel })
        if (isIpCamera(channel)) {
            val c = ip(channel) ?: return this
            return s.copy(ips = ips - c, relayRemoved = if (c.fromRelay) relayRemoved + c.host else relayRemoved)
        }
        val gone = s.copy(dvr = dvr.copy(disabled = dvr.disabled + channel), dvrRemoved = dvrRemoved + channel)
        if ((0 until dvr.channels).any { it !in gone.dvrRemoved }) return gone
        return gone.copy(relayRemoved = if (dvrFromRelay) relayRemoved + dvr.host else relayRemoved).removeDvr()     // that was its last one
    }

    /** A hidden camera or stream stays in the list and keeps its settings, but is in no layout. */
    fun hide(channel: Int, hide: Boolean): CameraSet = when {
        channel >= STREAM_BASE -> copy(streams = streams.map { if (it.channel == channel) it.copy(hidden = hide) else it })
        isIpCamera(channel) -> copy(ips = ips.map { if (it.channel == channel) it.copy(enabled = !hide) else it })
        else -> copy(dvr = dvr.copy(disabled = if (hide) dvr.disabled + channel else dvr.disabled - channel))
    }

    /** All the cameras of the relay may come, also those removed before. */
    fun welcome(found: List<RelayCamera>) = copy(relayRemoved = emptySet()).let { s ->
        if (found.none { it.isDvr && it.host == dvr.host }) s
        else s.copy(dvr = dvr.copy(disabled = dvr.disabled - dvrRemoved), dvrRemoved = emptySet())
    }

    /**
     * Puts the cameras of the relay among those of the application. One that is already there is not doubled: it keeps its name, its
     * place and its display choices, and follows the relay for the rest.
     */
    fun merge(found: List<RelayCamera>): CameraSet {
        val list = found.filter { it.host !in relayRemoved }
        var s = this
        // The application has room for one DVR.
        val d = list.firstOrNull { it.isDvr }
        if (d == null) {
            if (dvrFromRelay) s = s.removeDvr()
        } else if (dvr.channels == 0 || dvrFromRelay || dvr.host == d.host) {
            if (dvr.channels == 0 || dvr.host != d.host) s = s.removeDvr()      // another one: nothing of the old one stays
            s = s.withDvr(DvrConfig(d.host, d.port, d.user, d.password, d.channels, s.dvr.disabled.filter { it < d.channels }.toSet())).copy(dvrFromRelay = true)
        }

        val left = s.ips.filter { c -> c.fromRelay && list.none { !it.isDvr && it.host == c.host } }
        s = s.forget(left.map { it.channel }).copy(ips = s.ips - left.toSet())
        for (r in list.filter { !it.isDvr }) {
            val path = when (r.brand) { "tapo" -> IpCamConfig.TAPO_PATH; "xiongmai" -> ""; else -> r.path }
            val known = s.ips.firstOrNull { it.host == r.host }
            val channel = known?.channel ?: freeIp(s) ?: break
            s = s.withIp((known ?: IpCamConfig(channel, enabled = true, host = r.host)).let {
                it.copy(name = it.name.ifEmpty { r.name }, port = r.port, user = r.user, password = r.password, path = path, fromRelay = true)
            })
        }
        return s
    }

    /** The relay goes: its cameras too, or they stay and are reached directly. */
    fun removeRelay(keepCameras: Boolean) = (if (keepCameras) this else merge(emptyList()))
        .let { s -> s.copy(relay = RelayConfig(), relayRemoved = emptySet(), dvrFromRelay = false, ips = s.ips.map { it.copy(fromRelay = false) }) }

    fun save(prefs: SharedPreferences) {
        val e = prefs.edit()
        e.putBoolean("configured", dvr.channels > 0).putString("host", dvr.host).putInt("port", dvr.port).putString("user", dvr.user)
            .putString("password", dvr.password).putInt("channels", dvr.channels).putString("disabled", dvr.disabled.joinToString(","))
            .putBoolean("dvr_from_relay", dvrFromRelay).putString("dvr_removed", dvrRemoved.joinToString(","))
            .putString("dvr_names", dvrNames.entries.joinToString("\n") { "${it.key}|${it.value}" })
        for (slot in 0 until MAX_IP_CAMERAS) {
            val c = ip(IP_CAMERA + slot)
            if (c == null) {
                for (k in listOf("name", "enabled", "host", "port", "user", "password", "low_res", "path", "from_relay")) e.remove(ipKey(slot, k))
                continue
            }
            e.putString(ipKey(slot, "name"), c.name).putBoolean(ipKey(slot, "enabled"), c.enabled).putString(ipKey(slot, "host"), c.host)
                .putInt(ipKey(slot, "port"), c.port).putString(ipKey(slot, "user"), c.user).putString(ipKey(slot, "password"), c.password)
                .putBoolean(ipKey(slot, "low_res"), c.lowRes).putString(ipKey(slot, "path"), c.path).putBoolean(ipKey(slot, "from_relay"), c.fromRelay)
        }
        e.putBoolean("relay_enabled", relay.enabled).putString("relay_host", relay.host).putInt("relay_port", relay.port)
            .putString("relay_user", relay.user).putString("relay_password", relay.password).putString("relay_removed", relayRemoved.joinToString(","))
        e.putString("streams", streams.joinToString("\n") { it.serialize() })
            .putString("stream_names", streams.filter { it.name.isNotEmpty() }.joinToString("\n") { "${it.channel}|${it.name}" })
            .putString("streams_hidden", streams.filter { it.hidden }.joinToString(",") { it.channel.toString() })
        for (ch in forget) for (k in DISPLAY_KEYS) e.remove(k + ch)
        e.apply()
    }

    companion object {
        private val NO_DVR = DvrConfig("", 9000, "admin", "", 0)

        const val KEY_FORMAT = "picture_format_"
        const val KEY_TURN = "picture_turn_"
        const val KEY_ZOOM = "picture_zoom_"
        private val DISPLAY_KEYS = listOf(KEY_FORMAT, KEY_TURN, KEY_ZOOM)

        /** Null: no room for one more. */
        fun freeIp(s: CameraSet) = (IP_CAMERA until IP_CAMERA + MAX_IP_CAMERAS).firstOrNull { s.ip(it) == null }
        fun freeStream(s: CameraSet) = (STREAM_BASE until STREAM_BASE + MAX_STREAMS).firstOrNull { s.stream(it) == null }

        /** The first IP camera has the keys "ip_host"…, the next ones "ip2_host"… */
        private fun ipKey(slot: Int, key: String) = if (slot == 0) "ip_$key" else "ip${slot + 1}_$key"

        fun load(p: SharedPreferences): CameraSet {
            fun text(key: String, default: String = "") = p.getString(key, default)!!
            fun numbers(key: String) = text(key).split(',').mapNotNull { it.trim().toIntOrNull() }.toSet()
            fun names(key: String) = text(key).split('\n').mapNotNull { l -> l.substringBefore('|').toIntOrNull()?.let { it to l.substringAfter('|') } }.toMap()
            val dvr = if (!p.getBoolean("configured", false)) NO_DVR else DvrConfig(
                text("host"), p.getInt("port", 9000), text("user", "admin"), text("password"), p.getInt("channels", 8).coerceIn(0, 16), numbers("disabled"))
            val ips = (0 until MAX_IP_CAMERAS).map { slot ->
                fun key(k: String) = ipKey(slot, k)
                IpCamConfig(IP_CAMERA + slot, text(key("name")), p.getBoolean(key("enabled"), false), text(key("host")), p.getInt(key("port"), 554),
                    text(key("user"), "admin"), text(key("password")), p.getBoolean(key("low_res"), false), text(key("path")),
                    fromRelay = p.getBoolean(key("from_relay"), false))
            }.filter { it.host.isNotBlank() }
            val relay = RelayConfig(p.getBoolean("relay_enabled", false), text("relay_host"), p.getInt("relay_port", 8554), text("relay_user"), text("relay_password"))
            val streamNames = names("stream_names")
            val hidden = numbers("streams_hidden")
            val streams = text("streams").split('\n').mapNotNull { StreamConfig.parse(it) }.distinctBy { it.channel }
                .map { it.copy(name = streamNames[it.channel].orEmpty(), hidden = it.channel in hidden) }
            return CameraSet(dvr, p.getBoolean("dvr_from_relay", false), names("dvr_names"), numbers("dvr_removed").intersect(dvr.disabled), ips, relay,
                text("relay_removed").split(',').filter { it.isNotBlank() }.toSet(), streams)
        }
    }
}
