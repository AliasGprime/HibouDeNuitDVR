package net.dvrlive

import android.app.Activity
import android.app.Dialog
import android.graphics.Color
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.widget.BaseAdapter
import android.widget.Button
import android.widget.CheckBox
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.TextView

/** A line of the list: a camera or a stream by its channel, or the relay ([RELAY], always last). */
data class CameraRow(val id: Int, val name: String, val origin: String, val hidden: Boolean = false) {
    companion object { const val RELAY = -1 }
}

/** "Gestion des caméras": every camera in a list, with Ajouter, Éditer, Supprimer, Renommer and Cacher. */
class CameraManager(private val activity: Activity, selected: IntArray, private val actions: Actions) :
    Dialog(activity, android.R.style.Theme_DeviceDefault_NoActionBar) {

    interface Actions {
        fun rows(): List<CameraRow>
        fun add()
        fun edit(id: Int)
        fun remove(ids: List<Int>)
        fun rename(id: Int)
        fun hide(ids: List<Int>, hide: Boolean)
    }

    private var rows = emptyList<CameraRow>()
    private val chosen = selected.toMutableSet()
    val selection get() = chosen.toIntArray()

    private val d = activity.resources.displayMetrics.density
    private fun dp(v: Int) = (v * d).toInt()

    private val adapter = object : BaseAdapter() {
        override fun getCount() = rows.size
        override fun getItem(position: Int) = rows[position]
        override fun getItemId(position: Int) = rows[position].id.toLong()
        override fun getView(position: Int, old: View?, parent: ViewGroup): View {
            val line = old as? LinearLayout ?: LinearLayout(activity).apply {
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(8), dp(6), dp(8), dp(6))
                addView(CheckBox(activity).apply { isClickable = false; isFocusable = false })
                addView(LinearLayout(activity).apply {
                    orientation = LinearLayout.VERTICAL
                    setPadding(dp(8), 0, 0, 0)
                    addView(TextView(activity).apply { textSize = 16f; setTextColor(Color.WHITE); maxLines = 1; ellipsize = android.text.TextUtils.TruncateAt.END })
                    addView(TextView(activity).apply { textSize = 13f; setTextColor(Color.LTGRAY) })
                }, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
            }
            val r = rows[position]
            (line.getChildAt(0) as CheckBox).isChecked = r.id in chosen
            val texts = line.getChildAt(1) as LinearLayout
            (texts.getChildAt(0) as TextView).text = r.name
            (texts.getChildAt(1) as TextView).text = if (r.hidden) activity.getString(R.string.cameras_hidden, r.origin) else r.origin
            texts.alpha = if (r.hidden) 0.55f else 1f
            return line
        }
    }

    private fun button(text: Int, action: () -> Unit) = Button(activity).apply {
        setText(text)
        isAllCaps = false
        maxLines = 1
        minWidth = 0; minimumWidth = 0
        setPadding(dp(4), 0, dp(4), 0)
        setOnClickListener { action() }
    }
    private val ids get() = rows.map { it.id }.filter { it in chosen }          // in the order of the list: the relay last
    private val edit = button(R.string.cameras_edit) { ids.singleOrNull()?.let { actions.edit(it) } }
    private val remove = button(R.string.cameras_remove) { if (ids.isNotEmpty()) actions.remove(ids) }
    private val rename = button(R.string.cameras_rename) { ids.singleOrNull()?.let { actions.rename(it) } }
    private val hide = button(R.string.cameras_hide) { if (ids.isNotEmpty()) actions.hide(ids, anyShown) }
    private val anyShown get() = rows.any { !it.hidden && it.id in chosen }
    private val empty = TextView(activity).apply {
        setText(R.string.cameras_none)
        gravity = Gravity.CENTER
        setTextColor(Color.LTGRAY)
        textSize = 15f
    }

    private val listView = ListView(activity)

    init {
        val all = listOf(button(R.string.cameras_add) { actions.add() }, edit, remove, rename, hide, button(R.string.cameras_close) { dismiss() })
        val wide = activity.resources.configuration.screenWidthDp >= 600
        val bar = LinearLayout(activity).apply { orientation = LinearLayout.VERTICAL }
        for (line in all.chunked(if (wide) 6 else 3)) bar.addView(LinearLayout(activity).apply {
            line.forEach { addView(it, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)) }
        })
        listView.apply {
            this.adapter = this@CameraManager.adapter
            setOnItemClickListener { _, _, i, _ ->
                val id = rows[i].id
                if (!chosen.remove(id)) chosen.add(id)
                show(rows)
            }
        }
        setContentView(LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            fitsSystemWindows = true
            setBackgroundColor(Color.rgb(20, 22, 26))
            addView(TextView(activity).apply {
                setText(R.string.cameras_title)
                textSize = 20f; setTextColor(Color.WHITE)
                setPadding(dp(16), dp(12), dp(16), dp(8))
            })
            addView(empty, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
            addView(listView, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
            addView(bar.apply { setPadding(dp(8), dp(4), dp(8), dp(8)) })
        })
        window?.setLayout(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT)
        refresh()
    }

    /** The list again, with the same lines selected. */
    fun refresh() = show(actions.rows())

    private fun show(now: List<CameraRow>) {
        rows = now
        chosen.retainAll(rows.map { it.id }.toSet())
        adapter.notifyDataSetChanged()
        empty.visibility = if (rows.isEmpty()) View.VISIBLE else View.GONE
        listView.visibility = if (rows.isEmpty()) View.GONE else View.VISIBLE
        val cameras = chosen.isNotEmpty() && CameraRow.RELAY !in chosen
        edit.isEnabled = chosen.size == 1
        remove.isEnabled = chosen.isNotEmpty()
        rename.isEnabled = chosen.size == 1 && cameras
        hide.isEnabled = cameras
        for (b in listOf(edit, remove, rename, hide)) b.alpha = if (b.isEnabled) 1f else 0.4f
        hide.setText(if (cameras && !anyShown) R.string.cameras_show else R.string.cameras_hide)
    }
}
