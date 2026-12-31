package net.dvrlive

import android.annotation.SuppressLint
import android.app.AlertDialog
import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.View
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView

/** The settings of a Tapo camera, beside its picture when it is shown alone. Each change is sent at once. */
@SuppressLint("ViewConstructor")
class TapoPanel(context: Context, private val client: () -> TapoClient?, private val onClose: () -> Unit) : LinearLayout(context) {
    private val d = resources.displayMetrics.density
    private fun dp(v: Int) = (v * d).toInt()
    private val list = LinearLayout(context).apply { orientation = VERTICAL; setPadding(0, 0, 0, dp(16)) }
    private val status = text(13f)
    /** What shows the values of the last list built. */
    private var refreshers = emptyMap<TapoSetting, (TapoValue) -> Unit>()

    init {
        orientation = VERTICAL
        isClickable = true                               // a tap here is not for the picture
        setBackgroundColor(Color.argb(235, 10, 11, 14))
        setPadding(dp(14), dp(8), dp(14), 0)
        addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(text(16f, R.string.tapo_title), LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))
            addView(button("✕") { onClose() }.apply { contentDescription = context.getString(R.string.tapo_close) }, LayoutParams(dp(44), dp(40)))
        })
        addView(status)
        addView(ScrollView(context).apply { addView(list) }, LayoutParams(LayoutParams.MATCH_PARENT, 0, 1f))
    }

    fun refresh() {
        val c = client() ?: return
        val values = c.values
        if (values.keys != refreshers.keys) build(values)
        values.forEach { (s, v) -> refreshers[s]?.invoke(v) }
        val refused = values.values.any { it.refused }
        status.text = c.error ?: context.getString(if (values.isEmpty()) R.string.tapo_reading else if (refused) R.string.tapo_refused else R.string.tapo_hint)
        status.setTextColor(if (c.error != null || refused) RED else Color.LTGRAY)
    }

    private fun build(values: Map<TapoSetting, TapoValue>) {
        list.removeAllViews()
        var group = 0
        val made = LinkedHashMap<TapoSetting, (TapoValue) -> Unit>()
        for ((s, v) in values) {
            if (s.group != group) {
                group = s.group
                list.addView(text(15f, group).apply { setTextColor(ACCENT); setPadding(0, dp(14), 0, dp(2)) })
            }
            made[s] = if (s.slider) slider(s) else buttons(s, v.choices)
        }
        refreshers = made
        if (values.isEmpty()) return
        fun action(label: Int, run: () -> Unit) = list.addView(button(context.getString(label), run), LayoutParams(LayoutParams.MATCH_PARENT, dp(42)).apply { topMargin = dp(10) })
        action(R.string.tapo_restore) { client()?.restore(); refresh() }
        action(R.string.tapo_reboot) {
            AlertDialog.Builder(context).setMessage(R.string.tapo_reboot_ask)
                .setPositiveButton(R.string.tapo_yes) { _, _ -> client()?.reboot() }.setNegativeButton(R.string.tapo_no, null).show()
        }
    }

    private fun buttons(s: TapoSetting, choices: List<TapoChoice>): (TapoValue) -> Unit {
        val label = text(14f, s.label)
        val row = LinearLayout(context)
        val made = choices.map { c ->
            val b = button(if (c.label != 0) context.getString(c.label) else c.shown) { client()?.set(s, c.value); refresh() }
            row.addView(b, LayoutParams(0, dp(38), 1f).apply { marginEnd = dp(4) })
            c.value to b
        }
        val line = LinearLayout(context).apply { gravity = Gravity.CENTER_VERTICAL; setPadding(0, dp(4), 0, dp(4)) }
        if (choices.size > 3) {                          // the buttons take a line of their own
            line.orientation = VERTICAL; line.gravity = Gravity.START
            line.addView(label); line.addView(row, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT).apply { topMargin = dp(4) })
        } else {
            line.addView(label, LayoutParams(0, LayoutParams.WRAP_CONTENT, 4f)); line.addView(row, LayoutParams(0, LayoutParams.WRAP_CONTENT, 6f))
        }
        list.addView(line)
        return { v ->
            label.setTextColor(if (v.refused) RED else Color.WHITE)
            made.forEach { (value, b) -> (b.background as GradientDrawable).setColor(if (value == v.value) ACCENT else GREY); b.isSelected = value == v.value }
        }
    }

    private fun slider(s: TapoSetting): (TapoValue) -> Unit {
        val label = text(14f, s.label)
        val number = text(14f).apply { gravity = Gravity.END }
        var held = false
        val bar = SeekBar(context).apply {
            max = 100
            contentDescription = context.getString(s.label)
            setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(b: SeekBar, p: Int, fromUser: Boolean) { if (fromUser) { number.text = "$p"; client()?.set(s, "$p") } }
                override fun onStartTrackingTouch(b: SeekBar) { held = true }
                override fun onStopTrackingTouch(b: SeekBar) { held = false }
            })
        }
        list.addView(LinearLayout(context).apply {
            gravity = Gravity.CENTER_VERTICAL
            addView(label, LayoutParams(0, LayoutParams.WRAP_CONTENT, 4f))
            addView(bar, LayoutParams(0, dp(42), 5f)); addView(number, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))
        })
        return { v ->
            label.setTextColor(if (v.refused) RED else Color.WHITE)
            if (!held) { bar.progress = v.value.toIntOrNull() ?: 0; number.text = v.value }
        }
    }

    private fun text(size: Float, label: Int = 0) = TextView(context).apply {
        textSize = size; setTextColor(Color.WHITE); if (label != 0) setText(label)
    }
    private fun button(label: String, run: () -> Unit) = text(14f).apply {
        text = label; gravity = Gravity.CENTER; maxLines = 1
        background = GradientDrawable().apply { setColor(GREY); cornerRadius = 6 * d }
        setOnClickListener { run() }
    }

    private companion object {
        val ACCENT = Color.rgb(60, 130, 220)
        val GREY = Color.rgb(56, 61, 74)
        val RED = Color.rgb(255, 115, 115)
    }
}
