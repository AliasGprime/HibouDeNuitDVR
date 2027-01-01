package net.dvrlive

import android.content.Context
import android.graphics.Color
import android.graphics.Rect
import android.graphics.SurfaceTexture
import android.os.Build
import android.view.Gravity
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.TextureView
import android.view.View
import android.widget.TextView
import kotlin.math.max
import kotlin.math.roundToInt

/**
 * One camera: a SurfaceView kept at the video's aspect ratio, with a label and an FPS counter.
 * A SurfaceView is not cut at the edges of the tile: a picture that stays enlarged in the layout is shown in a
 * TextureView instead, which costs a little more.
 * The decoder lives exactly as long as the surface; when the surface appears the channel's
 * stream is (re)started so it begins with a key frame and shows an image immediately.
 */
class CameraTile(
    context: Context,
    channel: Int,
    title: String,
    private val callbacks: Callbacks,
) : Tile(context, channel) {

    interface Callbacks {
        fun onTileSurfaceReady(tile: CameraTile)
        fun onTileSurfaceGone(tile: CameraTile)
    }

    override var title = title
        set(value) { field = value; showTitle() }

    @Volatile var decoder: VideoDecoder? = null
        private set

    var videoWidth = if (isIpCamera(channel)) 1920 else 352
        private set
    var videoHeight = if (isIpCamera(channel)) 1080 else 240
        private set
    private var lowPicture = false
    /** Size of the decoded pictures. */
    private var pictureWidth = videoWidth
    private var pictureHeight = videoHeight

    var pictureFormat = PictureFormat.ORIGINAL
        set(value) {
            field = value
            decoder?.crop = cropInDecoder
            picture.requestLayout()
        }
    var pictureTurn = PictureTurn.NONE
        set(value) {
            if (field == value) return
            field = value
            resetZoom()
            picture.requestLayout()
            // Only taken by a new decoder.
            surface?.let { s -> decoder?.let { openDecoder(s, it.h265) } }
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
    val surfaceReady get() = surface != null
    private var surface: Surface? = null

    private inner class PlainView : SurfaceView(context), SurfaceHolder.Callback {
        init { holder.addCallback(this) }
        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) =
            measurePicture(widthMeasureSpec, heightMeasureSpec) { w, h -> setMeasuredDimension(w, h) }
        override fun surfaceCreated(holder: SurfaceHolder) { if (picture === this) surfaceShown(holder.surface) }
        override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}
        override fun surfaceDestroyed(holder: SurfaceHolder) { if (picture === this) surfaceGone() }
    }

    private inner class ZoomedView : TextureView(context), TextureView.SurfaceTextureListener {
        private var own: Surface? = null
        private var shown = false
        init { surfaceTextureListener = this; isOpaque = false }
        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) =
            measurePicture(widthMeasureSpec, heightMeasureSpec) { w, h -> setMeasuredDimension(w, h) }
        /** Like a SurfaceView, only has a surface while on screen: that is what starts and stops the stream. */
        private fun update() {
            if (picture !== this) return
            val s = own
            if (shown && s != null) { if (surface !== s) surfaceShown(s) } else surfaceGone()
        }
        override fun onVisibilityAggregated(isVisible: Boolean) { super.onVisibilityAggregated(isVisible); shown = isVisible; update() }
        override fun onSurfaceTextureAvailable(t: SurfaceTexture, width: Int, height: Int) { own = Surface(t); update() }
        override fun onSurfaceTextureSizeChanged(t: SurfaceTexture, width: Int, height: Int) {}
        override fun onSurfaceTextureUpdated(t: SurfaceTexture) {}
        override fun onSurfaceTextureDestroyed(t: SurfaceTexture): Boolean {
            val s = own
            own = null
            update()
            s?.release()
            return true
        }
    }

    private var picture: View = PlainView()
    /** A TextureView does not cut the edges the same way everywhere: it holds the whole picture, and hides them itself. */
    private val cropInDecoder get() = pictureFormat.crop && picture is PlainView

    /** Once the tile is back in the layout: the view that suits what it shows. */
    fun settle() {
        if (zoomed == picture is ZoomedView) return
        surfaceGone()
        val old = picture
        picture = if (zoomed) ZoomedView() else PlainView()
        picture.visibility = visibility
        removeView(old)
        addView(picture, 0, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT, Gravity.CENTER))
    }

    /** A SurfaceView keeps its surface, and so its stream, when only the view around it is hidden: it is hidden itself. */
    override fun setVisibility(visibility: Int) {
        super.setVisibility(visibility)
        picture.visibility = visibility
    }

    private fun measurePicture(widthSpec: Int, heightSpec: Int, set: (Int, Int) -> Unit) {
        val w = MeasureSpec.getSize(widthSpec)
        val h = MeasureSpec.getSize(heightSpec)
        // Analog 4:3 cameras sent in a CIF frame: display at 4:3.
        val aspect = if (ip) 16f / 9f else DISPLAY_ASPECT
        val sideways = pictureTurn.sideways
        val (bw, bh) = if (sideways) pictureFormat.box(aspect, h.toFloat(), w.toFloat()).let { it.second to it.first }
                       else pictureFormat.box(aspect, w.toFloat(), h.toFloat())
        if (picture is ZoomedView) {
            val native = if (sideways) 1 / aspect else aspect
            val iw = if (pictureFormat.crop) max(bw, bh * native) else bw
            val ih = if (pictureFormat.crop) iw / native else bh
            val left = ((iw - bw) / 2).roundToInt(); val top = ((ih - bh) / 2).roundToInt()
            picture.clipBounds = if (left + top == 0) null else Rect(left, top, left + bw.roundToInt(), top + bh.roundToInt())
            widthScale = 1f
            boxWidth = bw; boxHeight = bh
            set(iw.roundToInt(), ih.roundToInt())
            applyZoom()
            return
        }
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
        set((bw / k).roundToInt(), bh.roundToInt())
        applyZoom()
    }

    private var widthScale = 1f

    override fun showZoom() {
        picture.scaleX = widthScale * zoom; picture.scaleY = zoom
        picture.translationX = panX; picture.translationY = panY
    }

    private val fps = TextView(context).apply {
        setTextColor(Color.rgb(160, 255, 160))
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 11f
        setPadding(12, 6, 12, 6)
    }

    init {
        build(picture)
        addView(fps, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.END))
    }

    private fun surfaceShown(s: Surface) {
        surface = s
        forceSoftware = false
        if (ip) callbacks.onTileSurfaceReady(this)   // the decoder follows, see setCodec
        else openDecoder(s)
    }

    private fun surfaceGone() {
        if (surface == null) return
        surface = null
        callbacks.onTileSurfaceGone(this)
        decoder?.release()
        decoder = null
        decoderFailed = false
    }

    private fun openDecoder(target: Surface, h265: Boolean = false, restart: Boolean = true) {
        decoder?.release()
        decoder = try {
            VideoDecoder(target, videoWidth, videoHeight, forceSoftware, h265, cropInDecoder, pictureTurn.degrees,
                { w, h -> post { setPictureSize(w, h) } }) { failed ->
                // Hardware decoder failed after starting (out of resources): retry in software.
                post {
                    if (decoder === failed && target.isValid) {
                        forceSoftware = true
                        openDecoder(target, h265)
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
    fun setCodec(h265: Boolean, low: Boolean) {
        // Some decoders stop for good when the size of the pictures changes: another quality gets a new one.
        val resized = low != lowPicture
        lowPicture = low
        surface?.let { if (decoder?.h265 != h265 || resized) openDecoder(it, h265, restart = false) }
    }

    private fun setPictureSize(width: Int, height: Int) {
        if (width <= 0 || height <= 0 || width == pictureWidth && height == pictureHeight) return
        pictureWidth = width; pictureHeight = height
        picture.requestLayout()
    }

    fun setStreamSize(width: Int, height: Int) {
        videoWidth = width; videoHeight = height
    }

    /** Called once per second by the activity. */
    fun updateFps(viaRelay: Boolean) {
        val d = decoder ?: run { fps.text = if (decoderFailed) context.getString(R.string.decoder_error) else ""; showTexts(); return }
        if (hideText) showTexts()                 // an error that is over
        val n = d.renderedFrames
        val r = d.receivedFrames
        val shown = (n - lastCount).toInt()
        val got = (r - lastReceived).toInt()
        fps.text = if (got - shown > 2) context.getString(R.string.fps_label_rx, shown, got)
                   else context.getString(R.string.fps_label, shown)
        val total = d.receivedBytes
        bytes.addLast(total - lastBytes)
        if (bytes.size > 5) bytes.removeFirst()
        if (zoomable) fps.text = context.getString(if (viaRelay) R.string.fps_relay else R.string.fps_direct, (bytes.average() * 8 / 1000).toInt(), fps.text)     // shown alone
        lastBytes = total
        lastCount = n
        lastReceived = r
    }

    /** The FPS counter is hidden while the layout is edited (the × button sits there). */
    override fun showTexts() {
        label.visibility = if (hideText && !editing) View.GONE else View.VISIBLE
        fps.visibility = if (editing || hideText && !decoderFailed) View.INVISIBLE else View.VISIBLE
    }

    companion object {
        const val DISPLAY_ASPECT = 4f / 3f
    }
}
