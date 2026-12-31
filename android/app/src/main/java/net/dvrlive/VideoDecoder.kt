package net.dvrlive

import android.media.MediaCodec
import android.media.MediaFormat
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.util.Log
import android.view.Surface

/**
 * Hardware H.264 or H.265 decoder that renders each frame to the surface as soon as it is decoded.
 * No jitter buffer: latency is network + decode only. If frames pile up (decoder slower than
 * the stream), the backlog is dropped and decoding resumes at the next key frame.
 * A missing frame (lost by the DVR or the network) would make the decoder show black until the
 * next key frame: such gaps are detected and the last good picture stays on screen instead.
 */
class VideoDecoder(
    surface: Surface,
    width: Int,
    height: Int,
    forceSoftware: Boolean = false,
    val h265: Boolean = false,
    crop: Boolean = false,
    /** Turns the picture clockwise. */
    degrees: Int = 0,
    /** Size of the decoded pictures (called on the decoder thread). */
    private val onSize: ((Int, Int) -> Unit)? = null,
    /** Called (on the decoder thread) if the codec fails after starting, e.g. hardware out of resources. */
    private val onFatalError: ((VideoDecoder) -> Unit)? = null,
) {

    private val thread = HandlerThread("decoder").apply { start() }
    private val codec: MediaCodec
    /** Name of the decoder in use (hardware first, software if the hardware refused). */
    val codecName: String
    private val freeInputs = ArrayDeque<Int>()
    private val pending = ArrayDeque<Pair<ByteArray, Boolean>>()
    private var released = false
    private var failed = false
    private var waitingForKey = true
    private val gapDetector = H264GapDetector()
    private var pts = 0L

    /** Cuts the edges of the picture to fill the surface, instead of stretching it. */
    var crop = crop
        set(value) = synchronized(this) { field = value; applyScaling() }

    /** Called with the lock held; the codec forgets it when its output format changes. */
    private fun applyScaling() {
        if (released) return
        try {
            codec.setVideoScalingMode(if (crop) MediaCodec.VIDEO_SCALING_MODE_SCALE_TO_FIT_WITH_CROPPING
                                      else MediaCodec.VIDEO_SCALING_MODE_SCALE_TO_FIT)
        } catch (e: IllegalStateException) {
            Log.w(TAG, "scaling mode", e)
        }
    }

    @Volatile var renderedFrames = 0L
        private set
    @Volatile var receivedBytes = 0L
        private set
    @Volatile var receivedFrames = 0L
        private set
    @Volatile var droppedFrames = 0L
        private set
    /** Number of times a missing frame was detected (decoding then waits for the next key frame). */
    @Volatile var gaps = 0L
        private set

    init {
        val mime = if (h265) MediaFormat.MIMETYPE_VIDEO_HEVC else MediaFormat.MIMETYPE_VIDEO_AVC
        val format = MediaFormat.createVideoFormat(mime, width, height)
        // An IP camera's key pictures (up to 4K) are far larger than the DVR's.
        format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, if (width > 1000) 4 * 1024 * 1024 else 1024 * 1024)
        format.setInteger(MediaFormat.KEY_PRIORITY, 0) // real-time
        if (degrees != 0) format.setInteger(MediaFormat.KEY_ROTATION, degrees)
        if (Build.VERSION.SDK_INT >= 30) format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
        val handler = Handler(thread.looper)
        // The phone's hardware decoder accepts a limited number of simultaneous instances
        // (7 on a Pixel 7 Pro); beyond that, fall back to Android's software decoder.
        var chosen: MediaCodec? = null
        var lastError: Exception? = null
        val candidates = if (h265) listOf(null, "c2.android.hevc.decoder", "OMX.google.hevc.decoder")
            else listOf(null, "c2.android.avc.decoder", "OMX.google.h264.decoder")
        for (name in if (forceSoftware) candidates.drop(1) else candidates) {
            var c: MediaCodec? = null
            try {
                c = if (name == null) MediaCodec.createDecoderByType(mime) else MediaCodec.createByCodecName(name)
                c.setCallback(callback, handler)
                c.configure(format, surface, null, 0)
                c.start()
                chosen = c
                break
            } catch (e: Exception) {
                Log.w(TAG, "decoder ${name ?: "default"} unavailable: ${e.message}")
                lastError = e
                try { c?.release() } catch (_: Exception) {}
            }
        }
        codec = chosen ?: run { thread.quitSafely(); throw lastError ?: IllegalStateException("no decoder") }
        codecName = codec.name
        Log.i(TAG, "using $codecName")
    }

    private val callback: MediaCodec.Callback
        get() = object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(mc: MediaCodec, index: Int) {
                synchronized(this@VideoDecoder) {
                    if (released) return
                    freeInputs.addLast(index)
                    feed()
                }
            }

            override fun onOutputBufferAvailable(mc: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
                synchronized(this@VideoDecoder) {
                    if (released) return
                    try {
                        mc.releaseOutputBuffer(index, true) // render now
                        renderedFrames++
                    } catch (e: IllegalStateException) {
                        Log.w(TAG, "release output", e)
                    }
                }
            }

            override fun onError(mc: MediaCodec, e: MediaCodec.CodecException) {
                Log.e(TAG, "codec error (${mc.name})", e)
                if (!e.isTransient) {
                    val first = synchronized(this@VideoDecoder) { !released && !failed.also { failed = true } }
                    if (first) onFatalError?.invoke(this@VideoDecoder)
                }
            }

            override fun onOutputFormatChanged(mc: MediaCodec, format: MediaFormat) {
                synchronized(this@VideoDecoder) { applyScaling() }
                fun v(key: String) = if (format.containsKey(key)) format.getInteger(key) else null
                val w = v("crop-right")?.let { it - (v("crop-left") ?: 0) + 1 } ?: v(MediaFormat.KEY_WIDTH) ?: return
                val h = v("crop-bottom")?.let { it - (v("crop-top") ?: 0) + 1 } ?: v(MediaFormat.KEY_HEIGHT) ?: return
                onSize?.invoke(w, h)
            }
        }

    fun submit(data: ByteArray, keyFrame: Boolean) {
        synchronized(this) {
            if (released) return
            receivedFrames++
            receivedBytes += data.size
            if (!h265 && gapDetector.check(data) == H264GapDetector.Result.GAP && !waitingForKey) {
                gaps++
                Log.w(TAG, "missing frame, waiting for next key frame")
                waitingForKey = true
            }
            if (waitingForKey) {
                if (!keyFrame) { droppedFrames++; return }
                waitingForKey = false
            }
            if (pending.size >= MAX_BACKLOG) {
                droppedFrames += pending.size
                Log.w(TAG, "decoder backlog ${pending.size}, dropping until next key frame")
                pending.clear()
                if (!keyFrame) { waitingForKey = true; droppedFrames++; return }
            }
            pending.addLast(data to keyFrame)
            feed()
        }
    }

    /** Called with the lock held. */
    private fun feed() {
        while (freeInputs.isNotEmpty() && pending.isNotEmpty()) {
            val index = freeInputs.removeFirst()
            val (data, key) = pending.removeFirst()
            try {
                val buf = codec.getInputBuffer(index)
                if (buf == null || data.size > buf.capacity()) {
                    // Never lose an input slot: give it back and drop this frame.
                    Log.w(TAG, "frame ${data.size} B does not fit input buffer ${buf?.capacity()}")
                    freeInputs.addFirst(index)
                    droppedFrames++
                    // Any lost frame breaks the following ones: resume at the next key frame.
                    waitingForKey = true
                    pending.clear()
                    continue
                }
                buf.clear()
                buf.put(data)
                pts += 33_333
                codec.queueInputBuffer(index, 0, data.size, pts,
                    if (key) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0)
            } catch (e: IllegalStateException) {
                Log.w(TAG, "queue input", e)
            }
        }
    }

    fun release() {
        synchronized(this) {
            if (released) return
            released = true
            pending.clear()
            freeInputs.clear()
        }
        try { codec.stop() } catch (_: Exception) {}
        try { codec.release() } catch (_: Exception) {}
        thread.quitSafely()
    }

    companion object {
        private const val TAG = "VideoDecoder"
        private const val MAX_BACKLOG = 10 // ~330 ms at 30 fps
    }
}
