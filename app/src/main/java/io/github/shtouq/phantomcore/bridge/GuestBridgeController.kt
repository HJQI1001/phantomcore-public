package io.github.shtouq.phantomcore.bridge

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.content.ClipData
import android.content.Context
import android.content.Intent
import android.net.Uri
import io.github.shtouq.phantomcore.MainActivity
import io.github.shtouq.phantomcore.diag.ScopedFileProvider
import org.json.JSONObject
import java.io.File

/**
 * GuestBridgeController —— 宿主通知代理与受控 Intent 导出控制器（零 AndroidX 依赖）。
 * 安全约束：
 *  1. 通知 PendingIntent 恒带 FLAG_IMMUTABLE，仅允许回唤本应用内融合会话。
 *  2. OPEN_URI 严格限定 https / mailto / geo，严禁显式外部 ComponentName 与控制字符。
 *  3. SHARE_FILE 仅允许 rootfs/data/local/tmp/ 下规范化后的单层普通文件（拒绝符号链接逃逸），
 *     拷贝至 cache/share_staging/ 后经 ScopedFileProvider 生成只读 URI，仅附 FLAG_GRANT_READ_URI_PERMISSION。
 */
object GuestBridgeController {
    const val CHANNEL_ID = "pc_fusion_notify"
    const val ACTION_NOTIFY_WAKE = "io.github.shtouq.phantomcore.BRIDGE_NOTIFY_WAKE"
    const val EXTRA_SESSION_ID = "pc.bridge.session_id"
    const val EXTRA_NOTIFY_ID = "pc.bridge.notify_id"
    private const val MAX_SHARE_BYTES = 10L * 1024L * 1024L
    private const val HW_OK = 0
    private const val HW_E_PROTO = -1
    private const val HW_E_SIZE = -3
    private const val HW_E_DEVICE = -7

    private fun writeDiagJson(ctx: Context, fileName: String, obj: JSONObject) {
        try {
            val dir = File(ctx.filesDir, "diag").apply { mkdirs() }
            val dst = File(dir, fileName)
            val tmp = File(dir, "$fileName.tmp")
            tmp.writeText(obj.toString(), Charsets.UTF_8)
            tmp.renameTo(dst)
        } catch (_: Throwable) {}
    }

    /** 构造受控通知点击 PendingIntent（恒带 FLAG_IMMUTABLE，仅携带整型 sessionId/notifyId） */
    fun buildWakePendingIntent(ctx: Context, sessionId: Int, notifyId: Int): PendingIntent {
        val wakeIntent = Intent(ctx, MainActivity::class.java).apply {
            action = ACTION_NOTIFY_WAKE
            putExtra(EXTRA_SESSION_ID, sessionId)
            putExtra(EXTRA_NOTIFY_ID, notifyId)
            addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP)
        }
        val reqCode = ((sessionId and 0xFF) shl 16) or (notifyId and 0xFFFF)
        return PendingIntent.getActivity(
            ctx,
            reqCode,
            wakeIntent,
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )
    }

    /** 投递代理通知并记录最近一次唤醒元数据 */
    fun postNotification(ctx: Context, sessionId: Int, notifyId: Int, title: String, body: String): Int {
        if (sessionId !in 0..4 || title.isEmpty()) return HW_E_PROTO
        return try {
            val nm = ctx.getSystemService(NotificationManager::class.java) ?: return HW_E_DEVICE
            val ch = NotificationChannel(CHANNEL_ID, "PhantomCore guest bridge", NotificationManager.IMPORTANCE_DEFAULT)
            nm.createNotificationChannel(ch)
            val pi = buildWakePendingIntent(ctx, sessionId, notifyId)
            val notif = Notification.Builder(ctx, CHANNEL_ID)
                .setContentTitle(title)
                .setContentText(body)
                .setSmallIcon(android.R.drawable.stat_notify_chat)
                .setContentIntent(pi)
                .setAutoCancel(true)
                .build()
            nm.notify("pc_bridge_$sessionId", notifyId, notif)
            writeDiagJson(
                ctx,
                "bridge_notify_last.json",
                JSONObject()
                    .put("sessionId", sessionId)
                    .put("notifyId", notifyId)
                    .put("tag", "pc_bridge_$sessionId")
                    .put("channelId", CHANNEL_ID)
                    .put("pendingIntentImmutable", true)
            )
            HW_OK
        } catch (_: Throwable) {
            HW_E_DEVICE
        }
    }

    /** 取消指定代理通知 */
    fun cancelNotification(ctx: Context, sessionId: Int, notifyId: Int): Int {
        if (sessionId !in 0..4) return HW_E_PROTO
        return try {
            val nm = ctx.getSystemService(NotificationManager::class.java) ?: return HW_E_DEVICE
            nm.cancel("pc_bridge_$sessionId", notifyId)
            HW_OK
        } catch (_: Throwable) {
            HW_E_DEVICE
        }
    }

    /** 清理全部桥接通知与 share_staging 缓存文件 */
    fun clearAllNotifications(ctx: Context) {
        try {
            ctx.getSystemService(NotificationManager::class.java)?.cancelAll()
        } catch (_: Throwable) {}
        try {
            val dir = File(ctx.cacheDir, "share_staging")
            if (dir.isDirectory) dir.listFiles()?.forEach { it.delete() }
        } catch (_: Throwable) {}
    }

    /** 校验并构造受控外部链接 Intent（严禁显式 ComponentName 与非白名单 Scheme） */
    fun handleOpenUri(ctx: Context, sessionId: Int, uriStr: String): Int {
        if (sessionId !in 0..4 || uriStr.isEmpty() || uriStr.length > 1024) return HW_E_PROTO
        if (uriStr.any { it.code < 0x20 || it.code == 0x7f || it.isWhitespace() || it == '\\' }) return HW_E_PROTO
        val lower = uriStr.lowercase()
        if (lower.contains("#intent") || lower.contains("intent:") || lower.contains("component=")) return HW_E_PROTO
        val scheme = when {
            lower.startsWith("https://") && uriStr.length > 8 -> "https"
            lower.startsWith("mailto:") && uriStr.contains("@") -> "mailto"
            lower.startsWith("geo:") && uriStr.length > 4 && (uriStr[4].isDigit() || uriStr[4] == '-') -> "geo"
            else -> return HW_E_PROTO
        }
        return try {
            val parsed = Uri.parse(uriStr)
            val viewIntent = Intent(Intent.ACTION_VIEW, parsed).apply {
                addCategory(Intent.CATEGORY_BROWSABLE)
                component = null
            }
            val resolved = ctx.packageManager.resolveActivity(viewIntent, 0) != null
            writeDiagJson(
                ctx,
                "bridge_intent_last.json",
                JSONObject()
                    .put("kind", "OPEN_URI")
                    .put("sessionId", sessionId)
                    .put("scheme", scheme)
                    .put("componentNull", viewIntent.component == null)
                    .put("resolved", resolved)
            )
            HW_OK
        } catch (_: Throwable) {
            HW_E_PROTO
        }
    }

    /** 校验 Guest 文件路径、防符号链接逃逸，拷贝进 share_staging/ 并以只读 ScopedFileProvider URI 导出 */
    fun handleShareFile(ctx: Context, sessionId: Int, guestPath: String, mime: String): Int {
        if (sessionId !in 0..4 || guestPath.isEmpty() || mime.length < 3 || mime.length > 128) return HW_E_PROTO
        if (!guestPath.startsWith("/data/local/tmp/")) return HW_E_PROTO
        if (guestPath.contains('\\') || guestPath.any { it.code < 0x20 || it.code == 0x7f }) return HW_E_PROTO
        val rel = guestPath.removePrefix("/data/local/tmp/")
        if (rel.isEmpty() || rel.split('/').any { it.isEmpty() || it == "." || it == ".." }) return HW_E_PROTO
        if (mime.count { it == '/' } != 1 || !Regex("^[a-zA-Z0-9.+-]+/[a-zA-Z0-9.+-]+$").matches(mime)) {
            return HW_E_PROTO
        }

        return try {
            val guestRoot = File(ctx.filesDir, "guest/rootfs/data/local/tmp").canonicalFile
            val src = File(guestRoot, rel).canonicalFile
            // 严禁符号链接越界读取 guest rootfs 之外的文件
            if (!src.path.startsWith(guestRoot.path + File.separator)) return HW_E_PROTO
            if (!src.isFile) return HW_E_PROTO
            if (src.length() > MAX_SHARE_BYTES) return HW_E_SIZE

            val safeName = src.name.replace(Regex("[^a-zA-Z0-9._-]"), "_").ifEmpty { "shared.bin" }
            val stageDir = File(ctx.cacheDir, "share_staging").apply { mkdirs() }
            val staged = File(stageDir, "s${sessionId}_$safeName")
            val tmp = File(stageDir, ".s${sessionId}_$safeName.tmp")
            src.inputStream().use { ins -> tmp.outputStream().use { outs -> ins.copyTo(outs) } }
            if (!tmp.renameTo(staged)) {
                tmp.copyTo(staged, overwrite = true)
                tmp.delete()
            }

            val uri = ScopedFileProvider.getUriForFile(ctx, staged)
            val shareIntent = Intent(Intent.ACTION_SEND).apply {
                type = mime
                putExtra(Intent.EXTRA_STREAM, uri)
                clipData = ClipData.newRawUri("phantomcore_share", uri)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                component = null
            }
            val hasGrantRead = (shareIntent.flags and Intent.FLAG_GRANT_READ_URI_PERMISSION) != 0
            val hasGrantWrite = (shareIntent.flags and Intent.FLAG_GRANT_WRITE_URI_PERMISSION) != 0
            val verifiedBytes = ctx.contentResolver.openInputStream(uri)?.use { it.readBytes().size } ?: -1
            if (!hasGrantRead || hasGrantWrite || shareIntent.component != null || verifiedBytes != staged.length().toInt()) {
                return HW_E_DEVICE
            }

            writeDiagJson(
                ctx,
                "bridge_intent_last.json",
                JSONObject()
                    .put("kind", "SHARE_FILE")
                    .put("sessionId", sessionId)
                    .put("contentUri", uri.toString())
                    .put("mime", mime)
                    .put("hasGrantRead", hasGrantRead)
                    .put("hasGrantWrite", hasGrantWrite)
                    .put("componentNull", shareIntent.component == null)
                    .put("verifiedBytes", verifiedBytes)
            )
            HW_OK
        } catch (_: SecurityException) {
            HW_E_PROTO
        } catch (_: Throwable) {
            HW_E_DEVICE
        }
    }
}
