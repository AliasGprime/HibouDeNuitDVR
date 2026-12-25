package net.dvrlive

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.os.SystemClock
import android.util.Log
import android.view.MotionEvent
import android.view.View
import org.json.JSONObject
import java.io.DataInputStream
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.ByteBuffer
import java.nio.ByteOrder

/** [command]: name in the camera's protocol ("ZoomTile" is its own spelling). */
enum class PtzMove(val command: String, val label: Int) {
    UP("DirectionUp", R.string.ptz_up), DOWN("DirectionDown", R.string.ptz_down),
    // Seen on the real camera: the protocol names the way the picture slides, not the way the camera turns.
    LEFT("DirectionRight", R.string.ptz_left), RIGHT("DirectionLeft", R.string.ptz_right),
    ZOOM_IN("ZoomTile", R.string.ptz_zoom_in), ZOOM_OUT("ZoomWide", R.string.ptz_zoom_out),
}

/**
 * Turns and zooms a XiongMai IP camera over the local network (its native protocol, TCP 34567).
 * The camera moves from move(x) until move(null). Same logic as windows/src/ptz_client.cpp.
 */
class PtzClient(
    private val config: IpCamConfig,
    /** On the worker thread; null = working again. */
    private val onError: (String?) -> Unit,
) {
    private val lock = Object()
    private var want: PtzMove? = null          // what the user holds now
    private var tap: PtzMove? = null           // last press the worker has not seen yet
    private var tapAt = 0L
    private var ready = false
    private var quit = false

    // Worker thread only.
    private var refused = false                // wrong password: never tried again
    private var answers = false                // this camera acknowledges the moves
    private var socket: Socket? = null
    private var input: DataInputStream? = null
    private var session = 0
    private var seq = 0

    init { Thread({ run() }, "ptz").start() }

    /** Never blocks; a quick tap gives a small step. */
    fun move(m: PtzMove?) = synchronized(lock) {
        if (m != want) {
            want = m
            if (m != null) { tap = m; tapAt = SystemClock.elapsedRealtime() }
            lock.notifyAll()
        }
    }

    /** On: stay logged in, so that a press acts at once. */
    fun ready(on: Boolean) = synchronized(lock) { if (on != ready) { ready = on; lock.notifyAll() } }

    /** Stops the camera if it is moving, then hangs up (in the background). */
    fun close() = synchronized(lock) { quit = true; lock.notifyAll() }

    private class AuthError : IOException("identifiant ou mot de passe refusé")

    private fun quitting() = synchronized(lock) { quit }

    private fun run() {
        var moving: PtzMove? = null
        var startedAt = 0L
        var usedAt = 0L
        var retryAt = 0L
        var stopFailures = 0
        while (true) {
            var next: PtzMove? = null
            var pressedAt = 0L
            var stayReady = false
            var early = false
            var repeat = false
            val work = synchronized(lock) {
                fun work() = quit || tap != null || want != moving
                fun early() = ready && socket == null && !refused && SystemClock.elapsedRealtime() >= retryAt
                if (moving == PtzMove.ZOOM_IN || moving == PtzMove.ZOOM_OUT) {
                    // The real camera zooms one step per command: while the button is held, it is repeated.
                    while (!work()) {
                        val left = startedAt + ZOOM_REPEAT - SystemClock.elapsedRealtime()
                        if (left <= 0) { repeat = true; break }
                        lock.wait(left)
                    }
                } else if (!work() && !early()) lock.wait(5000)
                stayReady = ready; early = !work() && early()
                if (quit) { tap = null; want = null }
                if (quit && moving == null) null
                else (repeat || work()).also { if (it) { next = tap ?: want; pressedAt = tapAt; tap = null } }
            } ?: break
            if (!work) {
                if (early) {
                    // Log in before the first press. A failure is only shown if the user then presses.
                    try { connect(); usedAt = SystemClock.elapsedRealtime() }
                    catch (_: AuthError) { disconnect(); refused = true }
                    catch (_: Exception) { disconnect(); retryAt = SystemClock.elapsedRealtime() + 15_000 }
                    continue
                }
                // Idle: hang up after a while (the camera would do it), unless moves are expected or going on.
                if (socket == null || SystemClock.elapsedRealtime() - usedAt < 10_000) continue
                if (moving == null && !stayReady) disconnect()
                else try {
                    send(KEEP_ALIVE, JSONObject().put("Name", "KeepAlive").put("SessionID", sessionName()))
                    if (moving == null) reply(KEEP_ALIVE, 250) // also notices a closed connection
                    usedAt = SystemClock.elapsedRealtime()
                } catch (_: IOException) { disconnect() }     // the stop will reconnect
                continue
            }
            var report = false
            var error: String? = null
            try {
                val m = moving
                if (m != null && (m != next || repeat)) {
                    sleepUntil(startedAt + 200)                // a tap still moves a little
                    command(m, false)
                    moving = null
                    stopFailures = 0
                }
                val n = next
                if (n != null && n != moving) {
                    if (refused) throw AuthError()
                    if (socket == null) connect()
                    val held = synchronized(lock) { want == n && !quit }
                    // Released long ago (slow connection): too late to move.
                    if (held || SystemClock.elapsedRealtime() - pressedAt < 1500) {
                        moving = n                             // before sending: if in doubt, a stop will follow
                        startedAt = SystemClock.elapsedRealtime()
                        command(n, true)
                    }
                    report = !repeat
                }
                usedAt = SystemClock.elapsedRealtime()
            } catch (e: Exception) {
                Log.w(TAG, "command failed: ${e.javaClass.simpleName}")
                disconnect()
                report = true
                error = if (e is AuthError || e is Refusal) e.message else "la caméra ne répond pas"
                if (e is AuthError) { refused = true; moving = null }
                // The camera may still be turning: reconnect to stop it, a few times.
                else if (moving != null && ++stopFailures > (if (quitting()) 1 else 3)) { moving = null; stopFailures = 0 }
                if (moving != null) {
                    Thread.sleep(300)
                    try { connect() } catch (_: Exception) { disconnect() }
                }
                synchronized(lock) { want = null }             // needs a new press
            }
            if (report && !quitting()) onError(error)
        }
        disconnect()
    }

    private fun sleepUntil(t: Long) { val d = t - SystemClock.elapsedRealtime(); if (d > 0) Thread.sleep(d) }

    private fun disconnect() {
        try { socket?.close() } catch (_: IOException) {}
        socket = null; input = null
    }

    private fun connect() {
        disconnect()
        session = 0; seq = 0
        val s = Socket()
        socket = s
        s.tcpNoDelay = true
        s.connect(InetSocketAddress(config.host, PORT), 2500)
        input = DataInputStream(s.getInputStream())
        send(LOGIN, JSONObject().put("EncryptType", "MD5").put("LoginType", "DVRIP-Web")
            .put("PassWord", IpCamClient.xmPasswordHash(config.password)).put("UserName", config.user))
        val r = reply(LOGIN, 4000) ?: throw SocketTimeoutException()
        if (!ok(r)) throw AuthError()
    }

    private fun sessionName() = "0x%08X".format(session)
    private fun ok(r: JSONObject) = r.optInt("Ret") in intArrayOf(100, 515)

    /** Header: FF 00 00 00 | u32 session | u32 sequence | 2 bytes | u16 message | u32 length, then JSON. */
    private fun send(msg: Int, json: JSONObject) {
        val out = socket?.getOutputStream() ?: throw IOException("not connected")
        val body = json.toString().toByteArray()
        val b = ByteBuffer.allocate(22 + body.size).order(ByteOrder.LITTLE_ENDIAN)
        b.putInt(0xFF).putInt(session).putInt(seq++).putShort(0).putShort(msg.toShort()).putInt(body.size + 2)
        b.put(body).put('\n'.code.toByte()).put(0)
        out.write(b.array())
        out.flush()
    }

    /** Null: nothing came in time. */
    private fun reply(msg: Int, ms: Int): JSONObject? {
        val s = socket ?: throw IOException("not connected")
        val i = input ?: throw IOException("not connected")
        val end = SystemClock.elapsedRealtime() + ms
        while (true) {
            val h = ByteArray(20)
            s.soTimeout = (end - SystemClock.elapsedRealtime()).toInt().coerceAtLeast(1)
            val first = try { i.read() } catch (_: SocketTimeoutException) { return null }
            if (first < 0) throw IOException("closed")
            s.soTimeout = 2000                                 // the rest of a started message follows at once
            i.readFully(h, 1, 19)
            val b = ByteBuffer.wrap(h).order(ByteOrder.LITTLE_ENDIAN)
            val id = b.getShort(14).toInt() and 0xffff
            val len = b.getInt(16)
            if (first != 0xFF || len !in 0..(1 shl 20)) throw IOException("bad answer")
            val body = ByteArray(len).also { i.readFully(it) }
            if (id != msg + 1 && !(msg == LOGIN && id == LOGIN)) continue    // older answer, alarm…
            if (msg == LOGIN) session = b.getInt(4)
            return try { JSONObject(String(body).trim('\u0000', '\n', ' ')) } catch (_: org.json.JSONException) { JSONObject() }
        }
    }

    private fun command(m: PtzMove, start: Boolean) {
        val p = JSONObject()
            .put("AUX", JSONObject().put("Number", 0).put("Status", "On"))
            .put("Channel", 0).put("MenuOpts", "Enter")
            .put("POINT", JSONObject().put("bottom", 0).put("left", 0).put("right", 0).put("top", 0))
            .put("Pattern", "SetBegin")
            .put("Preset", if (start) 65535 else -1)           // 65535 starts a move that lasts until -1
            .put("Step", 5).put("Tour", 0)
        send(PTZ, JSONObject().put("Name", "OPPTZControl").put("SessionID", sessionName())
            .put("OPPTZControl", JSONObject().put("Command", m.command).put("Parameter", p)))
        // Do not delay the stop while starting; a stop must be confirmed (if this camera ever answers).
        val r = reply(PTZ, if (start || !answers) 250 else 1500)
        if (r != null) {
            answers = true
            if (start && !ok(r)) throw Refusal("mouvement refusé (code ${r.optInt("Ret")})")
        } else if (!start && answers) throw Refusal("arrêt non confirmé par la caméra")
    }

    private class Refusal(message: String) : IOException(message)

    companion object {
        private const val TAG = "Ptz"
        private const val PORT = 34567
        private const val ZOOM_REPEAT = 250L
        private const val LOGIN = 1000
        private const val KEEP_ALIVE = 1006
        private const val PTZ = 1400
    }
}

/** Button held to move the camera. */
class PtzButton(context: Context, private val move: PtzMove, private val hold: (PtzMove?) -> Unit) : View(context) {
    private val back = Paint(Paint.ANTI_ALIAS_FLAG)
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE; color = Color.WHITE; strokeCap = Paint.Cap.ROUND; strokeJoin = Paint.Join.ROUND
    }

    init { contentDescription = context.getString(move.label); isClickable = true }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> { isPressed = true; hold(move) }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { isPressed = false; hold(null) }
        }
        invalidate()
        return true
    }

    /** Screen readers click instead of holding: a small step. */
    override fun performClick(): Boolean { super.performClick(); hold(move); hold(null); return true }

    override fun onDraw(c: Canvas) {
        val w = width.toFloat(); val x = w / 2; val y = height / 2f
        back.color = if (isPressed) Color.argb(230, 92, 168, 255) else Color.argb(130, 0, 0, 0)
        c.drawRoundRect(0f, 0f, w, height.toFloat(), w * .16f, w * .16f, back)
        stroke.strokeWidth = w * .06f
        val k = w * .2f; val h = k / 2
        if (move == PtzMove.ZOOM_IN || move == PtzMove.ZOOM_OUT) {
            c.drawLine(x - k, y, x + k, y, stroke)
            if (move == PtzMove.ZOOM_IN) c.drawLine(x, y - k, x, y + k, stroke)
            return
        }
        c.save()
        c.rotate(when (move) { PtzMove.RIGHT -> 90f; PtzMove.DOWN -> 180f; PtzMove.LEFT -> 270f; else -> 0f }, x, y)
        c.drawPath(Path().apply { moveTo(x - k, y + h); lineTo(x, y - h); lineTo(x + k, y + h) }, stroke)
        c.restore()
    }
}
