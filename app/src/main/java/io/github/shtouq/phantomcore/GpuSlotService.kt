package io.github.shtouq.phantomcore

import android.app.Service
import android.content.Intent
import android.os.Binder
import android.os.IBinder
import android.os.Parcel
import android.util.Log

/**
 * GpuSlotService —— 运行在独立 :gpu_slot 进程中的 GPU 指令流执行与 AHB 槽位服务。
 */
class GpuSlotService : Service() {
    companion object {
        const val DESCRIPTOR = "io.github.shtouq.phantomcore.IGpuSlot"
        const val TX_START = IBinder.FIRST_CALL_TRANSACTION
        const val TX_STOP = IBinder.FIRST_CALL_TRANSACTION + 1
        private const val TAG = "PC_SLOT_SVC"

        init {
            System.loadLibrary("phantom_gpuslot")
        }

        @JvmStatic
        external fun nativeStart(filesDir: String, backend: String, sessionId: Long): Boolean

        @JvmStatic
        external fun nativeStop()
    }

    private val binder = object : Binder() {
        override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
            when (code) {
                TX_START -> {
                    data.enforceInterface(DESCRIPTOR)
                    val files = data.readString() ?: filesDir.absolutePath
                    val backend = data.readString() ?: "gles"
                    val sessionId = data.readLong()
                    val ok = try {
                        nativeStart(files, backend, sessionId)
                    } catch (t: Throwable) {
                        Log.e(TAG, "nativeStart failed", t)
                        false
                    }
                    reply?.writeNoException()
                    reply?.writeInt(if (ok) 1 else 0)
                    return true
                }
                TX_STOP -> {
                    data.enforceInterface(DESCRIPTOR)
                    try { nativeStop() } catch (_: Throwable) {}
                    reply?.writeNoException()
                    return true
                }
            }
            return super.onTransact(code, data, reply, flags)
        }
    }

    override fun onBind(intent: Intent?): IBinder = binder

    override fun onDestroy() {
        try { nativeStop() } catch (_: Throwable) {}
        super.onDestroy()
    }
}
