package io.github.shtouq.phantomcore

import android.app.Service
import android.content.Intent
import android.media.MediaCodecList
import android.os.Binder
import android.os.IBinder
import android.os.Parcel
import android.util.Log

/**
 * HwBridgeService —— 运行在独立 :hw_bridge 进程中的媒体与外设桥接服务。
 * 使用宿主 MediaCodecList 动态发现非安全硬解/软解名称与分辨率上限，避免写死厂商解码器名。
 */
class HwBridgeService : Service() {
    companion object {
        const val DESCRIPTOR = "io.github.shtouq.phantomcore.IHwBridge"
        const val TX_START = IBinder.FIRST_CALL_TRANSACTION
        const val TX_STOP = IBinder.FIRST_CALL_TRANSACTION + 1
        private const val TAG = "PC_HW_SVC"

        init {
            System.loadLibrary("phantom_hw")
        }

        @JvmStatic
        external fun nativeStart(
            service: HwBridgeService,
            filesDir: String,
            hwAvc: String, swAvc: String, avcMaxW: Int, avcMaxH: Int,
            hwHevc: String, swHevc: String, hevcMaxW: Int, hevcMaxH: Int
        ): Boolean

        @JvmStatic
        external fun nativeStop()
    }

    private data class CodecPair(
        val hwName: String = "",
        val swName: String = "",
        val maxW: Int = 0,
        val maxH: Int = 0
    )

    private fun discoverDecoders(mime: String): CodecPair {
        var hwName = ""
        var swName = ""
        var maxW = 0
        var maxH = 0
        val infos = try {
            MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
        } catch (t: Throwable) {
            Log.e(TAG, "MediaCodecList failed", t)
            return CodecPair()
        }
        for (info in infos) {
            if (info.isEncoder) continue
            val lname = info.name.lowercase()
            // 排除 secure / low_latency 专用变体，保证标准 YUV 输出兼容
            if (lname.contains("secure") || lname.contains("low_latency")) continue
            if (!info.supportedTypes.any { it.equals(mime, ignoreCase = true) }) continue
            val caps = try {
                info.getCapabilitiesForType(mime).videoCapabilities
            } catch (_: Throwable) {
                null
            }
            val cw = caps?.supportedWidths?.upper ?: 0
            val ch = caps?.supportedHeights?.upper ?: 0
            if (info.isHardwareAccelerated) {
                if (hwName.isEmpty()) {
                    hwName = info.name
                    maxW = cw
                    maxH = ch
                }
            } else {
                if (swName.isEmpty()) {
                    swName = info.name
                    if (maxW == 0) maxW = cw
                    if (maxH == 0) maxH = ch
                }
            }
        }
        return CodecPair(hwName, swName, maxW, maxH)
    }

    private val binder = object : Binder() {
        override fun onTransact(code: Int, data: Parcel, reply: Parcel?, flags: Int): Boolean {
            when (code) {
                TX_START -> {
                    data.enforceInterface(DESCRIPTOR)
                    val files = data.readString() ?: filesDir.absolutePath
                    val avc = discoverDecoders("video/avc")
                    val hevc = discoverDecoders("video/hevc")
                    val ok = try {
                        nativeStart(
                            this@HwBridgeService,
                            files,
                            avc.hwName, avc.swName, avc.maxW, avc.maxH,
                            hevc.hwName, hevc.swName, hevc.maxW, hevc.maxH
                        )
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

    /** 供 libphantom_hw.so 经 JNI 回调投递代理通知（M4-2b） */
    fun onBridgeNotifyPost(sessionId: Int, notifyId: Int, titleBytes: ByteArray, bodyBytes: ByteArray): Int {
        return io.github.shtouq.phantomcore.bridge.GuestBridgeController.postNotification(
            applicationContext,
            sessionId,
            notifyId,
            String(titleBytes, Charsets.UTF_8),
            String(bodyBytes, Charsets.UTF_8)
        )
    }

    /** 供 libphantom_hw.so 经 JNI 回调取消代理通知 */
    fun onBridgeNotifyCancel(sessionId: Int, notifyId: Int): Int {
        return io.github.shtouq.phantomcore.bridge.GuestBridgeController.cancelNotification(
            applicationContext, sessionId, notifyId
        )
    }

    /** 供 libphantom_hw.so 经 JNI 回调处理白名单外部链接打开请求 */
    fun onBridgeIntentOpen(sessionId: Int, uriBytes: ByteArray): Int {
        return io.github.shtouq.phantomcore.bridge.GuestBridgeController.handleOpenUri(
            applicationContext, sessionId, String(uriBytes, Charsets.UTF_8)
        )
    }

    /** 供 libphantom_hw.so 经 JNI 回调处理受控文件只读分享请求 */
    fun onBridgeIntentShare(sessionId: Int, pathBytes: ByteArray, mimeBytes: ByteArray): Int {
        return io.github.shtouq.phantomcore.bridge.GuestBridgeController.handleShareFile(
            applicationContext,
            sessionId,
            String(pathBytes, Charsets.UTF_8),
            String(mimeBytes, Charsets.UTF_8)
        )
    }

    override fun onBind(intent: Intent?): IBinder = binder

    override fun onDestroy() {
        try { nativeStop() } catch (_: Throwable) {}
        super.onDestroy()
    }
}
