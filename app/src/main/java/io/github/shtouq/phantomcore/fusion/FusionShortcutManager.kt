package io.github.shtouq.phantomcore.fusion

import android.content.Context
import android.content.Intent
import android.content.pm.ShortcutInfo
import android.content.pm.ShortcutManager
import android.graphics.drawable.Icon
import android.net.Uri
import io.github.shtouq.phantomcore.MainActivity

/**
 * FusionShortcutManager —— 使用原生 ShortcutManager 创建与同步融合会话桌面快捷方式。
 * 安全约束：快捷方式 Intent 仅携带整型 session_id，严禁夹带命令字符串或文件路径；
 * 桌面不支持固定弹窗时如实返回 pin_unsupported，不虚报成功。
 */
object FusionShortcutManager {
    const val ACTION_LAUNCH_SHORTCUT = "io.github.shtouq.phantomcore.FUSION_SHORTCUT"
    const val EXTRA_SHORTCUT_SESSION_ID = "pc.fusion.shortcut_session_id"

    data class PinResult(
        val supported: Boolean,
        val requested: Boolean,
        val status: String,
        val shortcutId: String,
        val intentAction: String,
        val intentData: String,
        val extraKeys: List<String>,
        val dynamicCount: Int,
        val pinnedCount: Int
    )

    /** 构造受控桌面快捷方式 Intent：仅允许目标 MainActivity 与单个整型会话 ID */
    fun buildShortcutIntent(ctx: Context, sessionId: Int): Intent {
        require(sessionId in 1..FusionSessionStore.MAX_SESSIONS) { "invalid sessionId=$sessionId" }
        return Intent(ctx, MainActivity::class.java).apply {
            action = ACTION_LAUNCH_SHORTCUT
            data = Uri.parse("phantomcore-fusion://shortcut/$sessionId")
            putExtra(EXTRA_SHORTCUT_SESSION_ID, sessionId)
        }
    }

    private fun buildShortcutInfo(ctx: Context, session: FusionSessionStore.FusionSession): ShortcutInfo {
        val label = session.label.ifEmpty { "Fusion #${session.sessionId}" }
        return ShortcutInfo.Builder(ctx, "pc_fusion_${session.sessionId}")
            .setShortLabel(label)
            .setLongLabel("PhantomCore · $label")
            .setIcon(Icon.createWithResource(ctx, android.R.drawable.sym_def_app_icon))
            .setIntent(buildShortcutIntent(ctx, session.sessionId))
            .build()
    }

    /** 同步当前存活融合会话至动态快捷方式列表（最多 4 条） */
    fun syncDynamicShortcuts(ctx: Context, sessions: List<FusionSessionStore.FusionSession>): Int {
        val sm = ctx.getSystemService(ShortcutManager::class.java) ?: return 0
        val infos = sessions
            .filter { it.sessionId in 1..FusionSessionStore.MAX_SESSIONS }
            .take(FusionSessionStore.MAX_SESSIONS)
            .map { buildShortcutInfo(ctx, it) }
        return try {
            sm.dynamicShortcuts = infos
            sm.dynamicShortcuts.size
        } catch (_: Throwable) {
            0
        }
    }

    /** 清空全部动态快捷方式 */
    fun clearDynamicShortcuts(ctx: Context) {
        try {
            ctx.getSystemService(ShortcutManager::class.java)?.removeAllDynamicShortcuts()
        } catch (_: Throwable) {}
    }

    /** 请求创建桌面固定快捷方式，并诚实回报系统支持状态与请求结果 */
    fun requestPinShortcut(ctx: Context, session: FusionSessionStore.FusionSession): PinResult {
        val shortcutId = "pc_fusion_${session.sessionId}"
        val intent = buildShortcutIntent(ctx, session.sessionId)
        val extraKeys = intent.extras?.keySet()?.sorted() ?: emptyList()
        val sm = ctx.getSystemService(ShortcutManager::class.java)
            ?: return PinResult(
                supported = false,
                requested = false,
                status = "pin_unsupported",
                shortcutId = shortcutId,
                intentAction = intent.action ?: "",
                intentData = intent.dataString ?: "",
                extraKeys = extraKeys,
                dynamicCount = 0,
                pinnedCount = 0
            )

        val currentSessions = FusionSessionStore.list(ctx).sessions.ifEmpty { listOf(session) }
        val dynamicCount = syncDynamicShortcuts(ctx, currentSessions)
        val info = buildShortcutInfo(ctx, session)
        val supported = try { sm.isRequestPinShortcutSupported } catch (_: Throwable) { false }
        if (!supported) {
            val pinnedCount = try { sm.pinnedShortcuts.size } catch (_: Throwable) { 0 }
            return PinResult(
                supported = false,
                requested = false,
                status = "pin_unsupported",
                shortcutId = shortcutId,
                intentAction = intent.action ?: "",
                intentData = intent.dataString ?: "",
                extraKeys = extraKeys,
                dynamicCount = dynamicCount,
                pinnedCount = pinnedCount
            )
        }

        val ok = try { sm.requestPinShortcut(info, null) } catch (_: Throwable) { false }
        if (ok && !session.pinned) {
            FusionSessionStore.update(ctx, session.sessionId, flags = session.flags or FusionSessionStore.FLAG_PINNED)
        }
        val pinnedCount = try { sm.pinnedShortcuts.size } catch (_: Throwable) { 0 }
        return PinResult(
            supported = true,
            requested = ok,
            status = if (ok) "pin_requested" else "pin_rejected",
            shortcutId = shortcutId,
            intentAction = intent.action ?: "",
            intentData = intent.dataString ?: "",
            extraKeys = extraKeys,
            dynamicCount = dynamicCount,
            pinnedCount = pinnedCount
        )
    }
}
