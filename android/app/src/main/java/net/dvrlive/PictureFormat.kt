package net.dvrlive

import kotlin.math.min

/**
 * Display format chosen for a camera. Only the display changes: the DVR and the cameras are left alone.
 * Same order as windows/src/picture_format.h.
 */
enum class PictureFormat(val label: Int, private val ratio: Float?, val crop: Boolean) {
    ORIGINAL(R.string.format_original, null, false),
    F4_3_STRETCH(R.string.format_4_3_stretch, 4f / 3f, false),
    F4_3_FILL(R.string.format_4_3_fill, 4f / 3f, true),
    F16_9_STRETCH(R.string.format_16_9_stretch, 16f / 9f, false),
    F16_9_FILL(R.string.format_16_9_fill, 16f / 9f, true),
    CELL_STRETCH(R.string.format_cell_stretch, null, false),
    CELL_FILL(R.string.format_cell_fill, null, true);

    /** Visible size of the picture in a cell; [native]: width/height as the camera sees it. */
    fun box(native: Float, cellW: Float, cellH: Float): Pair<Float, Float> {
        val r = when (this) {
            ORIGINAL -> native
            CELL_STRETCH, CELL_FILL -> return cellW to cellH
            else -> ratio!!
        }
        val w = min(cellW, cellH * r)
        return w to w / r
    }
}

/** How a camera is turned on screen, for those fixed upside down or on their side. Same order as on Windows and Linux. */
enum class PictureTurn(val label: Int) {
    NONE(R.string.turn_none), RIGHT(R.string.turn_right), HALF(R.string.turn_half), LEFT(R.string.turn_left);

    val degrees get() = ordinal * 90
    val sideways get() = ordinal % 2 == 1

    /** The arrow for the camera: they follow what is on screen. */
    fun move(m: PtzMove?): PtzMove? {
        val around = listOf(PtzMove.UP, PtzMove.RIGHT, PtzMove.DOWN, PtzMove.LEFT)
        val i = around.indexOf(m)
        return if (i < 0) m else around[(i + 4 - ordinal) % 4]
    }
}
