package net.dvrlive

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.view.MotionEvent
import android.view.ViewGroup
import kotlin.math.abs

/**
 * Places the camera tiles according to a [CameraLayout] (or one camera over the whole area when
 * focused). In edit mode it takes all touches: drag a camera onto another to swap them or onto an
 * empty cell to move it, drag the corner handle to enlarge it, tap × to remove it, tap an empty
 * cell to add a camera.
 */
class LayoutGrid(context: Context, private val listener: Listener) : ViewGroup(context) {

    interface Listener {
        fun onLayoutEdited()
        fun onEmptyCellTapped(col: Int, row: Int)
        fun nameOf(channel: Int): String
    }

    var layout: CameraLayout = CameraLayout("")
        set(value) { field = value; requestLayout(); invalidate() }
    var focused: Tile? = null
        set(value) { field = value; requestLayout() }
    var editing = false
        set(value) { field = value; drag = Drag.NONE; requestLayout(); invalidate() }

    private enum class Drag { NONE, MOVE, RESIZE }
    private var drag = Drag.NONE
    private var dragChannel = -1
    private var downX = 0f; private var downY = 0f
    private var nowX = 0f; private var nowY = 0f
    private var moved = false

    private val density = resources.displayMetrics.density
    private fun dp(v: Float) = v * density

    private val outline = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = dp(2f); color = Color.rgb(92, 168, 255) }
    private val accent = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.rgb(92, 168, 255) }
    private val dashed = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE; strokeWidth = dp(1.5f); color = Color.argb(115, 255, 255, 255)
        pathEffect = DashPathEffect(floatArrayOf(dp(5f), dp(4f)), 0f)
    }
    private val plus = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.argb(115, 255, 255, 255); textSize = dp(30f); textAlign = Paint.Align.CENTER }
    private val circle = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.argb(200, 0, 0, 0) }
    private val cross = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE; strokeWidth = dp(2f); strokeCap = Paint.Cap.ROUND }
    private val ok = Paint().apply { color = Color.argb(90, 77, 217, 102) }
    private val bad = Paint().apply { color = Color.argb(90, 255, 77, 77) }
    private val ghost = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.argb(150, 40, 44, 52) }
    private val ghostText = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE; textSize = dp(15f); textAlign = Paint.Align.CENTER }

    init { setWillNotDraw(false) }

    // ---- geometry ----

    fun cellRect(col: Int, row: Int, w: Int, h: Int): RectF {
        val cw = width.toFloat() / layout.cols
        val ch = height.toFloat() / layout.rows
        return RectF((cw * col).toInt() + 1f, (ch * row).toInt() + 1f, (cw * (col + w)).toInt() - 1f, (ch * (row + h)).toInt() - 1f)
    }

    private fun rectOf(c: CameraCell) = cellRect(c.col, c.row, c.w, c.h)

    private fun cellAt(x: Float, y: Float): Pair<Int, Int>? {
        if (x < 0 || y < 0 || x >= width || y >= height) return null
        return (x * layout.cols / width).toInt().coerceIn(0, layout.cols - 1) to
            (y * layout.rows / height).toInt().coerceIn(0, layout.rows - 1)
    }

    private fun removeButton(r: RectF): RectF { val s = dp(34f); val m = dp(4f); return RectF(r.right - s - m, r.top + m, r.right - m, r.top + m + s) }
    private fun resizeHandle(r: RectF): RectF { val s = dp(40f); return RectF(r.right - s, r.bottom - s, r.right, r.bottom) }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec)
        val h = MeasureSpec.getSize(heightMeasureSpec)
        setMeasuredDimension(w, h)
        for (i in 0 until childCount) {
            val t = getChildAt(i) as? Tile ?: continue
            val r = targetRect(t, w, h) ?: continue
            t.measure(MeasureSpec.makeMeasureSpec(r.width().toInt().coerceAtLeast(0), MeasureSpec.EXACTLY),
                      MeasureSpec.makeMeasureSpec(r.height().toInt().coerceAtLeast(0), MeasureSpec.EXACTLY))
        }
    }

    private fun targetRect(t: Tile, w: Int, h: Int): RectF? {
        if (t === focused) return RectF(0f, 0f, w.toFloat(), h.toFloat())
        if (focused != null && t !is StreamTile) return null      // the streams keep their size, out of sight
        val c = layout.find(t.channel) ?: return null
        val cw = w.toFloat() / layout.cols
        val ch = h.toFloat() / layout.rows
        return RectF((cw * c.col).toInt() + 1f, (ch * c.row).toInt() + 1f, (cw * (c.col + c.w)).toInt() - 1f, (ch * (c.row + c.h)).toInt() - 1f)
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        for (i in 0 until childCount) {
            val tile = getChildAt(i) as? Tile ?: continue
            val rect = targetRect(tile, r - l, b - t) ?: continue
            tile.layout(rect.left.toInt(), rect.top.toInt(), rect.right.toInt(), rect.bottom.toInt())
        }
    }

    // ---- edit mode drawing ----

    override fun dispatchDraw(canvas: Canvas) {
        super.dispatchDraw(canvas)
        if (!editing) return
        val l = layout
        for (r in 0 until l.rows) for (c in 0 until l.cols) {
            if (l.at(c, r) != null) continue
            val cr = cellRect(c, r, 1, 1)
            cr.inset(dp(3f), dp(3f))
            canvas.drawRect(cr, dashed)
            canvas.drawText("+", cr.centerX(), cr.centerY() - (plus.ascent() + plus.descent()) / 2, plus)
        }
        for (c in l.cells) {
            val r = rectOf(c)
            canvas.drawRect(RectF(r).apply { inset(1f, 1f) }, outline)
            val x = removeButton(r)
            canvas.drawCircle(x.centerX(), x.centerY(), x.width() / 2, circle)
            val k = x.width() * 0.22f
            canvas.drawLine(x.centerX() - k, x.centerY() - k, x.centerX() + k, x.centerY() + k, cross)
            canvas.drawLine(x.centerX() + k, x.centerY() - k, x.centerX() - k, x.centerY() + k, cross)
            val hnd = resizeHandle(r)
            val p = Path().apply {
                moveTo(hnd.right - 2, hnd.top + hnd.height() * 0.35f)
                lineTo(hnd.right - 2, hnd.bottom - 2)
                lineTo(hnd.left + hnd.width() * 0.35f, hnd.bottom - 2)
                close()
            }
            canvas.drawPath(p, accent)
        }
        val src = l.find(dragChannel) ?: return
        val cell = cellAt(nowX, nowY) ?: return
        when (drag) {
            Drag.RESIZE -> {
                val n = resized(src, cell)
                canvas.drawRect(rectOf(n), if (l.copy().place(n)) ok else bad)
            }
            Drag.MOVE -> if (moved) {
                val target = l.at(cell.first, cell.second)
                if (target != null) {
                    canvas.drawRect(rectOf(target), ok)
                } else {
                    val n = movedTo(src, cell)
                    canvas.drawRect(rectOf(n), if (l.fits(n)) ok else bad)
                }
                val sr = rectOf(src)
                val gw = minOf(sr.width(), dp(160f)); val gh = gw * 3 / 4
                val g = RectF(nowX - gw / 2, nowY - gh / 2, nowX + gw / 2, nowY + gh / 2)
                canvas.drawRoundRect(g, dp(6f), dp(6f), ghost)
                canvas.drawText(listener.nameOf(src.channel), g.centerX(),
                    g.centerY() - (ghostText.ascent() + ghostText.descent()) / 2, ghostText)
            }
            Drag.NONE -> {}
        }
    }

    private fun resized(src: CameraCell, cell: Pair<Int, Int>) =
        src.copy(w = maxOf(1, cell.first - src.col + 1), h = maxOf(1, cell.second - src.row + 1))

    private fun movedTo(src: CameraCell, cell: Pair<Int, Int>): CameraCell {
        val n = src.copy(col = cell.first, row = cell.second)
        return if (layout.fits(n)) n else n.copy(w = 1, h = 1)
    }

    // ---- edit mode touches ----

    override fun onInterceptTouchEvent(ev: MotionEvent) = editing

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (!editing) return false
        val x = ev.x; val y = ev.y
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                downX = x; downY = y; nowX = x; nowY = y; moved = false
                drag = Drag.NONE; dragChannel = -1
                val cell = cellAt(x, y) ?: return true
                val cam = layout.at(cell.first, cell.second)
                if (cam != null) {
                    val r = rectOf(cam)
                    dragChannel = cam.channel
                    drag = when {
                        removeButton(r).contains(x, y) -> Drag.NONE   // handled on ACTION_UP
                        resizeHandle(r).contains(x, y) -> Drag.RESIZE
                        else -> Drag.MOVE
                    }
                }
                parent?.requestDisallowInterceptTouchEvent(true)
                invalidate()
            }
            MotionEvent.ACTION_MOVE -> {
                nowX = x; nowY = y
                if (abs(x - downX) + abs(y - downY) > dp(10f)) moved = true
                invalidate()
            }
            MotionEvent.ACTION_UP -> {
                nowX = x; nowY = y
                finishTouch(x, y)
                drag = Drag.NONE; dragChannel = -1
                invalidate()
            }
            MotionEvent.ACTION_CANCEL -> { drag = Drag.NONE; dragChannel = -1; invalidate() }
        }
        return true
    }

    private fun finishTouch(x: Float, y: Float) {
        val l = layout
        val src = l.find(dragChannel)
        val cell = cellAt(x, y)
        if (src == null) {
            // Tap on an empty cell: offer to add a camera.
            val start = cellAt(downX, downY)
            if (!moved && start != null && l.at(start.first, start.second) == null) listener.onEmptyCellTapped(start.first, start.second)
            return
        }
        if (drag == Drag.NONE) {
            // Tap on ×.
            if (!moved && removeButton(rectOf(src)).contains(x, y)) { l.remove(src.channel); changed() }
            return
        }
        if (cell == null) return
        if (drag == Drag.RESIZE) {
            if (l.place(resized(src, cell))) changed()   // cameras under the enlarged one move to free cells
            return
        }
        if (!moved) return
        val target = l.at(cell.first, cell.second)
        if (target != null && target.channel != src.channel) {
            // Dropped on another camera: the two swap places (each cell keeps its size).
            val i = l.cells.indexOf(src); val j = l.cells.indexOf(target)
            l.cells[i] = src.copy(channel = target.channel)
            l.cells[j] = target.copy(channel = src.channel)
            changed()
        } else if (target == null) {
            val n = movedTo(src, cell)
            if (l.fits(n) && l.place(n)) changed()
        }
    }

    private fun changed() {
        requestLayout()
        invalidate()
        listener.onLayoutEdited()
    }
}
