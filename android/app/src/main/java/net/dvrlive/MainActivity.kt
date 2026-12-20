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
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageButton
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher

class MainActivity : Activity(), CameraTile.Callbacks, DvrClient.Listener {

    private val ui = Handler(Looper.getMainLooper())
    private lateinit var config: DvrConfig
    private lateinit var tiles: Array<CameraTile>
    /** Tile for each DVR channel, null when the camera is disabled. */
    private lateinit var tileByChannel: Array<CameraTile?>
    private val rows = ArrayList<LinearLayout>()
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
        val grid = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val enabled = (0 until config.channels).filter { it !in config.disabled }
        tiles = Array(enabled.size) { i ->
            CameraTile(this, enabled[i], this).apply { setOnClickListener { toggleFocus(this) } }
        }
        tileByChannel = arrayOfNulls(config.channels)
        tiles.forEach { tileByChannel[it.channel] = it }
        val landscape = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        val n = tiles.size.coerceAtLeast(1)
        val cols = when {
            n <= 1 -> 1
            landscape && n > 4 -> 4
            landscape -> 2
            n <= 8 -> 2
            else -> 3
        }
        tiles.toList().chunked(cols).forEach { rowTiles ->
            val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            rowTiles.forEach { t ->
                row.addView(t, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f).apply {
                    setMargins(1, 1, 1, 1)
                })
            }
            // keep columns equal width when the last row is short
            repeat(cols - rowTiles.size) {
                row.addView(View(this), LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.MATCH_PARENT, 1f))
            }
            grid.addView(row, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
            rows.add(row)
        }
        root.addView(grid, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))

        status = TextView(this).apply {
            setTextColor(Color.WHITE)
            setBackgroundColor(Color.argb(170, 0, 0, 0))
            setPadding(32, 16, 32, 16)
            textSize = 15f
            gravity = Gravity.CENTER
        }
        root.addView(status, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER))

        val gear = ImageButton(this).apply {
            setImageResource(android.R.drawable.ic_menu_preferences)
            setBackgroundColor(Color.argb(90, 0, 0, 0))
            alpha = 0.7f
            setOnClickListener { showSettings() }
        }
        root.addView(gear, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM or Gravity.END))

        setContentView(root)
        hideSystemBars()

        if (!prefs().getBoolean(KEY_CONFIGURED, false)) showSettings() else updater.checkAtStartup()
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
        tiles.filter { it.decoder != null }.forEach { c.startChannel(it.channel) }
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

    private fun toggleFocus(tile: CameraTile) {
        if (focused == null) {
            focused = tile
            tiles.forEach { if (it !== tile) it.visibility = View.GONE }
            rows.forEach { r -> if (r.indexOfChild(tile) < 0) r.visibility = View.GONE }
            rows.find { it.indexOfChild(tile) >= 0 }?.let { r ->
                for (i in 0 until r.childCount) if (r.getChildAt(i) !is CameraTile) r.getChildAt(i).visibility = View.GONE
            }
            registerBack()
        } else {
            unfocus()
        }
    }

    private fun unfocus() {
        focused = null
        rows.forEach { r ->
            r.visibility = View.VISIBLE
            for (i in 0 until r.childCount) r.getChildAt(i).visibility = View.VISIBLE
        }
        unregisterBack()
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
        if (focused != null) unfocus() else @Suppress("DEPRECATION") super.onBackPressed()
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
            when (state) {
                DvrClient.State.CONNECTED -> status.visibility = View.GONE
                DvrClient.State.CONNECTING -> showStatus(getString(R.string.state_connecting))
                DvrClient.State.DISCONNECTED -> showStatus(getString(R.string.state_disconnected, message ?: "?"))
                DvrClient.State.AUTH_FAILED -> showStatus(getString(R.string.state_auth))
            }
        }
    }

    private fun showStatus(text: String) {
        status.text = text
        status.visibility = View.VISIBLE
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
                prefs().edit()
                    .putString(KEY_HOST, host.text.toString().trim())
                    .putInt(KEY_PORT, port.text.toString().toIntOrNull() ?: 9000)
                    .putString(KEY_USER, user.text.toString())
                    .putString(KEY_PASSWORD, pass.text.toString())
                    .putInt(KEY_CHANNELS, count)
                    .putString(KEY_DISABLED, disabled)
                    .putBoolean(KEY_CONFIGURED, true)
                    .putBoolean(Updater.KEY_CHECK, checkUpdates.isChecked)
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
    }
}
