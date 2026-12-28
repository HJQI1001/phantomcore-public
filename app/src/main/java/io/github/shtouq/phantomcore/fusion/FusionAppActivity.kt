package io.github.shtouq.phantomcore.fusion

import android.app.Activity
import android.app.ActivityManager
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.net.Uri
import android.os.Bundle
import android.view.Gravity
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowManager
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import io.github.shtouq.phantomcore.CtlClient
import io.github.shtouq.phantomcore.GuestService
import io.github.shtouq.phantomcore.GuestSurfaceView
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.concurrent.atomic.AtomicInteger

/**
 * FusionAppActivity —— 融合模式独立多任务卡片宿主页面（documentLaunchMode="intoExisting"）。
 * 每个会话对应独立文档 URI 与 Task ID，支持动态切换 excludeFromRecents 隐身真后台与桌面快捷方式直达。
 */
class FusionAppActivity : Activity() {
    companion object {
        const val ACTION_OPEN_SESSION = "io.github.shtouq.phantomcore.OPEN_FUSION_SESSION"
        const val EXTRA_SESSION_ID = "pc.fusion.session_id"
        private val startedCount = AtomicInteger(0)

        /** 构造按会话隔离的文档启动意图，保证每个会话拥有独立多任务卡片且再次打开复用原卡 */
        fun createLaunchIntent(ctx: Context, sessionId: Int): Intent {
            require(sessionId in 1..FusionSessionStore.MAX_SESSIONS) { "invalid sessionId=$sessionId" }
            return Intent(ctx, FusionAppActivity::class.java).apply {
                action = ACTION_OPEN_SESSION
                data = Uri.parse("phantomcore-fusion://session/$sessionId")
                putExtra(EXTRA_SESSION_ID, sessionId)
                addFlags(Intent.FLAG_ACTIVITY_NEW_DOCUMENT)
                if (ctx !is Activity) addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            }
        }

        /** 按目标 Task ID 动态开关最近任务卡片隐身状态（excludeFromRecents） */
        fun applyExcludeFromRecentsForTask(ctx: Context, targetTaskId: Int, exclude: Boolean): Boolean {
            val am = ctx.getSystemService(ActivityManager::class.java) ?: return false
            for (appTask in am.appTasks) {
                val info = try { appTask.taskInfo } catch (_: Throwable) { null } ?: continue
                if (info.taskId == targetTaskId) {
                    return try {
                        appTask.setExcludeFromRecents(exclude)
                        true
                    } catch (_: Throwable) {
                        false
                    }
                }
            }
            return false
        }

        /** 采集当前应用全部最近任务卡片快照（供验收与状态排查核对） */
        fun inspectAppTasksJson(ctx: Context): JSONArray {
            val arr = JSONArray()
            val am = ctx.getSystemService(ActivityManager::class.java) ?: return arr
            for (appTask in am.appTasks) {
                val info = try { appTask.taskInfo } catch (_: Throwable) { continue }
                val baseIntent = info.baseIntent
                val exclude = (baseIntent.flags and Intent.FLAG_ACTIVITY_EXCLUDE_FROM_RECENTS) != 0
                arr.put(
                    JSONObject()
                        .put("taskId", info.taskId)
                        .put("baseIntentData", baseIntent.dataString ?: "")
                        .put("baseIntentClass", baseIntent.component?.className ?: "")
                        .put("excludeFromRecents", exclude)
                        .put("numActivities", info.numActivities)
                )
            }
            return arr
        }

        /** 移除全部 FusionAppActivity 独立文档卡片 */
        fun finishAllFusionTasks(ctx: Context): Int {
            val am = ctx.getSystemService(ActivityManager::class.java) ?: return 0
            var removed = 0
            for (appTask in am.appTasks) {
                val info = try { appTask.taskInfo } catch (_: Throwable) { continue }
                val cls = info.baseIntent.component?.className ?: ""
                if (cls.endsWith(".fusion.FusionAppActivity")) {
                    try {
                        appTask.finishAndRemoveTask()
                        removed++
                    } catch (_: Throwable) {}
                }
            }
            return removed
        }

        fun hasStartedFusionUi(): Boolean = startedCount.get() > 0
    }

    private var sessionId: Int = 0
    private var sessionLabel: String = ""
    private var currentFlags: Int = 0
    private var stealthBg: Boolean = false
    private lateinit var titleView: TextView
    private lateinit var stealthBtn: Button
    private lateinit var imeBridgeView: io.github.shtouq.phantomcore.bridge.GuestImeBridgeView
    private lateinit var surfaceView: GuestSurfaceView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        sessionId = parseSessionId(intent)
        if (sessionId !in 1..FusionSessionStore.MAX_SESSIONS) {
            finish()
            return
        }

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(0x12, 0x16, 0x1c))
        }

        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(16, 10, 12, 10)
            setBackgroundColor(Color.rgb(0x1e, 0x26, 0x33))
        }

        titleView = TextView(this).apply {
            setTextColor(Color.WHITE)
            textSize = 13f
            text = "Fusion #$sessionId (displayId=0)"
        }
        bar.addView(titleView, LinearLayout.LayoutParams(0, WRAP_CONTENT, 1f))

        stealthBtn = Button(this).apply {
            text = "Stealth"
            textSize = 11f
            setOnClickListener { toggleStealth() }
        }
        bar.addView(stealthBtn, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))

        bar.addView(Button(this).apply {
            text = "Pin"
            textSize = 11f
            setOnClickListener { pinCurrentShortcut() }
        }, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))

        bar.addView(Button(this).apply {
            text = "IME"
            textSize = 11f
            setOnClickListener { imeBridgeView.showSoftKeyboard() }
        }, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))

        bar.addView(Button(this).apply {
            text = "Close"
            textSize = 11f
            setOnClickListener { closeSession() }
        }, LinearLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT))

        root.addView(bar, LinearLayout.LayoutParams(MATCH_PARENT, WRAP_CONTENT))

        imeBridgeView = io.github.shtouq.phantomcore.bridge.GuestImeBridgeView(this).apply {
            sessionId = this@FusionAppActivity.sessionId
        }
        root.addView(imeBridgeView, LinearLayout.LayoutParams(1, 1))

        surfaceView = GuestSurfaceView(this).apply {
            setFusionSessionId(sessionId)
        }
        root.addView(surfaceView, LinearLayout.LayoutParams(MATCH_PARENT, 0, 1f))
        setContentView(root)

        bindSessionMetadata()
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        setIntent(intent)
        val nextId = parseSessionId(intent)
        if (nextId in 1..FusionSessionStore.MAX_SESSIONS && nextId != sessionId) {
            sessionId = nextId
            imeBridgeView.sessionId = nextId
            surfaceView.setFusionSessionId(sessionId)
        }
        bindSessionMetadata()
    }

    override fun onStart() {
        super.onStart()
        startedCount.incrementAndGet()
        notifySupervisorBg(inBackground = false)
    }

    override fun onResume() {
        super.onResume()
        surfaceView.acquireDisplayLease()
        surfaceView.setOffscreenSink(false)
        val sid = sessionId
        val app = applicationContext
        Thread {
            if (sid in 1..FusionSessionStore.MAX_SESSIONS) {
                FusionSessionStore.focus(app, sid)
            }
        }.start()
    }

    override fun onStop() {
        surfaceView.yieldDisplayLease()
        val remaining = startedCount.decrementAndGet().coerceAtLeast(0)
        if (remaining == 0) startedCount.set(0)
        val sid = sessionId
        val app = applicationContext
        Thread {
            if (sid in 1..FusionSessionStore.MAX_SESSIONS) {
                FusionSessionStore.background(app, sid)
            }
            if (remaining == 0 && GuestService.isRunning()) {
                try { CtlClient.call(app.filesDir.absolutePath, CtlClient.CMD_APP_LIFECYCLE, "bg=1") } catch (_: Throwable) {}
            }
        }.start()
        super.onStop()
    }

    override fun onDestroy() {
        surfaceView.yieldDisplayLease()
        super.onDestroy()
    }

    private fun parseSessionId(src: Intent?): Int {
        if (src == null) return 0
        val extra = src.getIntExtra(EXTRA_SESSION_ID, 0)
        if (extra in 1..FusionSessionStore.MAX_SESSIONS) return extra
        val seg = src.data?.lastPathSegment?.toIntOrNull() ?: 0
        return if (seg in 1..FusionSessionStore.MAX_SESSIONS) seg else 0
    }

    private fun bindSessionMetadata() {
        val sid = sessionId
        val tid = taskId
        val app = applicationContext
        Thread {
            val session = FusionSessionStore.getSession(app, sid)
            val label = session?.label?.ifEmpty { "会话$sid" } ?: "会话$sid"
            val flags = session?.flags ?: 0
            val stealth = (flags and FusionSessionStore.FLAG_STEALTH_BG) != 0
            FusionSessionStore.update(app, sid, taskId = tid)
            val applied = applyExcludeFromRecentsForTask(app, tid, stealth)
            val snap = FusionSessionStore.list(app)
            FusionShortcutManager.syncDynamicShortcuts(app, snap.sessions)
            writeSessionDiag(app, sid, tid, stealth, applied, label)
            runOnUiThread {
                if (!isDestroyed) {
                    sessionLabel = label
                    currentFlags = flags
                    stealthBg = stealth
                    titleView.text = "Fusion #$sid · $label (displayId=0)"
                    stealthBtn.text = if (stealth) "Stealth:ON" else "Stealth"
                    setTaskDescription(ActivityManager.TaskDescription("PhantomCore · $label"))
                }
            }
        }.start()
    }

    private fun toggleStealth() {
        val sid = sessionId
        val tid = taskId
        val nextStealth = !stealthBg
        val nextFlags = if (nextStealth) {
            currentFlags or FusionSessionStore.FLAG_STEALTH_BG
        } else {
            currentFlags and FusionSessionStore.FLAG_STEALTH_BG.inv()
        }
        val app = applicationContext
        Thread {
            val snap = FusionSessionStore.update(app, sid, taskId = tid, flags = nextFlags)
            val applied = applyExcludeFromRecentsForTask(app, tid, nextStealth)
            writeSessionDiag(app, sid, tid, nextStealth, applied, sessionLabel)
            runOnUiThread {
                if (!isDestroyed) {
                    currentFlags = nextFlags
                    stealthBg = nextStealth
                    stealthBtn.text = if (nextStealth) "Stealth:ON" else "Stealth"
                    val msg = if (snap.ok && applied) {
                        "已切换隐身: $nextStealth"
                    } else {
                        "隐身更新失败(ok=${snap.ok}, applied=$applied)"
                    }
                    Toast.makeText(this, msg, Toast.LENGTH_SHORT).show()
                }
            }
        }.start()
    }

    private fun pinCurrentShortcut() {
        val sid = sessionId
        val app = applicationContext
        Thread {
            val session = FusionSessionStore.getSession(app, sid)
                ?: FusionSessionStore.FusionSession(
                    sessionId = sid,
                    vuid = 10000 + sid,
                    hostTaskId = taskId,
                    virtualDisplayId = sid,
                    reportedDisplayId = 0,
                    flags = currentFlags,
                    state = FusionSessionStore.STATE_FOREGROUND,
                    sinkMode = "DISPLAY",
                    label = sessionLabel.ifEmpty { "会话$sid" }
                )
            val res = FusionShortcutManager.requestPinShortcut(app, session)
            runOnUiThread {
                if (!isDestroyed) {
                    Toast.makeText(this, "快捷方式状态: ${res.status}", Toast.LENGTH_SHORT).show()
                }
            }
        }.start()
    }

    private fun closeSession() {
        val sid = sessionId
        val app = applicationContext
        surfaceView.yieldDisplayLease()
        Thread {
            FusionSessionStore.destroy(app, sid)
            val snap = FusionSessionStore.list(app)
            FusionShortcutManager.syncDynamicShortcuts(app, snap.sessions)
        }.start()
        finishAndRemoveTask()
    }

    private fun notifySupervisorBg(inBackground: Boolean) {
        if (!GuestService.isRunning()) return
        val files = filesDir.absolutePath
        val payload = if (inBackground) "bg=1" else "bg=0"
        Thread {
            try { CtlClient.call(files, CtlClient.CMD_APP_LIFECYCLE, payload) } catch (_: Throwable) {}
        }.start()
    }

    private fun writeSessionDiag(
        app: Context,
        sid: Int,
        tid: Int,
        stealth: Boolean,
        applied: Boolean,
        label: String
    ) {
        try {
            val dir = File(app.filesDir, "diag").apply { mkdirs() }
            val dst = File(dir, "fusion_ui_session_$sid.json")
            val tmp = File(dir, "fusion_ui_session_$sid.json.tmp")
            val obj = JSONObject()
                .put("sessionId", sid)
                .put("taskId", tid)
                .put("excludeFromRecents", stealth)
                .put("excludeApplied", applied)
                .put("reportedDisplayId", 0)
                .put("stealth", stealth)
                .put("label", label)
            tmp.writeText(obj.toString(), Charsets.UTF_8)
            tmp.renameTo(dst)
        } catch (_: Throwable) {}
    }
}
