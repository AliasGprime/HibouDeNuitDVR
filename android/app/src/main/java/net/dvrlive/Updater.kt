package net.dvrlive

import android.app.Activity
import android.app.AlertDialog
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageInstaller
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.widget.Toast
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest

/**
 * Checks the GitHub releases of the project (the same release carries the APK and the Windows EXE),
 * downloads the APK, checks its SHA-256 against the digest GitHub publishes, and installs it with
 * PackageInstaller. Android always asks the user to confirm the installation.
 */
class Updater(private val activity: Activity) {

    data class Release(val version: String, val url: String, val sha256: String?)

    private val ui = Handler(Looper.getMainLooper())
    private val prefs = activity.getSharedPreferences("dvr", Context.MODE_PRIVATE)
    private var pendingApk: File? = null
    private var receiver: BroadcastReceiver? = null

    val currentVersion: String =
        activity.packageManager.getPackageInfo(activity.packageName, 0).versionName ?: "0"

    /** Startup check: silent on errors, respects "ignore this version". */
    fun checkAtStartup() {
        if (!prefs.getBoolean(KEY_CHECK, true) || checkedThisProcess) return
        checkedThisProcess = true
        check(manual = false)
    }

    fun check(manual: Boolean) {
        Thread {
            val result = runCatching { fetchLatest() }
            ui.post {
                if (activity.isFinishing || activity.isDestroyed) return@post
                val release = result.getOrNull()
                when {
                    release == null -> if (manual) toast(activity.getString(R.string.update_error,
                        result.exceptionOrNull()?.message ?: "?"))
                    release.url.isEmpty() || compareVersions(release.version, currentVersion) <= 0 ->
                        if (manual) toast(activity.getString(R.string.update_none, currentVersion))
                    !manual && release.version == prefs.getString(KEY_SKIPPED, null) -> Unit
                    else -> offer(release, manual)
                }
            }
        }.start()
    }

    private fun offer(r: Release, manual: Boolean) {
        val b = AlertDialog.Builder(activity)
            .setTitle(R.string.update_title)
            .setMessage(activity.getString(R.string.update_message, r.version, currentVersion))
            .setPositiveButton(R.string.update_now) { _, _ -> download(r) }
            .setNegativeButton(R.string.update_later, null)
        if (!manual) b.setNeutralButton(R.string.update_skip) { _, _ ->
            prefs.edit().putString(KEY_SKIPPED, r.version).apply()
        }
        b.show()
    }

    private fun download(r: Release) {
        val progress = AlertDialog.Builder(activity)
            .setMessage(R.string.update_downloading)
            .setCancelable(false)
            .show()
        Thread {
            val result = runCatching {
                val dir = File(activity.cacheDir, "update").apply { mkdirs() }
                dir.listFiles()?.forEach { it.delete() }
                val file = File(dir, "HibouDeNuitDVR-${r.version}.apk")
                val digest = MessageDigest.getInstance("SHA-256")
                open(r.url).inputStream.use { input ->
                    file.outputStream().use { out ->
                        val buf = ByteArray(64 * 1024)
                        while (true) {
                            val n = input.read(buf)
                            if (n < 0) break
                            digest.update(buf, 0, n)
                            out.write(buf, 0, n)
                        }
                    }
                }
                val hex = digest.digest().joinToString("") { "%02x".format(it) }
                if (r.sha256 != null && !hex.equals(r.sha256, ignoreCase = true)) {
                    file.delete()
                    error(activity.getString(R.string.update_bad_hash))
                }
                file
            }
            ui.post {
                progress.dismiss()
                result.onSuccess { install(it) }
                    .onFailure { toast(activity.getString(R.string.update_error, it.message ?: "?")) }
            }
        }.start()
    }

    /** Call from onResume: continues an install that waited for the "unknown apps" permission. */
    fun onResume() {
        val apk = pendingApk ?: return
        if (activity.packageManager.canRequestPackageInstalls()) {
            pendingApk = null
            install(apk)
        }
    }

    private fun install(apk: File) {
        if (!activity.packageManager.canRequestPackageInstalls()) {
            // Android asks once for the permission to install apps from this application.
            pendingApk = apk
            toast(activity.getString(R.string.update_permission))
            activity.startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:${activity.packageName}")))
            return
        }
        val installer = activity.packageManager.packageInstaller
        val params = PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL).apply {
            setAppPackageName(activity.packageName)
            if (Build.VERSION.SDK_INT >= 31) setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_REQUIRED)
        }
        try {
            val id = installer.createSession(params)
            installer.openSession(id).use { session ->
                session.openWrite("base.apk", 0, apk.length()).use { out ->
                    apk.inputStream().use { it.copyTo(out) }
                    session.fsync(out)
                }
                registerReceiver()
                val intent = Intent(ACTION_INSTALL_STATUS).setPackage(activity.packageName)
                val pi = PendingIntent.getBroadcast(activity, id, intent,
                    PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE)
                session.commit(pi.intentSender)
            }
        } catch (e: Exception) {
            toast(activity.getString(R.string.update_error, e.message ?: e.javaClass.simpleName))
        }
    }

    private fun registerReceiver() {
        if (receiver != null) return
        val r = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                when (val status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE)) {
                    PackageInstaller.STATUS_PENDING_USER_ACTION -> {
                        @Suppress("DEPRECATION")
                        val confirm = if (Build.VERSION.SDK_INT >= 33)
                            intent.getParcelableExtra(Intent.EXTRA_INTENT, Intent::class.java)
                        else intent.getParcelableExtra(Intent.EXTRA_INTENT)
                        confirm?.let { activity.startActivity(it.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)) }
                    }
                    PackageInstaller.STATUS_SUCCESS -> Unit  // the app is restarted by the system
                    PackageInstaller.STATUS_FAILURE_ABORTED -> Unit  // the user said no
                    else -> toast(activity.getString(R.string.update_error,
                        intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE) ?: "code $status"))
                }
            }
        }
        val filter = IntentFilter(ACTION_INSTALL_STATUS)
        if (Build.VERSION.SDK_INT >= 33) activity.registerReceiver(r, filter, Context.RECEIVER_NOT_EXPORTED)
        else @Suppress("UnspecifiedRegisterReceiverFlag") activity.registerReceiver(r, filter)
        receiver = r
    }

    fun release() {
        receiver?.let { runCatching { activity.unregisterReceiver(it) } }
        receiver = null
    }

    private fun toast(text: String) = Toast.makeText(activity, text, Toast.LENGTH_LONG).show()

    private fun open(url: String): HttpURLConnection =
        (URL(url).openConnection() as HttpURLConnection).apply {
            connectTimeout = 10_000
            readTimeout = 30_000
            instanceFollowRedirects = true
            setRequestProperty("User-Agent", "HibouDeNuitDVR/$currentVersion")
            setRequestProperty("Accept", "application/vnd.github+json")
            if (responseCode == 404) error(activity.getString(R.string.update_no_release))
            if (responseCode != 200) error("HTTP $responseCode")
        }

    /** The latest release; its url is empty when it carries no APK (a Windows-only fix, for example). */
    private fun fetchLatest(): Release {
        val json = JSONObject(open(activity.getString(R.string.update_api_url)).inputStream.bufferedReader().use { it.readText() })
        val tag = json.getString("tag_name").removePrefix("v").removePrefix("V")
        val assets = json.optJSONArray("assets") ?: return Release(tag, "", null)
        for (i in 0 until assets.length()) {
            val a = assets.getJSONObject(i)
            if (a.optString("name") != ASSET_NAME) continue
            val digest = a.optString("digest").takeIf { it.startsWith("sha256:") }?.removePrefix("sha256:")
            return Release(tag, a.getString("browser_download_url"), digest)
        }
        return Release(tag, "", null)
    }

    companion object {
        const val KEY_CHECK = "check_updates"
        private const val KEY_SKIPPED = "skipped_version"
        private const val ASSET_NAME = "HibouDeNuitDVR.apk"
        private const val ACTION_INSTALL_STATUS = "net.dvrlive.INSTALL_STATUS"
        private var checkedThisProcess = false

        fun compareVersions(a: String, b: String): Int {
            fun parts(v: String) = v.split('.').map { p -> p.takeWhile { it.isDigit() }.toIntOrNull() ?: 0 }
                .let { it + List((3 - it.size).coerceAtLeast(0)) { 0 } }
            val pa = parts(a); val pb = parts(b)
            for (i in 0 until maxOf(pa.size, pb.size)) {
                val x = pa.getOrElse(i) { 0 }; val y = pb.getOrElse(i) { 0 }
                if (x != y) return x.compareTo(y)
            }
            return 0
        }
    }
}
