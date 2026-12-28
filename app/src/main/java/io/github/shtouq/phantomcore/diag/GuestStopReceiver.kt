package io.github.shtouq.phantomcore.diag

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.system.Os
import io.github.shtouq.phantomcore.GuestService
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.MessageDigest
import java.security.SecureRandom

/**
 * GuestStopReceiver —— 仅限内部调用的停止广播接收器（android:exported="false"）。
 * 每次启动 Guest 生成一次性随机 actionToken 并绑定 instanceId，采用恒定时间比对，
 * 校验失败一律拒停且绝不在结果日志中回显预期令牌。
 */
class GuestStopReceiver : BroadcastReceiver() {
    data class Session(val actionToken: String, val instanceId: String)

    companion object {
        const val ACTION_STOP_GUEST = "io.github.shtouq.phantomcore.action.STOP_GUEST"
        const val EXTRA_ACTION_TOKEN = "pc.stop.action_token"
        const val EXTRA_INSTANCE_ID = "pc.stop.instance_id"

        private val rng = SecureRandom()

        @Volatile
        private var activeSession: Session? = null

        /** 签发本次启动会话的一次性随机停止令牌（16 字节 hex） */
        fun issueSession(instanceId: String): Session {
            val raw = ByteArray(16)
            rng.nextBytes(raw)
            val sb = StringBuilder(32)
            for (b in raw) {
                val v = b.toInt() and 0xFF
                sb.append("0123456789abcdef"[v ushr 4])
                sb.append("0123456789abcdef"[v and 0x0F])
            }
            val s = Session(sb.toString(), instanceId)
            activeSession = s
            return s
        }

        fun currentSession(): Session? = activeSession

        fun clearSession() {
            activeSession = null
        }

        /** 恒定时间校验令牌与实例 ID */
        fun verify(token: String?, instanceId: String?): Boolean {
            val cur = activeSession ?: return false
            if (token.isNullOrEmpty() || instanceId.isNullOrEmpty()) return false
            if (cur.instanceId != instanceId) return false
            return MessageDigest.isEqual(
                cur.actionToken.toByteArray(Charsets.UTF_8),
                token.toByteArray(Charsets.UTF_8)
            )
        }

        private fun writeDecision(ctx: Context, accepted: Boolean, reason: String, instanceId: String) {
            try {
                val dst = File(ctx.filesDir, "diag/stop_receiver_last.json")
                dst.parentFile?.mkdirs()
                val tmp = File(dst.parentFile, "stop_receiver_last.json.tmp.${android.os.Process.myPid()}")
                val payload = JSONObject()
                    .put("accepted", accepted)
                    .put("reason", reason)
                    .put("instanceId", instanceId)
                    .put("timestampMs", System.currentTimeMillis())
                    .toString()
                FileOutputStream(tmp).use { fos ->
                    fos.write(payload.toByteArray(Charsets.UTF_8))
                    fos.fd.sync()
                }
                try { Os.chmod(tmp.absolutePath, 0b110_000_000) } catch (_: Throwable) {}
                Files.move(
                    tmp.toPath(),
                    dst.toPath(),
                    StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING
                )
            } catch (_: Throwable) {
            }
        }
    }

    override fun onReceive(context: Context, intent: Intent?) {
        if (intent == null || intent.action != ACTION_STOP_GUEST) {
            writeDecision(context, false, "invalid_action", "")
            return
        }
        val token = intent.getStringExtra(EXTRA_ACTION_TOKEN)
        val instanceId = intent.getStringExtra(EXTRA_INSTANCE_ID) ?: ""
        if (!verify(token, instanceId)) {
            writeDecision(context, false, "token_or_instance_mismatch", instanceId)
            return
        }
        // 校验通过后立即销毁会话令牌防重放
        clearSession()
        writeDecision(context, true, "verified_stop", instanceId)
        context.startService(
            Intent(context, GuestService::class.java).setAction(GuestService.ACTION_STOP)
        )
    }
}
