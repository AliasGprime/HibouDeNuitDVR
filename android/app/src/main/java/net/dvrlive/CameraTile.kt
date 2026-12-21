package net.dvrlive

import android.content.Context
import android.graphics.Color
import android.view.Gravity
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.widget.FrameLayout
import android.widget.TextView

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

    var videoWidth = 352
        private set
    var videoHeight = 240
        private set
    private var lastCount = 0L
    private var lastReceived = 0L
    private var decoderFailed = false

    private val surfaceView = object : SurfaceView(context) {
        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
            val w = MeasureSpec.getSize(widthMeasureSpec)
            val h = MeasureSpec.getSize(heightMeasureSpec)
            // Analog 4:3 cameras sent in a CIF frame: display at 4:3.
            val aspect = DISPLAY_ASPECT
            if (w / aspect <= h) setMeasuredDimension(w, (w / aspect).toInt())
            else setMeasuredDimension((h * aspect).toInt(), h)
        }
    }

    private val label = TextView(context).apply {
        setTextColor(Color.WHITE)
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 12f
        setPadding(12, 6, 12, 6)
        text = context.getString(R.string.camera_label, channel + 1)
    }

    private val fps = TextView(context).apply {
        setTextColor(Color.rgb(160, 255, 160))
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 11f
        setPadding(12, 6, 12, 6)
    }

    init {
        setBackgroundColor(Color.BLACK)
        addView(surfaceView, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT, Gravity.CENTER))
        addView(label, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.START))
        addView(fps, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.END))

        surfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                openDecoder(holder, forceSoftware = false)
            }

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}

            override fun surfaceDestroyed(holder: SurfaceHolder) {
                callbacks.onTileSurfaceGone(this@CameraTile)
                decoder?.release()
                decoder = null
                decoderFailed = false
            }
        })
    }

    private fun openDecoder(holder: SurfaceHolder, forceSoftware: Boolean) {
        decoder?.release()
        decoder = try {
            VideoDecoder(holder.surface, videoWidth, videoHeight, forceSoftware) { failed ->
                // Hardware decoder failed after starting (out of resources): retry in software.
                post {
                    if (decoder === failed && holder.surface.isValid) openDecoder(holder, forceSoftware = true)
                }
            }
        } catch (e: Exception) {
            null
        }
        decoderFailed = decoder == null
        lastCount = 0; lastReceived = 0
        // (Re)start the stream so the new decoder begins with a key frame.
        if (decoder != null) callbacks.onTileSurfaceReady(this)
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
    }
}
