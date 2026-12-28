package io.github.shtouq.phantomcore

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.ServiceConnection
import android.content.pm.ApplicationInfo
import android.os.IBinder
import android.os.Parcel
import android.util.Log
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference

/**
 * GuestService —— 前台服务（specialUse）。
 * 启动前先在 :gpu_probe 隔离探测 GPU 能力，按需拉起 :gpu_slot，再启动 libphantom_init.so 监督进程。
 */
class GuestService : Service() {
    companion object {
        const val ACTION_START = "io.github.shtouq.phantomcore.START"
        const val ACTION_STOP = "io.github.shtouq.phantomcore.STOP"
        const val EXTRA_GPU_FORCE = "pc.gpu.force"
        const val EXTRA_GPU_CRASH_PROBE = "pc.gpu.crash_probe"
        const val EXTRA_BACKEND = "pc.backend"
        private const val TAG = "PC_SVC"
        private const val CHANNEL = "pc_guest"
        @Volatile var process: Process? = null
            private set

        fun isRunning(): Boolean = process?.isAlive == true

        @Volatile private var starting = false
        @Volatile private var startEpoch = 0
    }

    private var slotConn: ServiceConnection? = null
    private var slotBinder: IBinder? = null
    private var hwConn: ServiceConnection? = null
    private var hwBinder: IBinder? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                startEpoch++
                starting = false
                stopGuest()
                stopForeground(STOP_FOREGROUND_REMOVE)
                stopSelf()
                return START_NOT_STICKY
            }
            else -> {
                val forceExtra = intent?.getStringExtra(EXTRA_GPU_FORCE) ?: ""
                val crashExtra = intent?.getStringExtra(EXTRA_GPU_CRASH_PROBE) ?: ""
                val backendExtra = intent?.getStringExtra(EXTRA_BACKEND) ?: ""
                startForeground(1, notification())
                startGuest(forceExtra, crashExtra, backendExtra)
            }
        }
        return START_NOT_STICKY
    }

    private fun notification(session: io.github.shtouq.phantomcore.diag.GuestStopReceiver.Session? = io.github.shtouq.phantomcore.diag.GuestStopReceiver.currentSession()): Notification {
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(NotificationChannel(CHANNEL, "PhantomCore guest", NotificationManager.IMPORTANCE_LOW))
        val builder = Notification.Builder(this, CHANNEL)
            .setContentTitle("PhantomCore")
            .setContentText("Guest running")
            .setSmallIcon(android.R.drawable.stat_notify_sync)
        if (session != null) {
            val stopIntent = Intent(this, io.github.shtouq.phantomcore.diag.GuestStopReceiver::class.java)
                .setAction(io.github.shtouq.phantomcore.diag.GuestStopReceiver.ACTION_STOP_GUEST)
                .putExtra(io.github.shtouq.phantomcore.diag.GuestStopReceiver.EXTRA_ACTION_TOKEN, session.actionToken)
                .putExtra(io.github.shtouq.phantomcore.diag.GuestStopReceiver.EXTRA_INSTANCE_ID, session.instanceId)
            val pi = PendingIntent.getBroadcast(
                this,
                0,
                stopIntent,
                PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
            )
            builder.addAction(Notification.Action.Builder(null, "Stop", pi).build())
        }
        return builder.build()
    }

    private fun writeGpuSession(backend: String, sessionId: Long) {
        val dir = File(filesDir, "run").apply { mkdirs() }
        val target = File(dir, "gpu_session.txt")
        val tmp = File(dir, "gpu_session.txt.tmp")
        tmp.writeText("backend=$backend\nsession_id=$sessionId\n")
        if (!tmp.renameTo(target)) {
            target.writeText("backend=$backend\nsession_id=$sessionId\n")
            tmp.delete()
        }
    }

    private fun startGpuSlot(backend: String, sessionId: Long): Boolean {
        stopGpuSlot()
        val ref = AtomicReference<IBinder?>(null)
        val latch = CountDownLatch(1)
        val conn = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, service: IBinder?) {
                ref.set(service)
                latch.countDown()
            }

            override fun onServiceDisconnected(name: ComponentName?) {
                slotBinder = null
            }
        }
        val intent = Intent(this, GpuSlotService::class.java)
        val bound = try {
            bindService(intent, conn, Context.BIND_AUTO_CREATE)
        } catch (t: Throwable) {
            Log.e(TAG, "bind :gpu_slot failed", t)
            false
        }
        if (!bound) return false
        if (!latch.await(5000, TimeUnit.MILLISECONDS)) {
            try { unbindService(conn) } catch (_: Throwable) {}
            return false
        }
        val b = ref.get() ?: run {
            try { unbindService(conn) } catch (_: Throwable) {}
            return false
        }
        val data = Parcel.obtain()
        val reply = Parcel.obtain()
        val ok = try {
            data.writeInterfaceToken(GpuSlotService.DESCRIPTOR)
            data.writeString(filesDir.absolutePath)
            data.writeString(backend)
            data.writeLong(sessionId)
            b.transact(GpuSlotService.TX_START, data, reply, 0)
            reply.readException()
            reply.readInt() == 1
        } catch (t: Throwable) {
            Log.e(TAG, ":gpu_slot TX_START failed", t)
            false
        } finally {
            data.recycle()
            reply.recycle()
        }
        if (!ok) {
            try { unbindService(conn) } catch (_: Throwable) {}
            return false
        }
        slotConn = conn
        slotBinder = b
        // 等待监听 socket 就绪（vk 模式额外等待 kumquat-gpu-0 就绪，最多 5 秒）
        val gpuSock = File(filesDir, "run/gs/${BuildConfig.PC_SOCK_GPU}")
        val outSock = File(filesDir, "run/${BuildConfig.PC_SOCK_GPU_OUT}")
        val kqSock = File(filesDir, "run/gs/kumquat-gpu-0")
        val waitMs = if (backend == "vk") 5000L else 3000L
        val deadline = System.currentTimeMillis() + waitMs
        while (System.currentTimeMillis() < deadline) {
            val ready = gpuSock.exists() && outSock.exists() && (backend != "vk" || kqSock.exists())
            if (ready) return true
            try { Thread.sleep(50) } catch (_: InterruptedException) { break }
        }
        return gpuSock.exists() && outSock.exists() && (backend != "vk" || kqSock.exists())
    }

    private fun stopGpuSlot() {
        val b = slotBinder
        if (b != null) {
            val data = Parcel.obtain()
            val reply = Parcel.obtain()
            try {
                data.writeInterfaceToken(GpuSlotService.DESCRIPTOR)
                b.transact(GpuSlotService.TX_STOP, data, reply, 0)
                reply.readException()
            } catch (_: Throwable) {
            } finally {
                data.recycle()
                reply.recycle()
            }
        }
        slotBinder = null
        slotConn?.let {
            try { unbindService(it) } catch (_: Throwable) {}
        }
        slotConn = null
    }

    private fun startHwBridge(): Boolean {
        stopHwBridge()
        val ref = AtomicReference<IBinder?>(null)
        val latch = CountDownLatch(1)
        val conn = object : ServiceConnection {
            override fun onServiceConnected(name: ComponentName?, service: IBinder?) {
                ref.set(service)
                latch.countDown()
            }

            override fun onServiceDisconnected(name: ComponentName?) {
                hwBinder = null
            }
        }
        val intent = Intent(this, HwBridgeService::class.java)
        val bound = try {
            bindService(intent, conn, Context.BIND_AUTO_CREATE)
        } catch (t: Throwable) {
            Log.e(TAG, "bind :hw_bridge failed", t)
            false
        }
        if (!bound) return false
        if (!latch.await(5000, TimeUnit.MILLISECONDS)) {
            try { unbindService(conn) } catch (_: Throwable) {}
            return false
        }
        val b = ref.get() ?: run {
            try { unbindService(conn) } catch (_: Throwable) {}
            return false
        }
        val data = Parcel.obtain()
        val reply = Parcel.obtain()
        val ok = try {
            data.writeInterfaceToken(HwBridgeService.DESCRIPTOR)
            data.writeString(filesDir.absolutePath)
            b.transact(HwBridgeService.TX_START, data, reply, 0)
            reply.readException()
            reply.readInt() == 1
        } catch (t: Throwable) {
            Log.e(TAG, ":hw_bridge TX_START failed", t)
            false
        } finally {
            data.recycle()
            reply.recycle()
        }
        if (!ok) {
            try { unbindService(conn) } catch (_: Throwable) {}
            return false
        }
        hwConn = conn
        hwBinder = b
        val hwSock = File(filesDir, "run/gs/${BuildConfig.PC_SOCK_HW}")
        val deadline = System.currentTimeMillis() + 3000L
        while (System.currentTimeMillis() < deadline) {
            if (hwSock.exists()) return true
            try { Thread.sleep(50) } catch (_: InterruptedException) { break }
        }
        return hwSock.exists()
    }

    private fun stopHwBridge() {
        val b = hwBinder
        if (b != null) {
            val data = Parcel.obtain()
            val reply = Parcel.obtain()
            try {
                data.writeInterfaceToken(HwBridgeService.DESCRIPTOR)
                b.transact(HwBridgeService.TX_STOP, data, reply, 0)
                reply.readException()
            } catch (_: Throwable) {
            } finally {
                data.recycle()
                reply.recycle()
            }
        }
        hwBinder = null
        hwConn?.let {
            try { unbindService(it) } catch (_: Throwable) {}
        }
        hwConn = null
    }

    /** 清理上一会话与旧多态种子残留的 GPU/HW 会话与 socket，防止升级或冷启误连旧端点 */
    private fun clearGpuRunFiles() {
        try { File(filesDir, "run/gpu_session.txt").delete() } catch (_: Throwable) {}
        try { File(filesDir, "run/${BuildConfig.PC_SOCK_GPU_OUT}").delete() } catch (_: Throwable) {}
        try { File(filesDir, "run/gs/${BuildConfig.PC_SOCK_GPU}").delete() } catch (_: Throwable) {}
        try { File(filesDir, "run/gs/kumquat-gpu-0").delete() } catch (_: Throwable) {}
        try { File(filesDir, "run/gs/${BuildConfig.PC_SOCK_HW}").delete() } catch (_: Throwable) {}
        // Unix Socket 不是普通文件（isFile 为 false），仅用 !isDirectory 并严格限定文件名范围，绝不触碰 logdw
        try {
            File(filesDir, "run").listFiles()?.forEach { f ->
                if (!f.isDirectory && f.name.endsWith(".sock")) f.delete()
            }
        } catch (_: Throwable) {}
        try {
            val polyGsSock = Regex("^[gh]_[0-9a-f]{8}$")
            File(filesDir, "run/gs").listFiles()?.forEach { f ->
                val n = f.name
                if (!f.isDirectory && (n == "pc_gpu" || n == "pc_hw" || polyGsSock.matches(n))) {
                    f.delete()
                }
            }
        } catch (_: Throwable) {}
    }

    private fun startGuest(forceExtra: String, crashExtra: String, backendExtra: String) {
        val epoch: Int
        synchronized(this) {
            if (isRunning() || starting) {
                Log.i(TAG, "supervisor already running")
                return
            }
            starting = true
            epoch = startEpoch
            clearGpuRunFiles()
            // 每次启动签发一次性随机停止令牌并更新前台通知动作
            val sess = io.github.shtouq.phantomcore.diag.GuestStopReceiver.issueSession(SafeMode.DEFAULT_INSTANCE)
            getSystemService(NotificationManager::class.java).notify(1, notification(sess))
        }
        Thread({
            try {
                val verify = RootfsInstaller.verifyRootfs(this)
                val deployed = RootfsInstaller.deployGuestPrograms(this)
                val recState = RecoveryManager.recoverUnfinishedOnBoot(this)
                val safeMode = SafeMode.isEnabled(this)
                if (safeMode) {
                    SafeMode.applyRuntimeSuppression(this)
                    Log.w(TAG, "SafeMode active: skipped KSU policy, module overlay, and Zygisk")
                } else {
                    SafeMode.clearRuntimeSuppression(this)
                    io.github.shtouq.phantomcore.ksu.KsuRepository.syncLocalPolicyFile(this)
                    io.github.shtouq.phantomcore.ksu.ModuleInstaller.syncOverlayModules(this)
                }
                val ppk = PpkDetector.detectBeforeGuestStart(this)
                val sessionId = System.currentTimeMillis()
                // 在独立 :gpu_probe 进程中执行能力探测
                val gpu = GpuBackend.runIsolatedProbe(this, forceExtra, crashExtra)
                var activeBackend = gpu.selected
                if (activeBackend == "gles" || activeBackend == "vk") {
                    if (!startGpuSlot(activeBackend, sessionId)) {
                        Log.w(TAG, ":gpu_slot failed to start, falling back to shm")
                        activeBackend = "shm"
                    }
                } else {
                    stopGpuSlot()
                }
                writeGpuSession(activeBackend, sessionId)
                val hwOk = startHwBridge()
                Log.i(TAG, "$verify; deployed=$deployed; rec=$recState; safeMode=$safeMode; ppk=${ppk.state}; gpu=$activeBackend (${gpu.reason}); hw=$hwOk")
                if (epoch != startEpoch) {
                    stopHwBridge()
                    stopGpuSlot()
                    Log.i(TAG, "start cancelled before supervisor launch")
                    return@Thread
                }
                synchronized(this) {
                    if (epoch != startEpoch || isRunning()) return@synchronized
                    val exe = File(applicationInfo.nativeLibraryDir, "libphantom_init.so")
                    val isDebuggable = (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0
                    val args = mutableListOf(
                        exe.absolutePath,
                        "--files=${filesDir.absolutePath}",
                        "--nlib=${applicationInfo.nativeLibraryDir}"
                    )
                    if (isDebuggable) {
                        args.add("--debuggable")
                        // 仅 debuggable 包允许显式切换后端做隔离验证，默认维持 ULX
                        if (backendExtra == "ulx" || backendExtra == "gvisor") {
                            args.add("--backend=$backendExtra")
                        }
                    }
                    val pb = ProcessBuilder(args)
                    pb.redirectErrorStream(true)
                    try {
                        startFrameLog()
                        val p = pb.start()
                        process = p
                        val watchEpoch = epoch
                        Thread {
                            val pids = File(filesDir, "run/pids.json")
                            val deadline = System.currentTimeMillis() + 30_000L
                            var recorded = false
                            while (System.currentTimeMillis() < deadline && watchEpoch == startEpoch && p.isAlive) {
                                try {
                                    if (pids.isFile && pids.readText(Charsets.UTF_8).contains("\"ready\":1")) {
                                        RecoveryManager.recordColdBootResult(this@GuestService, true)
                                        recorded = true
                                        break
                                    }
                                } catch (_: Throwable) {}
                                try { Thread.sleep(250L) } catch (_: InterruptedException) { break }
                            }
                            if (!recorded && watchEpoch == startEpoch && !p.isAlive) {
                                RecoveryManager.recordColdBootResult(this@GuestService, false)
                            }
                        }.start()
                        val exitWatchEpoch = epoch
                        Thread {
                            val framePat = Regex("""lib[A-Za-z0-9_.-]+\.so\+0x[0-9a-fA-F]+""")
                            try {
                                p.inputStream.bufferedReader().forEachLine { line ->
                                    Log.i("PC_INIT_OUT", line)
                                    if (framePat.containsMatchIn(line) ||
                                        line.contains("Fatal signal") ||
                                        line.contains("SIGSEGV") ||
                                        line.contains("SIGABRT")
                                    ) {
                                        io.github.shtouq.phantomcore.diag.CrashReportBundle.recordCrashEvent(
                                            this@GuestService, "supervisor_out", line
                                        )
                                    }
                                }
                            } catch (_: java.io.IOException) {
                                // 停止阶段销毁子进程会触发管道 read interrupted，属预期退出
                            }
                            try {
                                val rc = p.waitFor()
                                Log.i(TAG, "supervisor exited: $rc")
                                if (rc != 0 && exitWatchEpoch == startEpoch) {
                                    io.github.shtouq.phantomcore.diag.CrashReportBundle.recordCrashEvent(
                                        this@GuestService, "supervisor_exit", "exit_rc=$rc"
                                    )
                                }
                            } catch (_: InterruptedException) {
                            }
                        }.start()
                        Log.i(TAG, "supervisor started: ${exe.absolutePath}")
                    } catch (t: Throwable) {
                        Log.e(TAG, "failed to start supervisor", t)
                    }
                }
            } finally {
                starting = false
            }
        }, "pc-guest-start").start()
    }

    /** frames.csv 按 Guest 启动会话初始化；之后渲染端只追加，Surface 重建不会清空 */
    private fun startFrameLog() {
        val csv = File(filesDir, "diag/frames.csv")
        csv.parentFile?.mkdirs()
        csv.writeText("seq,guest_mono_ns,host_mono_ns,crc_ok\n")
        if (CtlClient.loaded) {
            try { GuestSurfaceView.nativeResetTouchLog(filesDir.absolutePath) } catch (_: Throwable) {}
        }
    }

    @Synchronized
    private fun stopGuest() {
        io.github.shtouq.phantomcore.diag.GuestStopReceiver.clearSession()
        // 停机前先全量唤醒可能处于 SIGSTOP 冻结态的 Guest 子进程，杜绝僵死残留
        CtlClient.call(filesDir.absolutePath, CtlClient.CMD_APP_FREEZE, "action=sweep")
        CtlClient.call(filesDir.absolutePath, CtlClient.CMD_STOP)
        process?.let {
            try { it.destroy() } catch (_: Throwable) {}
        }
        process = null
        stopHwBridge()
        stopGpuSlot()
        clearGpuRunFiles()
        val pruned = try { RecoveryManager.pruneExpiredBackupsOnShutdown(this) } catch (_: Throwable) { 0 }
        if (pruned > 0) Log.i(TAG, "shutdown pruned $pruned expired backup snapshot(s)")
    }

    override fun onDestroy() {
        startEpoch++
        starting = false
        stopGuest()
        super.onDestroy()
    }
}
