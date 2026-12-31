package net.dvrlive

import android.content.Context
import android.graphics.Color
import android.os.Build
import android.view.Gravity
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.widget.TextView
import kotlin.math.roundToInt

/**
 * One camera: a SurfaceView kept at the video's aspect ratio, with a label and an FPS counter.
 * The decoder lives exactly as long as the surface; when the surface appears the channel's
 * stream is (re)started so it begins with a key frame and shows an image immediately.
 */
class CameraTile(
    context: Context,
    channel: Int,
    override val title: String,
    private val callbacks: Callbacks,
) : Tile(context, channel) {

    interface Callbacks {
        fun onTileSurfaceReady(tile: CameraTile)
        fun onTileSurfaceGone(tile: CameraTile)
    }

    @Volatile var decoder: VideoDecoder? = null
        private set

    var videoWidth = if (isIpCamera(channel)) 1920 else 352
        private set
    var videoHeight = if (isIpCamera(channel)) 1080 else 240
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
    var pictureTurn = PictureTurn.NONE
        set(value) {
            if (field == value) return
            field = value
            resetZoom()
            surfaceView.requestLayout()
            // Only taken by a new decoder.
            if (surfaceReady) decoder?.let { openDecoder(surfaceView.holder, it.h265) }
        }
    private var lastCount = 0L
    private var lastReceived = 0L
    private var lastBytes = 0L
    /** Bytes received in each of the last seconds: the whole pictures sent now and then weigh much more than the others. */
    private val bytes = ArrayDeque<Long>()
    private var decoderFailed = false
    /** The IP cameras are widescreen, and their video format is only known once connected. */
    private val ip = isIpCamera(channel)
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
            val sideways = pictureTurn.sideways
            val (bw, bh) = if (sideways) pictureFormat.box(aspect, h.toFloat(), w.toFloat()).let { it.second to it.first }
                           else pictureFormat.box(aspect, w.toFloat(), h.toFloat())
            // When the edges are cut, the system assumes square pixels, which these pictures do not
            // always have (352x240 shown at 4:3): measured as if they were, then scaled to the right width.
            val square = aspect * pictureHeight / pictureWidth
            val k = when {
                !pictureFormat.crop -> 1f
                !sideways -> square
                // Since Android 12 the edges are cut before the picture is turned, to the shape of the view as it is.
                Build.VERSION.SDK_INT >= 31 -> bw / bh * (bw / bh) * square
                else -> 1 / square
            }
            widthScale = k
            boxWidth = bw; boxHeight = bh
            setMeasuredDimension((bw / k).roundToInt(), bh.roundToInt())
            applyZoom()
        }
    }

    private var widthScale = 1f

    override fun showZoom() {
        surfaceView.scaleX = widthScale * zoom; surfaceView.scaleY = zoom
        surfaceView.translationX = panX; surfaceView.translationY = panY
    }

    private val fps = TextView(context).apply {
        setTextColor(Color.rgb(160, 255, 160))
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 11f
        setPadding(12, 6, 12, 6)
    }

    init {
        build(surfaceView)
        addView(fps, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.END))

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
            VideoDecoder(holder.surface, videoWidth, videoHeight, forceSoftware, h265, pictureFormat.crop, pictureTurn.degrees,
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
        lastCount = 0; lastReceived = 0; lastBytes = 0; bytes.clear()
        // (Re)start the stream so the new decoder begins with a key frame.
        if (decoder != null && restart) callbacks.onTileSurfaceReady(this)
    }

    /** IP camera: opens the decoder for the announced format, unless it is already the right one. */
    fun setCodec(h265: Boolean) {
        if (surfaceReady && decoder?.h265 != h265) openDecoder(surfaceView.holder, h265, restart = false)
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
        val total = d.receivedBytes
        bytes.addLast(total - lastBytes)
        if (bytes.size > 5) bytes.removeFirst()
        if (zoomable) fps.text = context.getString(R.string.fps_kbits, (bytes.average() * 8 / 1000).toInt(), fps.text)     // shown alone
        lastBytes = total
        lastCount = n
        lastReceived = r
    }

    /** The FPS counter is hidden while the layout is edited (the × button sits there). */
    override fun setEditing(on: Boolean) {
        fps.visibility = if (on) View.INVISIBLE else View.VISIBLE
    }

    companion object {
        const val DISPLAY_ASPECT = 4f / 3f
    }
}
