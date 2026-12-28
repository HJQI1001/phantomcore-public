package io.github.shtouq.phantomcore.fusion

import android.content.Context
import io.github.shtouq.phantomcore.CtlClient
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

/**
 * FusionSessionStore —— 通过监督进程 ctl.sock (PC_CTL_FUSION_SESSION=17) 管理融合模式会话。
 * 保持零外部依赖，仅使用 Android SDK 与 org.json；当控制面暂不可达时可只读回退 fusion_sessions.json。
 */
object FusionSessionStore {
    const val MAX_SESSIONS = 4
    const val FLAG_STEALTH_BG = 1
    const val FLAG_PINNED = 2
    const val STATE_IDLE = 0
    const val STATE_FOREGROUND = 1
    const val STATE_BACKGROUND = 2
    const val STATE_FROZEN = 3

    data class FusionSession(
        val sessionId: Int,
        val vuid: Int,
        val hostTaskId: Int,
        val virtualDisplayId: Int,
        val reportedDisplayId: Int,
        val flags: Int,
        val state: Int,
        val sinkMode: String,
        val label: String
    ) {
        val stealthBg: Boolean get() = (flags and FLAG_STEALTH_BG) != 0
        val pinned: Boolean get() = (flags and FLAG_PINNED) != 0
    }

    data class FusionSnapshot(
        val ok: Boolean,
        val status: Int,
        val maxSessions: Int,
        val count: Int,
        val activeSessionId: Int,
        val leaseGen: Long,
        val reportedDisplayId: Int,
        val invariantOk: Boolean,
        val sessions: List<FusionSession>,
        val error: String,
        val rawJson: String
    )

    /** 清洗显示名称：去掉空白、控制字符、引号与反斜杠，按 UTF-8 控制在 60 字节内 */
    fun sanitizeLabel(raw: String): String {
        val sb = StringBuilder()
        var bytes = 0
        for (ch in raw.trim()) {
            if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '"' || ch == '\\' || ch.code < 0x20 || ch.code == 0x7f) {
                continue
            }
            val chBytes = ch.toString().toByteArray(Charsets.UTF_8).size
            if (bytes + chBytes > 60) break
            sb.append(ch)
            bytes += chBytes
        }
        return if (sb.isEmpty()) "融合会话" else sb.toString()
    }

    private fun parseSnapshot(st: Int, body: String): FusionSnapshot {
        return try {
            val obj = JSONObject(body)
            val ok = (st == 0 && obj.optInt("ok", 0) == 1)
            val arr = obj.optJSONArray("sessions") ?: JSONArray()
            val list = ArrayList<FusionSession>(arr.length())
            for (i in 0 until arr.length()) {
                val item = arr.optJSONObject(i) ?: continue
                list.add(
                    FusionSession(
                        sessionId = item.optInt("session_id", 0),
                        vuid = item.optInt("vuid", 0),
                        hostTaskId = item.optInt("host_task_id", 0),
                        virtualDisplayId = item.optInt("virtual_display_id", 0),
                        reportedDisplayId = item.optInt("reported_display_id", 0),
                        flags = item.optInt("flags", 0),
                        state = item.optInt("state", STATE_IDLE),
                        sinkMode = item.optString("sink_mode", "OFFSCREEN"),
                        label = item.optString("label", "")
                    )
                )
            }
            FusionSnapshot(
                ok = ok,
                status = st,
                maxSessions = obj.optInt("max_sessions", MAX_SESSIONS),
                count = obj.optInt("count", list.size),
                activeSessionId = obj.optInt("active_session_id", 0),
                leaseGen = obj.optLong("lease_gen", 0L),
                reportedDisplayId = obj.optInt("reported_display_id", 0),
                invariantOk = obj.optInt("invariant_ok", 0) == 1,
                sessions = list,
                error = obj.optString("err", ""),
                rawJson = body
            )
        } catch (t: Throwable) {
            FusionSnapshot(
                ok = false,
                status = st,
                maxSessions = MAX_SESSIONS,
                count = 0,
                activeSessionId = 0,
                leaseGen = 0L,
                reportedDisplayId = 0,
                invariantOk = false,
                sessions = emptyList(),
                error = t.message ?: "parse_error",
                rawJson = body
            )
        }
    }

    private fun callCtl(ctx: Context, payload: String): FusionSnapshot {
        val (st, body) = CtlClient.call(ctx.filesDir.absolutePath, CtlClient.CMD_FUSION_SESSION, payload)
        return parseSnapshot(st, body)
    }

    /** 查询全部融合会话；控制面暂不可达时回退读取最近一次原子快照文件 */
    fun list(ctx: Context): FusionSnapshot {
        val snap = callCtl(ctx, "op=list")
        if (snap.ok) return snap
        return try {
            val f = File(ctx.filesDir, "run/fusion_sessions.json")
            if (f.isFile) parseSnapshot(0, f.readText(Charsets.UTF_8)) else snap
        } catch (_: Throwable) {
            snap
        }
    }

    fun getSession(ctx: Context, sessionId: Int): FusionSession? {
        if (sessionId !in 1..MAX_SESSIONS) return null
        return list(ctx).sessions.firstOrNull { it.sessionId == sessionId }
    }

    fun create(ctx: Context, vuid: Int, taskId: Int, flags: Int, label: String): FusionSnapshot {
        val cleanLabel = sanitizeLabel(label)
        return callCtl(ctx, "op=create vuid=$vuid task_id=$taskId flags=$flags label=$cleanLabel")
    }

    fun focus(ctx: Context, sessionId: Int): FusionSnapshot {
        return callCtl(ctx, "op=focus id=$sessionId")
    }

    fun background(ctx: Context, sessionId: Int): FusionSnapshot {
        return callCtl(ctx, "op=background id=$sessionId")
    }

    fun update(
        ctx: Context,
        sessionId: Int,
        taskId: Int? = null,
        flags: Int? = null,
        label: String? = null
    ): FusionSnapshot {
        val parts = ArrayList<String>()
        parts.add("op=update")
        parts.add("id=$sessionId")
        if (taskId != null) parts.add("task_id=$taskId")
        if (flags != null) parts.add("flags=$flags")
        if (label != null) parts.add("label=${sanitizeLabel(label)}")
        return callCtl(ctx, parts.joinToString(" "))
    }

    fun destroy(ctx: Context, sessionId: Int): FusionSnapshot {
        return callCtl(ctx, "op=destroy id=$sessionId")
    }

    fun clear(ctx: Context): FusionSnapshot {
        return callCtl(ctx, "op=clear")
    }
}
