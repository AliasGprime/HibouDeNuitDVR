package net.dvrlive

/**
 * Camera layouts: a grid of cols x rows cells; each camera occupies a rectangle of cells
 * (a camera can be large). Several named layouts; each can be tied to an orientation so the
 * app switches to it when the screen becomes horizontal or vertical.
 * Same model and text format as the Windows app (layout.cpp).
 */
enum class LayoutOrientation { NONE, LANDSCAPE, PORTRAIT }

data class CameraCell(val channel: Int, val col: Int, val row: Int, val w: Int, val h: Int) {
    fun overlaps(o: CameraCell) = !(col + w <= o.col || o.col + o.w <= col || row + h <= o.row || o.row + o.h <= row)
}

class CameraLayout(
    var name: String,
    var orientation: LayoutOrientation = LayoutOrientation.NONE,
    var cols: Int = 2,
    var rows: Int = 2,
    val cells: MutableList<CameraCell> = ArrayList(),
) {
    fun copy(newName: String = name) = CameraLayout(newName, orientation, cols, rows, ArrayList(cells))

    fun find(channel: Int) = cells.firstOrNull { it.channel == channel }

    /** Camera covering grid cell (col,row), or null. */
    fun at(col: Int, row: Int) = cells.firstOrNull { col >= it.col && col < it.col + it.w && row >= it.row && row < it.row + it.h }

    private fun inGrid(c: CameraCell) = c.w >= 1 && c.h >= 1 && c.col >= 0 && c.row >= 0 && c.col + c.w <= cols && c.row + c.h <= rows

    /** True if [c] is inside the grid and overlaps no other camera (except [c] itself). */
    fun fits(c: CameraCell) = inGrid(c) && cells.none { it.channel != c.channel && it.overlaps(c) }

    /**
     * Puts camera [n] at its cell, moving the cameras it covers to free 1x1 cells (reading order).
     * Returns false (and changes nothing) if there is not enough room.
     */
    fun place(n: CameraCell): Boolean {
        if (!inGrid(n)) return false
        val t = copy()
        t.cells.removeAll { it.channel == n.channel }
        val displaced = t.cells.filter { it.overlaps(n) }
        t.cells.removeAll(displaced)
        t.cells.add(n)
        for (d in displaced) {
            val free = t.firstFree() ?: return false
            t.cells.add(CameraCell(d.channel, free.first, free.second, 1, 1))
        }
        cells.clear()
        cells.addAll(t.cells)
        return true
    }

    private fun firstFree(): Pair<Int, Int>? {
        for (r in 0 until rows) for (c in 0 until cols) if (at(c, r) == null) return c to r
        return null
    }

    /** Places a camera 1x1 in the first free cell, growing the grid when it is full. */
    fun add(channel: Int) {
        if (find(channel) != null) return
        repeat(2 * MAX_GRID) {
            firstFree()?.let { (c, r) -> cells.add(CameraCell(channel, c, r, 1, 1)); return }
            if ((cols <= rows || rows >= MAX_GRID) && cols < MAX_GRID) cols++
            else if (rows < MAX_GRID) rows++
            else return
        }
    }

    fun remove(channel: Int) { cells.removeAll { it.channel == channel } }

    /** Changes the grid size; cameras that no longer fit are shrunk, or removed when they start outside. */
    fun resize(newCols: Int, newRows: Int) {
        cols = newCols.coerceIn(1, MAX_GRID)
        rows = newRows.coerceIn(1, MAX_GRID)
        val kept = cells.filter { it.col < cols && it.row < rows }
            .map { it.copy(w = minOf(it.w, cols - it.col), h = minOf(it.h, rows - it.row)) }
        cells.clear()
        cells.addAll(kept)
    }

    /** Drops cameras that are not in [enabled] (and duplicates/invalid cells). */
    fun prune(enabled: List<Int>) {
        cols = cols.coerceIn(1, MAX_GRID)
        rows = rows.coerceIn(1, MAX_GRID)
        val all = ArrayList(cells)
        cells.clear()
        for (c in all) {
            if (c.channel !in enabled || find(c.channel) != null || !fits(c)) continue
            cells.add(c)
        }
    }

    /** "orientation|cols|rows|ch:col,row,w,h;...|name" */
    fun serialize(): String =
        "${orientation.ordinal}|$cols|$rows|" +
            cells.joinToString(";") { "${it.channel}:${it.col},${it.row},${it.w},${it.h}" } + "|" + name

    companion object {
        const val MAX_GRID = 8

        fun parse(s: String): CameraLayout? {
            val f = s.split('|', limit = 5)
            if (f.size < 5) return null
            val o = f[0].toIntOrNull() ?: return null
            val l = CameraLayout(
                name = f[4].ifBlank { "Disposition" },
                orientation = LayoutOrientation.entries.getOrElse(o) { LayoutOrientation.NONE },
                cols = (f[1].toIntOrNull() ?: return null).coerceIn(1, MAX_GRID),
                rows = (f[2].toIntOrNull() ?: return null).coerceIn(1, MAX_GRID),
            )
            for (item in f[3].split(';')) {
                val m = Regex("""^(\d+):(\d+),(\d+),(\d+),(\d+)$""").find(item.trim()) ?: continue
                val v = m.groupValues.drop(1).map { it.toInt() }
                l.cells.add(CameraCell(v[0], v[1], v[2], v[3], v[4]))
            }
            return l
        }

        /** Automatic grid (the previous fixed layout): 4 columns in landscape, 2 in portrait. */
        fun auto(name: String, o: LayoutOrientation, channels: List<Int>): CameraLayout {
            val n = channels.size.coerceAtLeast(1)
            val landscape = o != LayoutOrientation.PORTRAIT
            val cols = when {
                n <= 1 -> 1
                landscape -> if (n > 4) 4 else 2
                else -> if (n <= 8) 2 else 3
            }
            val rows = minOf(MAX_GRID, (n + cols - 1) / cols)
            val l = CameraLayout(name, o, cols, rows)
            channels.forEachIndexed { i, ch -> if (i / cols < rows) l.cells.add(CameraCell(ch, i % cols, i / cols, 1, 1)) }
            return l
        }
    }
}

class LayoutSet(
    val layouts: MutableList<CameraLayout>,
    var current: Int = 0,
    var lastLandscape: Int = -1,
    var lastPortrait: Int = -1,
) {
    val currentLayout get() = layouts[current]

    /** Called when the screen orientation is known: returns true if [current] changed. */
    fun selectForOrientation(landscape: Boolean): Boolean {
        val want = if (landscape) LayoutOrientation.LANDSCAPE else LayoutOrientation.PORTRAIT
        if (currentLayout.orientation == want) return false
        val last = if (landscape) lastLandscape else lastPortrait
        val pick = if (last in layouts.indices && layouts[last].orientation == want) last
                   else layouts.indexOfFirst { it.orientation == want }
        if (pick < 0 || pick == current) return false
        current = pick
        return true
    }

    /** Manual choice from the menu. */
    fun select(index: Int) {
        if (index !in layouts.indices) return
        current = index
        when (layouts[index].orientation) {
            LayoutOrientation.LANDSCAPE -> lastLandscape = index
            LayoutOrientation.PORTRAIT -> lastPortrait = index
            LayoutOrientation.NONE -> {}
        }
    }

    fun erase(index: Int) {
        if (layouts.size <= 1 || index !in layouts.indices) return
        layouts.removeAt(index)
        fun fix(i: Int) = if (i == index) -1 else if (i > index) i - 1 else i
        lastLandscape = fix(lastLandscape)
        lastPortrait = fix(lastPortrait)
        if (current >= index && current > 0) current--
    }

    /** After the camera settings changed: removes disabled cameras, adds newly enabled ones. */
    fun updateChannels(before: List<Int>, after: List<Int>) {
        for (l in layouts) {
            if (before.isEmpty() && l.cells.isEmpty()) {       // the first cameras: a grid of the right size, in order
                val fresh = CameraLayout.auto(l.name, l.orientation, after)
                l.cols = fresh.cols; l.rows = fresh.rows
                l.cells.addAll(fresh.cells)
                continue
            }
            l.prune(after)
            after.filter { it !in before }.forEach { l.add(it) }
        }
    }

    fun serialize(): String = layouts.joinToString("\n") { it.serialize() }

    companion object {
        fun defaults(channels: List<Int>) = LayoutSet(
            mutableListOf(
                CameraLayout.auto("Horizontal", LayoutOrientation.LANDSCAPE, channels),
                CameraLayout.auto("Vertical", LayoutOrientation.PORTRAIT, channels),
            ),
            current = 0, lastLandscape = 0, lastPortrait = 1,
        )

        fun parse(text: String?, current: Int, lastLandscape: Int, lastPortrait: Int, enabled: List<Int>): LayoutSet {
            val ls = text.orEmpty().split('\n').mapNotNull { if (it.isBlank()) null else CameraLayout.parse(it) }
            if (ls.isEmpty()) return defaults(enabled)
            ls.forEach { it.prune(enabled) }
            fun idx(v: Int, def: Int) = if (v < ls.size) v else def
            return LayoutSet(ls.toMutableList(), idx(current, 0).coerceAtLeast(0), idx(lastLandscape, -1), idx(lastPortrait, -1))
        }
    }
}
