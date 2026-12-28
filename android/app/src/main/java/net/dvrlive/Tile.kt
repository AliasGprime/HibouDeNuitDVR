package net.dvrlive

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Color
import android.view.Gravity
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import android.view.ViewConfiguration
import android.widget.FrameLayout
import android.widget.TextView
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min

/**
 * One rectangle of the layout: a camera ([CameraTile]) or a video from the Internet ([StreamTile]), with its name,
 * a message in the middle when there is no picture, and the digital zoom.
 */
abstract class Tile(context: Context, val channel: Int) : FrameLayout(context) {

    /** Name shown on the tile and in the menus. */
    abstract val title: String
    /** Size of the picture on screen, without zoom. */
    protected var boxWidth = 0f
    protected var boxHeight = 0f

    // Digital zoom while shown alone (two fingers, then one to move): only the display changes.
    protected var zoom = 1f
        private set
    protected var panX = 0f
        private set
    protected var panY = 0f
        private set
    private var lastX = 0f
    private var lastY = 0f
    private var gesture = false                // zooming or moving: no longer a tap
    private val slop = ViewConfiguration.get(context).scaledTouchSlop

    var zoomable = false
        set(value) { field = value; if (!value) resetZoom() }

    /** Shows the picture with [zoom], [panX] and [panY]. */
    protected abstract fun showZoom()

    /** Back to the whole picture; false if it was already shown. */
    fun resetZoom(): Boolean {
        if (zoom == 1f) return false
        zoom = 1f; panX = 0f; panY = 0f
        applyZoom()
        return true
    }

    /** What is at this point, given from the middle, stays there. */
    fun zoomBy(factor: Float, x: Float = 0f, y: Float = 0f) {
        if (!zoomable) return
        var to = (zoom * factor).coerceIn(1f, MAX_ZOOM)
        if (to < 1.02f && factor < 1f) to = 1f
        panX = x - (x - panX) * to / zoom; panY = y - (y - panY) * to / zoom
        zoom = to
        applyZoom()
    }

    /** The enlarged picture may use the black bands around it, and never leaves an empty edge. */
    protected fun applyZoom() {
        val mx = max(0f, (boxWidth * zoom - min(measuredWidth.toFloat(), boxWidth * zoom)) / 2)
        val my = max(0f, (boxHeight * zoom - min(measuredHeight.toFloat(), boxHeight * zoom)) / 2)
        panX = panX.coerceIn(-mx, mx); panY = panY.coerceIn(-my, my)
        showZoom()
        showTitle()
    }

    protected fun showTitle() {
        label.text = if (zoom == 1f) title else "$title  ×%.1f".format(java.util.Locale.CANADA_FRENCH, zoom)
    }

    private val pinch = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
        override fun onScale(d: ScaleGestureDetector): Boolean {
            zoomBy(d.scaleFactor, d.focusX - width / 2f, d.focusY - height / 2f)     // between the fingers
            return true
        }
    }).apply { isQuickScaleEnabled = false }

    @SuppressLint("ClickableViewAccessibility")     // taps still go through performClick
    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (!zoomable) return super.onTouchEvent(e)
        pinch.onTouchEvent(e)
        val up = if (e.actionMasked == MotionEvent.ACTION_POINTER_UP) e.actionIndex else -1
        val fingers = (0 until e.pointerCount).filter { it != up }
        val x = fingers.map { e.getX(it) }.average().toFloat(); val y = fingers.map { e.getY(it) }.average().toFloat()
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> { gesture = false; lastX = x; lastY = y }
            MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> { startGesture(e); lastX = x; lastY = y }
            MotionEvent.ACTION_MOVE -> {
                if (!gesture && zoom > 1f && (abs(x - lastX) > slop || abs(y - lastY) > slop)) startGesture(e)
                if (gesture) { panX += x - lastX; panY += y - lastY; lastX = x; lastY = y; applyZoom() }
            }
        }
        return gesture || super.onTouchEvent(e)
    }

    private fun startGesture(e: MotionEvent) {
        if (gesture) return
        gesture = true
        val cancel = MotionEvent.obtain(e).apply { action = MotionEvent.ACTION_CANCEL }
        super.onTouchEvent(cancel)
        cancel.recycle()
    }

    protected val label = TextView(context).apply {
        setTextColor(Color.WHITE)
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 12f
        setPadding(12, 6, 12, 6)
    }

    /** Problem of this tile alone (the DVR's own state covers the whole screen). */
    private val status = TextView(context).apply {
        setTextColor(Color.WHITE)
        setShadowLayer(3f, 1f, 1f, Color.BLACK)
        textSize = 13f
        gravity = Gravity.CENTER
        setPadding(16, 8, 16, 8)
        visibility = View.GONE
    }

    /** Puts the texts over [picture]. */
    protected fun build(picture: View) {
        setBackgroundColor(Color.BLACK)
        addView(picture, 0, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT, Gravity.CENTER))
        addView(label, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.START))
        addView(status, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.CENTER))
        showTitle()
    }

    fun setStatus(text: String?) {
        status.text = text
        status.visibility = if (text == null) View.GONE else View.VISIBLE
    }

    /** While the layout is edited (the × button sits in the corner). */
    open fun setEditing(on: Boolean) {}

    companion object {
        private const val MAX_ZOOM = 10f
    }
}
