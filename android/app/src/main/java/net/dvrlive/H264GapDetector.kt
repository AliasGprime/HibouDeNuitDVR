package net.dvrlive

/**
 * Detects missing frames in an H.264 stream from the slice headers' frame_num.
 * When a reference frame is missing, decoders show black (or garbage) until the next key frame;
 * it is better to keep the last good picture and wait for that key frame.
 * Same logic as windows/src/h264_gap.h.
 */
class H264GapDetector {
    enum class Result { OK, GAP, UNKNOWN }

    private var log2MaxFrameNum = 0
    private var havePrev = false
    private var prevFrameNum = 0
    private var prevWasRef = true

    /** Call for each access unit, in order. Returns GAP when one or more frames are missing before it. */
    fun check(data: ByteArray): Result {
        var haveSlice = false
        var idr = false
        var frameNum = 0
        var refIdc = 0
        forEachNal(data) { start, end ->
            if (haveSlice || end - start < 2) return@forEachNal
            val header = data[start].toInt()
            val type = header and 0x1f
            if (type == 7) {
                parseSps(data, start + 1, end)
            } else if ((type == 1 || type == 5) && log2MaxFrameNum > 0) {
                val b = Bits(unescape(data, start + 1, end, 16))
                b.ue()                               // first_mb_in_slice
                b.ue()                               // slice_type
                b.ue()                               // pic_parameter_set_id
                val fn = b.u(log2MaxFrameNum)        // frame_num
                if (b.failed) return@forEachNal
                frameNum = fn
                refIdc = (header shr 5) and 3
                idr = type == 5
                haveSlice = true
            }
        }
        if (!haveSlice) return Result.UNKNOWN
        var r = Result.OK
        if (!idr && havePrev) {
            val max = 1 shl log2MaxFrameNum
            val expected = if (prevWasRef) (prevFrameNum + 1) % max else prevFrameNum
            if (frameNum != expected) r = Result.GAP
        }
        havePrev = true
        prevFrameNum = frameNum
        prevWasRef = refIdc != 0
        return r
    }

    /** Forget the history (after frames were dropped on purpose; the next key frame restarts it). */
    fun reset() { havePrev = false }

    private class Bits(private val d: ByteArray) {
        private var pos = 0
        var failed = false
            private set

        private fun bit(): Int {
            if (pos >= d.size * 8) { failed = true; return 0 }
            val v = (d[pos / 8].toInt() shr (7 - pos % 8)) and 1
            pos++
            return v
        }

        fun u(n: Int): Int {
            var v = 0
            repeat(n) { v = (v shl 1) or bit() }
            return v
        }

        fun ue(): Int {
            var zeros = 0
            while (!failed && bit() == 0) if (++zeros > 31) { failed = true; return 0 }
            return ((1 shl zeros) - 1) + u(zeros)
        }
    }

    private fun parseSps(d: ByteArray, start: Int, end: Int) {
        val b = Bits(unescape(d, start, end, 64))
        val profile = b.u(8)
        b.u(16)                                      // constraint flags, level_idc
        b.ue()                                       // seq_parameter_set_id
        if (profile in HIGH_PROFILES) return         // more fields; the DVR only sends Baseline
        val log2 = b.ue() + 4                        // log2_max_frame_num_minus4 + 4
        if (!b.failed && log2 <= 16) log2MaxFrameNum = log2
    }

    companion object {
        private val HIGH_PROFILES = setOf(100, 110, 122, 244, 44, 83, 86, 118, 128)

        /** Removes emulation-prevention bytes (00 00 03) from the first [max] bytes. */
        private fun unescape(p: ByteArray, start: Int, end: Int, max: Int): ByteArray {
            val out = java.io.ByteArrayOutputStream(max)
            var zeros = 0
            var i = start
            while (i < end && out.size() < max) {
                val v = p[i].toInt() and 0xff
                if (zeros >= 2 && v == 3) { zeros = 0; i++; continue }
                zeros = if (v == 0) zeros + 1 else 0
                out.write(v)
                i++
            }
            return out.toByteArray()
        }

        /** Calls [fn] with the bounds of each NAL unit of an Annex-B buffer. */
        private inline fun forEachNal(d: ByteArray, fn: (Int, Int) -> Unit) {
            var i = 0
            var start = -1
            while (i + 3 <= d.size) {
                if (d[i].toInt() == 0 && d[i + 1].toInt() == 0 && d[i + 2].toInt() == 1) {
                    if (start >= 0) {
                        var end = i
                        while (end > start && d[end - 1].toInt() == 0) end--
                        fn(start, end)
                    }
                    i += 3
                    start = i
                } else {
                    i++
                }
            }
            if (start in 0 until d.size) {
                var end = d.size
                while (end > start && d[end - 1].toInt() == 0) end--
                fn(start, end)
            }
        }
    }
}
