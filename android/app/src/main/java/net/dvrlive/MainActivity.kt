package net.dvrlive

import android.app.Activity
import android.app.AlertDialog
import android.content.res.Configuration
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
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
import kotlin.concurrent.thread

class MainActivity : Activity(), CameraTile.Callbacks, DvrClient.Listener, LayoutGrid.Listener, IpCamClient.Listener {

    private val ui = Handler(Looper.getMainLooper())
    /** Everything the user added. The screen was made with it, unless [rebuild]. */
    private var cams = CameraSet()
    private var rebuild = false
    /** Channels removed since: what is kept about their picture must not come back. */
    private val forgotten = HashSet<Int>()
    private var manager: CameraManager? = null
    private lateinit var tiles: Array<CameraTile>
    /** Videos from the Internet (YouTube, Angelcam), next to the cameras. */
    private val streamTiles = ArrayList<StreamTile>()
    private val allTiles: List<Tile> get() = tiles.toList() + streamTiles
    private val placeable: List<Int> get() = cams.placeable
    private var started = false
    /** Tile for each DVR channel, null when the camera is disabled. */
    private lateinit var tileByChannel: Array<CameraTile?>
    private lateinit var grid: LayoutGrid
    private lateinit var layouts: LayoutSet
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
        cams = CameraSet.load(prefs())
        ipConfigs = cams.ips
        ipClients = ipConfigs.filter { it.usable }.associate { it.channel to IpCamClient(it, cams.relay, this) }
        updater = Updater(this)

        val root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        val enabledChannels = cams.enabled
        layouts = loadLayouts()
        focusDoubleTap = prefs().getBoolean(KEY_FOCUS_DOUBLE_TAP, false)
        grid = LayoutGrid(this, this)
        tiles = Array(enabledChannels.size) { i ->
            CameraTile(this, enabledChannels[i], nameOf(enabledChannels[i]), this).apply {
                pictureFormat = PictureFormat.entries.getOrElse(prefs().getInt(CameraSet.KEY_FORMAT + channel, 0)) { PictureFormat.ORIGINAL }
                pictureTurn = PictureTurn.entries.getOrElse(prefs().getInt(CameraSet.KEY_TURN + channel, 0)) { PictureTurn.NONE }
                restoreZoom(prefs().getString(CameraSet.KEY_ZOOM + channel, null))
                setOnClickListener { onTileTapped(this) }
            }
        }
        tileByChannel = arrayOfNulls(IP_CAMERA + MAX_IP_CAMERAS)
        tiles.forEach { tileByChannel[it.channel] = it; grid.addView(it) }
        cams.streams.filter { !it.hidden }.forEach { addStreamTile(it) }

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
        status.setOnClickListener { openManager() }
        status.isClickable = false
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

        val selection = savedInstanceState?.getIntArray(STATE_MANAGER)
        if (selection != null) openManager(selection)
        updater.checkAtStartup()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBoolean(STATE_EDITING, editing)
        manager?.let { outState.putIntArray(STATE_MANAGER, it.selection) }
    }

    override fun onResume() {
        super.onResume()
        updater.onResume()
    }

    override fun onDestroy() {
        manager?.let { manager = null; it.dismiss() }
        streamTiles.forEach { it.close() }
        updater.release()
        super.onDestroy()
    }

    override fun onStart() {
        super.onStart()
        val c = RelayedDvr(cams.dvr, cams.relay, this)
        client = c
        tiles.filter { it.surfaceReady && it.visibility == View.VISIBLE }.forEach {
            if (isIpCamera(it.channel)) ipClients[it.channel]?.start() else if (it.decoder != null) c.startChannel(it.channel)
        }
        if (tiles.any { !isIpCamera(it.channel) }) c.start()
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
        ui.post(relayCheck)
    }

    override fun onStop() {
        ui.removeCallbacks(fpsTicker)
        ui.removeCallbacks(relayCheck)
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
        val now = SystemClock.uptimeMillis()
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
        allTiles.filter { it.channel !in forgotten }.forEach { t -> t.savedZoom()?.let { edit.putString(CameraSet.KEY_ZOOM + t.channel, it) } ?: edit.remove(CameraSet.KEY_ZOOM + t.channel) }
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
            saveLayouts()
        }
        grid.editing = on
        allTiles.forEach { it.setEditing(on) }
        showTexts()
        toolbar.visibility = if (on) View.VISIBLE else View.GONE
        hint.visibility = if (on) View.VISIBLE else View.GONE
        gear.visibility = if (on) View.GONE else View.VISIBLE
        applyLayout()
        updateToolbar()
    }

    private fun showTexts() {
        val hide = prefs().getBoolean(KEY_HIDE_TEXT, false)
        allTiles.forEach { it.hideText = hide }
    }

    override fun onLayoutEdited() {
        applyLayout()
        updateToolbar()
    }

    override fun onEmptyCellTapped(col: Int, row: Int) {
        val free = placeable.filter { layouts.currentLayout.find(it) == null }
        val names = (free.map { nameOf(it) } + getString(R.string.cameras_menu)).toTypedArray()
        AlertDialog.Builder(this)
            .setTitle(R.string.add_camera)
            .setItems(names) { _, which ->
                if (which == free.size) { openManager(); return@setItems }
                layouts.currentLayout.cells.add(CameraCell(free[which], col, row, 1, 1))
                onLayoutEdited()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
    }

    // ---- streams ----

    override fun nameOf(channel: Int): String =
        cams.stream(channel)?.let { s -> s.name.ifBlank { s.title }.ifBlank { getString(R.string.stream_name) } }
            ?: cams.ip(channel)?.name?.ifEmpty { null }
            ?: cams.dvrNames[channel]
            ?: when {
                channel == IP_CAMERA -> getString(R.string.ip_camera)
                isIpCamera(channel) -> getString(R.string.ip_camera_n, channel - IP_CAMERA + 1)
                else -> getString(R.string.camera_label, channel + 1)
            }

    private fun addStreamTile(s: StreamConfig) {
        val t = StreamTile(this, s) { new ->                    // the title, once the site gives it
            cams.stream(new.channel)?.takeIf { it.video == new.video }?.let {
                cams = cams.withStream(it.copy(title = new.title))
                cams.save(prefs())
                manager?.refresh()
            }
        }
        t.setOnClickListener { onTileTapped(t) }
        t.setOnLongClickListener { showStreamMenu(t); true }
        t.setEditing(editing)
        t.restoreZoom(prefs().getString(CameraSet.KEY_ZOOM + s.channel, null))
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

    /** The players of the current layout run while they are on screen; the others are closed. */
    private fun showStreams() {
        streamTiles.forEach { it.update(layouts.currentLayout.find(it.channel) != null, started && it.visibility == View.VISIBLE) }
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
        m.add(0, MENU_CAMERAS, 2, R.string.cameras_menu)
        m.add(0, MENU_SETTINGS, 3, R.string.settings_menu)
        menu.setOnMenuItemClickListener { item ->
            when (item.itemId) {
                MENU_EDIT -> setEditing(true)
                MENU_SETTINGS -> showSettings()
                MENU_CAMERAS -> openManager()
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
                chosen.forEach { it.pictureFormat = PictureFormat.entries[i]; edit.putInt(CameraSet.KEY_FORMAT + it.channel, i) }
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
                prefs().edit().putInt(CameraSet.KEY_TURN + tile.channel, i).apply()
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
    override fun onIpFormat(channel: Int, h265: Boolean, low: Boolean) {
        val done = CountDownLatch(1)
        ui.post { tileByChannel[channel]?.setCodec(h265, low); done.countDown() }
        done.await(3, TimeUnit.SECONDS)
    }

    override fun onIpFrame(channel: Int, data: ByteArray, keyFrame: Boolean) {
        tileByChannel[channel]?.decoder?.submit(data, keyFrame)
    }

    private fun updateStatus() {
        // The connection text is about the DVR: useless while an IP camera or a stream is shown alone.
        val text = connectionText.takeIf { (focused?.channel ?: 0) < IP_CAMERA } ?: when {
            editing || focused != null -> null
            cams.isEmpty -> getString(R.string.no_camera)
            placeable.isEmpty() -> getString(R.string.all_hidden)
            layouts.currentLayout.cells.isEmpty() -> getString(R.string.layout_empty, layouts.currentLayout.name)
            else -> null
        }
        status.text = text
        status.isClickable = cams.isEmpty && !editing
        status.visibility = if (text == null) View.GONE else View.VISIBLE
    }

    private fun prefs() = getSharedPreferences("dvr", MODE_PRIVATE)

    // ---- "Gestion des caméras" ----

    private fun message(text: String) { AlertDialog.Builder(this).setMessage(text).setPositiveButton(android.R.string.ok, null).show() }

    private fun openManager(selection: IntArray = IntArray(0)) {
        if (manager != null) return
        val m = CameraManager(this, selection, object : CameraManager.Actions {
            override fun rows() = cameraRows()
            override fun add() = chooseSource()
            override fun edit(id: Int) = editRow(id)
            override fun remove(ids: List<Int>) = removeRows(ids)
            override fun rename(id: Int) = askName(R.string.cameras_rename_title, nameOf(id)) { renameCamera(id, it.take(40)) }
            override fun hide(ids: List<Int>, hide: Boolean) {
                val shown = if (hide) emptyList() else ids.filter { it >= STREAM_BASE && cams.stream(it)?.hidden == true }
                change(ids.fold(cams) { s, id -> s.hide(id, hide) }, shown)
            }
        })
        manager = m
        m.setOnDismissListener {
            if (manager !== m) return@setOnDismissListener      // the activity is going
            manager = null
            if (rebuild) recreate() else hideSystemBars()
        }
        m.show()
    }

    private fun cameraRows(): List<CameraRow> {
        val via = if (cams.relay.used) getString(R.string.origin_relay) else ""
        val rows = ArrayList<CameraRow>()
        for (ch in 0 until cams.dvr.channels) if (ch !in cams.dvrRemoved)
            rows += CameraRow(ch, nameOf(ch), getString(R.string.origin_swann, ch + 1) + if (cams.dvrFromRelay) via else "", ch in cams.dvr.disabled)
        for (c in cams.ips) {
            val kind = when (c.kind) { IpCamKind.TAPO -> "Tapo"; IpCamKind.XIONGMAI -> "iCSee"; IpCamKind.OTHER -> getString(R.string.ip_camera) }
            rows += CameraRow(c.channel, nameOf(c.channel), "$kind  ·  ${c.host}" + if (c.fromRelay) via else "", !c.enabled)
        }
        for (s in cams.streams) rows += CameraRow(s.channel, nameOf(s.channel), getString(if (s.isAngelcam) R.string.origin_angelcam else R.string.origin_youtube), s.hidden)
        if (cams.relay.host.isNotBlank()) rows += CameraRow(CameraRow.RELAY, getString(R.string.relay_row), cams.relay.host + if (cams.relay.enabled) "" else getString(R.string.relay_unused))
        return rows
    }

    /**
     * Keeps [now], and puts the cameras that appear in the layouts. The streams only go where they are asked: [streams], in the
     * current layout. The screen is made again with them, when the list of the cameras is closed if it is open.
     */
    private fun change(now: CameraSet, streams: List<Int> = emptyList()) {
        val old = cams
        val before = old.placeable
        layouts.updateChannels(before, now.placeable.filter { it in before || it < STREAM_BASE })
        streams.forEach { layouts.currentLayout.add(it) }
        now.ips.filter { it != old.ip(it.channel) }.forEach { IpCamClient.forgetRefusal(it.channel) }
        if (now.relay != old.relay) { IpCamClient.forgetRelayRefusal(); relayNext = 0 }
        forgotten += now.forget
        now.save(prefs())
        cams = now.copy(forget = emptySet())
        saveLayouts()
        rebuild = true
        manager?.refresh() ?: recreate()
    }

    private fun renameCamera(channel: Int, name: String) {
        val s = cams.stream(channel)
        val c = cams.ip(channel)
        cams = when {
            s != null -> cams.withStream(s.copy(name = name))
            c != null -> cams.withIp(c.copy(name = name))
            name == getString(R.string.camera_label, channel + 1) -> cams.copy(dvrNames = cams.dvrNames - channel)
            else -> cams.copy(dvrNames = cams.dvrNames + (channel to name))
        }
        cams.save(prefs())
        tileByChannel.getOrNull(channel)?.title = nameOf(channel)
        cams.stream(channel)?.let { now -> streamTiles.firstOrNull { it.channel == channel && it.video == now.video }?.configure(now) }
        manager?.refresh()
    }

    private fun removeRows(all: List<Int>) {
        val relay = CameraRow.RELAY in all
        val ids = all - CameraRow.RELAY
        fun removed() = ids.fold(cams) { s, id -> s.remove(id) }
        fun askRelay() {
            if (cams.let { removed() }.let { s -> !s.dvrFromRelay && s.ips.none { it.fromRelay } }) {
                if (ids.isNotEmpty()) { change(removed().removeRelay(true)); return }
                AlertDialog.Builder(this).setMessage(R.string.relay_remove).setNegativeButton(R.string.cancel, null)
                    .setPositiveButton(R.string.delete) { _, _ -> change(removed().removeRelay(true)) }.show()
                return
            }
            AlertDialog.Builder(this).setMessage(R.string.relay_remove_keep)
                .setPositiveButton(R.string.relay_keep) { _, _ -> change(removed().removeRelay(true)) }
                .setNegativeButton(R.string.relay_drop) { _, _ -> change(removed().removeRelay(false)) }
                .setNeutralButton(R.string.cancel, null).show()
        }
        if (ids.isEmpty()) { askRelay(); return }
        var text = if (ids.size == 1) getString(R.string.cameras_remove_one, nameOf(ids[0])) else getString(R.string.cameras_remove_many, ids.size)
        if (!relay) {
            if (ids.any { cams.ip(it)?.fromRelay ?: (it < IP_CAMERA && cams.dvrFromRelay) }) text += "\n\n" + getString(R.string.cameras_remove_relay)
            else if (ids[0] < IP_CAMERA && ids.size < cams.dvr.channels - cams.dvrRemoved.size) text += "\n\n" + getString(R.string.cameras_remove_dvr)
        }
        AlertDialog.Builder(this).setMessage(text).setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.delete) { _, _ -> if (relay) askRelay() else change(removed()) }.show()
    }

    private fun editRow(id: Int) {
        if (id == CameraRow.RELAY) showRelay(false)
        else if (id >= STREAM_BASE) cams.stream(id)?.let { showStream(it, false) }
        else if (isIpCamera(id)) cams.ip(id)?.let { showIpCamera(it, false) }
        else showDvr(false)
    }

    private fun chooseSource() {
        val choices = listOf(R.string.source_ip to R.string.source_ip_note, R.string.source_swann to R.string.source_swann_note,
            R.string.source_relay to R.string.source_relay_note, R.string.source_stream to R.string.source_stream_note)
        val list = object : ArrayAdapter<String>(this, android.R.layout.simple_list_item_2, android.R.id.text1, choices.map { getString(it.first) }) {
            override fun getView(position: Int, old: View?, parent: android.view.ViewGroup) = super.getView(position, old, parent).apply {
                findViewById<TextView>(android.R.id.text2).setText(choices[position].second)
            }
        }
        AlertDialog.Builder(this).setTitle(R.string.source_title)
            .setAdapter(list) { _, i ->
                when (i) {
                    0 -> CameraSet.freeIp(cams)?.let { showIpCamera(IpCamConfig(it, enabled = true, user = "", path = IpCamConfig.TAPO_PATH), true) }
                        ?: message(getString(R.string.ip_no_room))
                    1 -> showDvr(true)
                    2 -> showRelay(true)
                    else -> CameraSet.freeStream(cams)?.let { showStream(StreamConfig(it, "", ""), true) } ?: message(getString(R.string.stream_no_room))
                }
            }
            .setNegativeButton(R.string.cancel, null).show()
    }

    /** A window with fields; [ok] tells whether it can close. */
    private inner class Form {
        val box = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.VERTICAL; setPadding(48, 24, 48, 0) }
        lateinit var dialog: AlertDialog
        fun label(text: Int) = TextView(this@MainActivity).apply { setText(text); box.addView(this) }
        fun note(text: String) = TextView(this@MainActivity).apply { this.text = text; alpha = 0.6f; setPadding(0, 16, 0, 0); box.addView(this) }
        fun check(text: Int, on: Boolean) = CheckBox(this@MainActivity).apply { setText(text); isChecked = on; box.addView(this) }
        fun field(label: Int, value: String, type: Int, hint: Int = label) = EditText(this@MainActivity).apply {
            label(label)
            setSingleLine(); setHint(hint); setText(value); inputType = type
            box.addView(this)
        }
        fun show(title: Int, isNew: Boolean, ok: () -> Boolean) {
            dialog = AlertDialog.Builder(this@MainActivity).setTitle(title)
                .setView(ScrollView(this@MainActivity).apply { addView(box) })
                .setPositiveButton(if (isNew) R.string.form_add else R.string.save, null)
                .setNegativeButton(R.string.cancel, null).show()
            // Set here, so the window stays open when something is missing.
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener { if (ok()) dialog.dismiss() }
        }
        fun filled(f: EditText, missing: Int): Boolean {
            if (f.text.isNotBlank()) return true
            f.error = getString(missing); f.requestFocus()
            return false
        }
    }
    private val uriType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
    private val nameType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
    private val userType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
    private val passwordType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD
    private fun portOf(f: EditText, default: Int) = f.text.toString().toIntOrNull()?.takeIf { it in 1..65535 } ?: default

    private fun showStream(s: StreamConfig, isNew: Boolean) = Form().run {
        val link = field(R.string.stream_link, if (isNew) "" else s.link, uriType)
        val name = field(R.string.ip_name, s.name, nameType, R.string.stream_name_hint)
        name.filters = arrayOf(android.text.InputFilter.LengthFilter(40))
        note(getString(R.string.stream_note))
        show(if (isNew) R.string.stream_add_title else R.string.stream_edit_title, isNew) {
            val video = StreamConfig.videoOf(link.text.toString())
            val named = name.text.toString().trim()
            if (video == null) { message(getString(R.string.stream_unknown)); return@show false }
            if (isNew) {
                val trial = layouts.currentLayout.copy("").apply { add(s.channel) }
                if (trial.find(s.channel) == null) { message(getString(R.string.stream_no_room)); return@show false }
                change(cams.withStream(s.copy(video = video, name = named)), listOf(s.channel))
            } else cams.stream(s.channel)?.let { now ->          // its title may have come while the window was open
                change(cams.withStream(if (video == now.video) now.copy(name = named) else now.copy(video = video, title = "", name = named))
                    .let { if (video == now.video) it else it.copy(forget = setOf(s.channel)) })
            }
            true
        }
    }

    private fun showIpCamera(c: IpCamConfig, isNew: Boolean) = Form().run {
        val name = field(R.string.ip_name, c.name, nameType, R.string.ip_name_hint)
        name.filters = arrayOf(android.text.InputFilter.LengthFilter(40))
        fun nameText() = name.text.toString().replace('\n', ' ').trim()
        // With a relay, the quality follows the way the picture comes.
        fun low() = if (cams.relay.used) null else check(R.string.ip_low_res, c.lowRes)
        if (c.fromRelay) {
            val low = low()
            val enabled = check(R.string.ip_enabled, c.enabled)
            note(getString(R.string.ip_note_relay, c.host))
            if (low == null) note(getString(R.string.ip_note_quality))
            show(R.string.ip_camera, false) {
                change(cams.withIp(c.copy(name = nameText(), lowRes = low?.isChecked ?: c.lowRes, enabled = enabled.isChecked)))
                true
            }
            return@run
        }
        label(R.string.ip_kind)
        val kind = Spinner(this@MainActivity).apply {
            adapter = ArrayAdapter(this@MainActivity, android.R.layout.simple_spinner_dropdown_item, IpCamKind.entries.map { getString(it.label) })
            setSelection(c.kind.ordinal)
            box.addView(this)
        }
        val host = field(R.string.host, c.host, uriType)
        val port = field(R.string.ip_port, c.port.toString(), InputType.TYPE_CLASS_NUMBER)
        val user = field(R.string.user, c.user, userType)
        val pass = field(R.string.password, c.password, passwordType)
        val pathLabel = label(R.string.ip_path)
        val path = EditText(this@MainActivity).apply { setSingleLine(); setText(if (c.kind == IpCamKind.OTHER) c.path else ""); inputType = uriType; box.addView(this) }
        val low = low()
        val enabled = if (isNew) null else check(R.string.ip_enabled, c.enabled)
        val note = note("")
        if (low == null) note(getString(R.string.ip_note_quality))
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
        show(if (isNew) R.string.ip_add_title else R.string.ip_camera, isNew) {
            if (!filled(host, R.string.ip_no_host)) return@show false
            val now = IpCamConfig(
                c.channel, nameText(), enabled?.isChecked ?: true, host.text.toString().trim(), portOf(port, 554),
                user.text.toString().trim(), pass.text.toString(), low?.isChecked ?: c.lowRes,
                when (chosen()) {
                    IpCamKind.TAPO -> IpCamConfig.TAPO_PATH
                    IpCamKind.XIONGMAI -> ""
                    IpCamKind.OTHER -> path.text.toString().trim().ifEmpty { "/" }
                },
            )
            if (isNew && cams.ips.any { it.host == now.host && it.port == now.port }) {
                AlertDialog.Builder(this@MainActivity).setMessage(R.string.ip_twice).setNegativeButton(R.string.cancel, null)
                    .setPositiveButton(R.string.form_add) { _, _ -> dialog.dismiss(); change(cams.withIp(now)) }.show()
                return@show false
            }
            change(cams.withIp(now))
            true
        }
    }

    /** The whole Swann DVR: address, account, and which cameras are shown. */
    private fun showDvr(isNew: Boolean) = Form().run {
        val c = cams.dvr
        val relay = cams.dvrFromRelay && !isNew
        if (isNew && c.channels > 0) note(getString(R.string.dvr_already))
        val host = if (relay) null else field(R.string.host, c.host, uriType)
        val port = if (relay) null else field(R.string.port, c.port.toString(), InputType.TYPE_CLASS_NUMBER)
        val user = if (relay) null else field(R.string.user, c.user, userType)
        val pass = if (relay) null else field(R.string.password, c.password, passwordType)
        val chans = if (relay) null else field(R.string.channels, (if (c.channels > 0) c.channels else 8).toString(), InputType.TYPE_CLASS_NUMBER)
        fun count() = if (chans == null) c.channels else (chans.text.toString().toIntOrNull() ?: 0).coerceIn(0, 16)

        label(R.string.active_cameras).setPadding(0, 24, 0, 0)
        val checks = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.VERTICAL; box.addView(this) }
        val enabled = BooleanArray(16) { it !in c.disabled }
        fun rebuildChecks() {
            checks.removeAllViews()
            val count = count()
            var row: LinearLayout? = null
            for (ch in 0 until count) {
                if (ch % 4 == 0) {
                    row = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.HORIZONTAL }
                    checks.addView(row)
                }
                row!!.addView(CheckBox(this@MainActivity).apply {
                    text = (ch + 1).toString()
                    isChecked = enabled[ch]
                    setOnCheckedChangeListener { _, on -> enabled[ch] = on }
                }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
            }
            // pad the last row so the columns stay aligned
            if (count % 4 != 0) repeat(4 - count % 4) {
                row?.addView(View(this@MainActivity), LinearLayout.LayoutParams(0, 0, 1f))
            }
        }
        rebuildChecks()
        chans?.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) = rebuildChecks()
        })
        if (relay) note(getString(R.string.dvr_note_relay, c.host))
        show(if (isNew) R.string.dvr_add_title else R.string.dvr_edit_title, isNew) {
            if (host != null && !filled(host, R.string.dvr_no_host)) return@show false
            val n = count()
            if (n == 0) { chans?.error = getString(R.string.dvr_no_channels); chans?.requestFocus(); return@show false }
            val disabled = (0 until n).filter { !enabled[it] }.toSet()
            change(cams.withDvr(if (host == null) c.copy(disabled = disabled) else
                DvrConfig(host.text.toString().trim(), portOf(port!!, 9000), user!!.text.toString().trim(), pass!!.text.toString(), n, disabled)))
            true
        }
    }

    /** Address and account of the user's own relay: its cameras come with it. */
    private fun showRelay(isNew: Boolean) = Form().run {
        val c = cams.relay
        if (isNew && c.host.isNotBlank()) note(getString(R.string.relay_already))
        val host = field(R.string.relay_host, c.host, uriType)
        val port = field(R.string.relay_port, c.port.toString(), InputType.TYPE_CLASS_NUMBER)
        val user = field(R.string.relay_user, c.user, userType)
        val pass = field(R.string.relay_password, c.password, passwordType)
        val used = if (isNew) null else check(R.string.relay_enabled, c.enabled)
        val note = note(getString(R.string.relay_note))
        show(if (isNew) R.string.relay_add_title else R.string.relay_title, isNew) {
            if (!filled(host, R.string.relay_no_host)) return@show false
            val r = RelayConfig(used?.isChecked ?: true, host.text.toString().trim(), portOf(port, 8554), user.text.toString().trim(), pass.text.toString())
            if (!r.enabled) { change(cams.copy(relay = r)); return@show true }
            val ok = dialog.getButton(AlertDialog.BUTTON_POSITIVE)
            ok.isEnabled = false
            note.setText(R.string.relay_asking)
            thread(isDaemon = true) {
                val answer = IpCamClient.askRelay(r)
                ui.post {
                    if (isDestroyed || !dialog.isShowing) return@post
                    ok.isEnabled = true
                    note.setText(R.string.relay_note)
                    if (answer.result == RelayAnswer.Result.OK) {
                        dialog.dismiss()
                        relayAdded(r, answer.cameras, isNew)
                        return@post
                    }
                    val problem = getString(when (answer.result) {
                        RelayAnswer.Result.REFUSED -> R.string.relay_refused
                        RelayAnswer.Result.ABSENT -> R.string.relay_absent
                        RelayAnswer.Result.TOO_OLD -> R.string.relay_too_old
                        else -> R.string.relay_failed
                    })
                    if (isNew) { message(problem); return@post }
                    AlertDialog.Builder(this@MainActivity).setMessage(problem + "\n\n" + getString(R.string.relay_save_anyway))
                        .setNegativeButton(R.string.cancel, null)
                        .setPositiveButton(R.string.save) { _, _ -> dialog.dismiss(); change(cams.copy(relay = r)) }.show()
                }
            }
            false
        }
    }

    private fun relayAdded(r: RelayConfig, found: List<RelayCamera>, isNew: Boolean) {
        val before = cams.enabled.size
        val now = cams.copy(relay = r).let { if (isNew) it.welcome(found) else it }.merge(found)
        change(now)
        relayNext = SystemClock.elapsedRealtime() + 300_000
        if (!isNew) return
        val tell = ArrayList<String>()
        if (found.isEmpty()) tell += getString(R.string.relay_empty)
        else if (now.enabled.size <= before) tell += getString(R.string.relay_same)
        found.filter { it.isDvr && it.host != now.dvr.host }.forEach { tell += getString(R.string.relay_other_dvr, it.host, now.dvr.host) }
        if (tell.isNotEmpty()) message(tell.joinToString("\n\n"))
    }

    /** Asks the relay from time to time what its cameras are now. */
    private val relayCheck = object : Runnable {
        override fun run() {
            ui.postDelayed(this, 5_000)
            val relay = cams.relay
            // Not under an open window or menu, nor while the user looks at one camera: it waits.
            if (!relay.used || relayAsking || !mayRefresh() || SystemClock.elapsedRealtime() < relayNext) return
            relayAsking = true
            thread(isDaemon = true) {
                val answer = IpCamClient.askRelay(relay)
                ui.post {
                    relayAsking = false
                    if (!started || relay != cams.relay || !mayRefresh()) return@post
                    // A relay too old to answer, or a wrong password: no use asking often.
                    relayNext = SystemClock.elapsedRealtime() + when (answer.result) {
                        RelayAnswer.Result.OK -> 300_000
                        RelayAnswer.Result.ABSENT, RelayAnswer.Result.FAILED -> 30_000
                        else -> 3_600_000
                    }
                    if (answer.result != RelayAnswer.Result.OK) return@post
                    val now = cams.merge(answer.cameras)
                    val next = relayNext
                    if (now.copy(forget = emptySet()) != cams) { change(now); relayNext = next }
                }
            }
        }
    }
    private var relayAsking = false
    private fun mayRefresh() = manager == null && !editing && focused == null && hasWindowFocus()

    // ---- settings ----

    private fun showSettings() {
        val form = Form()
        val doubleTap = form.check(R.string.focus_double_tap, focusDoubleTap)
        val hideText = form.check(R.string.hide_text, prefs().getBoolean(KEY_HIDE_TEXT, false))
        val checkUpdates = form.check(R.string.check_updates, prefs().getBoolean(Updater.KEY_CHECK, true))
        form.note(getString(R.string.version_label, updater.currentVersion))
        AlertDialog.Builder(this)
            .setTitle(R.string.settings_title)
            .setView(ScrollView(this).apply { addView(form.box) })
            .setPositiveButton(R.string.save) { _, _ ->
                focusDoubleTap = doubleTap.isChecked
                prefs().edit().putBoolean(Updater.KEY_CHECK, checkUpdates.isChecked).putBoolean(KEY_FOCUS_DOUBLE_TAP, focusDoubleTap)
                    .putBoolean(KEY_HIDE_TEXT, hideText.isChecked).apply()
                showTexts()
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
        private const val KEY_LAYOUTS = "layouts"
        private const val KEY_LAYOUT_CURRENT = "layout_current"
        private const val KEY_LAYOUT_LAST_LAND = "layout_last_landscape"
        private const val KEY_LAYOUT_LAST_PORT = "layout_last_portrait"
        private const val STATE_EDITING = "editing"
        private const val STATE_MANAGER = "manager"
        /** When to ask the relay for its cameras again, for the life of the app. */
        private var relayNext = 0L
        private const val KEY_HIDE_TEXT = "hide_text"
        private const val KEY_FOCUS_DOUBLE_TAP = "focus_double_tap"
        private const val MENU_EDIT = 1
        private const val MENU_SETTINGS = 2
        private const val MENU_NEW_LAYOUT = 3
        private const val MENU_RENAME_LAYOUT = 4
        private const val MENU_DELETE_LAYOUT = 5
        private const val MENU_CAMERAS = 6
        private const val MENU_FORMAT = 7
        private const val MENU_REFRESH = 9
        private const val MENU_TURN = 10
        private const val MENU_WHOLE = 11
        private const val OUT_OF_SIGHT = 100000f
        private const val KEY_PTZ_SPEED = "ptz_speed"
        private const val KEY_PTZ_LENS = "ptz_lens_"
        private const val MENU_LAYOUT_BASE = 100
    }
}
