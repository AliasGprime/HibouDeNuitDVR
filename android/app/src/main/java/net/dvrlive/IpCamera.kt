package net.dvrlive

import android.util.Base64
import android.util.Log
import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.io.DataInputStream
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.net.UnknownHostException
import java.security.MessageDigest
import kotlin.concurrent.thread

/** Channel numbers of the IP cameras in the layouts: IP_CAMERA + slot (the DVR's cameras are 0 to 15). Same as on Windows and Linux. */
const val IP_CAMERA = 16
const val MAX_IP_CAMERAS = 16
fun isIpCamera(channel: Int) = channel in IP_CAMERA until IP_CAMERA + MAX_IP_CAMERAS

/** What the settings show as the kind of camera; it is told by the path. */
enum class IpCamKind(val label: Int, val note: Int) {
    TAPO(R.string.ip_kind_tapo, R.string.ip_note_tapo),
    XIONGMAI(R.string.ip_kind_xiongmai, R.string.ip_note),
    OTHER(R.string.ip_kind_other, R.string.ip_note_other),
}

data class IpCamConfig(
    /** Number in the layouts. */
    val channel: Int = IP_CAMERA,
    /** Given by the user; empty = "Caméra IP". */
    val name: String = "",
    val enabled: Boolean = false,
    val host: String = "",
    val port: Int = 554,
    val user: String = "admin",
    val password: String = "",
    /** Secondary stream: smaller picture, less data. Only followed without a relay. */
    val lowRes: Boolean = false,
    /** RTSP path for other brands; empty = XiongMai cameras (iCSee, XMEye…). */
    val path: String = "",
    /** 1 to 16: camera of the DVR at [host], which does not speak RTSP (relay only). */
    val dvrCamera: Int = 0,
    /** Added with the relay, and kept as the relay says. */
    val fromRelay: Boolean = false,
) {
    val usable get() = enabled && host.isNotBlank()
    val kind get() = when (path) { "" -> IpCamKind.XIONGMAI; TAPO_PATH -> IpCamKind.TAPO; else -> IpCamKind.OTHER }
    /** The same, without what the camera does not see. */
    val login get() = copy(name = "", enabled = true, lowRes = false, fromRelay = false)
    override fun toString() = "IpCamConfig"   // never lets the password reach a log

    companion object { const val TAPO_PATH = "/stream1" }        // "/stream2" is its smaller picture
}

/** The user's own relay (server/): connects once to each camera and gives its picture to all the viewers. */
data class RelayConfig(
    val enabled: Boolean = false,
    val host: String = "",
    val port: Int = 8554,
    /** Its own account, not the one of a camera. */
    val user: String = "",
    val password: String = "",
) {
    val used get() = enabled && host.isNotBlank()
    override fun toString() = "RelayConfig"
}

/**
 * Rebuilds pictures (Annex B) from RTP packets: H.264 (RFC 6184) or H.265 (RFC 7798).
 * Nothing is delivered before the first key picture. Same logic as windows/src/rtsp_client.cpp.
 */
class RtpVideo(
    private val h265: Boolean,
    private val params: ByteArray,
    private val onFrame: (ByteArray, Boolean) -> Unit,
) {
    private val hdr = if (h265) 2 else 1
    private var au = ByteArrayOutputStream(1 shl 16)
    private var ts: Int? = null
    private var picture = false
    private var key = false
    private var sps = false
    private var fragment = false
    private var started = false

    fun packet(p: ByteArray, size: Int) {
        fun u(i: Int) = p[i].toInt() and 0xff
        var n = size
        if (n < 12 || u(0) shr 6 != 2) return
        var i = 12 + (u(0) and 15) * 4
        if (u(0) and 0x10 != 0) {
            if (n < i + 4) return
            i += 4 + (u(i + 2) shl 8 or u(i + 3)) * 4
        }
        if (u(0) and 0x20 != 0) n -= u(n - 1)
        if (n - i <= hdr) return
        val t = u(4) shl 24 or (u(5) shl 16) or (u(6) shl 8) or u(7)
        if (ts != null && ts != t && picture) flush()
        ts = t
        // Both formats have single units, aggregates of several units, and fragments of one unit.
        val type = if (h265) u(i) shr 1 and 63 else u(i) and 31
        when {
            type == (if (h265) 48 else 24) -> {
                var o = i + hdr
                while (o + 2 < n) {
                    val len = u(o) shl 8 or u(o + 1)
                    o += 2
                    if (len <= hdr || o + len > n) break
                    nal(p, o, len)
                    o += len
                }
            }
            type == (if (h265) 49 else 28) -> {
                val fu = u(i + hdr)
                if (fu and 0x80 != 0) {
                    begin(if (h265) u(i) and 0x81 or (fu and 63 shl 1) else u(i) and 0xE0 or (fu and 31), u(i + 1))
                    fragment = true
                }
                if (fragment) au.write(p, i + hdr + 1, n - i - hdr - 1)
                if (fu and 0x40 != 0) fragment = false
            }
            type < (if (h265) 48 else 24) -> nal(p, i, n - i)
        }
        if (au.size() > MAX_PICTURE) reset()
        // Some cameras also set the marker on the parameter sets: wait for the picture itself.
        if (u(1) and 0x80 != 0 && picture) flush()
    }

    private fun begin(b0: Int, b1: Int) {
        val type = if (h265) b0 shr 1 and 63 else b0 and 31
        if (type == (if (h265) 33 else 7)) sps = true
        if (if (h265) type in 16..21 else type == 5) key = true
        if (if (h265) type < 32 else type in 1..5) picture = true
        au.write(START, 0, 4)
        au.write(b0)
        if (h265) au.write(b1)
    }

    private fun nal(p: ByteArray, off: Int, len: Int) {
        begin(p[off].toInt() and 0xff, p[off + 1].toInt() and 0xff)
        au.write(p, off + hdr, len - hdr)
    }

    private fun flush() {
        val data = if (key && !sps) params + au.toByteArray() else au.toByteArray()
        val k = key
        reset()
        if (k) started = true
        if (started) onFrame(data, k)
    }

    private fun reset() {
        au.reset()
        picture = false; key = false; sps = false; fragment = false
    }

    companion object {
        private val START = byteArrayOf(0, 0, 0, 1)
        private const val MAX_PICTURE = 8 shl 20
    }
}

/**
 * Live video of an IP camera on the local network, over RTSP (RTP carried in the same TCP
 * connection). Only ever talks to the configured addresses: with a relay, the picture comes from it; the camera itself is
 * used when the relay is off or does not have this camera, until the relay answers again.
 */
class IpCamClient(private val config: IpCamConfig, private val relay: RelayConfig, private val listener: Listener) {

    /** DIRECT: camera of the DVR, to be asked from the DVR itself until the next state. */
    enum class Status { CONNECTING, CONNECTED, DISCONNECTED, AUTH_FAILED, DIRECT }

    /** Where the picture comes from. */
    val viaRelay get() = relay.used && !relayDown

    /** All called on the network thread. */
    interface Listener {
        fun onIpState(channel: Int, state: Status, message: String?)
        /** Before the first picture of a connection; [low]: the reduced one. May wait until the decoder is ready. */
        fun onIpFormat(channel: Int, h265: Boolean, low: Boolean)
        fun onIpFrame(channel: Int, data: ByteArray, keyFrame: Boolean)
    }

    @Volatile private var session: Session? = null
    @Volatile private var relayDown = false
    @Volatile private var relaySeen = false
    /** Off rather than without this camera: looked at from time to time. */
    @Volatile private var probeRelay = false
    @Volatile private var renew = false

    fun start() {
        if (session != null) return
        if (relay.used && relay == refusedRelay) { listener.onIpState(config.channel, Status.DISCONNECTED, RELAY_REFUSED); return }
        // Cameras lock the account after a few wrong passwords: never try refused settings again.
        if (config.login in refused) { listener.onIpState(config.channel, Status.AUTH_FAILED, null); return }
        val s = Session()
        session = s                    // before it runs: a session only lives while it is the current one
        s.start()
    }

    fun stop() {
        val s = session
        session = null
        s?.close()
    }

    /** New connection, so the video begins with a key picture. */
    fun restart() { stop(); start() }

    /** The same after another picture size was asked from the camera: the relay opens it again too. */
    fun renew() { renew = true; restart() }

    private class AuthError : IOException()
    private class RelayAbsent : IOException()
    private class RelayWithout : IOException()
    private class Response(val status: Int, val headers: List<Pair<String, String>>, val body: String) {
        fun all(name: String) = headers.filter { it.first == name }.map { it.second }
        fun header(name: String) = all(name).firstOrNull().orEmpty()
    }
    private class Sdp(val codec: String, val control: String, val base: String, val params: ByteArray)

    private inner class Session : Thread("ipcam") {
        private var socket: Socket? = null
        private lateinit var input: DataInputStream
        private var realm = ""; private var nonce = ""; private var sessionId = ""
        private var digest = false; private var basic = false; private var qop = false
        private var cseq = 0
        /** Where this connection goes: the camera or the relay. */
        private var target = config
        private var viaRelay = false
        @Volatile private var relayBack = false
        @Volatile private var watching: Any? = null

        private val live get() = session === this
        private fun report(state: Status, message: String? = null) { if (live) listener.onIpState(config.channel, state, message) }

        fun close() {
            interrupt()
            closeSocket()
        }

        @Synchronized private fun closeSocket() {
            try { socket?.close() } catch (_: IOException) {}
            socket = null
        }

        override fun run() {
            while (live) {
                report(Status.CONNECTING)
                viaRelay = relay.used && !relayDown
                // The relay knows a camera by its address. It always gives the normal picture; while it is away, the camera itself is
                // asked for its reduced one. Without a relay, the user chooses.
                target = if (!viaRelay) config.copy(lowRes = relay.used || config.lowRes) else config.copy(host = relay.host, port = relay.port, user = relay.user, password = relay.password,
                    path = "/" + config.host + if (config.dvrCamera > 0) "/canal${config.dvrCamera}" else "/1")
                relayBack = false
                watching = null
                var now = false                   // no pause before the next try
                try {
                    if (relayDown && probeRelay) watchRelay()
                    if (config.dvrCamera > 0 && !viaRelay) awaitRelay()
                    play()
                } catch (_: AuthError) {
                    if (live && viaRelay) { refusedRelay = relay; report(Status.DISCONNECTED, RELAY_REFUSED) }
                    else if (live) { refused += config.login; report(Status.AUTH_FAILED) }
                    closeSocket()
                    return
                } catch (_: RelayWithout) {
                    relayDown = true; probeRelay = false; now = true
                } catch (_: RelayAbsent) {
                    // Just restarting, perhaps: a relay that was there gets a second chance before the camera is used directly.
                    if (relaySeen) relaySeen = false
                    else { relayDown = true; probeRelay = true; now = true }
                } catch (e: Exception) {
                    if (relayBack) {
                        now = true; relayDown = false
                    } else {
                        if (!viaRelay && live) relayDown = false  // the camera does not answer: the relay comes first again
                        Log.w(TAG, "session ended: ${e.javaClass.simpleName}")
                        report(Status.DISCONNECTED, when (e) {
                            is UnknownHostException -> "adresse introuvable"
                            is SocketTimeoutException -> "la caméra ne répond pas"
                            is Refusal -> e.message
                            else -> "connexion impossible"
                        })
                    }
                }
                closeSocket()
                if (!now) try { sleep(3000) } catch (_: InterruptedException) {}
            }
        }

        /** Asks the relay for its cameras. This session is never started as a thread. */
        fun ask(): RelayAnswer {
            viaRelay = true
            target = config.copy(host = relay.host, port = relay.port, user = relay.user, password = relay.password)
            val mine = ByteArray(16).also { java.security.SecureRandom().nextBytes(it) }.joinToString("") { "%02x".format(it) }
            try {
                connect()
                val url = "rtsp://" + (if (':' in relay.host) "[${relay.host}]" else relay.host) + ":${relay.port}/"
                val r = request("GET_PARAMETER", url, "X-Hibou-Cameras: $mine\r\n")
                return when {
                    r.status == 401 || r.status == 403 -> RelayAnswer(RelayAnswer.Result.REFUSED)
                    r.status != 200 -> RelayAnswer(RelayAnswer.Result.FAILED)
                    r.body.isEmpty() -> RelayAnswer(RelayAnswer.Result.TOO_OLD)
                    else -> RelayCamera.open(r.body, md5Hex("${relay.user}:$realm:${relay.password}"), nonce, mine)?.let { RelayCamera.parse(it) }
                        ?.let { RelayAnswer(RelayAnswer.Result.OK, it) } ?: RelayAnswer(RelayAnswer.Result.FAILED)
                }
            } catch (_: RelayAbsent) {
                return RelayAnswer(RelayAnswer.Result.ABSENT)
            } catch (_: Exception) {
                return RelayAnswer(RelayAnswer.Result.FAILED)
            } finally {
                closeSocket()
            }
        }

        /** Camera of the DVR, while the relay is away. */
        private fun awaitRelay() {
            report(Status.DIRECT)
            while (live && !relayBack) try { sleep(200) } catch (_: InterruptedException) {}
            throw IOException("relay back")
        }

        /** While the camera is used directly: tries the relay now and then, and ends this connection when it answers. */
        private fun watchRelay() {
            val mine = Any()
            watching = mine
            thread(name = "relay", isDaemon = true) {
                while (true) {
                    try { sleep(10_000) } catch (_: InterruptedException) { return@thread }
                    if (!live || watching !== mine) return@thread
                    try {
                        Socket().use { it.connect(InetSocketAddress(relay.host, relay.port), 2500) }
                    } catch (_: IOException) { continue }
                    if (live && watching === mine) { relayBack = true; closeSocket() }
                    return@thread
                }
            }
        }

        private fun connect() {
            closeSocket()
            val s = Socket()
            synchronized(this) {
                if (!live) throw IOException("stopped")
                socket = s
            }
            s.tcpNoDelay = true
            s.soTimeout = 8000
            try {
                s.connect(InetSocketAddress(target.host, target.port), if (viaRelay) 2500 else 4000)
            } catch (e: IOException) {
                throw if (viaRelay && live) RelayAbsent() else e
            }
            input = DataInputStream(BufferedInputStream(s.getInputStream(), 1 shl 16))
            digest = false; basic = false; sessionId = ""; cseq = 0
        }

        private fun send(method: String, url: String, extra: String = "") {
            val r = StringBuilder("$method $url RTSP/1.0\r\nCSeq: ${++cseq}\r\nUser-Agent: HibouDeNuitDVR\r\n")
            if (digest) {
                val ha1 = md5Hex("${target.user}:$realm:${target.password}")
                val ha2 = md5Hex("$method:$url")
                var tail = ""
                val resp = if (qop) {
                    val nc = "%08x".format(cseq)
                    val cnonce = md5Hex(nonce + nc).take(16)
                    tail = ", qop=auth, nc=$nc, cnonce=\"$cnonce\""
                    md5Hex("$ha1:$nonce:$nc:$cnonce:auth:$ha2")
                } else md5Hex("$ha1:$nonce:$ha2")
                r.append("Authorization: Digest username=\"${target.user}\", realm=\"$realm\", nonce=\"$nonce\", uri=\"$url\", response=\"$resp\"$tail\r\n")
            } else if (basic) {
                r.append("Authorization: Basic ${Base64.encodeToString("${target.user}:${target.password}".toByteArray(), Base64.NO_WRAP)}\r\n")
            }
            if (sessionId.isNotEmpty()) r.append("Session: $sessionId\r\n")
            val out = socket?.getOutputStream() ?: throw IOException("stopped")
            out.write(r.append(extra).append("\r\n").toString().toByteArray())
            out.flush()
        }

        private fun line(first: Int = -1): String {
            val b = ByteArrayOutputStream()
            if (first >= 0) b.write(first)
            while (true) {
                val c = input.readUnsignedByte()
                if (c == '\n'.code) return b.toString("UTF-8").trim()
                b.write(c)
                if (b.size() > 65536) throw Refusal("réponse RTSP invalide")
            }
        }

        /** [first]: first byte when already read. */
        private fun response(first: Int = -1): Response {
            var f = first
            while (true) {
                if (f < 0) f = input.readUnsignedByte()
                if (f == '$'.code) {                      // video already flowing: skip it
                    input.readUnsignedByte()
                    input.readFully(ByteArray(input.readUnsignedShort()))
                    f = -1
                    continue
                }
                val status = line(f)
                f = -1
                if (status.isEmpty()) continue
                val headers = ArrayList<Pair<String, String>>()
                while (true) {
                    val l = line()
                    if (l.isEmpty()) break
                    if (headers.size > 100) throw Refusal("réponse RTSP invalide")
                    val c = l.indexOf(':')
                    if (c > 0) headers += l.substring(0, c).trim().lowercase() to l.substring(c + 1).trim()
                }
                val len = headers.firstOrNull { it.first == "content-length" }?.second?.toIntOrNull() ?: 0
                if (len !in 0..(1 shl 20)) throw Refusal("réponse RTSP invalide")
                val body = ByteArray(len).also { input.readFully(it) }
                if (!status.startsWith("RTSP/1.")) continue    // a request from the camera: ignored
                return Response(status.split(' ').getOrNull(1)?.toIntOrNull() ?: 0, headers, String(body))
            }
        }

        private fun request(method: String, url: String, extra: String = ""): Response {
            send(method, url, extra)
            val r = response()
            if (r.status != 401) return r
            digest = false; basic = false
            for (h in r.all("www-authenticate")) {
                if (h.startsWith("digest", true)) {
                    realm = quoted(h, "realm"); nonce = quoted(h, "nonce")
                    qop = h.contains("qop=", true)
                    digest = true
                } else if (h.startsWith("basic", true)) basic = true
            }
            if (!digest && !basic) return r
            send(method, url, extra)
            return response()
        }

        private fun paths(): List<String> {
            if (target.kind == IpCamKind.TAPO && target.lowRes) return listOf("/stream2")
            if (target.path.isNotBlank()) return listOf("/" + target.path.trim().removePrefix("/"))
            // XiongMai: the account is part of the path. Most firmwares take the hashed password, some the plain one.
            fun path(pw: String) =
                "/user=${escape(config.user)}_password=${pw}_channel=0_stream=${if (target.lowRes) 1 else 0}&onvif=0.sdp?real_stream"
            return listOf(path(xmPasswordHash(config.password)), path(escape(config.password)))
        }

        private fun play() {
            val root = "rtsp://" + (if (':' in target.host) "[${target.host}]" else target.host) + ":${target.port}"
            var r: Response? = null
            var url = ""
            val paths = paths()
            for ((i, p) in paths.withIndex()) {
                connect()
                url = root + p
                r = try {
                    val again = viaRelay && renew
                    if (again) renew = false
                    request("DESCRIBE", url, "Accept: application/sdp\r\n" + if (again) "X-Hibou-Renew: 1\r\n" else "")
                } catch (e: IOException) {
                    // Some cameras hang up on a refused account instead of answering.
                    if (live && i + 1 < paths.size) continue
                    throw e
                }
                if (r.status == 200) break
            }
            if (viaRelay) {
                relaySeen = true
                if (r!!.status == 404) throw RelayWithout()
                if (r.status == 503) throw Refusal("le relais attend cette caméra")
            }
            if (r!!.status == 401 || r.status == 403) throw AuthError()
            if (r.status != 200) throw Refusal("erreur ${r.status}")

            val sdp = parseSdp(r.body) ?: throw Refusal("aucune vidéo proposée")
            val h265 = sdp.codec == "h265" || sdp.codec == "hevc"
            if (!h265 && sdp.codec != "h264") throw Refusal("format vidéo ${sdp.codec} non pris en charge")

            val base = r.header("content-base").ifEmpty { if (sdp.base.startsWith("rtsp://")) sdp.base else url }
            var track = when {
                sdp.control.isEmpty() || sdp.control == "*" -> base
                sdp.control.startsWith("rtsp://") -> sdp.control
                else -> base.removeSuffix("/") + "/" + sdp.control
            }
            // Never let the camera send us (and our credentials) to another machine.
            if (!track.startsWith("$root/")) track = root + "/" + track.removePrefix("rtsp://").substringAfter('/', "")

            r = request("SETUP", track, "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n")
            if (r.status != 200) throw Refusal("flux vidéo refusé, erreur ${r.status}")
            val s = r.header("session")
            sessionId = s.substringBefore(';').trim()
            val timeout = number(s, "timeout=") ?: 60
            val channel = number(r.header("transport"), "interleaved=") ?: 0

            if (live) listener.onIpFormat(config.channel, h265, !viaRelay && target.lowRes)
            val rtp = RtpVideo(h265, sdp.params) { data, key -> if (live) listener.onIpFrame(config.channel, data, key) }
            // Video may arrive before the answer to PLAY, so both are handled by the loop below.
            send("PLAY", url, "Range: npt=0.000-\r\n")
            var playing = false
            val keepAlive = (timeout / 2).coerceIn(5, 25) * 1_000_000_000L
            var next = System.nanoTime() + keepAlive
            var lastVideo = System.nanoTime()
            val packet = ByteArray(65536)
            while (live) {
                val now = System.nanoTime()
                if (now - lastVideo > 10_000_000_000L) throw Refusal("plus d'image")
                if (now - next >= 0) { send("GET_PARAMETER", url); next = now + keepAlive }
                when (val b = input.readUnsignedByte()) {
                    '$'.code -> {
                        val ch = input.readUnsignedByte()
                        val n = input.readUnsignedShort()
                        input.readFully(packet, 0, n)
                        if (ch != channel) continue
                        if (!playing) { playing = true; report(Status.CONNECTED) }
                        lastVideo = now
                        rtp.packet(packet, n)
                    }
                    'R'.code -> {
                        r = response(b)
                        if (!playing && r.status != 200) throw Refusal("lecture refusée, erreur ${r.status}")
                    }
                    // anything else: resynchronise on the next packet
                }
            }
        }
    }

    /** A failure whose message can be shown. */
    private class Refusal(message: String) : IOException(message)

    companion object {
        private const val TAG = "IpCamera"

        /** Settings the camera refused, for the life of the app. */
        @Volatile private var refused = emptySet<IpCamConfig>()

        @Volatile private var refusedRelay: RelayConfig? = null
        private const val RELAY_REFUSED = "identifiant ou mot de passe du relais refusé"
        fun forgetRelayRefusal() { refusedRelay = null }

        /** The cameras of a relay; takes up to a few seconds, not for the main thread. */
        fun askRelay(relay: RelayConfig): RelayAnswer {
            val c = IpCamClient(IpCamConfig(), relay, object : Listener {
                override fun onIpState(channel: Int, state: Status, message: String?) {}
                override fun onIpFormat(channel: Int, h265: Boolean, low: Boolean) {}
                override fun onIpFrame(channel: Int, data: ByteArray, keyFrame: Boolean) {}
            })
            return c.Session().also { c.session = it }.ask()
        }

        /** Called when the user saves the settings of this camera: allows one new try. */
        fun forgetRefusal(channel: Int) { refused = refused.filter { it.channel != channel }.toSet() }

        private fun md5(s: String) = MessageDigest.getInstance("MD5").digest(s.toByteArray())
        private fun md5Hex(s: String) = md5(s).joinToString("") { "%02x".format(it) }

        /** XiongMai cameras expect this 8-character digest where others take the password itself. */
        fun xmPasswordHash(password: String): String {
            val set = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
            val d = md5(password).map { it.toInt() and 0xff }
            return (0 until 16 step 2).joinToString("") { set[(d[it] + d[it + 1]) % 62].toString() }
        }

        private fun escape(s: String) = s.toByteArray().joinToString("") {
            val c = (it.toInt() and 0xff).toChar()
            if (c in 'a'..'z' || c in 'A'..'Z' || c in '0'..'9' || c in "-._~!$*()") c.toString() else "%%%02X".format(it)
        }

        private fun quoted(s: String, key: String) =
            Regex("$key=\"([^\"]*)\"", RegexOption.IGNORE_CASE).find(s)?.groupValues?.get(1).orEmpty()

        private fun number(s: String, key: String) =
            Regex(Regex.escape(key) + "(\\d{1,6})", RegexOption.IGNORE_CASE).find(s)?.groupValues?.get(1)?.toInt()

        private fun parseSdp(body: String): Sdp? {
            var video = false; var inVideo = false; var header = true
            var codec = ""; var control = ""; var base = ""
            val params = ByteArrayOutputStream()
            for (l in body.lines().map { it.trim() }) when {
                l.startsWith("m=") -> {
                    header = false
                    inVideo = l.startsWith("m=video") && !video
                    if (inVideo) video = true
                }
                l.startsWith("a=control:") -> {
                    val v = l.substring(10)
                    if (inVideo) control = v else if (header && v != "*") base = v
                }
                inVideo && l.startsWith("a=rtpmap:") -> codec = l.substringAfter(' ', "").substringBefore('/').trim().lowercase()
                // H.264: one list; H.265: one list per kind.
                inVideo && l.startsWith("a=fmtp:") -> for (k in listOf("sprop-parameter-sets=", "sprop-vps=", "sprop-sps=", "sprop-pps=")) {
                    if (k !in l) continue
                    for (v in l.substringAfter(k).substringBefore(';').split(',')) {
                        val nal = try { Base64.decode(v.trim(), Base64.DEFAULT) } catch (_: IllegalArgumentException) { continue }
                        if (nal.isNotEmpty()) { params.write(byteArrayOf(0, 0, 0, 1)); params.write(nal) }
                    }
                }
            }
            return if (video) Sdp(codec, control, base, params.toByteArray()) else null
        }
    }
}
