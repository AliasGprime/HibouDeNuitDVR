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
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.ImageButton
import android.widget.LinearLayout
import android.widget.PopupMenu
import android.widget.ScrollView
import android.widget.TextView
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher

class MainActivity : Activity(), CameraTile.Callbacks, DvrClient.Listener, LayoutGrid.Listener {

    private val ui = Handler(Looper.getMainLooper())
    private lateinit var config: DvrConfig
    private lateinit var tiles: Array<CameraTile>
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
    private var lastTapTile: CameraTile? = null
    private var lastTapTime = 0L
    private var connectionText: String? = null
    private lateinit var status: TextView
    private var client: DvrClient? = null
    private var focused: CameraTile? = null
    private var backCallback: Any? = null
    private lateinit var updater: Updater

    private val fpsTicker = object : Runnable {
        override fun run() {
            tiles.forEach { it.updateFps() }
            ui.postDelayed(this, 1000)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        config = loadConfig()
        updater = Updater(this)

        val root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        enabledChannels = (0 until config.channels).filter { it !in config.disabled }
        layouts = loadLayouts()
        focusDoubleTap = prefs().getBoolean(KEY_FOCUS_DOUBLE_TAP, false)
        grid = LayoutGrid(this, this)
        tiles = Array(enabledChannels.size) { i ->
            CameraTile(this, enabledChannels[i], this).apply { setOnClickListener { onTileTapped(this) } }
        }
        tileByChannel = arrayOfNulls(config.channels)
        tiles.forEach { tileByChannel[it.channel] = it; grid.addView(it) }

        toolbar = buildToolbar()
        hint = TextView(this).apply {
            setText(R.string.edit_hint)
            setTextColor(Color.argb(170, 255, 255, 255))
            textSize = 12f
            gravity = Gravity.CENTER
            setPadding(16, 10, 16, 10)
            setBackgroundColor(Color.rgb(20, 22, 26))
        }
        val content = LinearLayout(this).apply {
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
        updater.release()
        super.onDestroy()
    }

    override fun onStart() {
        super.onStart()
        val c = DvrClient(config, this)
        client = c
        tiles.filter { it.decoder != null && it.visibility == View.VISIBLE }.forEach { c.startChannel(it.channel) }
        c.start()
        ui.post(fpsTicker)
    }

    override fun onStop() {
        ui.removeCallbacks(fpsTicker)
        client?.stop()
        client = null
        super.onStop()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    // ---- tiles ----

    override fun onTileSurfaceReady(tile: CameraTile) {
        client?.startChannel(tile.channel)
    }

    override fun onTileSurfaceGone(tile: CameraTile) {
        client?.stopChannel(tile.channel)
    }

    /** One tap (or two quick taps, depending on the settings) shows a camera alone / returns to the grid. */
    private fun onTileTapped(tile: CameraTile) {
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

    private fun toggleFocus(tile: CameraTile) {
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
        tiles.forEach { t ->
            val show = if (focused != null) t === focused else l.find(t.channel) != null
            t.visibility = if (show) View.VISIBLE else View.GONE
        }
        updateStatus()
    }

    // ---- layouts ----

    private fun loadLayouts(): LayoutSet {
        val p = prefs()
        return LayoutSet.parse(
            p.getString(KEY_LAYOUTS, null), p.getInt(KEY_LAYOUT_CURRENT, 0),
            p.getInt(KEY_LAYOUT_LAST_LAND, -1), p.getInt(KEY_LAYOUT_LAST_PORT, -1), enabledChannels,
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
        tiles.forEach { it.setFpsVisible(!on) }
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
        val free = enabledChannels.filter { layouts.currentLayout.find(it) == null }
        if (free.isEmpty()) {
            AlertDialog.Builder(this).setMessage(R.string.all_cameras_placed).setPositiveButton(android.R.string.ok, null).show()
            return
        }
        val names = free.map { getString(R.string.camera_label, it + 1) }.toTypedArray()
        AlertDialog.Builder(this)
            .setTitle(R.string.add_camera)
            .setItems(names) { _, which ->
                layouts.currentLayout.cells.add(CameraCell(free[which], col, row, 1, 1))
                onLayoutEdited()
            }
            .setNegativeButton(R.string.cancel, null)
            .show()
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
        m.add(0, MENU_EDIT, 1, R.string.edit_layout)
        m.add(0, MENU_SETTINGS, 2, R.string.settings_menu)
        menu.setOnMenuItemClickListener { item ->
            when (item.itemId) {
                MENU_EDIT -> setEditing(true)
                MENU_SETTINGS -> showSettings()
                MENU_NEW_LAYOUT -> newLayout()
                else -> if (item.itemId >= MENU_LAYOUT_BASE) selectLayout(item.itemId - MENU_LAYOUT_BASE)
            }
            true
        }
        menu.show()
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
            val fresh = CameraLayout.auto(l.name, shape, enabledChannels)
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

    private fun updateStatus() {
        val text = connectionText ?: when {
            editing || focused != null -> null
            enabledChannels.isEmpty() -> getString(R.string.no_camera)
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
                val disabled = (0 until count).filter { !enabled[it] }.joinToString(",")
                layouts.updateChannels(enabledChannels, (0 until count).filter { enabled[it] })
                saveLayouts()
                prefs().edit()
                    .putString(KEY_HOST, host.text.toString().trim())
                    .putInt(KEY_PORT, port.text.toString().toIntOrNull() ?: 9000)
                    .putString(KEY_USER, user.text.toString())
                    .putString(KEY_PASSWORD, pass.text.toString())
                    .putInt(KEY_CHANNELS, count)
                    .putString(KEY_DISABLED, disabled)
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
        private const val MENU_LAYOUT_BASE = 100
    }
}
