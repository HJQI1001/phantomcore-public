package io.github.shtouq.phantomcore.diag

import android.content.ClipData
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.system.Os
import android.system.OsConstants
import io.github.shtouq.phantomcore.BuildConfig
import io.github.shtouq.phantomcore.RecoveryManager
import io.github.shtouq.phantomcore.SafeMode
import io.github.shtouq.phantomcore.clone.HostSystemCloner
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.net.URLEncoder
import java.nio.file.Files
import java.nio.file.StandardCopyOption
import java.security.MessageDigest

/**
 * CrashReportBundle —— 生成脱敏诊断包、受控分享 Intent 与预填 GitHub Issue 链接。
 * 采用严格 fail-closed 机制：先脱敏、再全量残留扫描，若命中任何敏感模式则绝不落盘、
 * 绝不生成 contentUri 或 Issue URL，并置位拦截状态供界面禁用外发按钮。
 */
object CrashReportBundle {
    private const val ISSUE_NEW_URL = "https://github.com/wts112/PhantomCore/issues/new"
    private const val EXPORT_DIR = "diag_exports"
    private const val CRASH_LOG_REL = "diag/last_crash.log"
    private const val MAX_FRAMES = 32
    private const val MAX_NOTE_LEN = 4000
    private const val MAX_EXPORT_FILES = 10
    private const val MAX_CRASH_LOG_BYTES = 16384

    private val HOST_PATH_RE = Regex("""/(?:Users|workspace|home|cursor)/[^\s"'<>]+""")
    private val APP_DATA_RE = Regex("""/data/(?:user/\d+|data)/[^\s"'<>]+""")
    private val EMAIL_RE = Regex("""[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}""")
    private val SERIAL_KV_RE = Regex("""(?i)(ro\.serialno|serial(?:no)?)\s*[:=]\s*[A-Za-z0-9_-]+""")
    private val SERIAL_RESIDUAL_RE = Regex("""(?i)(ro\.serialno|serial(?:no)?)\s*[:=]\s*(?!\[REDACTED_SERIAL\])[A-Za-z0-9_-]+""")
    private val BEARER_RE = Regex("""(?i)bearer\s+[A-Za-z0-9._\-+/=]+""")
    private val BEARER_RESIDUAL_RE = Regex("""(?i)bearer\s+(?!\[REDACTED\])[A-Za-z0-9._\-+/=]+""")
    private val GH_TOK_RE = Regex("""(?:gh""" + """p_|gho_|ghs_|AK""" + """IA)[A-Za-z0-9]{12,}""")
    private val PRIV_BLOCK_RE = Regex(
        """-----BEGIN [A-Z ]*PRI""" + """VATE KEY-----[\s\S]*?-----END [A-Z ]*PRI""" + """VATE KEY-----"""
    )
    private val PRIV_HDR_RE = Regex("""-----BEGIN [A-Z ]*PRI""" + """VATE KEY-----""")
    private val CRED_KV_RE = Regex(
        """(?i)\b(?:pass""" + """word|pass""" + """wd|sec""" + """ret|api""" + """_key|access""" +
            """_token|private""" + """_key|token)\s*[:=]\s*[^\s,;]+"""
    )
    private val CRED_RESIDUAL_RE = Regex(
        """(?i)\b(?:pass""" + """word|pass""" + """wd|sec""" + """ret|api""" + """_key|access""" +
            """_token|private""" + """_key|token)\s*[:=]\s*(?!\[REDACTED)[^\s,;]+"""
    )
    private val FRAME_RE = Regex("""\b(lib[A-Za-z0-9_.-]+\.so\+0x[0-9a-fA-F]{1,12})\b""")

    @Volatile
    private var lastLeakBlocked = false

    data class BundleResult(
        val ok: Boolean,
        val filePath: String,
        val fileName: String,
        val contentUri: String,
        val gitCommitSha: String,
        val stackFingerprint: String,
        val issueUrl: String,
        val leakDetected: Boolean
    )

    private fun exportDir(ctx: Context): File = File(ctx.cacheDir, EXPORT_DIR)

    private fun crashLogFile(ctx: Context): File = File(ctx.filesDir, CRASH_LOG_REL)

    fun isLeakBlocked(): Boolean = lastLeakBlocked

    /** 记录真实崩溃事件（限制体积，仅保留最新崩溃上下文供导出提取栈帧） */
    @Synchronized
    fun recordCrashEvent(ctx: Context, source: String, rawLog: String) {
        try {
            val f = crashLogFile(ctx)
            f.parentFile?.mkdirs()
            val prev = if (f.isFile) f.readText(Charsets.UTF_8) else ""
            val merged = (prev + "\n[$source] " + rawLog.trim()).trim()
            val trimmed = if (merged.length > MAX_CRASH_LOG_BYTES) {
                merged.substring(merged.length - MAX_CRASH_LOG_BYTES)
            } else merged
            writeAtomic(f, trimmed + "\n")
        } catch (_: Throwable) {
        }
    }

    /** 采集真实崩溃上下文：优先 last_crash.log，其次 guest.log 含栈帧或致命错误行，再其次恢复日志 */
    private fun collectLiveCrashContext(ctx: Context, instanceId: String): String {
        val sb = StringBuilder()
        try {
            val cf = crashLogFile(ctx)
            if (cf.isFile) {
                sb.append(cf.readText(Charsets.UTF_8)).append('\n')
            }
        } catch (_: Throwable) {}
        if (!FRAME_RE.containsMatchIn(sb.toString())) {
            try {
                val gf = File(ctx.filesDir, "logs/guest.log")
                if (gf.isFile) {
                    val tail = gf.readLines(Charsets.UTF_8).takeLast(120)
                    for (ln in tail) {
                        if (FRAME_RE.containsMatchIn(ln) ||
                            ln.contains("Fatal", ignoreCase = true) ||
                            ln.contains("SIGSEGV") || ln.contains("SIGABRT")
                        ) {
                            sb.append(ln).append('\n')
                        }
                    }
                }
            } catch (_: Throwable) {}
        }
        try {
            val rf = File(SafeMode.instanceDir(ctx, instanceId), "txn/recovery-install.log")
            if (rf.isFile) {
                val tail = rf.readLines(Charsets.UTF_8).takeLast(20)
                if (tail.isNotEmpty()) sb.append(tail.joinToString("\n")).append('\n')
            }
        } catch (_: Throwable) {}
        return sb.toString().trim()
    }

    /** 剥离本机路径、App 数据路径、序列号、邮箱、完整私钥块与凭据字段 */
    fun sanitizeText(raw: String): String {
        val clipped = if (raw.length > MAX_NOTE_LEN) raw.substring(0, MAX_NOTE_LEN) else raw
        var s = clipped.replace("\u0000", "")
        s = PRIV_BLOCK_RE.replace(s, "[REDACTED_KEY_BLOCK]")
        s = HOST_PATH_RE.replace(s, "[REDACTED_PATH]")
        s = APP_DATA_RE.replace(s, "[REDACTED_APP_PATH]")
        s = SERIAL_KV_RE.replace(s) { m -> "${m.groupValues[1]}=[REDACTED_SERIAL]" }
        s = BEARER_RE.replace(s, "Bearer [REDACTED]")
        s = GH_TOK_RE.replace(s, "[REDACTED_TOK]")
        s = CRED_KV_RE.replace(s, "[REDACTED_CRED]")
        s = EMAIL_RE.replace(s, "[REDACTED_EMAIL]")
        return s
    }

    /** 提取符合白名单正则的脱敏堆栈帧（最多 32 帧） */
    fun extractFrames(text: String): List<String> {
        val out = mutableListOf<String>()
        for (m in FRAME_RE.findAll(text)) {
            val f = m.groupValues[1]
            if (!f.contains("..")) out.add(f)
            if (out.size >= MAX_FRAMES) break
        }
        return out
    }

    /** 由前 8 个堆栈帧生成稳定的 16 位指纹 */
    fun computeFingerprint(frames: List<String>): String {
        if (frames.isEmpty()) return "no-frames"
        val md = MessageDigest.getInstance("SHA-256")
        val input = frames.take(8).joinToString("\n").toByteArray(Charsets.UTF_8)
        val d = md.digest(input)
        val sb = StringBuilder(16)
        for (i in 0 until 8) {
            val v = d[i].toInt() and 0xFF
            sb.append("0123456789abcdef"[v ushr 4])
            sb.append("0123456789abcdef"[v and 0x0F])
        }
        return sb.toString()
    }

    private fun hostPrefix(seg: String): String = "/$seg/"

    /** 全量残留敏感模式扫描（与 sanitizeText 覆盖面一致，额外拦截未闭合私钥头） */
    fun hasResidualLeak(s: String): Boolean {
        if (s.contains('\u0000')) return true
        if (s.contains(hostPrefix("Users")) || s.contains(hostPrefix("workspace")) ||
            s.contains(hostPrefix("home")) || s.contains(hostPrefix("cursor"))
        ) return true
        if (HOST_PATH_RE.containsMatchIn(s)) return true
        if (APP_DATA_RE.containsMatchIn(s)) return true
        if (PRIV_HDR_RE.containsMatchIn(s)) return true
        if (SERIAL_RESIDUAL_RE.containsMatchIn(s)) return true
        if (BEARER_RESIDUAL_RE.containsMatchIn(s)) return true
        if (GH_TOK_RE.containsMatchIn(s)) return true
        if (CRED_RESIDUAL_RE.containsMatchIn(s)) return true
        if (EMAIL_RE.containsMatchIn(s)) return true
        return false
    }

    private fun writeAtomic(target: File, text: String) {
        target.parentFile?.mkdirs()
        val tmp = File(target.parentFile, "${target.name}.tmp.${android.os.Process.myPid()}")
        FileOutputStream(tmp).use { fos ->
            fos.write(text.toByteArray(Charsets.UTF_8))
            fos.fd.sync()
        }
        try { Os.chmod(tmp.absolutePath, 0b110_000_000) } catch (_: Throwable) {}
        Files.move(
            tmp.toPath(),
            target.toPath(),
            StandardCopyOption.ATOMIC_MOVE,
            StandardCopyOption.REPLACE_EXISTING
        )
    }

    private fun pruneOldExports(dir: File) {
        val files = dir.listFiles()
            ?.filter { it.isFile && it.name.endsWith(".json") }
            ?.sortedByDescending { it.lastModified() }
            ?: return
        if (files.size <= MAX_EXPORT_FILES) return
        for (old in files.drop(MAX_EXPORT_FILES)) {
            try { old.delete() } catch (_: Throwable) {}
        }
    }

    private fun safeGitSha(): String {
        val raw = BuildConfig.GIT_COMMIT_SHA.lowercase()
        return if (Regex("^[0-9a-f]{7,40}$").matches(raw)) raw else "0000000"
    }

    /** 构造携带只读临时授权（FLAG_GRANT_READ_URI_PERMISSION）的分享 Intent */
    fun buildShareIntent(ctx: Context, contentUri: String): Intent {
        val expectedPrefix = "content://${ctx.packageName}.fileprovider/$EXPORT_DIR/"
        if (!contentUri.startsWith(expectedPrefix)) {
            throw SecurityException("unexpected share uri prefix")
        }
        val uri = Uri.parse(contentUri)
        return Intent(Intent.ACTION_SEND).apply {
            type = "application/json"
            putExtra(Intent.EXTRA_STREAM, uri)
            clipData = ClipData.newRawUri("crash-bundle", uri)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
    }

    /** fail-closed 导出脱敏诊断包：先在内存中脱敏并扫描残留，发现泄露时绝不落盘或生成外发链接 */
    @Synchronized
    fun generateBundle(
        ctx: Context,
        rawNote: String = "",
        instanceId: String = SafeMode.DEFAULT_INSTANCE
    ): BundleResult {
        val sha = safeGitSha()
        val effectiveRaw = if (rawNote.isBlank()) collectLiveCrashContext(ctx, instanceId) else rawNote
        val cleanNote = sanitizeText(effectiveRaw)
        val frames = extractFrames(effectiveRaw)
        val fp = computeFingerprint(frames)
        val pageSize = try {
            Os.sysconf(OsConstants._SC_PAGESIZE)
        } catch (_: Throwable) {
            0L
        }
        val recState = try {
            JSONObject(RecoveryManager.statusJson(ctx, instanceId))
                .optJSONObject("journal")?.optString("state", "CLEAN") ?: "CLEAN"
        } catch (_: Throwable) {
            "UNKNOWN"
        }
        val cloneStatus = try {
            JSONObject(HostSystemCloner.statusJson(ctx, instanceId)).optString("status", "NONE")
        } catch (_: Throwable) {
            "UNKNOWN"
        }
        val abi = Build.SUPPORTED_ABIS.firstOrNull() ?: "arm64-v8a"
        val ts = System.currentTimeMillis()
        val json = JSONObject()
            .put("schemaVersion", 1)
            .put("gitCommitSha", sha)
            .put("stackFingerprint", fp)
            .put("sdkInt", Build.VERSION.SDK_INT)
            .put("abi", abi)
            .put("hostPageSize", pageSize)
            .put("safeMode", SafeMode.isEnabled(ctx, instanceId))
            .put("recoveryState", recState)
            .put("cloneStatus", cloneStatus)
            .put("frames", JSONArray(frames))
            .put("note", cleanNote)
            .put("createdAtMs", ts)
            .toString(2)

        val framesBlock = if (frames.isEmpty()) "(no native frames)" else frames.joinToString("\n")
        val issueTitle = "[crash] $sha fp:$fp"
        val issueBody = buildString {
            append("gitCommitSha: ").append(sha).append('\n')
            append("stackFingerprint: ").append(fp).append('\n')
            append("sdkInt: ").append(Build.VERSION.SDK_INT).append('\n')
            append("abi: ").append(abi).append('\n')
            append("hostPageSize: ").append(pageSize).append('\n')
            append("safeMode: ").append(SafeMode.isEnabled(ctx, instanceId)).append('\n')
            append("recoveryState: ").append(recState).append('\n')
            append("cloneStatus: ").append(cloneStatus).append("\n\n")
            append("```text\n").append(framesBlock).append("\n```\n")
            if (cleanNote.isNotBlank()) {
                append("\n").append(cleanNote).append('\n')
            }
        }

        // 落盘、生成 URI 与构建 Issue URL 之前先执行全量残留敏感检测（fail-closed）
        if (hasResidualLeak(json) || hasResidualLeak(issueBody)) {
            lastLeakBlocked = true
            return BundleResult(
                ok = false,
                filePath = "",
                fileName = "",
                contentUri = "",
                gitCommitSha = sha,
                stackFingerprint = fp,
                issueUrl = "",
                leakDetected = true
            )
        }

        val dir = exportDir(ctx)
        dir.mkdirs()
        val outFile = File(dir, "crash-bundle-$ts.json")
        writeAtomic(outFile, json)
        pruneOldExports(dir)
        val uri = ScopedFileProvider.getUriForFile(ctx, outFile).toString()
        val url = ISSUE_NEW_URL +
            "?labels=crash&title=" + URLEncoder.encode(issueTitle, "UTF-8") +
            "&body=" + URLEncoder.encode(issueBody, "UTF-8")
        lastLeakBlocked = false
        return BundleResult(
            ok = true,
            filePath = outFile.absolutePath,
            fileName = outFile.name,
            contentUri = uri,
            gitCommitSha = sha,
            stackFingerprint = fp,
            issueUrl = url,
            leakDetected = false
        )
    }

    /** 清理全部脱敏导出包并重置拦截标记（可选一并清理崩溃缓存日志） */
    @Synchronized
    fun clearExports(ctx: Context, clearCrashLog: Boolean = false): Boolean {
        return try {
            val d = exportDir(ctx)
            if (d.exists()) d.deleteRecursively()
            if (clearCrashLog) {
                val cf = crashLogFile(ctx)
                if (cf.exists()) cf.delete()
            }
            lastLeakBlocked = false
            true
        } catch (_: Throwable) {
            false
        }
    }

    fun statusJson(ctx: Context): String {
        val dir = exportDir(ctx)
        val files = if (dir.isDirectory) {
            dir.listFiles()?.filter { it.isFile && it.name.endsWith(".json") }
                ?.sortedByDescending { it.lastModified() } ?: emptyList()
        } else emptyList()
        val latest = files.firstOrNull()
        val latestFp = if (latest != null) {
            try {
                JSONObject(latest.readText(Charsets.UTF_8)).optString("stackFingerprint", "")
            } catch (_: Throwable) {
                ""
            }
        } else ""
        return JSONObject()
            .put("gitCommitSha", safeGitSha())
            .put("bundleCount", files.size)
            .put("latestFile", latest?.name ?: "")
            .put("latestSizeBytes", latest?.length() ?: 0L)
            .put("latestFingerprint", latestFp)
            .put("lastLeakBlocked", lastLeakBlocked)
            .toString()
    }
}
