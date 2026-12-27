package io.github.shtouq.phantomcore

import android.app.Service
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.os.Binder
import android.os.IBinder
import android.os.Parcel
import android.os.Process
import android.util.Log
import io.github.shtouq.phantomcore.probe.PhantomAppComponentFactory
import org.json.JSONObject

/**
 * GpuProbeService —— 运行在独立 :gpu_probe 进程中的 GPU 能力探测服务。
 * 隔离潜在的驱动崩溃，避免拖垮宿主主进程。
 */
class GpuProbeService : Service() {
    companion object {
        const val DESCRIPTOR = "io.github.shtouq.phantomcore.IGpuProbe"
        const val TX_PROBE_STAGE = IBinder.FIRST_CALL_TRANSACTION
        private const val TAG = "PC_PROBE_SVC"

        init {
            System.loadLibrary("phantom_gpuprobe")
        }

        @JvmStatic
        external fun nativeProbeStage(
            stage: String,
            diagDir: String,
            crashStage: String,
            allowTestCrash: Boolean
        ): String
    }

    private val binder = object : Binder() {
        override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
            if (code == TX_PROBE_STAGE) {
                data.enforceInterface(DESCRIPTOR)
                val stage = data.readString() ?: ""
                val diagDir = data.readString() ?: ""
                val crashStage = data.readString() ?: ""
                val isDebuggable = (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE) != 0
                val rawResult = try {
                    nativeProbeStage(stage, diagDir, crashStage, isDebuggable)
                } catch (t: Throwable) {
                    Log.e(TAG, "probe failed stage=$stage", t)
                    "{\"error\":\"exception\"}"
                }
                val result = if (stage == "sys") {
                    try {
                        JSONObject(rawResult)
                            .put("empty_probe_app", PhantomAppComponentFactory.isEmptyProbeApp)
                            .toString()
                    } catch (_: Throwable) {
                        rawResult
                    }
                } else {
                    rawResult
                }
                reply?.writeNoException()
                reply?.writeString(result)
                return true
            }
            return super.onTransact(code, data, reply, flags)
        }
    }

    override fun onBind(intent: Intent?): IBinder = binder

    override fun onUnbind(intent: Intent?): Boolean {
        // 探测服务用完即退，释放驱动上下文与内存
        Process.killProcess(Process.myPid())
        return false
    }
}
