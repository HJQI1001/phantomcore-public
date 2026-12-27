package io.github.shtouq.phantomcore

import android.app.Activity
import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.Choreographer
import android.view.Display
import android.view.Surface
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.math.roundToInt

/**
 * DisplayPaceController —— 读取宿主 Display.Mode 物理刷新率上限，钳制 Guest 目标帧率，
 * 并联动 Surface.setFrameRate、WindowManager preferredDisplayModeId 与 Choreographer（M3-0c）。
 */
class DisplayPaceController(private val context: Context) {

    companion object {
        private const val TAG = "PC_PACE"
        private const val MIN_HZ = 30
        private const val MAX_HZ = 185
        private const val SAFE_MAX_HZ = 60
        private const val DEFAULT_HZ = 30

        /** 与 native/include/pc/pc_gpu.h 中 pc_gpu_clamp_pace 保持完全一致 */
        fun clampTargetHz(requestedHz: Int, maxSupportedHz: Int, disableHighRefresh: Boolean): Int {
            val req = (if (requestedHz <= 0) DEFAULT_HZ else requestedHz).coerceAtMost(MAX_HZ)
            var cap = (if (maxSupportedHz < MIN_HZ) SAFE_MAX_HZ else maxSupportedHz).coerceAtMost(MAX_HZ)
            if (disableHighRefresh && cap > SAFE_MAX_HZ) {
                cap = SAFE_MAX_HZ
            }
            return req.coerceAtMost(cap).coerceAtLeast(1)
        }
    }

    private val mainHandler = Handler(Looper.getMainLooper())
    private val displayManager = context.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
    @Volatile private var attachedSurface: Surface? = null
    @Volatile private var attachedActivity: Activity? = null
    @Volatile private var currentRequestedHz: Int = DEFAULT_HZ
    @Volatile private var hostVsyncHz: Double = 0.0
    @Volatile private var active = false

    private var lastFrameTimeNs: Long = 0L
    private var vsyncSamples: Int = 0
    private var vsyncAccumNs: Long = 0L

    private val displayListener = object : DisplayManager.DisplayListener {
        override fun onDisplayAdded(displayId: Int) {}
        override fun onDisplayRemoved(displayId: Int) {}
        override fun onDisplayChanged(displayId: Int) {
            if (!active) return
            val targetDisplayId = resolveDisplay()?.displayId ?: Display.DEFAULT_DISPLAY
            if (displayId == targetDisplayId) {
                applyPace(currentRequestedHz, attachedSurface, attachedActivity)
            }
        }
    }

    // 仅采样宿主 VSync 实际节拍写入 display_pace.json，绝不向 frames.csv 灌水
    private val vsyncCallback = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!active) return
            if (lastFrameTimeNs > 0L && frameTimeNanos > lastFrameTimeNs) {
                val dt = frameTimeNanos - lastFrameTimeNs
                if (dt in 2_000_000L..100_000_000L) {
                    vsyncAccumNs += dt
                    vsyncSamples++
                    if (vsyncSamples >= 30) {
                        hostVsyncHz = (vsyncSamples.toDouble() * 1_000_000_000.0) / vsyncAccumNs.toDouble()
                        vsyncSamples = 0
                        vsyncAccumNs = 0L
                    }
                }
            }
            lastFrameTimeNs = frameTimeNanos
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    private fun resolveDisplay(): Display? {
        return attachedActivity?.display ?: displayManager.getDisplay(Display.DEFAULT_DISPLAY)
    }

    private fun readDisableHighRefresh(): Boolean {
        val f = File(context.filesDir, "diag/host_caps.json")
        if (!f.exists()) return false
        return try {
            val obj = JSONObject(f.readText())
            obj.optBoolean("disable_high_refresh", false)
        } catch (_: Throwable) {
            false
        }
    }

    private fun pickBestMode(modes: List<Display.Mode>, clampedHz: Int): Display.Mode? {
        if (modes.isEmpty()) return null
        val exact = modes.firstOrNull { it.refreshRate.roundToInt() == clampedHz }
        if (exact != null) return exact
        // 例如 30Hz 请求时优先匹配最小整倍数刷新率（60Hz），兼顾顺滑与省电
        val mult = modes
            .filter {
                val r = it.refreshRate.roundToInt()
                r >= clampedHz && clampedHz > 0 && r % clampedHz == 0
            }
            .minByOrNull { it.refreshRate }
        if (mult != null) return mult
        val ge = modes.filter { it.refreshRate.roundToInt() >= clampedHz }.minByOrNull { it.refreshRate }
        return ge ?: modes.maxByOrNull { it.refreshRate }
    }

    private fun writeAtomic(file: File, text: String) {
        file.parentFile?.mkdirs()
        val tmp = File(file.parentFile, "${file.name}.tmp")
        tmp.writeText(text)
        if (!tmp.renameTo(file)) {
            file.writeText(text)
            tmp.delete()
        }
    }

    /** 绑定 Surface 与宿主 Activity，立即探测并落盘 display_pace.json */
    fun attach(surface: Surface?, activity: Activity?, initialTargetHz: Int) {
        attachedSurface = surface
        attachedActivity = activity
        currentRequestedHz = if (initialTargetHz > 0) initialTargetHz else DEFAULT_HZ
        if (!active) {
            active = true
            try {
                displayManager.registerDisplayListener(displayListener, mainHandler)
            } catch (t: Throwable) {
                Log.w(TAG, "registerDisplayListener failed", t)
            }
            mainHandler.post {
                if (active) {
                    lastFrameTimeNs = 0L
                    vsyncSamples = 0
                    vsyncAccumNs = 0L
                    Choreographer.getInstance().postFrameCallback(vsyncCallback)
                }
            }
        }
        applyPace(currentRequestedHz, surface, activity)
    }

    /** 解除监听与 Choreographer 回调，防止 Surface 销毁后泄漏 */
    fun detach() {
        active = false
        try {
            displayManager.unregisterDisplayListener(displayListener)
        } catch (_: Throwable) {}
        mainHandler.post {
            try {
                Choreographer.getInstance().removeFrameCallback(vsyncCallback)
            } catch (_: Throwable) {}
        }
        attachedSurface = null
        attachedActivity = null
    }

    /** 钳制并应用目标帧率至 Surface 与窗口首选模式，同时原子更新双份 JSON */
    fun applyPace(requestedHz: Int, surface: Surface?, activity: Activity?) {
        val req = (if (requestedHz <= 0) DEFAULT_HZ else requestedHz).coerceAtMost(MAX_HZ)
        currentRequestedHz = req
        if (surface != null) attachedSurface = surface
        if (activity != null) attachedActivity = activity

        val display = resolveDisplay()
        val activeMode = display?.mode
        val allModes = display?.supportedModes?.toList().orEmpty()
        val matchedModes = if (activeMode != null) {
            allModes.filter {
                it.physicalWidth == activeMode.physicalWidth &&
                    it.physicalHeight == activeMode.physicalHeight
            }.ifEmpty { allModes }
        } else {
            allModes
        }

        val supportedHz = matchedModes
            .map { it.refreshRate.roundToInt() }
            .filter { it > 0 }
            .distinct()
            .sorted()
        val rawMaxHz = supportedHz.maxOrNull() ?: activeMode?.refreshRate?.roundToInt() ?: SAFE_MAX_HZ
        val maxSupportedHz = rawMaxHz.coerceIn(MIN_HZ, MAX_HZ)
        val disableHr = readDisableHighRefresh()
        val clampedHz = clampTargetHz(req, maxSupportedHz, disableHr)
        val intervalNs = 1_000_000_000L / clampedHz.toLong()
        val preferredMode = pickBestMode(matchedModes, clampedHz)

        var surfaceApplied = false
        val s = attachedSurface
        if (s != null && s.isValid) {
            try {
                s.setFrameRate(
                    clampedHz.toFloat(),
                    Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                    Surface.CHANGE_FRAME_RATE_ALWAYS
                )
                surfaceApplied = true
            } catch (t: Throwable) {
                Log.w(TAG, "setFrameRate failed", t)
            }
        }

        val act = attachedActivity
        val applyWindow = {
            if (act != null && !act.isDestroyed && preferredMode != null) {
                try {
                    val lp = act.window.attributes
                    if (lp.preferredDisplayModeId != preferredMode.modeId ||
                        lp.preferredRefreshRate != preferredMode.refreshRate
                    ) {
                        lp.preferredDisplayModeId = preferredMode.modeId
                        lp.preferredRefreshRate = preferredMode.refreshRate
                        act.window.attributes = lp
                    }
                } catch (t: Throwable) {
                    Log.w(TAG, "set preferredDisplayModeId failed", t)
                }
            }
        }
        if (Looper.myLooper() == Looper.getMainLooper()) {
            applyWindow()
        } else {
            mainHandler.post(applyWindow)
        }

        val doc = JSONObject().apply {
            put("max_supported_hz", maxSupportedHz)
            put("supported_hz_list", JSONArray(supportedHz))
            put("active_mode_id", activeMode?.modeId ?: -1)
            put("active_refresh_hz", activeMode?.refreshRate?.toDouble() ?: 0.0)
            put("preferred_mode_id", preferredMode?.modeId ?: -1)
            put("preferred_refresh_hz", preferredMode?.refreshRate?.toDouble() ?: 0.0)
            put("disable_high_refresh", disableHr)
            put("requested_hz", req)
            put("clamped_hz", clampedHz)
            put("interval_ns", intervalNs)
            put("host_vsync_hz", hostVsyncHz)
            put("surface_frame_rate_applied", surfaceApplied)
            put("timestamp_ms", System.currentTimeMillis())
        }
        val text = doc.toString(2) + "\n"
        try {
            writeAtomic(File(context.filesDir, "run/display_pace.json"), text)
            writeAtomic(File(context.filesDir, "diag/display_pace.json"), text)
        } catch (t: Throwable) {
            Log.w(TAG, "write display_pace.json failed", t)
        }
        Log.i(
            TAG,
            "applyPace req=$req clamped=$clampedHz max=$maxSupportedHz disable_hr=$disableHr " +
                "prefMode=${preferredMode?.modeId ?: -1}@${preferredMode?.refreshRate ?: 0f} applied=$surfaceApplied"
        )
    }
}
