package net.dvrlive

import android.app.Activity
import android.app.AlertDialog
import android.content.res.Configuration
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.Editable
import android.text.InputType
import android.text.TextWatcher
import android.view.Gravity
import android.view.View
import android.view.ViewConfiguration
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.AdapterView
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ImageButton
import android.widget.LinearLayout
import android.widget.PopupMenu
import android.widget.ScrollView
import android.widget.Spinner
import android.widget.TextView
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

class MainActivity : Activity(), CameraTile.Callbacks, DvrClient.Listener, LayoutGrid.Listener, IpCamClient.Listener {

    private val ui = Handler(Looper.getMainLooper())
    private lateinit var config: DvrConfig
    private lateinit var tiles: Array<CameraTile>
    /** Videos from the Internet (YouTube, Angelcam), next to the cameras. */
    private val streamTiles = ArrayList<StreamTile>()
    private var streams = emptyList<StreamConfig>()
    private val allTiles: List<Tile> get() = tiles.toList() + streamTiles
    private val placeable: List<Int> get() = enabledChannels + streams.map { it.channel }
    private var started = false
    /** Tile for each DVR channel, null when the camera is disabled. */
    private lateinit var tileByChannel: Array<CameraTile?>
    private lateinit var grid: LayoutGrid
    private lateinit var layouts: LayoutSet
    private lateinit var enabledChannels: List<Int>
    private lateinit var toolbar: LinearLayout
    private lateinit var hint: TextView
    private lateinit var gear: ImageButton
    private lateinit var layoutButton: Button
    private lateinit var colsLabel: TextView
    private lateinit var rowsLabel: TextView
    private lateinit var orientButton: Button
    private var editing = false
    private var focusDoubleTap = false
    private var lastTapTile: Tile? = null
    private var lastTapTime = 0L
    private var connectionText: String? = null
    private lateinit var status: TextView
    private var client: RelayedDvr? = null
    /** IP cameras, by channel, and what is connected to them. */
    private var ipConfigs = emptyList<IpCamConfig>()
    private var ipClients = emptyMap<Int, IpCamClient>()
    /** Turn the IP cameras that can (XiongMai); empty when stopped. */
    private var ptzs = emptyMap<Int, PtzClient>()
    /** That of the camera shown alone. */
    private val ptz: PtzClient? get() = focused?.let { ptzs[it.channel] }
    private lateinit var ptzPad: LinearLayout
    /** Settings of the Tapo cameras, by channel; empty when stopped. */
    private var tapos = emptyMap<Int, TapoClient>()
    private val tapo: TapoClient? get() = focused?.let { tapos[it.channel] }
    private lateinit var tapoButton: TextView
    private lateinit var tapoPanel: TapoPanel
    private lateinit var content: LinearLayout
    /** Lens of an IP camera when last seen, null = not known. */
    private fun savedLens(c: IpCamConfig) = PtzLens.entries.getOrNull(prefs().getInt(KEY_PTZ_LENS + c.host, -1))
    private var ptzSpeed: PtzSpeed
        get() = PtzSpeed.entries.getOrElse(prefs().getInt(KEY_PTZ_SPEED, -1)) { PtzSpeed.FAST }
        set(v) = prefs().edit().putInt(KEY_PTZ_SPEED, v.ordinal).apply()
    private lateinit var ptzError: TextView
    private var lensButtons = emptyMap<PtzLens, TextView>()
    private var focused: Tile? = null
    private var backCallback: Any? = null
    private lateinit var updater: Updater

    private val fpsTicker = object : Runnable {
        override fun run() {
            tiles.forEach {
                val ch = it.channel
                it.updateFps((if (isIpCamera(ch)) ipClients[ch]?.viaRelay else client?.viaRelay(ch)) == true)
            }
            ui.postDelayed(this, 1000)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        config = loadConfig()
        ipConfigs = (0 until MAX_IP_CAMERAS).mapNotNull { loadIpConfig(it) }
        ipClients = ipConfigs.filter { it.usable }.associate { it.channel to IpCamClient(it, loadRelay(), this) }
        updater = Updater(this)

        val root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        enabledChannels = channelsOf(config.channels, config.disabled, ipConfigs)
        streams = prefs().getString(KEY_STREAMS, "")!!.split('\n').mapNotNull { StreamConfig.parse(it) }.distinctBy { it.channel }
        layouts = loadLayouts()
        focusDoubleTap = prefs().getBoolean(KEY_FOCUS_DOUBLE_TAP, false)
        grid = LayoutGrid(this, this)
        tiles = Array(enabledChannels.size) { i ->
            CameraTile(this, enabledChannels[i], nameOf(enabledChannels[i]), this).apply {
                pictureFormat = PictureFormat.entries.getOrElse(prefs().getInt(KEY_FORMAT + channel, 0)) { PictureFormat.ORIGINAL }
                pictureTurn = PictureTurn.entries.getOrElse(prefs().getInt(KEY_TURN + channel, 0)) { PictureTurn.NONE }
                restoreZoom(prefs().getString(KEY_ZOOM + channel, null))
                setOnClickListener { onTileTapped(this) }
            }
        }
        tileByChannel = arrayOfNulls(IP_CAMERA + MAX_IP_CAMERAS)
        tiles.forEach { tileByChannel[it.channel] = it; grid.addView(it) }
        streams.forEach { addStreamTile(it) }

        toolbar = buildToolbar()
        hint = TextView(this).apply {
            setText(R.string.edit_hint)
            setTextColor(Color.argb(170, 255, 255, 255))
            textSize = 12f
            gravity = Gravity.CENTER
            setPadding(16, 10, 16, 10)
            setBackgroundColor(Color.rgb(20, 22, 26))
        }
        content = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(toolbar, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))
            addView(grid, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
            addView(hint, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))
        }
        root.addView(content, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))

        status = TextView(this).apply {
            setTextColor(Color.WHITE)
            setBackgroundColor(Color.argb(170, 0, 0, 0))
            setPadding(32, 16, 32, 16)
            textSize = 15f
            gravity = Gravity.CENTER
        }
        root.addView(status, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER))

        gear = ImageButton(this).apply {
            setImageResource(android.R.drawable.ic_menu_preferences)
            setBackgroundColor(Color.argb(90, 0, 0, 0))
            alpha = 0.7f
            setOnClickListener { showMainMenu(this) }
        }
        root.addView(gear, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM or Gravity.END))

        ptzPad = buildPtzPad()
        root.addView(ptzPad, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM or Gravity.START))

        val d = resources.displayMetrics.density
        tapoButton = TextView(this).apply {
            setText(R.string.tapo_title)
            setTextColor(Color.WHITE); textSize = 14f
            setPadding((14 * d).toInt(), (10 * d).toInt(), (14 * d).toInt(), (10 * d).toInt())
            background = android.graphics.drawable.GradientDrawable().apply { setColor(Color.argb(130, 0, 0, 0)); cornerRadius = 8 * d }
            setOnClickListener { showTapo(true) }
            visibility = View.GONE
        }
        root.addView(tapoButton, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM or Gravity.START)
            .apply { leftMargin = (20 * d).toInt(); bottomMargin = leftMargin })
        tapoPanel = TapoPanel(this, { tapo }) { showTapo(false) }.apply { visibility = View.GONE }
        val size = resources.displayMetrics
        root.addView(tapoPanel, if (size.widthPixels > size.heightPixels)
            FrameLayout.LayoutParams(minOf((380 * d).toInt(), size.widthPixels / 2), FrameLayout.LayoutParams.MATCH_PARENT, Gravity.END)
            else FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, size.heightPixels * 55 / 100, Gravity.BOTTOM))

        setContentView(root)
        hideSystemBars()

        // A layout tied to the screen's orientation is chosen automatically (the activity is
        // recreated on rotation). While editing, the edited layout stays.
        editing = savedInstanceState?.getBoolean(STATE_EDITING) ?: false
        val landscape = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        if (!editing && layouts.selectForOrientation(landscape)) saveLayouts()
        setEditing(editing)

        if (!prefs().getBoolean(KEY_CONFIGURED, false)) showSettings() else updater.checkAtStartup()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBoolean(STATE_EDITING, editing)
    }

    override fun onResume() {
        super.onResume()
        updater.onResume()
    }

    override fun onDestroy() {
        streamTiles.forEach { it.close() }
        updater.release()
        super.onDestroy()
    }

    override fun onStart() {
        super.onStart()
        val c = RelayedDvr(config, loadRelay(), this)
        client = c
        tiles.filter { it.surfaceReady && it.visibility == View.VISIBLE }.forEach {
            if (isIpCamera(it.channel)) ipClients[it.channel]?.start() else if (it.decoder != null) c.startChannel(it.channel)
        }
        c.start()
        ptzs = ipConfigs.filter { it.usable && it.kind == IpCamKind.XIONGMAI }.associate { cam ->
            cam.channel to PtzClient(cam, savedLens(cam)) { e -> ui.post { if (focused?.channel == cam.channel) showPtzError(e); showLens() } }
        }
        tapos = ipConfigs.filter { it.usable && it.kind == IpCamKind.TAPO }.associate { cam ->
            cam.channel to TapoClient(cam) { reopen ->
                ui.post {
                    if (reopen && client != null && tileByChannel[cam.channel]?.visibility == View.VISIBLE) ipClients[cam.channel]?.renew()
                    if (focused?.channel == cam.channel) tapoPanel.refresh()
                }
            }
        }
        if (tapoPanel.visibility == View.VISIBLE) tapo?.open()
        ptzs.values.forEach { it.speed = ptzSpeed }
        ptz?.ready(ptzPad.visibility == View.VISIBLE)
        showLens()
        started = true
        showStreams()
        ui.post(fpsTicker)
    }

    override fun onStop() {
        ui.removeCallbacks(fpsTicker)
        saveZooms()
        started = false
        showStreams()
        client?.stop()
        client = null
        ipClients.values.forEach { it.stop() }
        ptzs.values.forEach { it.close() }          // stops a camera that is turning
        ptzs = emptyMap()
        tapos.values.forEach { it.close() }
        tapos = emptyMap()
        super.onStop()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    // ---- tiles ----

    override fun onTileSurfaceReady(tile: CameraTile) {
        if (isIpCamera(tile.channel)) { if (client != null) ipClients[tile.channel]?.restart() }
        else client?.startChannel(tile.channel)
    }

    override fun onTileSurfaceGone(tile: CameraTile) {
        if (isIpCamera(tile.channel)) ipClients[tile.channel]?.stop() else client?.stopChannel(tile.channel)
    }

    /** One tap (or two quick taps, depending on the settings) shows a camera alone / returns to the grid. */
    private fun onTileTapped(tile: Tile) {
        if (!focusDoubleTap) { toggleFocus(tile); return }
        val now = android.os.SystemClock.uptimeMillis()
        if (lastTapTile === tile && now - lastTapTime <= ViewConfiguration.getDoubleTapTimeout()) {
            lastTapTile = null
            toggleFocus(tile)
        } else {
            lastTapTile = tile
            lastTapTime = now
        }
    }

    private fun toggleFocus(tile: Tile) {
        if (editing) return
        if (focused == null) {
            focused = tile
            registerBack()
        } else {
            focused = null
            unregisterBack()
        }
        applyLayout()
    }

    private fun unfocus() {
        if (editing) { setEditing(false); return }
        if (tapoPanel.visibility == View.VISIBLE) { showTapo(false); return }
        focused = null
        unregisterBack()
        applyLayout()
    }

    /**
     * Shows the cameras of the current layout (or only the focused one). Hidden tiles lose their
     * surface, which stops their stream: only visible cameras are requested from the DVR.
     */
    private fun applyLayout() {
        val l = layouts.currentLayout
        grid.layout = l
        grid.focused = focused
        allTiles.forEach { t ->
            val placed = l.find(t.channel) != null
            val show = if (focused != null) t === focused else placed
            // The streams keep playing out of sight: YouTube shows its title and buttons each time a video starts again.
            val behind = t is StreamTile && placed && !show
            t.visibility = if (show || behind) View.VISIBLE else View.GONE
            t.translationX = if (behind) OUT_OF_SIGHT else 0f
            t.zoomable = t === focused
            if (t !== focused) (t as? CameraTile)?.settle()
        }
        saveZooms()
        showStreams()
        val pad = !editing && ipConfigs.any { it.channel == focused?.channel && it.kind == IpCamKind.XIONGMAI }
        ptzs.forEach { (ch, p) ->
            val on = pad && ch == focused?.channel
            if (!on) p.move(null)
            p.ready(on)
        }
        if (pad) showLens() else { zoomHeld(0f); showPtzError(null) }
        ptzPad.visibility = if (pad) View.VISIBLE else View.GONE
        if (!tapoFocused) showTapo(false) else if (tapoPanel.visibility != View.VISIBLE) tapoButton.visibility = View.VISIBLE
        updateStatus()
    }

    /** What is enlarged stays so, also the next time. */
    private fun saveZooms() {
        val edit = prefs().edit()
        allTiles.forEach { t -> t.savedZoom()?.let { edit.putString(KEY_ZOOM + t.channel, it) } ?: edit.remove(KEY_ZOOM + t.channel) }
        edit.apply()
    }

    // ---- Tapo camera: its settings ----

    private val tapoFocused get() = !editing && ipConfigs.any { it.usable && it.channel == focused?.channel && it.kind == IpCamKind.TAPO }

    /** The picture keeps the rest of the screen, to see the effect. */
    private fun showTapo(on: Boolean) {
        tapoPanel.visibility = if (on) View.VISIBLE else View.GONE
        tapoButton.visibility = if (!on && tapoFocused) View.VISIBLE else View.GONE
        gear.visibility = if (on || editing) View.GONE else View.VISIBLE
        val p = tapoPanel.layoutParams as FrameLayout.LayoutParams
        val c = content.layoutParams as FrameLayout.LayoutParams
        val right = if (on && p.width > 0) p.width else 0
        val bottom = if (on && p.width <= 0) p.height else 0
        if (c.rightMargin != right || c.bottomMargin != bottom) {
            c.setMargins(0, 0, right, bottom)
            content.layoutParams = c
        }
        if (on) { tapo?.open(); tapoPanel.refresh() }
    }

    // ---- IP camera: turn and zoom ----

    private fun buildPtzPad(): LinearLayout {
        val d = resources.displayMetrics.density
        val size = (54 * d).toInt()
        val gap = (4 * d).toInt()
        val pad = FrameLayout(this)
        fun place(m: PtzMove, col: Float, row: Float) = pad.addView(
            PtzButton(this, m) {
                when (it) {
                    PtzMove.ZOOM_IN -> zoomHeld(1.03f)
                    PtzMove.ZOOM_OUT -> zoomHeld(1 / 1.03f)
                    else -> { zoomHeld(0f); ptz?.move((focused as? CameraTile)?.pictureTurn?.move(it) ?: it) }
                }
            },
            FrameLayout.LayoutParams(size, size).apply {
                leftMargin = (col * (size + gap)).toInt(); topMargin = (row * (size + gap)).toInt()
            })
        place(PtzMove.UP, 1f, 0f); place(PtzMove.LEFT, 0f, 1f); place(PtzMove.RIGHT, 2f, 1f); place(PtzMove.DOWN, 1f, 2f)
        place(PtzMove.ZOOM_IN, 3.4f, .5f); place(PtzMove.ZOOM_OUT, 3.4f, 1.5f)
        fun textButton() = TextView(this).apply {
            gravity = Gravity.CENTER; setTextColor(Color.WHITE); textSize = 13f; maxLines = 1
            background = android.graphics.drawable.GradientDrawable().apply { setColor(Color.argb(130, 0, 0, 0)); cornerRadius = size * .16f }
        }
        val speed = textButton().apply {
            fun show() {
                text = getString(ptzSpeed.label)
                contentDescription = getString(R.string.ptz_speed, text)
            }
            show()
            setOnClickListener {                               // fast, slow, fine, then fast again
                val all = PtzSpeed.entries
                ptzSpeed = all[(ptzSpeed.ordinal + all.size - 1) % all.size]
                ptzs.values.forEach { it.speed = ptzSpeed }
                show()
            }
        }
        pad.addView(speed, FrameLayout.LayoutParams(size, size).apply {
            leftMargin = size + gap; topMargin = size + gap        // in the middle of the arrows
        })
        lensButtons = PtzLens.entries.associateWith { l ->
            textButton().apply {
                text = getString(l.label)
                contentDescription = getString(R.string.ptz_lens, text)
                setOnClickListener { ptz?.choose(l); focused?.resetZoom(); showPtzError(null); showLens() }
            }
        }
        lensButtons.forEach { (l, b) ->
            pad.addView(b, FrameLayout.LayoutParams(size, size).apply {
                leftMargin = (4.4f * (size + gap)).toInt(); topMargin = ((.5f + l.ordinal) * (size + gap)).toInt()
            })
        }
        ptzError = TextView(this).apply {
            setTextColor(Color.rgb(255, 115, 115)); setShadowLayer(3f, 1f, 1f, Color.BLACK)
            textSize = 13f; setPadding(0, 0, 0, 2 * gap); visibility = View.GONE
        }
        return LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding((20 * d).toInt(), 0, 0, (20 * d).toInt())
            addView(ptzError); addView(pad)
            visibility = View.GONE
            // The left arrow is near the edge: holding it must not start Android's back gesture.
            if (Build.VERSION.SDK_INT >= 29) addOnLayoutChangeListener { v, l, t, r, b, _, _, _, _ ->
                v.systemGestureExclusionRects = listOf(android.graphics.Rect(0, 0, r - l, b - t))
            }
        }
    }

    private fun showLens() {
        lensButtons.forEach { (l, b) ->
            (b.background as android.graphics.drawable.GradientDrawable)
                .setColor(if (ptz?.lens == l) Color.argb(230, 92, 168, 255) else Color.argb(130, 0, 0, 0))
        }
        // Remembered for the next time once it is in place.
        for (c in ipConfigs) {
            val p = ptzs[c.channel] ?: continue
            val l = if (p.changing) null else p.lens
            if (l != savedLens(c)) prefs().edit().putInt(KEY_PTZ_LENS + c.host, l?.ordinal ?: -1).apply()
        }
    }

    /** + and - enlarge the picture here, a little at once and then smoothly while held; 0 = released. */
    private fun zoomHeld(factor: Float) {
        ui.removeCallbacks(zoomTick)
        zoomFactor = factor
        if (factor == 0f) return
        focused?.zoomBy(if (factor > 1f) 1.15f else 1 / 1.15f)
        ui.postDelayed(zoomTick, 300)
    }
    private var zoomFactor = 0f
    private val zoomTick = object : Runnable {
        override fun run() { focused?.zoomBy(zoomFactor); ui.postDelayed(this, 30) }
    }

    private fun showPtzError(e: String?) {
        val changing = e == null && ptz?.changing == true
        ptzError.text = if (e != null) getString(R.string.ptz_error, e) else getString(R.string.ptz_changing)
        ptzError.setTextColor(if (e != null) Color.rgb(255, 115, 115) else Color.WHITE)
        ptzError.visibility = if (e != null || changing) View.VISIBLE else View.GONE
    }

    // ---- layouts ----

    private fun loadLayouts(): LayoutSet {
        val p = prefs()
        return LayoutSet.parse(
            p.getString(KEY_LAYOUTS, null), p.getInt(KEY_LAYOUT_CURRENT, 0),
            p.getInt(KEY_LAYOUT_LAST_LAND, -1), p.getInt(KEY_LAYOUT_LAST_PORT, -1), placeable,
        )
    }

    private fun saveLayouts() {
        prefs().edit()
            .putString(KEY_LAYOUTS, layouts.serialize())
            .putInt(KEY_LAYOUT_CURRENT, layouts.current)
            .putInt(KEY_LAYOUT_LAST_LAND, layouts.lastLandscape)
            .putInt(KEY_LAYOUT_LAST_PORT, layouts.lastPortrait)
            .apply()
    }

    private fun selectLayout(index: Int) {
        layouts.select(index)
        saveLayouts()
        if (focused != null) { focused = null; unregisterBack() }
        applyLayout()
        updateToolbar()
    }

    private fun setEditing(on: Boolean) {
        editing = on
        if (on) {
            if (focused != null) { focused = null }
            registerBack()
        } else {
            unregisterBack()
            pruneStreams()
            saveLayouts()
        }
        grid.editing = on
        allTiles.forEach { it.setEditing(on) }
        toolbar.visibility = if (on) View.VISIBLE else View.GONE
        hint.visibility = if (on) View.VISIBLE else View.GONE
        gear.visibility = if (on) View.GONE else View.VISIBLE
        applyLayout()
        updateToolbar()
    }

    override fun onLayoutEdited() {
        applyLayout()
        updateToolbar()
    }

    override fun onEmptyCellTapped(col: Int, row: Int) {
        val free = placeable.filter { layouts.currentLayout.find(it) == null }
        val names = (free.map { nameOf(it) } + getString(R.string.ip_add) + getString(R.string.stream_menu)).toTypedArray()
        AlertDialog.Builder(this)
            .setTitle(R.string.add_camera)
            .setItems(names) { _, which ->
                if (which == free.size) { addIpCamera(col, row); return@setItems }
                if (which == free.size + 1) { askStream(col, row); return@setItems }
                layouts.currentLayout.cells.add(CameraCell(free[which], col, row, 1, 1))
                onLayoutEdited()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    // ---- streams ----

    override fun nameOf(channel: Int): String =
        streamTiles.firstOrNull { it.channel == channel }?.title
            ?: ipConfigs.firstOrNull { it.channel == channel }?.name?.ifEmpty { null }
            ?: when {
                channel == IP_CAMERA -> getString(R.string.ip_camera)
                isIpCamera(channel) -> getString(R.string.ip_camera_n, channel - IP_CAMERA + 1)
                else -> getString(R.string.camera_label, channel + 1)
            }

    private fun addStreamTile(s: StreamConfig) {
        val t = StreamTile(this, s) { new ->                    // the title, once the site gives it
            streams = streams.map { if (it.channel == new.channel) new else it }
            saveStreams()
        }
        t.setOnClickListener { onTileTapped(t) }
        t.setOnLongClickListener { showStreamMenu(t); true }
        t.setEditing(editing)
        t.restoreZoom(prefs().getString(KEY_ZOOM + s.channel, null))
        streamTiles.add(t)
        grid.addView(t)
    }

    private fun showStreamMenu(t: StreamTile) {
        if (editing) return
        val menu = PopupMenu(this, t, android.view.Gravity.CENTER)
        menu.menu.add(R.string.stream_refresh)
        menu.setOnMenuItemClickListener { t.refresh(); true }
        menu.show()
    }

    private fun saveStreams() = prefs().edit().putString(KEY_STREAMS, streams.joinToString("\n") { it.serialize() }).apply()

    /** The players of the current layout run while they are on screen; the others are closed. */
    private fun showStreams() {
        streamTiles.forEach { it.update(layouts.currentLayout.find(it.channel) != null, started && it.visibility == View.VISIBLE) }
    }

    /** Forgets the streams that are in no layout any more. */
    private fun pruneStreams() {
        val gone = streamTiles.filter { t -> layouts.layouts.none { it.find(t.channel) != null } }
        if (gone.isEmpty()) return
        val edit = prefs().edit()
        gone.forEach { it.close(); grid.removeView(it); edit.remove(KEY_ZOOM + it.channel) }
        edit.apply()
        streamTiles.removeAll(gone.toSet())
        streams = streams.filter { s -> gone.none { it.channel == s.channel } }
        saveStreams()
    }

    /** Asks for a link, then adds the video in this cell, or in the first free one. */
    private fun askStream(col: Int = -1, row: Int = -1, initial: String = "") {
        val edit = EditText(this).apply {
            setSingleLine(); setText(initial); setHint(R.string.stream_link)
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
        }
        val dlg = AlertDialog.Builder(this)
            .setTitle(R.string.stream_menu)
            .setView(FrameLayout(this).apply { setPadding(48, 16, 48, 0); addView(edit) })
            .setPositiveButton(android.R.string.ok) { _, _ ->
                val text = edit.text.toString()
                val video = StreamConfig.videoOf(text)
                if (video != null) addStream(video, col, row)
                else AlertDialog.Builder(this).setMessage(R.string.stream_unknown)
                    .setPositiveButton(android.R.string.ok) { _, _ -> askStream(col, row, text) }.show()
            }
            .setNegativeButton(R.string.cancel, null)
            .create()
        dlg.window?.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE)
        dlg.show()
        edit.requestFocus()
    }

    private fun addStream(video: String, col: Int, row: Int) {
        val l = layouts.currentLayout
        val channel = (STREAM_BASE until STREAM_BASE + MAX_STREAMS).firstOrNull { c -> streams.none { it.channel == c } }
        if (channel != null) {
            val cell = CameraCell(channel, col, row, 1, 1)
            if (col >= 0 && l.fits(cell)) l.cells.add(cell) else l.add(channel)
        }
        if (channel == null || l.find(channel) == null) {
            AlertDialog.Builder(this).setMessage(R.string.stream_no_room).setPositiveButton(android.R.string.ok, null).show()
            return
        }
        val s = StreamConfig(channel, video, "")
        streams = streams + s
        addStreamTile(s)
        saveStreams()
        saveLayouts()
        if (focused != null) { focused = null; if (!editing) unregisterBack() }
        onLayoutEdited()
    }

    private fun showMainMenu(anchor: View) {
        val menu = PopupMenu(this, anchor)
        val m = menu.menu
        val sub = m.addSubMenu(0, 0, 0, R.string.layout_menu)
        layouts.layouts.forEachIndexed { i, l ->
            sub.add(1, MENU_LAYOUT_BASE + i, i, l.name).isChecked = i == layouts.current
        }
        sub.setGroupCheckable(1, true, true)
        sub.add(0, MENU_NEW_LAYOUT, 100, R.string.new_layout)
        if (focused?.zoomed == true) m.add(0, MENU_WHOLE, 0, R.string.zoom_off)
        if (focused is StreamTile) m.add(0, MENU_REFRESH, 0, R.string.stream_refresh)
        m.add(0, MENU_EDIT, 1, R.string.edit_layout)
        if (tiles.isNotEmpty()) m.add(0, MENU_FORMAT, 2, R.string.format_menu)
        if (tiles.isNotEmpty()) m.add(0, MENU_TURN, 2, R.string.turn_menu)
        m.add(0, MENU_IP_CAMERA, 2, R.string.ip_camera_menu)
        m.add(0, MENU_STREAM, 2, R.string.stream_menu)
        m.add(0, MENU_SETTINGS, 3, R.string.settings_menu)
        menu.setOnMenuItemClickListener { item ->
            when (item.itemId) {
                MENU_EDIT -> setEditing(true)
                MENU_SETTINGS -> showSettings()
                MENU_IP_CAMERA -> chooseIpCamera()
                MENU_STREAM -> askStream()
                MENU_WHOLE -> { focused?.resetZoom(); saveZooms() }
                MENU_REFRESH -> (focused as? StreamTile)?.refresh()
                MENU_FORMAT -> (focused as? CameraTile)?.let { chooseFormat(listOf(it)) } ?: chooseFormatCamera()
                MENU_TURN -> (focused as? CameraTile)?.let { chooseTurn(it) } ?: chooseTurnCamera()
                MENU_NEW_LAYOUT -> newLayout()
                else -> if (item.itemId >= MENU_LAYOUT_BASE) selectLayout(item.itemId - MENU_LAYOUT_BASE)
            }
            true
        }
        menu.show()
    }

    private fun chooseFormatCamera() {
        val names = listOf(getString(R.string.format_all)) + tiles.map { it.title }
        AlertDialog.Builder(this)
            .setTitle(R.string.format_menu)
            .setItems(names.toTypedArray()) { _, i -> chooseFormat(if (i == 0) tiles.toList() else listOf(tiles[i - 1])) }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    /** Applied as soon as a choice is touched. */
    private fun chooseFormat(chosen: List<CameraTile>) {
        val name = if (chosen.size == 1) chosen[0].title else getString(R.string.format_all)
        val current = chosen.map { it.pictureFormat }.distinct().singleOrNull()?.ordinal ?: -1
        AlertDialog.Builder(this)
            .setTitle(getString(R.string.format_title, name))
            .setSingleChoiceItems(PictureFormat.entries.map { getString(it.label) }.toTypedArray(), current) { d, i ->
                val edit = prefs().edit()
                chosen.forEach { it.pictureFormat = PictureFormat.entries[i]; edit.putInt(KEY_FORMAT + it.channel, i) }
                edit.apply()
                d.dismiss()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun chooseTurnCamera() {
        AlertDialog.Builder(this)
            .setTitle(R.string.turn_menu)
            .setItems(tiles.map { it.title }.toTypedArray()) { _, i -> chooseTurn(tiles[i]) }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun chooseTurn(tile: CameraTile) {
        AlertDialog.Builder(this)
            .setTitle(getString(R.string.turn_title, tile.title))
            .setSingleChoiceItems(PictureTurn.entries.map { getString(it.label) }.toTypedArray(), tile.pictureTurn.ordinal) { d, i ->
                tile.pictureTurn = PictureTurn.entries[i]
                prefs().edit().putInt(KEY_TURN + tile.channel, i).apply()
                d.dismiss()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun showLayoutMenu(anchor: View) {
        val menu = PopupMenu(this, anchor)
        val m = menu.menu
        layouts.layouts.forEachIndexed { i, l ->
            m.add(1, MENU_LAYOUT_BASE + i, i, l.name).isChecked = i == layouts.current
        }
        m.setGroupCheckable(1, true, true)
        m.add(0, MENU_NEW_LAYOUT, 100, R.string.new_layout)
        m.add(0, MENU_RENAME_LAYOUT, 101, R.string.rename_layout)
        m.add(0, MENU_DELETE_LAYOUT, 102, R.string.delete_layout).isEnabled = layouts.layouts.size > 1
        menu.setOnMenuItemClickListener { item ->
            when (item.itemId) {
                MENU_NEW_LAYOUT -> newLayout()
                MENU_RENAME_LAYOUT -> renameLayout()
                MENU_DELETE_LAYOUT -> deleteLayout()
                else -> if (item.itemId >= MENU_LAYOUT_BASE) selectLayout(item.itemId - MENU_LAYOUT_BASE)
            }
            true
        }
        menu.show()
    }

    private fun askName(title: Int, initial: String, done: (String) -> Unit) {
        val edit = EditText(this).apply {
            setSingleLine(); setText(initial); selectAll()
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
        }
        val box = FrameLayout(this).apply { setPadding(48, 16, 48, 0); addView(edit) }
        val dlg = AlertDialog.Builder(this)
            .setTitle(title)
            .setView(box)
            .setPositiveButton(android.R.string.ok) { _, _ ->
                val name = edit.text.toString().replace('\n', ' ').trim()
                if (name.isNotEmpty()) done(name)
            }
            .setNegativeButton(R.string.cancel, null)
            .create()
        dlg.window?.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_VISIBLE)
        dlg.show()
        edit.requestFocus()
    }

    private fun newLayout() {
        askName(R.string.new_layout_title, getString(R.string.layout_default_name, layouts.layouts.size + 1)) { name ->
            layouts.layouts.add(layouts.currentLayout.copy(name))
            selectLayout(layouts.layouts.size - 1)
        }
    }

    private fun renameLayout() {
        askName(R.string.rename_layout, layouts.currentLayout.name) { name ->
            layouts.currentLayout.name = name
            saveLayouts()
            updateToolbar()
        }
    }

    private fun deleteLayout() {
        if (layouts.layouts.size <= 1) return
        AlertDialog.Builder(this)
            .setMessage(getString(R.string.delete_layout_confirm, layouts.currentLayout.name))
            .setPositiveButton(R.string.delete) { _, _ ->
                layouts.erase(layouts.current)
                if (!editing) pruneStreams()
                selectLayout(layouts.current)
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun buildToolbar(): LinearLayout {
        fun button(text: String, onClick: () -> Unit) = Button(this).apply {
            this.text = text
            isAllCaps = false
            textSize = 14f
            minWidth = 0; minimumWidth = 0
            setOnClickListener { onClick() }
        }
        fun stepper(label: TextView, minus: () -> Unit, plus: () -> Unit) = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(button("−", minus))
            addView(label.apply { setTextColor(Color.WHITE); textSize = 14f; setPadding(12, 0, 12, 0) })
            addView(button("+", plus))
            setPadding(0, 0, 24, 0)
        }
        fun edit(block: CameraLayout.() -> Unit) { layouts.currentLayout.block(); onLayoutEdited() }

        layoutButton = button("") { showLayoutMenu(layoutButton) }
        colsLabel = TextView(this)
        rowsLabel = TextView(this)
        orientButton = button("") {
            edit {
                orientation = when (orientation) {
                    LayoutOrientation.LANDSCAPE -> LayoutOrientation.PORTRAIT
                    LayoutOrientation.PORTRAIT -> LayoutOrientation.NONE
                    LayoutOrientation.NONE -> LayoutOrientation.LANDSCAPE
                }
            }
            layouts.select(layouts.current)  // remember it for its new orientation
        }
        val reset = button(getString(R.string.reset_layout)) {
            val l = layouts.currentLayout
            val shape = if (grid.width >= grid.height) LayoutOrientation.LANDSCAPE else LayoutOrientation.PORTRAIT
            val fresh = CameraLayout.auto(l.name, shape, placeable)
            l.cols = fresh.cols; l.rows = fresh.rows
            l.cells.clear(); l.cells.addAll(fresh.cells)
            onLayoutEdited()
        }
        val done = button(getString(R.string.done)) { setEditing(false) }

        val top = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            addView(layoutButton, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
            addView(done)
        }
        val controls = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(stepper(colsLabel, { edit { resize(cols - 1, rows) } }, { edit { resize(cols + 1, rows) } }))
            addView(stepper(rowsLabel, { edit { resize(cols, rows - 1) } }, { edit { resize(cols, rows + 1) } }))
            addView(orientButton)
            addView(reset)
        }
        return LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(20, 22, 26))
            setPadding(8, 4, 8, 4)
            addView(top)
            addView(HorizontalScrollView(this@MainActivity).apply { addView(controls) })
            visibility = View.GONE
        }
    }

    private fun updateToolbar() {
        val l = layouts.currentLayout
        layoutButton.text = getString(R.string.layout_button, l.name)
        colsLabel.text = resources.getQuantityString(R.plurals.columns, l.cols, l.cols)
        rowsLabel.text = resources.getQuantityString(R.plurals.rows, l.rows, l.rows)
        orientButton.text = getString(when (l.orientation) {
            LayoutOrientation.LANDSCAPE -> R.string.orient_landscape
            LayoutOrientation.PORTRAIT -> R.string.orient_portrait
            LayoutOrientation.NONE -> R.string.orient_none
        })
    }

    private fun registerBack() {
        if (Build.VERSION.SDK_INT >= 33 && backCallback == null) {
            val cb = OnBackInvokedCallback { unfocus() }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb)
            backCallback = cb
        }
    }

    private fun unregisterBack() {
        if (Build.VERSION.SDK_INT >= 33) {
            (backCallback as? OnBackInvokedCallback)?.let { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it) }
            backCallback = null
        }
    }

    @Deprecated("Used below API 33")
    override fun onBackPressed() {
        if (focused != null || editing) unfocus() else @Suppress("DEPRECATION") super.onBackPressed()
    }

    // ---- DVR client callbacks (network thread) ----

    override fun onFrame(channel: Int, data: ByteArray, keyFrame: Boolean) {
        tileByChannel.getOrNull(channel)?.decoder?.submit(data, keyFrame)
    }

    override fun onStreamInfo(channel: Int, width: Int, height: Int) {
        val tile = tileByChannel.getOrNull(channel) ?: return
        if (width > 0 && height > 0) ui.post { tile.setStreamSize(width, height) }
    }

    override fun onState(state: DvrClient.State, message: String?) {
        ui.post {
            connectionText = when (state) {
                DvrClient.State.CONNECTED -> null
                DvrClient.State.CONNECTING -> getString(R.string.state_connecting)
                DvrClient.State.DISCONNECTED -> getString(R.string.state_disconnected, message ?: "?")
                DvrClient.State.AUTH_FAILED -> getString(R.string.state_auth)
            }
            updateStatus()
        }
    }

    // ---- IP camera callbacks (network thread) ----

    override fun onIpState(channel: Int, state: IpCamClient.Status, message: String?) {
        ui.post {
            tileByChannel[channel]?.setStatus(when (state) {
                IpCamClient.Status.CONNECTED, IpCamClient.Status.DIRECT -> null
                IpCamClient.Status.CONNECTING -> getString(R.string.ip_connecting)
                IpCamClient.Status.DISCONNECTED -> getString(R.string.ip_disconnected, message ?: "?")
                IpCamClient.Status.AUTH_FAILED -> getString(R.string.ip_auth)
            })
        }
    }

    /** Waits for the decoder, so the first key picture is not lost (the next one can be seconds away). */
    override fun onIpFormat(channel: Int, h265: Boolean) {
        val done = CountDownLatch(1)
        ui.post { tileByChannel[channel]?.setCodec(h265); done.countDown() }
        done.await(3, TimeUnit.SECONDS)
    }

    override fun onIpFrame(channel: Int, data: ByteArray, keyFrame: Boolean) {
        tileByChannel[channel]?.decoder?.submit(data, keyFrame)
    }

    private fun updateStatus() {
        // The connection text is about the DVR: useless while an IP camera or a stream is shown alone.
        val text = connectionText.takeIf { (focused?.channel ?: 0) < IP_CAMERA } ?: when {
            editing || focused != null -> null
            placeable.isEmpty() -> getString(R.string.no_camera)
            layouts.currentLayout.cells.isEmpty() -> getString(R.string.layout_empty, layouts.currentLayout.name)
            else -> null
        }
        status.text = text
        status.visibility = if (text == null) View.GONE else View.VISIBLE
    }

    // ---- settings ----

    private fun prefs() = getSharedPreferences("dvr", MODE_PRIVATE)

    private fun loadConfig(): DvrConfig {
        val p = prefs()
        return DvrConfig(
            host = p.getString(KEY_HOST, "192.168.1.18")!!,
            port = p.getInt(KEY_PORT, 9000),
            user = p.getString(KEY_USER, "admin")!!,
            password = p.getString(KEY_PASSWORD, "")!!,
            channels = p.getInt(KEY_CHANNELS, 8).coerceIn(1, 16),
            disabled = p.getString(KEY_DISABLED, "")!!.split(',').mapNotNull { it.trim().toIntOrNull() }.toSet(),
        )
    }

    private fun channelsOf(count: Int, disabled: Set<Int>, ips: List<IpCamConfig>): List<Int> =
        (0 until count).filter { it !in disabled } + ips.filter { it.usable }.map { it.channel }

    private fun updateChannels(after: List<Int>) = streams.map { it.channel }.let { layouts.updateChannels(enabledChannels + it, after + it) }

    /** The first IP camera has the keys "ip_host"…, the next ones "ip2_host"… */
    private fun ipKey(slot: Int, key: String) = if (slot == 0) "ip_$key" else "ip${slot + 1}_$key"

    /** Null: no camera in this slot. */
    private fun loadIpConfig(slot: Int): IpCamConfig? {
        val p = prefs()
        fun text(key: String, default: String = "") = p.getString(ipKey(slot, key), default)!!
        return IpCamConfig(
            channel = IP_CAMERA + slot,
            name = text("name"),
            enabled = p.getBoolean(ipKey(slot, "enabled"), false),
            host = text("host"),
            port = p.getInt(ipKey(slot, "port"), 554),
            user = text("user", "admin"),
            password = text("password"),
            lowRes = p.getBoolean(ipKey(slot, "low_res"), false),
            path = text("path"),
        ).takeIf { it.host.isNotBlank() }
    }

    /** Keeps the settings of a camera (null: forgets it), puts it in the layouts and starts again with it. */
    private fun saveIpCamera(channel: Int, c: IpCamConfig?, col: Int = -1, row: Int = -1) {
        val slot = channel - IP_CAMERA
        updateChannels(channelsOf(config.channels, config.disabled, (ipConfigs.filter { it.channel != channel } + listOfNotNull(c)).sortedBy { it.channel }))
        val cell = CameraCell(channel, col, row, 1, 1)
        val l = layouts.currentLayout
        if (col >= 0 && l.find(channel) != null) {          // the cell that was touched instead of the first free one
            val before = l.cells.toList()
            l.remove(channel)
            if (l.fits(cell)) l.cells.add(cell) else { l.cells.clear(); l.cells.addAll(before) }
        }
        saveLayouts()
        val e = prefs().edit()
        if (c == null) {
            tileByChannel.getOrNull(channel)?.resetZoom()
            for (k in listOf("name", "enabled", "host", "port", "user", "password", "low_res", "path")) e.remove(ipKey(slot, k))
            e.remove(KEY_FORMAT + channel).remove(KEY_TURN + channel).remove(KEY_ZOOM + channel)
        } else {
            e.putString(ipKey(slot, "name"), c.name)
                .putBoolean(ipKey(slot, "enabled"), c.enabled)
                .putString(ipKey(slot, "host"), c.host)
                .putInt(ipKey(slot, "port"), c.port)
                .putString(ipKey(slot, "user"), c.user)
                .putString(ipKey(slot, "password"), c.password)
                .putBoolean(ipKey(slot, "low_res"), c.lowRes)
                .putString(ipKey(slot, "path"), c.path)
        }
        e.apply()
        IpCamClient.forgetRefusal(channel)
        recreate()
    }

    private fun chooseIpCamera() {
        if (ipConfigs.isEmpty()) { addIpCamera(); return }
        val names = ipConfigs.map { nameOf(it.channel) + if (it.usable) "" else " " + getString(R.string.ip_hidden) } + getString(R.string.ip_add) +
            getString(if (loadRelay().used) R.string.relay_on else R.string.relay_off)
        AlertDialog.Builder(this)
            .setTitle(R.string.ip_cameras)
            .setItems(names.toTypedArray()) { _, i ->
                if (i < ipConfigs.size) showIpCamera(ipConfigs[i], false) else if (i == ipConfigs.size) addIpCamera() else showRelay()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun loadRelay() = prefs().let { p ->
        RelayConfig(p.getBoolean(KEY_RELAY + "enabled", false), p.getString(KEY_RELAY + "host", "")!!, p.getInt(KEY_RELAY + "port", 8554),
            p.getString(KEY_RELAY + "user", "")!!, p.getString(KEY_RELAY + "password", "")!!)
    }

    /** Address and account of the user's own DVR. */
    private fun showRelay() {
        val c = loadRelay()
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(48, 24, 48, 0) }
        val enabled = CheckBox(this).apply { setText(R.string.relay_enabled); isChecked = c.enabled || c.host.isEmpty(); box.addView(this) }
        fun field(label: Int, value: String, type: Int) = EditText(this).apply {
            box.addView(TextView(this@MainActivity).apply { setText(label) })
            setSingleLine(); setHint(label); setText(value); inputType = type
            box.addView(this)
        }
        val host = field(R.string.relay_host, c.host, InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI)
        val port = field(R.string.relay_port, c.port.toString(), InputType.TYPE_CLASS_NUMBER)
        val user = field(R.string.relay_user, c.user, InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS)
        val pass = field(R.string.relay_password, c.password, InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD)
        box.addView(TextView(this).apply { setText(R.string.relay_note); alpha = 0.6f; setPadding(0, 16, 0, 0) })
        val dlg = AlertDialog.Builder(this)
            .setTitle(R.string.relay_title)
            .setView(ScrollView(this).apply { addView(box) })
            .setPositiveButton(R.string.save, null)
            .setNegativeButton(R.string.cancel, null)
            .show()
        dlg.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            if (enabled.isChecked && host.text.isBlank()) { host.error = getString(R.string.relay_no_host); host.requestFocus(); return@setOnClickListener }
            dlg.dismiss()
            prefs().edit().putBoolean(KEY_RELAY + "enabled", enabled.isChecked)
                .putString(KEY_RELAY + "host", host.text.toString().trim())
                .putInt(KEY_RELAY + "port", port.text.toString().toIntOrNull()?.takeIf { it in 1..65535 } ?: 8554)
                .putString(KEY_RELAY + "user", user.text.toString().trim())
                .putString(KEY_RELAY + "password", pass.text.toString())
                .apply()
            IpCamClient.forgetRelayRefusal()
            recreate()
        }
    }

    private fun addIpCamera(col: Int = -1, row: Int = -1) {
        val channel = (IP_CAMERA until IP_CAMERA + MAX_IP_CAMERAS).firstOrNull { c -> ipConfigs.none { it.channel == c } }
        if (channel == null) AlertDialog.Builder(this).setMessage(R.string.ip_no_room).setPositiveButton(android.R.string.ok, null).show()
        else showIpCamera(IpCamConfig(channel, enabled = true, user = "", path = IpCamConfig.TAPO_PATH), true, col, row)
    }

    private fun showIpCamera(c: IpCamConfig, isNew: Boolean, col: Int = -1, row: Int = -1) {
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(48, 24, 48, 0) }
        fun check(text: Int, on: Boolean) = CheckBox(this).apply { setText(text); isChecked = on; box.addView(this) }
        fun label(text: Int) = TextView(this).apply { setText(text); box.addView(this) }
        fun field(label: Int, value: String, type: Int) = EditText(this).apply {
            label(label)
            setSingleLine(); setHint(label); setText(value); inputType = type
            box.addView(this)
        }
        val uri = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
        val name = field(R.string.ip_name, c.name, InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES)
        name.setHint(R.string.ip_name_hint)
        name.filters = arrayOf(android.text.InputFilter.LengthFilter(40))
        label(R.string.ip_kind)
        val kind = Spinner(this).apply {
            adapter = ArrayAdapter(this@MainActivity, android.R.layout.simple_spinner_dropdown_item, IpCamKind.entries.map { getString(it.label) })
            setSelection(c.kind.ordinal)
            box.addView(this)
        }
        val host = field(R.string.host, c.host, uri)
        val port = field(R.string.ip_port, c.port.toString(), InputType.TYPE_CLASS_NUMBER)
        val user = field(R.string.user, c.user, InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS)
        val pass = field(R.string.password, c.password, InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD)
        val pathLabel = label(R.string.ip_path)
        val path = EditText(this).apply { setSingleLine(); setText(if (c.kind == IpCamKind.OTHER) c.path else ""); inputType = uri; box.addView(this) }
        val low = check(R.string.ip_low_res, c.lowRes)
        val enabled = check(R.string.ip_enabled, c.enabled)
        val note = TextView(this).apply { alpha = 0.6f; setPadding(0, 16, 0, 0); box.addView(this) }
        fun chosen() = IpCamKind.entries[kind.selectedItemPosition.coerceAtLeast(0)]
        fun showKind() {
            val other = if (chosen() == IpCamKind.OTHER) View.VISIBLE else View.GONE
            pathLabel.visibility = other; path.visibility = other
            note.setText(chosen().note)
            // The account every iCSee camera comes with.
            if (chosen() == IpCamKind.XIONGMAI && user.text.isEmpty()) user.setText("admin")
            else if (chosen() == IpCamKind.TAPO && user.text.toString() == "admin") user.setText("")
        }
        showKind()
        kind.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
            override fun onItemSelected(parent: AdapterView<*>?, view: View?, position: Int, id: Long) = showKind()
            override fun onNothingSelected(parent: AdapterView<*>?) {}
        }

        val dlg = AlertDialog.Builder(this)
            .setTitle(if (isNew) R.string.ip_add_title else R.string.ip_camera)
            .setView(ScrollView(this).apply { addView(box) })
            .setPositiveButton(R.string.save, null)
            .setNegativeButton(R.string.cancel, null)
            .apply { if (!isNew) setNeutralButton(R.string.ip_remove) { _, _ -> removeIpCamera(c) } }
            .show()
        // Set here, so the window stays open when the address is missing.
        dlg.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            if (host.text.isBlank()) { host.error = getString(R.string.ip_no_host); host.requestFocus(); return@setOnClickListener }
            dlg.dismiss()
            saveIpCamera(c.channel, IpCamConfig(
                c.channel, name.text.toString().replace('\n', ' ').trim(), enabled.isChecked, host.text.toString().trim(),
                port.text.toString().toIntOrNull()?.takeIf { it in 1..65535 } ?: 554,
                user.text.toString().trim(), pass.text.toString(), low.isChecked,
                when (chosen()) {
                    IpCamKind.TAPO -> IpCamConfig.TAPO_PATH
                    IpCamKind.XIONGMAI -> ""
                    IpCamKind.OTHER -> path.text.toString().trim().ifEmpty { "/" }
                },
            ), col, row)
        }
    }

    private fun removeIpCamera(c: IpCamConfig) {
        AlertDialog.Builder(this)
            .setMessage(getString(R.string.ip_remove_confirm, nameOf(c.channel)))
            .setPositiveButton(R.string.delete) { _, _ -> saveIpCamera(c.channel, null) }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    private fun showSettings() {
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(48, 24, 48, 0) }
        fun field(hint: Int, value: String, type: Int): EditText = EditText(this).apply {
            setSingleLine(); setHint(hint); setText(value); inputType = type
            box.addView(TextView(this@MainActivity).apply { setText(hint) })
            box.addView(this)
        }
        val host = field(R.string.host, config.host, InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI)
        val port = field(R.string.port, config.port.toString(), InputType.TYPE_CLASS_NUMBER)
        val user = field(R.string.user, config.user, InputType.TYPE_CLASS_TEXT)
        val pass = field(R.string.password, config.password, InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD)
        val chans = field(R.string.channels, config.channels.toString(), InputType.TYPE_CLASS_NUMBER)

        // One checkbox per camera; unchecked cameras are neither shown nor requested.
        box.addView(TextView(this).apply { setText(R.string.active_cameras); setPadding(0, 24, 0, 0) })
        val checks = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        box.addView(checks)
        val enabled = BooleanArray(16) { it !in config.disabled }
        fun rebuildChecks() {
            checks.removeAllViews()
            val count = (chans.text.toString().toIntOrNull() ?: 0).coerceIn(0, 16)
            var row: LinearLayout? = null
            for (ch in 0 until count) {
                if (ch % 4 == 0) {
                    row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
                    checks.addView(row)
                }
                row!!.addView(CheckBox(this).apply {
                    text = (ch + 1).toString()
                    isChecked = enabled[ch]
                    setOnCheckedChangeListener { _, on -> enabled[ch] = on }
                }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
            }
            // pad the last row so the columns stay aligned
            if (count % 4 != 0) repeat(4 - count % 4) {
                row?.addView(View(this), LinearLayout.LayoutParams(0, 0, 1f))
            }
        }
        rebuildChecks()
        chans.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) = rebuildChecks()
        })
        val checkUpdates = CheckBox(this).apply {
            setText(R.string.check_updates)
            isChecked = prefs().getBoolean(Updater.KEY_CHECK, true)
            setPadding(paddingLeft, 24, paddingRight, 0)
        }
        val doubleTap = CheckBox(this).apply {
            setText(R.string.focus_double_tap)
            isChecked = focusDoubleTap
            setPadding(paddingLeft, 24, paddingRight, 0)
        }
        box.addView(doubleTap)
        box.addView(checkUpdates)
        box.addView(TextView(this).apply {
            text = getString(R.string.version_label, updater.currentVersion)
            alpha = 0.6f
            setPadding(0, 16, 0, 0)
        })

        AlertDialog.Builder(this)
            .setTitle(R.string.settings_title)
            .setView(ScrollView(this).apply { addView(box) })
            .setPositiveButton(R.string.save) { _, _ ->
                val count = (chans.text.toString().toIntOrNull() ?: 8).coerceIn(1, 16)
                val disabled = (0 until count).filter { !enabled[it] }.toSet()
                updateChannels(channelsOf(count, disabled, ipConfigs))
                saveLayouts()
                prefs().edit()
                    .putString(KEY_HOST, host.text.toString().trim())
                    .putInt(KEY_PORT, port.text.toString().toIntOrNull() ?: 9000)
                    .putString(KEY_USER, user.text.toString())
                    .putString(KEY_PASSWORD, pass.text.toString())
                    .putInt(KEY_CHANNELS, count)
                    .putString(KEY_DISABLED, disabled.joinToString(","))
                    .putBoolean(KEY_CONFIGURED, true)
                    .putBoolean(Updater.KEY_CHECK, checkUpdates.isChecked)
                    .putBoolean(KEY_FOCUS_DOUBLE_TAP, doubleTap.isChecked)
                    .apply()
                recreate()
            }
            .setNegativeButton(R.string.cancel, null)
            .setNeutralButton(R.string.update_check_now) { _, _ -> updater.check(manual = true) }
            .show()
    }

    @Suppress("DEPRECATION")
    private fun hideSystemBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            window.decorView.systemUiVisibility = (View.SYSTEM_UI_FLAG_FULLSCREEN
                or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY)
        }
    }

    companion object {
        private const val KEY_HOST = "host"
        private const val KEY_PORT = "port"
        private const val KEY_USER = "user"
        private const val KEY_PASSWORD = "password"
        private const val KEY_CHANNELS = "channels"
        private const val KEY_DISABLED = "disabled"
        private const val KEY_CONFIGURED = "configured"
        private const val KEY_LAYOUTS = "layouts"
        private const val KEY_LAYOUT_CURRENT = "layout_current"
        private const val KEY_LAYOUT_LAST_LAND = "layout_last_landscape"
        private const val KEY_LAYOUT_LAST_PORT = "layout_last_portrait"
        private const val STATE_EDITING = "editing"
        private const val KEY_FOCUS_DOUBLE_TAP = "focus_double_tap"
        private const val MENU_EDIT = 1
        private const val MENU_SETTINGS = 2
        private const val MENU_NEW_LAYOUT = 3
        private const val MENU_RENAME_LAYOUT = 4
        private const val MENU_DELETE_LAYOUT = 5
        private const val MENU_IP_CAMERA = 6
        private const val MENU_FORMAT = 7
        private const val MENU_STREAM = 8
        private const val MENU_REFRESH = 9
        private const val MENU_TURN = 10
        private const val MENU_WHOLE = 11
        private const val OUT_OF_SIGHT = 100000f
        private const val KEY_STREAMS = "streams"
        private const val KEY_PTZ_SPEED = "ptz_speed"
        private const val KEY_RELAY = "relay_"
        private const val KEY_PTZ_LENS = "ptz_lens_"
        private const val KEY_FORMAT = "picture_format_"
        private const val KEY_TURN = "picture_turn_"
        private const val KEY_ZOOM = "picture_zoom_"
        private const val MENU_LAYOUT_BASE = 100
    }
}
