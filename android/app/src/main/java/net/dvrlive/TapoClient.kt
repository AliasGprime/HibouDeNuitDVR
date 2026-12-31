package net.dvrlive

import android.annotation.SuppressLint
import android.util.Base64
import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException
import java.net.Proxy
import java.net.URL
import java.security.MessageDigest
import java.security.SecureRandom
import java.security.cert.X509Certificate
import javax.crypto.Cipher
import javax.crypto.spec.IvParameterSpec
import javax.crypto.spec.SecretKeySpec
import javax.net.ssl.HttpsURLConnection
import javax.net.ssl.SSLContext
import javax.net.ssl.X509TrustManager

/** [shown]: text of a value, as it is or a string resource. */
class TapoChoice(val value: String, val label: Int = 0, val shown: String = value)

/**
 * A picture setting of a Tapo camera. Same list as windows/src/tapo_client.cpp, which tells what was left out and why.
 * [place]: the camera's object that holds it; [original]: factory value, null = "restore" leaves it alone.
 */
enum class TapoSetting(val group: Int, val label: Int, val key: String, val place: String, val slider: Boolean, val original: String?, vararg val choices: TapoChoice) {
    FRAME_RATE(R.string.tapo_g_stream, R.string.tapo_frame_rate, "frame_rate", "main", false, null),
    BITRATE(R.string.tapo_g_stream, R.string.tapo_bitrate, "bitrate", "main", false, null),
    SIZE(R.string.tapo_g_stream, R.string.tapo_size, "resolution", "main", false, null),
    BITRATE_TYPE(R.string.tapo_g_stream, R.string.tapo_bitrate_type, "bitrate_type", "main", false, null, TapoChoice("vbr", R.string.tapo_variable), TapoChoice("cbr", R.string.tapo_constant)),
    QUALITY(R.string.tapo_g_stream, R.string.tapo_quality, "quality", "main", false, null, TapoChoice("1", R.string.tapo_low), TapoChoice("3", R.string.tapo_medium), TapoChoice("5", R.string.tapo_high)),
    SMART(R.string.tapo_g_stream, R.string.tapo_smart, "smart_codec", "main", false, null, TapoChoice("off", R.string.tapo_no), TapoChoice("on", R.string.tapo_yes)),
    CONTRAST(R.string.tapo_g_picture, R.string.tapo_contrast, "contrast", "common", true, "50"),
    SHARPNESS(R.string.tapo_g_picture, R.string.tapo_sharpness, "sharpness", "common", true, "50"),
    COLOUR(R.string.tapo_g_picture, R.string.tapo_colour, "saturation", "common", true, "50"),
    WDR(R.string.tapo_g_light, R.string.tapo_wdr, "wide_dynamic", "common", false, "off", TapoChoice("off", R.string.tapo_no), TapoChoice("on", R.string.tapo_yes)),
    WDR_GAIN(R.string.tapo_g_light, R.string.tapo_wdr_gain, "wd_gain", "common", true, "50"),
    DEHAZE(R.string.tapo_g_light, R.string.tapo_dehaze, "dehaze", "common", false, "off", TapoChoice("off", R.string.tapo_no), TapoChoice("on", R.string.tapo_yes)),
    BALANCE(R.string.tapo_g_white, R.string.tapo_balance, "wb_type", "common", false, "auto", TapoChoice("auto", R.string.tapo_auto), TapoChoice("manual", R.string.tapo_manual)),
    RED(R.string.tapo_g_white, R.string.tapo_red, "wb_R_gain", "common", true, "50"),
    GREEN(R.string.tapo_g_white, R.string.tapo_green, "wb_G_gain", "common", true, "50"),
    BLUE(R.string.tapo_g_white, R.string.tapo_blue, "wb_B_gain", "common", true, "50"),
    DAY_NIGHT(R.string.tapo_g_camera, R.string.tapo_day_night, "inf_type", "common", false, null, TapoChoice("auto", R.string.tapo_auto), TapoChoice("off", R.string.tapo_day), TapoChoice("on", R.string.tapo_night)),
    FLIP(R.string.tapo_g_camera, R.string.tapo_flip, "flip_type", "switch", false, null, TapoChoice("off", R.string.tapo_no), TapoChoice("center", R.string.tapo_yes));

    /** The camera may have its own word for "manual". */
    fun shown(v: String) = if (this == BALANCE && v != "auto") "manual" else v
}

/** [refused]: the camera did not keep the last value asked for. */
data class TapoValue(val value: String, val choices: List<TapoChoice>, val waiting: Boolean = false, val refused: Boolean = false)

/**
 * Reads and changes the picture settings of a Tapo camera over the local network (its own HTTPS interface).
 * Same logic as windows/src/tapo_client.cpp.
 */
class TapoClient(
    private val config: IpCamConfig,
    /** On the worker thread; true = the video must be opened again. */
    private val onChange: (Boolean) -> Unit,
) {
    /** What the user is told; the message of any other failure is not made for them. */
    private open class Told(message: String) : IOException(message)
    private class WrongPassword : Told("le mot de passe de la caméra n'ouvre pas ses réglages")
    private class Expired(code: Int) : Told("la caméra a fermé la session (code $code)")

    private val lock = Object()
    private var state = emptyMap<TapoSetting, TapoValue>()
    private val wanted = LinkedHashMap<TapoSetting, String>()       // only the last value of each setting is sent
    private var restore = false
    private var reboot = false
    private var open = false
    private var quit = false
    /** null = fine. */
    @Volatile var error: String? = null
        private set
    /** Empty until read; what the camera does not have is absent. */
    val values get() = synchronized(lock) { state }

    // worker thread only
    private var cnonce = ""
    private var hash = ""
    private var token = ""
    private var seq = 0L
    private lateinit var key: SecretKeySpec
    private lateinit var iv: IvParameterSpec

    init { Thread({ run() }, "tapo").apply { isDaemon = true }.start() }

    /** Connects if needed, and reads the values again. */
    fun open() = synchronized(lock) { open = true; lock.notifyAll() }
    fun close() = synchronized(lock) { quit = true; lock.notifyAll() }

    fun set(s: TapoSetting, value: String) = synchronized(lock) {
        val v = state[s] ?: return@synchronized
        if (v.value == value && !v.refused) return@synchronized
        state = state + (s to v.copy(value = value, waiting = true, refused = false))
        wanted[s] = value
        lock.notifyAll()
    }

    /** Factory values of the picture. */
    fun restore() = order { restore = true }
    /** The camera is away for about a minute. */
    fun reboot() = order { reboot = true }
    private fun order(what: () -> Unit) = synchronized(lock) {
        wanted.clear()                                  // instead of what was still to be sent
        state = state.mapValues { it.value.copy(waiting = false, refused = false) }
        what()
        lock.notifyAll()
    }

    private fun run() {
        var retry = 0L
        var wrong = false
        while (true) {
            var set: Pair<TapoSetting, String>? = null
            var doRestore = false
            var doReboot = false
            synchronized(lock) {
                while (!quit) {
                    val wait = retry - now()
                    val work = !wrong && (open || restore || reboot || wanted.isNotEmpty())
                    if (work && wait <= 0) break
                    if (work) lock.wait(wait) else lock.wait()
                }
                if (quit) return
                if (state.isNotEmpty() && !open) {
                    doRestore = restore
                    doReboot = reboot && !restore
                    if (!doRestore && !doReboot) wanted.entries.first().let { set = it.key to it.value; wanted.remove(it.key) }
                    if (doRestore) restore = false
                    if (doReboot) reboot = false
                }
                open = false
            }
            var reopen = false
            try {
                val s = set
                when {
                    doRestore -> { restoreAll(); readAll() }
                    doReboot -> {
                        call("rebootDevice", obj("system", obj("reboot", "null")))
                        retry = now() + 40_000
                        throw Told(REBOOTING)
                    }
                    s != null -> { apply(s.first, s.second); reopen = s.first == TapoSetting.SIZE }
                    else -> readAll()
                }
                error = null
            } catch (e: Exception) {
                wrong = e is WrongPassword
                retry = maxOf(retry, now() + 5000)
                token = ""
                error = if (e is Told) e.message else NO_ANSWER
                synchronized(lock) {
                    set?.first?.let { k -> state[k]?.let { state = state + (k to it.copy(waiting = false, refused = true)) } }
                    open = !wrong                       // shows again what the camera really has
                }
            }
            if (synchronized(lock) { quit }) return
            onChange(reopen)
        }
    }

    private fun login() {
        token = ""
        cnonce = hex(ByteArray(8).also { SecureRandom().nextBytes(it) })
        fun params() = obj("cnonce", cnonce).put("encrypt_type", "3").put("username", "admin")
        val data = post("/", obj("method", "login").put("params", params()).toString()).optJSONObject("result")?.optJSONObject("data")
        val nonce = data?.optString("nonce").orEmpty()
        val proof = data?.optString("device_confirm").orEmpty()
        if (nonce.isEmpty() || proof.isEmpty()) throw Told("cette caméra ne donne pas accès à ses réglages")
        hash = sha(config.password)
        // Compared here: the camera locks itself after a few wrong passwords, and this way none is ever sent.
        val k = sha(cnonce + hash + nonce)
        if (proof != k + nonce + cnonce) throw WrongPassword()
        val r = post("/", obj("method", "login").put("params", params().put("digest_passwd", sha(hash + cnonce + nonce) + cnonce + nonce)).toString())
        val result = r.optJSONObject("result")
        val stok = result?.optString("stok").orEmpty()
        if (stok.isEmpty()) throw Told("la caméra refuse la connexion (code ${r.optInt("error_code")})")
        seq = result!!.getLong("start_seq")
        key = SecretKeySpec(sha256("lsk$cnonce$nonce$k").copyOf(16), "AES")
        iv = IvParameterSpec(sha256("ivb$cnonce$nonce$k").copyOf(16))
        token = stok
    }

    private fun ask(request: String): JSONObject {
        fun aes(mode: Int, d: ByteArray) = Cipher.getInstance("AES/CBC/PKCS5Padding").run { init(mode, this@TapoClient.key, this@TapoClient.iv); doFinal(d) }
        val body = obj("method", "securePassthrough")
            .put("params", obj("request", Base64.encodeToString(aes(Cipher.ENCRYPT_MODE, request.toByteArray()), Base64.NO_WRAP))).toString()
        val n = seq++
        val r = post("/stok=$token/ds", body, "Seq" to "$n", "Tapo_tag" to sha(sha(hash + cnonce) + body + n))
        val answer = r.optJSONObject("result")?.optString("response").orEmpty()
        if (answer.isNotEmpty()) return JSONObject(String(aes(Cipher.DECRYPT_MODE, Base64.decode(answer, Base64.DEFAULT))))
        if (r.optInt("error_code") == -40401) throw Expired(-40401)
        return r
    }

    /** A session ends by itself after a while: opened again once. */
    private fun request(request: String): JSONObject {
        if (token.isEmpty()) login()
        return try { ask(request) } catch (e: Expired) { login(); ask(request) }
    }

    private fun call(method: String, params: JSONObject): JSONObject {
        val r = request(obj("method", "multipleRequest").put("params", obj("requests", JSONArray().put(obj("method", method).put("params", params)))).toString())
        return r.optJSONObject("result")?.optJSONArray("responses")?.optJSONObject(0) ?: r
    }

    private fun read(place: String): JSONObject {
        val (method, params) = when (place) {
            "common" -> "getLightFrequencyInfo" to obj("image", obj("name", "common"))
            "switch" -> "getRotationStatus" to obj("image", obj("name", JSONArray().put("switch")))
            else -> "getVideoQualities" to obj("video", obj("name", JSONArray().put("main")))
        }
        return find(call(method, params), place) ?: JSONObject()
    }

    private fun readAll() {
        val can = find(call("getVideoCapability", obj("video_capability", obj("name", JSONArray().put("main")))), "main") ?: JSONObject()
        val now = listOf("common", "switch", "main").associateWith { read(it) }
        synchronized(lock) {
            val m = LinkedHashMap<TapoSetting, TapoValue>()
            for (s in TapoSetting.entries) {
                val v = now[s.place]!!.optString(s.key)
                if (v.isEmpty()) continue
                val old = state[s]
                m[s] = TapoValue(if (old?.waiting == true) old.value else s.shown(v), if (s.slider || s.choices.isNotEmpty()) s.choices.toList() else announced(s, can.optJSONArray(s.key + "s")),
                    old?.waiting == true, old?.refused == true)
            }
            if (m.isEmpty()) throw Told("cette caméra ne donne pas ses réglages")
            state = m
        }
    }

    private fun announced(s: TapoSetting, list: JSONArray?) = (0 until (list?.length() ?: 0)).map { list!!.getString(it) }.map { v ->
        TapoChoice(v, 0, when (s) {
            TapoSetting.FRAME_RATE -> ((v.toIntOrNull() ?: 0) and 0xFFFF).toString()      // 65551 = 65536 + 15
            TapoSetting.SIZE -> v.substringAfter('*') + "p"
            else -> v
        })
    }

    private fun send(byName: Boolean, s: TapoSetting, fields: JSONObject): Boolean {
        val body = obj(if (s.place == "main") "video" else "image", obj(s.place, fields))
        val r = if (byName) call(if (s == TapoSetting.DAY_NIGHT) "setDayNightModeConfig" else if (s.place == "switch") "setRotationStatus" else "setLightFrequencyInfo", body)
                else request(body.put("method", "set").toString())
        return r.optInt("error_code") == 0
    }

    private fun apply(s: TapoSetting, value: String) {
        var kept = false
        var now = JSONObject()
        val words = if (s == TapoSetting.BALANCE && value == "manual") listOf("manual", "custom") else listOf(value)
        // Two ways to ask, by firmware and by setting; the named one first where it is known to work.
        val named = s == TapoSetting.DAY_NIGHT || s.place == "switch"
        search@ for (word in words) for (byName in listOf(named, !named)) {
            if (byName && s.place == "main") continue
            if (!send(byName, s, obj(s.key, word))) continue
            for (i in 0 until 4) {                      // the video settings take a moment
                if (i > 0) Thread.sleep(500)
                now = read(s.place)
                kept = now.optString(s.key) == word
                if (synchronized(lock) { quit }) return
                if (kept) break@search
            }
        }
        if (now.length() == 0) now = read(s.place)
        synchronized(lock) {
            if (s in wanted) return                     // already changed again
            state[s]?.let { state = state + (s to TapoValue(s.shown(now.optString(s.key)), it.choices, refused = !kept)) }
        }
    }

    private fun restoreAll() {
        val all = TapoSetting.entries.filter { it.original != null }
        val fields = JSONObject().apply { all.forEach { put(it.key, it.original) } }
        if (!send(false, all[0], fields)) send(true, all[0], fields)
        Thread.sleep(700)
        val now = read("common")                        // what did not follow is sent alone
        all.forEach { if (now.has(it.key) && now.optString(it.key) != it.original) apply(it, it.original!!) }
    }

    private fun post(path: String, body: String, vararg headers: Pair<String, String>): JSONObject {
        val c = URL("https", config.host, path).openConnection(Proxy.NO_PROXY) as HttpsURLConnection
        try {
            c.sslSocketFactory = sockets
            c.setHostnameVerifier { _, _ -> true }
            c.connectTimeout = 5000; c.readTimeout = 8000
            c.instanceFollowRedirects = false
            c.requestMethod = "POST"; c.doOutput = true
            c.setRequestProperty("Content-Type", "application/json")
            c.setRequestProperty("User-Agent", "Tapo CameraClient Android")
            c.setRequestProperty("Connection", "close")
            headers.forEach { (k, v) -> c.setRequestProperty(k, v) }
            val b = body.toByteArray()
            c.setFixedLengthStreamingMode(b.size)
            c.outputStream.use { it.write(b) }
            val s = if (c.responseCode < 400) c.inputStream else c.errorStream ?: throw Told(NO_ANSWER)
            return JSONObject(s.use { String(it.readBytes()) })
        } finally {
            c.disconnect()
        }
    }

    private companion object {
        const val REBOOTING = "La caméra redémarre, environ une minute…"
        const val NO_ANSWER = "la caméra ne répond pas"

        /** The camera signs its own certificate; it proves itself with the password instead, see login(). Only used for it. */
        val sockets by lazy {
            @SuppressLint("CustomX509TrustManager", "TrustAllX509TrustManager")
            val any = object : X509TrustManager {
                override fun checkClientTrusted(chain: Array<X509Certificate>?, type: String?) {}
                override fun checkServerTrusted(chain: Array<X509Certificate>?, type: String?) {}
                override fun getAcceptedIssuers() = emptyArray<X509Certificate>()
            }
            SSLContext.getInstance("TLS").apply { init(null, arrayOf(any), null) }.socketFactory!!
        }

        fun now() = android.os.SystemClock.elapsedRealtime()
        fun obj(k: String, v: Any) = JSONObject().put(k, v)
        fun sha256(s: String) = MessageDigest.getInstance("SHA-256").digest(s.toByteArray())!!
        fun hex(b: ByteArray) = b.joinToString("") { "%02X".format(it) }
        fun sha(s: String) = hex(sha256(s))
        /** The first object with this name, wherever it is: its place changes with the firmware. */
        fun find(o: Any?, name: String): JSONObject? {
            when (o) {
                is JSONObject -> { o.optJSONObject(name)?.let { return it }; o.keys().forEach { k -> find(o.opt(k), name)?.let { return it } } }
                is JSONArray -> for (i in 0 until o.length()) find(o.opt(i), name)?.let { return it }
            }
            return null
        }
    }
}
