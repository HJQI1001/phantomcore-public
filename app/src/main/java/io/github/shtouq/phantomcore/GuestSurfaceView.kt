package io.github.shtouq.phantomcore

import android.app.Activity
import android.content.Context
import android.util.AttributeSet
import android.util.Log
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import java.io.File
import java.util.concurrent.atomic.AtomicLong
import kotlin.math.floor

/**
 * GuestSurfaceView —— Surface 就绪后按当前 GPU 会话选择 AHardwareBuffer 零拷贝或共享内存路径，
 * 并采集触摸事件经 libphantom_jni 转发至 :hw_bridge（M2-3d，§6.5）。
 */
class GuestSurfaceView @JvmOverloads constructor(
    context: Context, attrs: AttributeSet? = null
) : SurfaceView(context, attrs), SurfaceHolder.Callback {

    companion object {
        @JvmStatic external fun nativeCreate(surface: android.view.Surface, fbFd: Int, csvPath: String): Long
        @JvmStatic external fun nativeRenderFrame(handle: Long): Long
        @JvmStatic external fun nativeDestroy(handle: Long)

        @JvmStatic external fun nativeCreateAhb(
            surface: android.view.Surface,
            outSockPath: String,
            csvPath: String,
            backendName: String,
            sessionId: Long
        ): Long
        @JvmStatic external fun nativeRenderAhbFrame(handle: Long): Long
        @JvmStatic external fun nativeGetPaceTargetHz(handle: Long): Int
        @JvmStatic external fun nativeGetPaceClampedHz(handle: Long): Int
        @JvmStatic external fun nativeSetAhbSink(handle: Long, mode: Int, maxBgHz: Int, sessionId: Int): Boolean
        @JvmStatic external fun nativeDestroyAhb(handle: Long)

        @JvmStatic external fun nativeResetTouchLog(filesDir: String)
        @JvmStatic external fun nativeSendTouch(
            filesDir: String,
            seq: Long,
            eventTimeNs: Long,
            action: Int,
            pointerId: Int,
            gx: Int,
            gy: Int,
            vx: Float,
            vy: Float,
            vw: Int,
            vh: Int
        ): Boolean

        private val LEASE_LOCK = Any()
        @Volatile private var activeLeaseOwner: GuestSurfaceView? = null
    }

    private var thread: Thread? = null
    @Volatile private var running = false
    @Volatile private var leasePaused = false
    @Volatile private var surfaceValid = false
    @Volatile private var activeHolder: SurfaceHolder? = null
    @Volatile private var activeAhbHandle: Long = 0L
    @Volatile private var fusionSessionId: Int = 0
    private val touchSeq = AtomicLong(0L)
    private val paceController = DisplayPaceController(context)
    @Volatile private var requestedPaceHz: Int = 30

    /** 设置当前视图绑定的融合会话 ID（0 表示默认主视图） */
    fun setFusionSessionId(sessionId: Int) {
        fusionSessionId = sessionId.coerceIn(0, 4)
    }

    /** 抢占进程内唯一前台显示租约：先通知旧持有者让出并切离屏槽，避免双主抢占 :gpu_slot */
    fun acquireDisplayLease() {
        val oldOwner: GuestSurfaceView?
        synchronized(LEASE_LOCK) {
            oldOwner = if (activeLeaseOwner !== this) activeLeaseOwner else null
            activeLeaseOwner = this
            leasePaused = false
        }
        oldOwner?.yieldDisplayLeaseForHandoff()
        val holder = activeHolder
        if (surfaceValid && holder != null && !running && CtlClient.loaded) {
            startRenderLoop(holder)
        }
    }

    /** 被其他视图抢占时让出前台租约并切回离屏槽 */
    private fun yieldDisplayLeaseForHandoff() {
        leasePaused = true
        running = false
        setOffscreenSink(true)
        thread?.interrupt()
    }

    /** 主动让出前台显示租约（退后台或销毁时调用），不干扰已接管的新持有者 */
    fun yieldDisplayLease() {
        val wasOwner: Boolean
        synchronized(LEASE_LOCK) {
            wasOwner = (activeLeaseOwner === this)
            if (wasOwner) activeLeaseOwner = null
            leasePaused = true
        }
        running = false
        if (wasOwner) setOffscreenSink(true)
        thread?.interrupt()
    }

    /** 切换离屏渲染槽模式（0=DISPLAY 前台上屏，1=OFFSCREEN 后台节流排空） */
    fun setOffscreenSink(offscreen: Boolean, maxBgHz: Int = 1): Boolean {
        val h = activeAhbHandle
        if (h == 0L || !CtlClient.loaded) return false
        val mode = if (offscreen) 1 else 0
        return try {
            nativeSetAhbSink(h, mode, maxBgHz.coerceIn(1, 5), fusionSessionId)
        } catch (_: Throwable) {
            false
        }
    }

    /** 设置目标呈现帧率档位（宿主侧将按物理上限钳制并同步至 Surface 与 :gpu_slot） */
    fun setTargetPaceHz(hz: Int) {
        if (hz <= 0) return
        requestedPaceHz = hz
        val s = holder.surface
        if (s != null && s.isValid) {
            post { paceController.applyPace(hz, holder.surface, context as? Activity) }
        }
    }

    init {
        holder.addCallback(this)
    }

    private fun readGpuSession(files: String): Pair<String, Long> {
        val f = File(files, "run/gpu_session.txt")
        if (!f.exists()) return Pair("", 0L)
        return try {
            var be = ""
            var sid = 0L
            for (line in f.readLines()) {
                if (line.startsWith("backend=")) be = line.substringAfter('=').trim()
                if (line.startsWith("session_id=")) sid = line.substringAfter('=').trim().toLongOrNull() ?: 0L
            }
            Pair(be, sid)
        } catch (_: Throwable) {
            Pair("", 0L)
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        activeHolder = holder
        surfaceValid = true
        if (!CtlClient.loaded) return
        acquireDisplayLease()
    }

    private fun startRenderLoop(holder: SurfaceHolder) {
        if (running || leasePaused || !surfaceValid || !CtlClient.loaded) return
        val surface = holder.surface
        val files = context.filesDir.absolutePath
        // 渲染线程启动前先探测宿主刷新率上限并原子落盘 display_pace.json
        paceController.attach(surface, context as? Activity, requestedPaceHz)
        running = true
        thread = Thread {
            val csvPath = "$files/diag/frames.csv"
            val outSock = "$files/run/${BuildConfig.PC_SOCK_GPU_OUT}"

            // 外层重连循环：socket 断开或 :gpu_slot 重启时自动重新读取 gpu_session.txt
            while (running) {
                var session = Pair("", 0L)
                var waitCount = 0
                // 优先等待 GuestService 写入当前会话（最多 15 秒），避免冷启误落到旧 shm
                while (running && waitCount < 60) {
                    session = readGpuSession(files)
                    if (session.first.isNotEmpty()) break
                    waitCount++
                    try { Thread.sleep(250) } catch (_: InterruptedException) { break }
                }
                if (!running) break
                if (session.first.isEmpty()) {
                    if (CtlClient.fbFd(files).let { if (it >= 0) { android.os.ParcelFileDescriptor.adoptFd(it).close(); true } else false }) {
                        session = Pair("shm", 0L)
                    } else {
                        try { Thread.sleep(250) } catch (_: InterruptedException) { break }
                        continue
                    }
                }

                if (session.first == "gles" || session.first == "vk") {
                    var handle = 0L
                    var retries = 0
                    // 即使 outSock 已存在也重试最多 5 秒，避开进程重启与建链竞态
                    while (running && retries < 25) {
                        val cur = readGpuSession(files)
                        if (cur.first == "shm") {
                            session = cur
                            break
                        }
                        if (cur.first.isNotEmpty()) session = cur
                        handle = try {
                            nativeCreateAhb(surface, outSock, csvPath, session.first, session.second)
                        } catch (t: Throwable) {
                            Log.w("PC_GFX", "ahb init exception: $t")
                            0L
                        }
                        if (handle != 0L) break
                        retries++
                        try { Thread.sleep(200) } catch (_: InterruptedException) { break }
                    }
                    if (!running) break
                    if (handle != 0L) {
                        activeAhbHandle = handle
                        while (running) {
                            val seq = try { nativeRenderAhbFrame(handle) } catch (_: Throwable) { -2L }
                            if (seq == -3L) {
                                val tgt = try { nativeGetPaceTargetHz(handle) } catch (_: Throwable) { 0 }
                                val clm = try { nativeGetPaceClampedHz(handle) } catch (_: Throwable) { 0 }
                                val nextHz = if (tgt > 0) tgt else clm
                                if (nextHz > 0) {
                                    requestedPaceHz = nextHz
                                    post { paceController.applyPace(nextHz, holder.surface, context as? Activity) }
                                }
                                continue
                            }
                            if (seq == -2L) break
                        }
                        activeAhbHandle = 0L
                        try { nativeDestroyAhb(handle) } catch (_: Throwable) {}
                        if (running) {
                            try { Thread.sleep(250) } catch (_: InterruptedException) { break }
                        }
                        continue
                    }
                    if (session.first != "shm") {
                        Log.w("PC_GFX", "ahb connect retries exhausted, fallback to shm")
                    }
                }

                // 第三级兜底：Phase 1 共享内存三缓冲路径
                var fd = -1
                while (running) {
                    val cur = readGpuSession(files)
                    if (cur.first == "gles" || cur.first == "vk") break
                    fd = CtlClient.fbFd(files)
                    if (fd >= 0) break
                    try { Thread.sleep(500) } catch (_: InterruptedException) { break }
                }
                if (!running) break
                if (fd < 0) continue
                val handle = try {
                    nativeCreate(surface, fd, csvPath)
                } catch (t: Throwable) {
                    Log.w("PC_GFX", "gfx init failed: $t")
                    0L
                }
                if (handle == 0L) {
                    try { android.os.ParcelFileDescriptor.adoptFd(fd).close() } catch (_: Throwable) {}
                    try { Thread.sleep(250) } catch (_: InterruptedException) { break }
                    continue
                }
                while (running) {
                    val seq = try { nativeRenderFrame(handle) } catch (_: Throwable) { break }
                    if (seq < 0) {
                        try { Thread.sleep(4) } catch (_: InterruptedException) { break }
                    }
                }
                try { nativeDestroy(handle) } catch (_: Throwable) {}
                if (running) {
                    try { Thread.sleep(250) } catch (_: InterruptedException) { break }
                }
            }
        }.also { it.start() }
    }

    private fun recordViewBounds() {
        if (width <= 0 || height <= 0) return
        try {
            val loc = IntArray(2)
            getLocationOnScreen(loc)
            val diag = File(context.filesDir, "diag").apply { mkdirs() }
            val dst = File(diag, "touch_view.json")
            val tmp = File(diag, "touch_view.json.tmp")
            tmp.writeText(
                "{\"view_left\":${loc[0]},\"view_top\":${loc[1]},\"view_w\":$width,\"view_h\":$height}\n"
            )
            if (!tmp.renameTo(dst)) {
                dst.writeText(tmp.readText())
                tmp.delete()
            }
        } catch (_: Throwable) {}
    }

    override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
        super.onLayout(changed, left, top, right, bottom)
        recordViewBounds()
    }

    private fun emitTouch(eventTimeNs: Long, action: Int, pointerId: Int, vx: Float, vy: Float) {
        val vw = width
        val vh = height
        if (vw <= 0 || vh <= 0 || !CtlClient.loaded) return
        // 严格按 §6.5 公式换算至 720x1280 Guest 像素坐标
        val gx = floor(vx.toDouble() * 720.0 / vw.toDouble()).toInt().coerceIn(0, 719)
        val gy = floor(vy.toDouble() * 1280.0 / vh.toDouble()).toInt().coerceIn(0, 1279)
        val seq = touchSeq.incrementAndGet()
        val files = context.filesDir.absolutePath
        try {
            nativeSendTouch(files, seq, eventTimeNs, action, pointerId, gx, gy, vx, vy, vw, vh)
        } catch (_: Throwable) {}
    }

    override fun onTouchEvent(event: MotionEvent?): Boolean {
        if (event == null || width <= 0 || height <= 0) return super.onTouchEvent(event)
        val tNs = event.eventTime * 1_000_000L
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                val idx = event.actionIndex
                emitTouch(tNs, 0, event.getPointerId(idx), event.getX(idx), event.getY(idx))
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                val idx = event.actionIndex
                emitTouch(tNs, 1, event.getPointerId(idx), event.getX(idx), event.getY(idx))
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                // 只转发当前坐标（不含历史点），宿主对照日志同口径
                for (i in 0 until event.pointerCount) {
                    emitTouch(tNs, 2, event.getPointerId(i), event.getX(i), event.getY(i))
                }
                return true
            }
            MotionEvent.ACTION_CANCEL -> {
                val idx = event.actionIndex
                emitTouch(tNs, 3, event.getPointerId(idx), event.getX(idx), event.getY(idx))
                return true
            }
        }
        return super.onTouchEvent(event)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        recordViewBounds()
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        surfaceValid = false
        activeHolder = null
        yieldDisplayLease()
        paceController.detach()
        thread?.join(1000)
        thread = null
    }
}
