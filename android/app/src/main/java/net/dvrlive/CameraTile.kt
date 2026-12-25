package net.dvrlive

import android.content.Context
import android.graphics.Color
import android.view.Gravity
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.widget.FrameLayout
import android.widget.TextView
import kotlin.math.roundToInt

/**
 * One camera: a SurfaceView kept at the video's aspect ratio, with a label and an FPS counter.
 * The decoder lives exactly as long as the surface; when the surface appears the channel's
 * stream is (re)started so it begins with a key frame and shows an image immediately.
 */
class CameraTile(
    context: Context,
    val channel: Int,
    private val callbacks: Callbacks,
) : FrameLayout(context) {

    interface Callbacks {
        fun onTileSurfaceReady(tile: CameraTile)
        fun onTileSurfaceGone(tile: CameraTile)
    }

    @Volatile var decoder: VideoDecoder? = null
        private set

    var videoWidth = if (channel == IP_CAMERA) 1920 else 352
        private set
    var videoHeight = if (channel == IP_CAMERA) 1080 else 240
        private set
    /** Size of the decoded pictures. */
    private var pictureWidth = videoWidth
    private var pictureHeight = videoHeight

    var pictureFormat = PictureFormat.ORIGINAL
        set(value) {
            field = value
            decoder?.crop = value.crop
            surfaceView.requestLayout()
        }
    private var lastCount = 0L
    private var lastReceived = 0L
    private var decoderFailed = false
    /** The IP camera is widescreen, and its video format is only known once connected. */
    private val ip = channel == IP_CAMERA
    private var forceSoftware = false
    /** True while the tile is on screen and able to show pictures. */
    var surfaceReady = false
        private set

    private val surfaceView = object : SurfaceView(context) {
        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
            val w = MeasureSpec.getSize(widthMeasureSpec)
            val h = MeasureSpec.getSize(heightMeasureSpec)
            // Analog 4:3 cameras sent in a CIF frame: display at 4:3.
            val aspect = if (ip) 16f / 9f else DISPLAY_ASPECT
            val (bw, bh) = pictureFormat.box(aspect, w.toFloat(), h.toFloat())
            // When the edges are cut, the system assumes square pixels, which these pictures do not
            // always have (352x240 shown at 4:3): measured as if they were, then scaled to the right width.
            val k = if (pictureFormat.crop) aspect * pictureHeight / pictureWidth else 1f
            if (scaleX != k) scaleX = k
            setMeasuredDimension((bw / k).roundToInt(), bh.roundToInt())
        }
    }

    private val label = TextView(context).apply {
        setTextColor(Color.WHITE)
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 12f
        setPadding(12, 6, 12, 6)
        text = cameraName(context, channel)
    }

    private val fps = TextView(context).apply {
        setTextColor(Color.rgb(160, 255, 160))
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 11f
        setPadding(12, 6, 12, 6)
    }

    /** Connection problem of this camera alone (the DVR's own state covers the whole screen). */
    private val status = TextView(context).apply {
        setTextColor(Color.WHITE)
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 13f
        gravity = Gravity.CENTER
        setPadding(16, 8, 16, 8)
        visibility = View.GONE
    }

    init {
        setBackgroundColor(Color.BLACK)
        addView(surfaceView, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT, Gravity.CENTER))
        addView(label, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.START))
        addView(fps, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.END))
        addView(status, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.CENTER))

        surfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                surfaceReady = true
                forceSoftware = false
                if (ip) callbacks.onTileSurfaceReady(this@CameraTile)   // the decoder follows, see setCodec
                else openDecoder(holder)
            }

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

            override fun surfaceDestroyed(holder: SurfaceHolder) {
                surfaceReady = false
                callbacks.onTileSurfaceGone(this@CameraTile)
                decoder?.release()
                decoder = null
                decoderFailed = false
            }
        })
    }

    private fun openDecoder(holder: SurfaceHolder, h265: Boolean = false, restart: Boolean = true) {
        decoder?.release()
        decoder = try {
            VideoDecoder(holder.surface, videoWidth, videoHeight, forceSoftware, h265, pictureFormat.crop,
                { w, h -> post { setPictureSize(w, h) } }) { failed ->
                // Hardware decoder failed after starting (out of resources): retry in software.
                post {
                    if (decoder === failed && holder.surface.isValid) {
                        forceSoftware = true
                        openDecoder(holder, h265)
                    }
                }
            }
        } catch (e: Exception) {
            null
        }
        decoderFailed = decoder == null
        lastCount = 0; lastReceived = 0
        // (Re)start the stream so the new decoder begins with a key frame.
        if (decoder != null && restart) callbacks.onTileSurfaceReady(this)
    }

    /** IP camera: opens the decoder for the announced format, unless it is already the right one. */
    fun setCodec(h265: Boolean) {
        if (surfaceReady && decoder?.h265 != h265) openDecoder(surfaceView.holder, h265, restart = false)
    }

    fun setStatus(text: String?) {
        status.text = text
        status.visibility = if (text == null) View.GONE else View.VISIBLE
    }

    private fun setPictureSize(width: Int, height: Int) {
        if (width <= 0 || height <= 0 || width == pictureWidth && height == pictureHeight) return
        pictureWidth = width; pictureHeight = height
        surfaceView.requestLayout()
    }

    fun setStreamSize(width: Int, height: Int) {
        videoWidth = width; videoHeight = height
    }

    /** Called once per second by the activity. */
    fun updateFps() {
        val d = decoder ?: run { fps.text = if (decoderFailed) context.getString(R.string.decoder_error) else ""; return }
        val n = d.renderedFrames
        val r = d.receivedFrames
        val shown = (n - lastCount).toInt()
        val got = (r - lastReceived).toInt()
        fps.text = if (got - shown > 2) context.getString(R.string.fps_label_rx, shown, got)
                   else context.getString(R.string.fps_label, shown)
        lastCount = n
        lastReceived = r
    }

    /** The FPS counter is hidden while the layout is edited (the × button sits there). */
    fun setFpsVisible(visible: Boolean) {
        fps.visibility = if (visible) View.VISIBLE else View.INVISIBLE
    }

    fun setOverlaysVisible(visible: Boolean) {
        val v = if (visible) View.VISIBLE else View.GONE
        label.visibility = v; fps.visibility = v
    }

    companion object {
        const val DISPLAY_ASPECT = 4f / 3f

        fun cameraName(context: Context, channel: Int): String =
            if (channel == IP_CAMERA) context.getString(R.string.ip_camera) else context.getString(R.string.camera_label, channel + 1)
    }
}
