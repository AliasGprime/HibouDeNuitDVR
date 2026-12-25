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
