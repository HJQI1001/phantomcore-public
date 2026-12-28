package io.github.shtouq.phantomcore

import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.method.ScrollingMovementMethod
import android.view.Gravity
import android.view.WindowManager
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.inputmethod.EditorInfo
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.TextView
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/**
 * MainActivity —— 启动/停止 Guest、PPK 状态横幅、Guest 终端（输入命令、显示输出）、Guest 画面。
 * 通过 Intent extra "autostart"=true 可在启动 Activity 时自动启动 Guest（AC-07 使用）。
 */
class MainActivity : Activity() {
    private lateinit var banner: TextView
    private lateinit var output: TextView
    private lateinit var input: EditText
    private lateinit var surfaceView: GuestSurfaceView
    private val ui = Handler(Looper.getMainLooper())
    // rootfs 校验在后台线程执行，主线程只显示最近一次结果
    private val rootfsWorker = Executors.newSingleThreadExecutor()
    private val rootfsBusy = AtomicBoolean(false)
    private var rootfsText = "rootfs: checking..."
    private var gateText = ""
    private var lastPpk: PpkDetector.Result? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        banner = TextView(this).apply {
            setPadding(16, 16, 16, 16)
            setTextColor(Color.WHITE)
        }
        root.addView(banner, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        buttons.addView(Button(this).apply {
            text = "Start"
            setOnClickListener { startGuest() }
        })
        buttons.addView(Button(this).apply {
            text = "Stop"
            setOnClickListener {
                startService(Intent(this@MainActivity, GuestService::class.java).setAction(GuestService.ACTION_STOP))
                append("stop requested")
            }
        })
        buttons.addView(Button(this).apply {
            text = "Status"
            setOnClickListener { runCmd(null, CtlClient.CMD_STATUS) }
        })
        buttons.addView(Button(this).apply {
            text = "KSU"
            setOnClickListener {
                startActivity(Intent(this@MainActivity, io.github.shtouq.phantomcore.ksu.KsuConsoleActivity::class.java))
            }
        })
        buttons.addView(Button(this).apply {
            text = "Fusion"
            setOnClickListener { openDefaultFusionSession() }
        })
        root.addView(buttons, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        surfaceView = GuestSurfaceView(this)
        root.addView(surfaceView, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))

        output = TextView(this).apply {
            typeface = android.graphics.Typeface.MONOSPACE
            textSize = 11f
            movementMethod = ScrollingMovementMethod()
            setPadding(8, 8, 8, 8)
        }
        root.addView(output, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))

        input = EditText(this).apply {
            hint = "guest command"
            setSingleLine()
            imeOptions = EditorInfo.IME_ACTION_SEND
            setOnEditorActionListener { _, id, _ ->
                if (id == EditorInfo.IME_ACTION_SEND) {
                    val cmd = text.toString()
                    if (cmd.isNotBlank()) runCmd(cmd, CtlClient.CMD_SH_STDIN)
                    text.clear()
                    true
                } else false
            }
        }
        root.addView(input, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT).apply { gravity = Gravity.BOTTOM })
        setContentView(root)

        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        applyPaceExtra(intent)
        if (!handleShortcutIntent(intent) && !handleBridgeWakeIntent(intent)) {
            QaActionHook.handleIntent(applicationContext, intent, rootfsWorker, this)
        }
        PpkDetector.addListener(ppkListener)
        refreshBanner() // 开机后重判
        if (intent?.getBooleanExtra("autostart", false) == true) startGuest(intent)
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        applyPaceExtra(intent)
        if (!handleShortcutIntent(intent) && !handleBridgeWakeIntent(intent)) {
            QaActionHook.handleIntent(applicationContext, intent, rootfsWorker, this)
        }
        if (intent?.getBooleanExtra("autostart", false) == true) startGuest(intent)
    }

    /** 处理代理通知点击唤醒：校验仅含整型 session_id/notify_id，立即全量 SIGCONT 解冻并拉起会话卡片 */
    private fun handleBridgeWakeIntent(srcIntent: Intent?): Boolean {
        if (srcIntent == null) return false
        if (srcIntent.action != io.github.shtouq.phantomcore.bridge.GuestBridgeController.ACTION_NOTIFY_WAKE) {
            return false
        }
        val sk = io.github.shtouq.phantomcore.bridge.GuestBridgeController.EXTRA_SESSION_ID
        val nk = io.github.shtouq.phantomcore.bridge.GuestBridgeController.EXTRA_NOTIFY_ID
        val keys = srcIntent.extras?.keySet() ?: return true
        if (!keys.all { it == sk || it == nk }) {
            append("bridge wake rejected: unexpected extras")
            return true
        }
        val sid = srcIntent.getIntExtra(sk, 0)
        val nid = srcIntent.getIntExtra(nk, 0)
        val app = applicationContext
        rootfsWorker.execute {
            val (sweepRc, sweepBody) = CtlClient.call(app.filesDir.absolutePath, CtlClient.CMD_APP_FREEZE, "action=sweep")
            val (bgRc, _) = CtlClient.call(app.filesDir.absolutePath, CtlClient.CMD_APP_LIFECYCLE, "bg=0")
            val resumed = try { org.json.JSONObject(sweepBody).optInt("resumed", 0) } catch (_: Throwable) { 0 }
            val session = if (sid in 1..io.github.shtouq.phantomcore.fusion.FusionSessionStore.MAX_SESSIONS) {
                io.github.shtouq.phantomcore.fusion.FusionSessionStore.getSession(app, sid)
            } else null
            if (session != null) {
                io.github.shtouq.phantomcore.fusion.FusionSessionStore.focus(app, sid)
            }
            try {
                val diagDir = java.io.File(app.filesDir, "diag").apply { mkdirs() }
                val dst = java.io.File(diagDir, "bridge_wake_last.json")
                val tmp = java.io.File(diagDir, "bridge_wake_last.json.tmp")
                tmp.writeText(
                    org.json.JSONObject()
                        .put("sessionId", sid)
                        .put("notifyId", nid)
                        .put("sweepRc", sweepRc)
                        .put("sweepResumed", resumed)
                        .put("bg0Rc", bgRc)
                        .put("sessionFound", session != null)
                        .toString(),
                    Charsets.UTF_8
                )
                tmp.renameTo(dst)
            } catch (_: Throwable) {}
            runOnUiThread {
                if (isDestroyed || isFinishing) return@runOnUiThread
                if (session != null) {
                    startActivity(io.github.shtouq.phantomcore.fusion.FusionAppActivity.createLaunchIntent(this, sid))
                }
            }
        }
        return true
    }

    /** 处理受控桌面快捷方式分发：仅接受单一整型会话 ID，内部转跳独立多任务卡片 */
    private fun handleShortcutIntent(srcIntent: Intent?): Boolean {
        if (srcIntent == null) return false
        if (srcIntent.action != io.github.shtouq.phantomcore.fusion.FusionShortcutManager.ACTION_LAUNCH_SHORTCUT) {
            return false
        }
        val key = io.github.shtouq.phantomcore.fusion.FusionShortcutManager.EXTRA_SHORTCUT_SESSION_ID
        val keys = srcIntent.extras?.keySet() ?: return true
        if (!keys.all { it == key }) {
            append("shortcut rejected: unexpected extras")
            return true
        }
        val sid = srcIntent.getIntExtra(key, 0)
        if (sid !in 1..io.github.shtouq.phantomcore.fusion.FusionSessionStore.MAX_SESSIONS) {
            append("shortcut rejected: invalid session")
            return true
        }
        val app = applicationContext
        rootfsWorker.execute {
            val session = io.github.shtouq.phantomcore.fusion.FusionSessionStore.getSession(app, sid)
            runOnUiThread {
                if (isDestroyed || isFinishing) return@runOnUiThread
                if (session == null) {
                    append("shortcut session #$sid not found")
                } else {
                    startActivity(io.github.shtouq.phantomcore.fusion.FusionAppActivity.createLaunchIntent(this, sid))
                }
            }
        }
        return true
    }

    /** 从主界面打开或创建默认融合会话 #1 */
    private fun openDefaultFusionSession() {
        val app = applicationContext
        rootfsWorker.execute {
            val existing = io.github.shtouq.phantomcore.fusion.FusionSessionStore.getSession(app, 1)
            val sid = if (existing != null) {
                existing.sessionId
            } else {
                val created = io.github.shtouq.phantomcore.fusion.FusionSessionStore.create(
                    app, 10001, 0, 0, "融合会话1"
                )
                if (created.ok) created.sessions.firstOrNull()?.sessionId ?: 0 else 0
            }
            runOnUiThread {
                if (isDestroyed || isFinishing) return@runOnUiThread
                if (sid in 1..io.github.shtouq.phantomcore.fusion.FusionSessionStore.MAX_SESSIONS) {
                    startActivity(io.github.shtouq.phantomcore.fusion.FusionAppActivity.createLaunchIntent(this, sid))
                } else {
                    append("fusion session unavailable (start guest first)")
                }
            }
        }
    }

    /** 仅 debuggable 包接受 pc.pace.hz 目标档位参数（如 30/60/90/120/144/185） */
    private fun applyPaceExtra(srcIntent: Intent?) {
        val isDebuggable = (applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0
        if (!isDebuggable || srcIntent == null) return
        val hz = srcIntent.getIntExtra("pc.pace.hz", 0).takeIf { it > 0 }
            ?: srcIntent.getStringExtra("pc.pace.hz")?.toIntOrNull()
            ?: 0
        if (hz > 0) surfaceView.setTargetPaceHz(hz)
    }

    override fun onStart() {
        super.onStart()
        notifyLifecycle(inBackground = false)
    }

    override fun onResume() {
        super.onResume()
        surfaceView.acquireDisplayLease()
        refreshBanner()
    }

    override fun onStop() {
        surfaceView.yieldDisplayLease()
        if (!io.github.shtouq.phantomcore.fusion.FusionAppActivity.hasStartedFusionUi()) {
            notifyLifecycle(inBackground = true)
        }
        super.onStop()
    }

    /** 非阻塞同步宿主前后台状态到监督进程，触发恢复唤醒或后台空闲冻结策略 */
    private fun notifyLifecycle(inBackground: Boolean) {
        if (!GuestService.isRunning()) return
        val files = filesDir.absolutePath
        val payload = if (inBackground) "bg=1" else "bg=0"
        Thread {
            try { CtlClient.call(files, CtlClient.CMD_APP_LIFECYCLE, payload) } catch (_: Throwable) {}
        }.start()
    }

    private val ppkListener: (PpkDetector.Result) -> Unit = { r ->
        // 后台 90 秒探测结束后刷新横幅，不在主线程等待探测
        ui.post { applyBanner(r) }
    }

    override fun onDestroy() {
        PpkDetector.removeListener(ppkListener)
        rootfsWorker.shutdown()
        super.onDestroy()
    }

    private fun startGuest(srcIntent: Intent? = null) {
        // 先清理旧会话文件，避免 Surface 线程在冷启竞态下读到上一轮 backend/session_id
        try { java.io.File(filesDir, "run/gpu_session.txt").delete() } catch (_: Throwable) {}
        // 启动前重判由 GuestService 在后台线程完成，避免主线程阻塞 90 秒
        val si = Intent(this, GuestService::class.java).setAction(GuestService.ACTION_START)
        val isDebuggable = (applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0
        if (isDebuggable && srcIntent != null) {
            srcIntent.getStringExtra(GuestService.EXTRA_GPU_FORCE)?.let {
                si.putExtra(GuestService.EXTRA_GPU_FORCE, it)
            }
            srcIntent.getStringExtra(GuestService.EXTRA_GPU_CRASH_PROBE)?.let {
                si.putExtra(GuestService.EXTRA_GPU_CRASH_PROBE, it)
            }
            srcIntent.getStringExtra(GuestService.EXTRA_BACKEND)?.let {
                si.putExtra(GuestService.EXTRA_BACKEND, it)
            }
        }
        startForegroundService(si)
        append("start requested")
        ui.postDelayed({ refreshBanner() }, 1500)
        ui.postDelayed({ refreshBanner() }, 3500)
    }

    private fun refreshBanner() {
        val r = PpkDetector.detect(this) // 主线程只做快速判定；需要探测时先显示 NOT_LIFTED
        applyBanner(r)
    }

    private fun applyBanner(r: PpkDetector.Result) {
        if (isDestroyed) return
        lastPpk = r
        renderBanner()
        refreshRootfs()
    }

    private fun refreshRootfs() {
        if (!rootfsBusy.compareAndSet(false, true)) return
        val app = applicationContext
        rootfsWorker.execute {
            val text = try {
                RootfsInstaller.verifyRootfs(app)
            } catch (t: Throwable) {
                "rootfs check failed: $t"
            }
            val gate = readGateError()
            ui.post {
                rootfsText = text
                gateText = gate
                rootfsBusy.set(false)
                if (!isDestroyed) renderBanner()
            }
        }
    }

    /** 优先从 ctl.sock STATUS 读取门禁错误，退回只读 files/diag/rootfs_gate.json */
    private fun readGateError(): String {
        try {
            val (st, body) = CtlClient.call(filesDir.absolutePath, CtlClient.CMD_STATUS)
            if (st == 0) {
                val m = Regex("\"gate\"\\s*:\\s*\"([^\"]*)\"").find(body)
                if (m != null) return m.groupValues[1]
            }
        } catch (_: Throwable) {}
        return try {
            val jf = java.io.File(filesDir, "diag/rootfs_gate.json")
            if (!jf.exists()) "" else Regex("\"gate_error\"\\s*:\\s*\"([^\"]*)\"").find(jf.readText())?.groupValues?.get(1) ?: ""
        } catch (_: Throwable) { "" }
    }

    private fun renderBanner() {
        val r = lastPpk ?: return
        if (gateText.isNotEmpty()) {
            banner.setBackgroundColor(Color.rgb(0xc6, 0x28, 0x28))
            banner.text = "GATE: $gateText\n$rootfsText"
            return
        }
        if (r.state == PpkDetector.LIFTED) {
            banner.setBackgroundColor(Color.rgb(0x2e, 0x7d, 0x32))
            banner.text = "PPK: LIFTED (${r.source})\n$rootfsText"
        } else {
            banner.setBackgroundColor(Color.rgb(0xc6, 0x28, 0x28))
            banner.text = "PPK: NOT_LIFTED — run D-02:\n" + PpkDetector.D02_COMMANDS.joinToString("\n") + "\n$rootfsText"
        }
    }

    private fun runCmd(cmd: String?, code: Int) {
        if (cmd != null) append("$ $cmd")
        Thread {
            val (st, body) = CtlClient.call(filesDir.absolutePath, code, cmd ?: "")
            ui.post { append(body.trimEnd() + "\n[rc=$st]") }
        }.start()
    }

    private fun append(s: String) {
        output.append(s + "\n")
        val layout = output.layout ?: return
        val scroll = layout.getLineTop(output.lineCount) - output.height
        output.scrollTo(0, if (scroll > 0) scroll else 0)
    }
}
