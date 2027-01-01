package net.dvrlive

import android.annotation.SuppressLint
import android.content.Context
import android.view.MotionEvent
import android.view.View
import android.webkit.ConsoleMessage
import android.webkit.PermissionRequest
import android.webkit.RenderProcessGoneDetail
import android.webkit.WebChromeClient
import android.webkit.WebResourceRequest
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.FrameLayout
import kotlin.math.min

/** Channel numbers of the streams in the layouts: STREAM_BASE + slot (same as the Windows and Linux versions). */
const val STREAM_BASE = 200
const val MAX_STREAMS = 32

/**
 * [video] is a YouTube video id (11 characters) or "angelcam:<camera id>"; [title] is empty until the site gives it; [name] is given by
 * the user instead of it. A [hidden] one is in the list of the cameras, but in no layout.
 */
data class StreamConfig(val channel: Int, val video: String, val title: String, val name: String = "", val hidden: Boolean = false) {

    val isAngelcam get() = video.startsWith("angelcam:")
    /** A link that gives this video again. */
    val link get() = if (isAngelcam) "https://v.angelcam.com/iframe?v=" + video.removePrefix("angelcam:") else "https://www.youtube.com/watch?v=$video"

    fun serialize() = "${channel - STREAM_BASE}|$video|$title"

    companion object {
        private val ID = Regex("[A-Za-z0-9_-]{11}")
        private val ANGELCAM = Regex("angelcam:[A-Za-z0-9]{4,32}")
        private val ANGELCAM_LINK = Regex("""(?:^|[/\s])v\.angelcam\.com/[^\s"'<>#]*?[?&;]v=([A-Za-z0-9]{4,32})(?![A-Za-z0-9_-])""")

        /** What [video] holds for a link; null when the site is not known. */
        fun videoOf(link: String): String? = ANGELCAM_LINK.find(link)?.let { "angelcam:" + it.groupValues[1] } ?: youTubeId(link)

        fun parse(line: String): StreamConfig? {
            val f = line.split('|', limit = 3)
            val slot = f[0].toIntOrNull() ?: return null
            if (f.size < 3 || slot !in 0 until MAX_STREAMS || !(ID.matches(f[1]) || ANGELCAM.matches(f[1]))) return null
            return StreamConfig(STREAM_BASE + slot, f[1], f[2])
        }

        /** Video id of a YouTube link (watch?v=, youtu.be/, /live/, /shorts/, /embed/) or a bare id; null when there is none. */
        fun youTubeId(text: String): String? {
            // Sharing from the YouTube application can add words before the link.
            val s = text.trim().split(Regex("\\s+")).let { w -> w.firstOrNull { "youtu" in it.lowercase() } ?: w.singleOrNull() } ?: return null
            if (ID.matches(s)) return s
            val m = Regex("""^(?:https?://)?(?:(?:www|m|music)\.)?(youtu\.be|youtube\.com|youtube-nocookie\.com)(/.*)$""", RegexOption.IGNORE_CASE).find(s) ?: return null
            val rest = m.groupValues[2]
            val path = if (m.groupValues[1].equals("youtu.be", true)) "^/" else """^(?:/(?:live|shorts|embed|v)/|/watch/?\?(?:[^#]*&)?v=)"""
            return Regex("$path(${ID.pattern})(?=[/?&#]|$)").find(rest)?.groupValues?.get(1)
        }
    }
}

/**
 * Plays one video with the player of its site, muted (assets/youtube.html and angelcam.html, shared by all the versions).
 * The web page exists only while the tile is in the layout; it never receives the touches.
 */
@SuppressLint("ViewConstructor")
class StreamTile(context: Context, private var config: StreamConfig, private val onTitle: (StreamConfig) -> Unit) : Tile(context, config.channel) {

    private val holder = FrameLayout(context)
    private var web: WebView? = null
    private var ready = false
    private var editing = false
    private var active = false                 // on screen, application in front

    override val title get() = config.name.ifBlank { config.title }.ifBlank { context.getString(R.string.stream_name) }

    init {
        build(holder)
        label.maxLines = 1
        label.ellipsize = android.text.TextUtils.TruncateAt.END
    }

    override fun onInterceptTouchEvent(ev: MotionEvent) = true

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
        boxWidth = min(measuredWidth.toFloat(), measuredHeight * 16f / 9f)
        boxHeight = boxWidth * 9f / 16f
        applyZoom()
    }

    override fun showZoom() {
        if (ready && width > 0 && height > 0)
            call("view(%.4f, %.5f, %.5f)".format(java.util.Locale.ROOT, zoom, panX / width, panY / height))
    }

    override fun setEditing(on: Boolean) { editing = on; showLabel() }

    /** The name is not written over the picture, except while the layout is edited. */
    private fun showLabel() { label.visibility = if (editing || !ready) View.VISIBLE else View.GONE }

    /** [placed]: in the current layout; [shown]: the application is in front (also behind a camera shown alone). */
    fun update(placed: Boolean, shown: Boolean) {
        if (!placed) { close(); return }
        if (web == null) { if (shown) open() else return }
        if (shown == active) return
        active = shown
        if (shown) web?.onResume()
        call("show($shown)")
        if (!shown) web?.onPause()
    }

    private fun call(script: String) { web?.evaluateJavascript(script, null) }

    private fun load() {
        ready = false
        setStatus(context.getString(R.string.stream_loading))
        showLabel()
        val page = context.assets.open(if (config.isAngelcam) "angelcam.html" else "youtube.html").use { it.readBytes().toString(Charsets.UTF_8) }
        web?.loadDataWithBaseURL(ORIGIN, page.replace("'%VIDEO%'", "'${config.video}'"), "text/html", "utf-8", null)
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun open() {
        val w = try { WebView(context) } catch (e: Exception) {      // no WebView on this device, or being updated
            setStatus(context.getString(R.string.stream_no_webview))
            return
        }
        w.setBackgroundColor(android.graphics.Color.BLACK)
        w.isFocusable = false
        w.settings.apply {
            javaScriptEnabled = true
            domStorageEnabled = true
            mediaPlaybackRequiresUserGesture = false
            allowFileAccess = false
            allowContentAccess = false
        }
        w.webViewClient = object : WebViewClient() {
            override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest) = true     // no other page
            override fun onRenderProcessGone(view: WebView, detail: RenderProcessGoneDetail): Boolean {
                if (view === web) {
                    close()
                    setStatus(context.getString(R.string.stream_stopped))
                    postDelayed(reopen, 3000)
                }
                return true
            }
        }
        w.webChromeClient = object : WebChromeClient() {
            override fun onConsoleMessage(m: ConsoleMessage): Boolean {
                if (web === w && m.message().startsWith("hibou:")) onMessage(m.message().removePrefix("hibou:"))
                return true
            }
            override fun onPermissionRequest(request: PermissionRequest) = request.deny()
            override fun getDefaultVideoPoster(): android.graphics.Bitmap =       // no grey "play" picture before the video
                android.graphics.Bitmap.createBitmap(1, 1, android.graphics.Bitmap.Config.ARGB_8888)
        }
        web = w
        active = true
        holder.addView(w, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        load()
    }

    private val reopen = Runnable { if (web == null && isShown) open() }

    private fun onMessage(m: String) {
        when {
            m == "ready" -> { ready = true; setStatus(null); showLabel(); showZoom() }
            m == "reload" -> load()
            m.startsWith("title:") -> {
                val t = m.removePrefix("title:").replace(Regex("[\\p{Cntrl}]"), " ").trim().take(200)
                if (t.isNotEmpty() && t != config.title) { config = config.copy(title = t); showTitle(); onTitle(config) }
            }
            m.startsWith("error:") -> {
                ready = false
                showLabel()
                val code = m.removePrefix("error:").toIntOrNull() ?: -1
                setStatus(when (code) {
                    0 -> context.getString(R.string.stream_offline)
                    2 -> context.getString(R.string.stream_bad_link)
                    100 -> context.getString(R.string.stream_missing)
                    101, 150 -> context.getString(R.string.stream_refused)
                    else -> context.getString(R.string.stream_error, code)
                })
            }
        }
    }

    /** Another name for the same video. */
    fun configure(c: StreamConfig) { config = c; showTitle() }
    val video get() = config.video

    /** Starts the player again from scratch. */
    fun refresh() { close(); open() }

    fun close() {
        removeCallbacks(reopen)
        val w = web ?: return
        web = null
        ready = false
        active = false
        holder.removeView(w)
        w.destroy()
    }

    companion object {
        /** YouTube wants the id of the application that embeds its player, in this form. */
        private const val ORIGIN = "https://net.dvrlive/"
    }
}
