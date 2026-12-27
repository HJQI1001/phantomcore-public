package io.github.shtouq.phantomcore

import android.content.Context
import android.os.Looper
import android.provider.Settings
import android.util.Log
import java.io.File
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

/**
 * PpkDetector —— PPK（Phantom Process Killer）双态判定。
 * ppk_state ∈ {NOT_LIFTED, LIFTED}，证明不了就是 NOT_LIFTED。
 * 判 LIFTED 的条件：
 *   (a) tools/ppk_check.sh 回写的 files/diag/ppk.json 为 "ppk_state":"LIFTED" 且 source 为 ppk_check.sh，
 *       并且 settings_enable_monitor_phantom_procs 仍为 "false" 或读不到；
 *   (b) App 读到 settings_enable_monitor_phantom_procs == "false"（抛 SecurityException 视为未知，不能满足 (b)），
 *       并且主动拉起 40 个 sleep 子进程观察 90 秒，无一提前死亡。
 * 开机后、每次启动 Guest 前重判。主线程只做快速判定；90 秒探测放到后台，避免 ANR。
 * 本进程最近一次 (b) 探测通过的结果会保留，界面刷新直接沿用；
 * 进程冷启动、设置值不再是 "false" 或启动 Guest 前重判时作废。
 * max_phantom_processes 属于 device_config，普通 App 读不到，只由 ppk_check.sh 校验。
 */
object PpkDetector {
    const val NOT_LIFTED = "NOT_LIFTED"
    const val LIFTED = "LIFTED"

    private const val PROBE_CHILDREN = 40
    private const val PROBE_SECONDS = 90L
    private const val SLEEP_SECONDS = "95"
    private const val SOURCE_SCRIPT = "ppk_check.sh"
    private const val SOURCE_SETTINGS = "app_settings"
    private const val SOURCE_PROBE = "app_probe_40x90s"

    val D02_COMMANDS = listOf(
        "adb shell \"/system/bin/device_config set_sync_disabled_for_tests persistent\"",
        "adb shell \"/system/bin/device_config put activity_manager max_phantom_processes 2147483647\"",
        "adb shell \"settings put global settings_enable_monitor_phantom_procs false\""
    )

    data class Result(val state: String, val source: String, val detail: String)

    private val evalLock = Any()
    private val listeners = CopyOnWriteArrayList<(Result) -> Unit>()

    /** 只在写 ppk.json 与探测结果缓存时短暂持有，绝不跨越 90 秒探测 */
    private val saveLock = Any()
    /** 后台探测线程去重；主线程只做原子操作，不接触 evalLock */
    private val bgRunning = AtomicBoolean(false)
    /** 本进程最近一次通过的 (b) 探测结果（当时设置值为 "false"） */
    @Volatile private var probeLifted: Result? = null
    @Volatile private var lastFullEvalFinishedAt = 0L
    @Volatile private var lastFullEval: Result? = null

    fun addListener(listener: (Result) -> Unit) {
        listeners.addIfAbsent(listener)
    }

    fun removeListener(listener: (Result) -> Unit) {
        listeners.remove(listener)
    }

    /**
     * 界面线程入口：快速路径立即给出结论。
     * 若必须做 40×90 秒主动探测，先回写 NOT_LIFTED 并在后台探测，立即返回 NOT_LIFTED。
     * 非主线程调用时走完整重判（可能阻塞约 90 秒）。
     */
    fun detect(ctx: Context): Result {
        val app = ctx.applicationContext
        if (Looper.myLooper() != Looper.getMainLooper()) {
            return detectBeforeGuestStart(app)
        }
        val quick = quickDecision(app)
        if (quick != null) {
            return quick
        }
        // 设置已是 false，但 (a) 不成立：在探测完成前不能证明 LIFTED
        val shown = readMonitorShown(app)
        val pending = synchronized(saveLock) {
            // 探测可能刚好在此刻完成，不能用 NOT_LIFTED 覆盖它
            probeLifted ?: publish(app, NOT_LIFTED, SOURCE_SETTINGS, shown)
        }
        if (pending.state != LIFTED) startBackgroundProbe(app)
        return pending
    }

    /**
     * 每次启动 Guest 前的完整重判。必须在后台线程调用。
     * 若调用时已有一轮探测在进行，等它结束后复用该轮结果，避免连续探测两次。
     */
    fun detectBeforeGuestStart(ctx: Context): Result {
        val app = ctx.applicationContext
        if (Looper.myLooper() == Looper.getMainLooper()) {
            // 防御：主线程绝不阻塞等待 90 秒探测
            return detect(app)
        }
        return runFullEval(app)
    }

    /** 串行执行一轮完整重判（仅后台线程）。排队期间已有新结果时直接复用。 */
    private fun runFullEval(app: Context): Result {
        val requestedAt = System.nanoTime()
        val r = synchronized(evalLock) {
            val finished = lastFullEval
            if (finished != null && lastFullEvalFinishedAt >= requestedAt) {
                finished
            } else {
                val done = evaluateBlocking(app)
                lastFullEval = done
                lastFullEvalFinishedAt = System.nanoTime()
                done
            }
        }
        for (l in listeners) {
            try { l(r) } catch (t: Throwable) { Log.w("PC_PPK", "listener failed: $t") }
        }
        return r
    }

    private fun startBackgroundProbe(app: Context) {
        if (!bgRunning.compareAndSet(false, true)) return
        Thread({
            try {
                runFullEval(app)
            } finally {
                bgRunning.set(false)
            }
        }, "pc-ppk-probe").start()
    }

    /** 返回非空表示无需 90 秒探测即可下结论；返回 null 表示需要主动探测。 */
    private fun quickDecision(ctx: Context): Result? {
        val ppkJson = File(ctx.filesDir, "diag/ppk.json")
        val old = try { ppkJson.readText() } catch (t: Throwable) { "" }
        val mon = readMonitor(ctx)
        val scriptLifted = old.contains("\"ppk_state\":\"LIFTED\"") && old.contains("\"source\":\"$SOURCE_SCRIPT\"")
        // 脚本结果（含 max_phantom_processes 校验）仅在设置仍为 false 或读不到时有效，恢复默认后不沿用
        if (scriptLifted && (mon.value == "false" || !mon.readable)) {
            return log(Result(LIFTED, SOURCE_SCRIPT, old.trim()))
        }
        if (mon.value == "false") {
            val cached = probeLifted ?: return null
            // 文件被别处改写过时补写，保证监督进程读到的状态与横幅一致
            if (!old.contains("\"ppk_state\":\"LIFTED\"")) {
                synchronized(saveLock) { publish(ctx, LIFTED, SOURCE_PROBE, "false") }
            }
            return log(cached)
        }
        synchronized(saveLock) { probeLifted = null } // 设置已变化（或读不到）：上一轮探测结论作废
        val shown = if (!mon.readable) "unknown" else mon.value ?: "null"
        return synchronized(saveLock) { publish(ctx, NOT_LIFTED, SOURCE_SETTINGS, shown) }
    }

    private fun evaluateBlocking(ctx: Context): Result {
        probeLifted = null // 完整重判（含启动 Guest 前）必须重新探测
        val quick = quickDecision(ctx)
        if (quick != null) return quick
        val shown = readMonitorShown(ctx)
        // 探测完成前保持 NOT_LIFTED，避免监督进程读到上一轮的 LIFTED
        synchronized(saveLock) { publish(ctx, NOT_LIFTED, SOURCE_SETTINGS, shown) }
        val alive = probeFortySleeps()
        return synchronized(saveLock) {
            if (alive) {
                publish(ctx, LIFTED, SOURCE_PROBE, shown).also { probeLifted = it }
            } else {
                publish(ctx, NOT_LIFTED, SOURCE_SETTINGS, shown)
            }
        }
    }

    private data class Monitor(val value: String?, val readable: Boolean)

    private fun readMonitor(ctx: Context): Monitor {
        return try {
            Monitor(Settings.Global.getString(ctx.contentResolver, "settings_enable_monitor_phantom_procs"), true)
        } catch (e: SecurityException) {
            Monitor(null, false)
        }
    }

    private fun readMonitorShown(ctx: Context): String {
        val mon = readMonitor(ctx)
        return if (!mon.readable) "unknown" else mon.value ?: "null"
    }

    /** 拉起 40 个 /system/bin/sleep 95，观察满 90 秒；任一提前退出或启动失败则判定未解除。 */
    private fun probeFortySleeps(): Boolean {
        val kids = ArrayList<Process>(PROBE_CHILDREN)
        var ok = true
        try {
            for (i in 0 until PROBE_CHILDREN) {
                val p = try {
                    ProcessBuilder("/system/bin/sleep", SLEEP_SECONDS).redirectErrorStream(true).start()
                } catch (t: Throwable) {
                    Log.w("PC_PPK", "cannot start sleep probe: $t")
                    ok = false
                    break
                }
                kids.add(p)
            }
            if (kids.size != PROBE_CHILDREN) ok = false
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(PROBE_SECONDS)
            while (ok && System.nanoTime() < deadline) {
                for (p in kids) {
                    if (!p.isAlive) {
                        ok = false
                        break
                    }
                }
                if (!ok) break
                val remainMs = TimeUnit.NANOSECONDS.toMillis(deadline - System.nanoTime())
                if (remainMs <= 0L) break
                try {
                    Thread.sleep(if (remainMs < 200L) remainMs else 200L)
                } catch (ie: InterruptedException) {
                    Thread.currentThread().interrupt()
                    ok = false
                    break
                }
            }
            if (ok) {
                for (p in kids) {
                    if (!p.isAlive) {
                        ok = false
                        break
                    }
                }
            }
            return ok && kids.size == PROBE_CHILDREN
        } finally {
            // 无论成败都强制回收全部探测子进程，避免僵尸或孤儿进程泄漏
            for (p in kids) {
                try { p.destroyForcibly() } catch (_: Throwable) {}
                try { p.waitFor() } catch (_: Throwable) {}
            }
        }
    }

    private fun publish(ctx: Context, state: String, source: String, value: String): Result {
        save(File(ctx.filesDir, "diag/ppk.json"), state, source, value)
        val r = Result(state, source, "settings_enable_monitor_phantom_procs=$value")
        return log(r)
    }

    private fun save(f: File, state: String, source: String, value: String) {
        try {
            f.parentFile?.mkdirs()
            val safe = value.filter { it.isLetterOrDigit() }
            val tmp = File(f.path + ".app.tmp")
            tmp.writeText("{\"ppk_state\":\"$state\",\"settings_enable_monitor_phantom_procs\":\"$safe\",\"source\":\"$source\"}\n")
            if (!tmp.renameTo(f)) Log.w("PC_PPK", "cannot write " + f.path)
        } catch (t: Throwable) {
            Log.w("PC_PPK", "cannot write " + f.path + ": " + t)
        }
    }

    private fun log(r: Result): Result {
        Log.i("PC_PPK", "PC_PPK state=${r.state} source=${r.source} ${r.detail}")
        return r
    }
}
