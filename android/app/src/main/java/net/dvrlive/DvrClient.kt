package net.dvrlive

import android.util.Log
import java.io.BufferedInputStream
import java.io.DataInputStream
import java.io.EOFException
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import java.util.concurrent.Executors

/**
 * Client for the proprietary protocol of the Swann SWDVR-81250H (DVR5208) on TCP port 9000.
 *
 * Every message: 20-byte little-endian header
 *   u32 magic 0x0ABCDEF0 | u32 cmd | u32 bodyLength | u32 seq | u32 arg (server: status, 200 = OK)
 * followed by bodyLength bytes. See PROTOCOL.md.
 *
 * One TCP connection carries the login and all live streams; each stream is identified by the
 * seq of the request that started it.
 */
class DvrClient(private val config: DvrConfig, private val listener: Listener) {

    interface Listener {
        fun onState(state: State, message: String?)
        fun onStreamInfo(channel: Int, width: Int, height: Int)
        fun onFrame(channel: Int, data: ByteArray, keyFrame: Boolean)
    }

    enum class State { CONNECTING, CONNECTED, DISCONNECTED, AUTH_FAILED }

    private val lock = Any()
    @Volatile private var running = false
    private var thread: Thread? = null
    private var socket: Socket? = null
    private var output: OutputStream? = null
    private var connected = false
    private var nextSeq = 1

    private val wanted = HashSet<Int>()               // channels the UI wants to see
    private val seqToChannel = HashMap<Int, Int>()
    private val channelToSeq = HashMap<Int, Int>()
    private val partial = HashMap<Int, Partial>()     // seq -> frame being reassembled

    private val writer = Executors.newSingleThreadExecutor { r -> Thread(r, "dvr-writer") }

    private class Partial(val buf: ByteArray, var have: Int, val key: Boolean)

    fun start() {
        if (running) return
        running = true
        thread = Thread({ runLoop() }, "dvr-reader").apply { start() }
    }

    fun stop() {
        running = false
        closeSocket()
        thread?.interrupt()
        writer.shutdownNow()
    }

    /** Starts (or restarts, to get a key frame right away) the live stream of a channel. */
    fun startChannel(channel: Int) {
        synchronized(lock) {
            wanted.add(channel)
            requestedAt = System.nanoTime()
            if (connected) requestStart(channel)
        }
    }

    fun stopChannel(channel: Int) {
        synchronized(lock) {
            wanted.remove(channel)
            if (connected) requestStop(channel)
        }
    }

    // ---- requests (called with lock held) ----

    private fun requestStart(channel: Int) {
        if (channelToSeq.containsKey(channel)) requestStop(channel)
        val seq = nextSeq++
        seqToChannel[seq] = channel
        channelToSeq[channel] = seq
        send(CMD_LIVE_START, seq, 0, liveBody(channel, seq))
    }

    private fun requestStop(channel: Int) {
        val seq = channelToSeq.remove(channel) ?: return
        seqToChannel.remove(seq)
        partial.remove(seq)
        send(CMD_LIVE_STOP, seq, 0, liveBody(channel, seq))
    }

    /**
     * u32 channel, u32 stream handle, 8 bytes 0. The handle must be unique per stream on the
     * connection: with the same handle, each new request replaces the previous stream. We use
     * the request's seq (never 0), and send the same handle to stop it.
     */
    private fun liveBody(channel: Int, handle: Int): ByteArray =
        ByteBuffer.allocate(16).order(ByteOrder.LITTLE_ENDIAN).putInt(channel).putInt(handle).array()

    private fun send(cmd: Int, seq: Int, arg: Int, body: ByteArray) {
        val out = output ?: return
        val msg = ByteBuffer.allocate(HEADER + body.size).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(MAGIC).putInt(cmd).putInt(body.size).putInt(seq).putInt(arg)
            .put(body).array()
        writer.execute {
            try {
                out.write(msg); out.flush()
            } catch (e: Exception) {
                Log.w(TAG, "write failed", e)
                closeSocket()
            }
        }
    }

    // ---- connection loop ----

    private fun runLoop() {
        var backoff = 500L
        while (running) {
            listener.onState(State.CONNECTING, null)
            try {
                val s = Socket()
                s.tcpNoDelay = true
                s.receiveBufferSize = 1 shl 20
                s.connect(InetSocketAddress(config.host, config.port), 5000)
                s.soTimeout = 10000
                synchronized(lock) { socket = s; output = s.getOutputStream() }
                val input = DataInputStream(BufferedInputStream(s.getInputStream(), 256 * 1024))

                if (!login(input)) {
                    listener.onState(State.AUTH_FAILED, "Identifiant ou mot de passe refusé")
                    closeSocket()
                    sleep(10000)
                    continue
                }
                synchronized(lock) {
                    connected = true
                    seqToChannel.clear(); channelToSeq.clear(); partial.clear()
                    for (ch in wanted) requestStart(ch)
                }
                listener.onState(State.CONNECTED, null)
                backoff = 500L
                readLoop(input)
            } catch (e: Exception) {
                if (running) Log.w(TAG, "connection error", e)
                if (running) listener.onState(State.DISCONNECTED, e.message ?: e.javaClass.simpleName)
            } finally {
                synchronized(lock) { connected = false }
                closeSocket()
            }
            sleep(backoff)
            backoff = (backoff * 2).coerceAtMost(5000L)
        }
    }

    private fun login(input: DataInputStream): Boolean {
        val body = ByteArray(LOGIN_BODY)
        hashField(config.user).copyInto(body, 0)
        hashField(config.password).copyInto(body, 32)
        synchronized(lock) { send(CMD_LOGIN, 0, 0, body) }
        val h = readHeader(input)
        input.skipFully(h.length)
        return h.cmd == CMD_LOGIN && h.arg == STATUS_OK
    }

    /** The DVR expects uppercase hex MD5, truncated to 31 chars + NUL in a 32-byte field. */
    private fun hashField(s: String): ByteArray {
        val md5 = MessageDigest.getInstance("MD5").digest(s.toByteArray(Charsets.UTF_8))
        val hex = md5.joinToString("") { "%02X".format(it) }.substring(0, 31)
        return hex.toByteArray(Charsets.US_ASCII).copyOf(32)
    }

    private class Header(val cmd: Int, val length: Int, val seq: Int, val arg: Int)

    private val headerBuf = ByteArray(HEADER)
    private var requestedAt = 0L                      // last time a channel was requested (lock held)

    private fun readHeader(input: DataInputStream): Header {
        input.readFully(headerBuf)
        val b = ByteBuffer.wrap(headerBuf).order(ByteOrder.LITTLE_ENDIAN)
        if (b.getInt(0) != MAGIC) throw IllegalStateException("bad magic")
        val len = b.getInt(8)
        if (len < 0 || len > 4 * 1024 * 1024) throw IllegalStateException("bad length $len")
        return Header(b.getInt(4), len, b.getInt(12), b.getInt(16))
    }

    /**
     * Waits for the next message. A long silence means a dead connection, but only while a camera is
     * requested: with only the IP camera on screen, the DVR has nothing to send.
     */
    private fun waitData(input: DataInputStream) {
        while (true) {
            input.mark(1)
            try {
                if (input.read() < 0) throw EOFException()
                input.reset()
                return
            } catch (e: SocketTimeoutException) {
                val idle = synchronized(lock) { wanted.isEmpty() || System.nanoTime() - requestedAt < 10_000_000_000L }
                if (!running || !idle) throw e
            }
        }
    }

    private fun readLoop(input: DataInputStream) {
        var body = ByteArray(64 * 1024)
        while (running) {
            waitData(input)
            val h = readHeader(input)
            if (h.length > body.size) body = ByteArray(h.length)
            input.readFully(body, 0, h.length)
            when (h.cmd) {
                CMD_LIVE_START -> if (h.length > 16) onVideo(h.seq, body, h.length)
                CMD_STREAM_INFO -> if (h.length >= 16) {
                    val b = ByteBuffer.wrap(body, 0, h.length).order(ByteOrder.LITTLE_ENDIAN)
                    val ch = synchronized(lock) { seqToChannel[h.seq] }
                    if (ch != null) listener.onStreamInfo(ch, b.getInt(8), b.getInt(12))
                }
                // 0x5b / 0x5c etc.: status pushes, ignored.
            }
        }
    }

    /**
     * Video message body: 24-byte frame header then H.264 Annex-B data.
     *   [0..3] "Nkdc" (N = channel digit, k = '0' key frame / '1' P frame) [4..7] "H264"
     *   u32 dataLength | u32 extLength (8 on key frames) | u32 timestamp (us) | u32 0
     *   extLength extra bytes, then dataLength bytes, padded to 8.
     * Big frames continue in following messages with the same seq and no frame header.
     */
    private fun onVideo(seq: Int, body: ByteArray, len: Int) {
        val channel: Int
        val p: Partial?
        synchronized(lock) {
            channel = seqToChannel[seq] ?: return
            p = partial[seq]
        }
        if (p != null && isFrameHeader(body, len)) {
            // The DVR gave up on the unfinished frame and started a new one: drop the partial one
            // (the decoder notices the missing frame and waits for the next key frame).
            synchronized(lock) { partial.remove(seq) }
        } else if (p != null) {
            val n = minOf(len, p.buf.size - p.have)
            System.arraycopy(body, 0, p.buf, p.have, n)
            p.have += n
            if (p.have >= p.buf.size) {
                synchronized(lock) { partial.remove(seq) }
                listener.onFrame(channel, p.buf, p.key)
            }
            return
        }
        if (!isFrameHeader(body, len)) return
        val b = ByteBuffer.wrap(body, 0, len).order(ByteOrder.LITTLE_ENDIAN)
        val dataLen = b.getInt(8)
        val ext = b.getInt(12)
        if (dataLen <= 0 || dataLen > 4 * 1024 * 1024 || ext < 0 || ext > 1024) return
        val key = body[1] == '0'.code.toByte()
        val start = 24 + ext
        val avail = (len - start).coerceAtLeast(0)
        val frame = ByteArray(dataLen)
        val n = minOf(avail, dataLen)
        System.arraycopy(body, start, frame, 0, n)
        if (n >= dataLen) {
            listener.onFrame(channel, frame, key)
        } else {
            synchronized(lock) { partial[seq] = Partial(frame, n, key) }
        }
    }

    /** "Nkdc" + "H264": N = channel digit, k = '0' for a key frame. */
    private fun isFrameHeader(b: ByteArray, len: Int) = len >= 24 &&
        b[2] == 'd'.code.toByte() && b[3] == 'c'.code.toByte() && b[4] == 'H'.code.toByte() &&
        b[5] == '2'.code.toByte() && b[6] == '6'.code.toByte() && b[7] == '4'.code.toByte()

    private fun closeSocket() {
        synchronized(lock) {
            try { socket?.close() } catch (_: Exception) {}
            socket = null
            output = null
            connected = false
        }
    }

    private fun sleep(ms: Long) {
        try { Thread.sleep(ms) } catch (_: InterruptedException) {}
    }

    private fun DataInputStream.skipFully(n: Int) {
        var left = n
        while (left > 0) {
            val s = skipBytes(left)
            if (s <= 0) { if (read() < 0) throw EOFException(); left-- } else left -= s
        }
    }

    companion object {
        private const val TAG = "DvrClient"
        const val MAGIC = 0x0ABCDEF0
        const val HEADER = 20
        const val CMD_LOGIN = 0x01
        const val CMD_LIVE_START = 0x03
        const val CMD_LIVE_STOP = 0x04
        const val CMD_STREAM_INFO = 0x06
        const val STATUS_OK = 200
        const val LOGIN_BODY = 1792
    }
}

data class DvrConfig(
    val host: String,
    val port: Int,
    val user: String,
    val password: String,
    val channels: Int,
    /** Channels (0-based) the user turned off: never requested, so they use no bandwidth. */
    val disabled: Set<Int> = emptySet(),
) {
    override fun toString() = "DvrConfig"   // never lets the password reach a log
}
